#!/usr/bin/env python3
"""pielink.py -- links clang's ARM ELF objects into an AAR app image (profile A32).

AAR (Amiga ARM Runtime, spec/aar.md section 2.2) loads position-independent
ELF images: ET_DYN, EM_ARM, EABI5 hard-float, every relocation
R_ARM_RELATIVE from PT_DYNAMIC, one AAR note in a PT_NOTE segment, no
PT_INTERP and no DT_NEEDED. The AAR SDK links with GNU ld and
libaar/a32/aar.ld; this does the same job for a Mac that has Apple's clang
but no ELF linker, with a similar layout:

  * a read-only, executable segment at vaddr 0: .text.aar_start first (the
    entry, symbol aar_start), then .text*, .rodata*, the generated .rel.dyn
    and .dynamic, and the objects' .note.aar
  * a read-write segment on the next 4 KiB boundary: .data* (including
    .data.rel.ro), then .bss* (memsz beyond filesz)
  * PT_LOAD x2, PT_NOTE, PT_DYNAMIC; section headers, a symbol table with the
    objects' mapping symbols ($a/$d), so llvm-objdump shows literal pools

Relocations (ARM state, implicit addends): R_ARM_ABS32 (written as S + A and
listed as R_ARM_RELATIVE), REL32, CALL, JUMP24, MOVW_PREL_NC, MOVT_PREL; NONE
and V4BX are ignored. Anything else is an error, as are undefined symbols,
COMMON symbols, GOT relocations and an ABS32 in a read-only section (only the
RW segment of this layout takes relocations): compile with -fPIE
-fvisibility=hidden -fno-common, so every reference is PC-relative or a
pointer in .data / .data.rel.ro. Unwind tables (.ARM.exidx/.ARM.extab) are
discarded, as in aar.ld.

usage: pielink.py -o app.elf [--map app.map] obj.o ...

Copyright (c) 2026 bubbob42
SPDX-License-Identifier: MIT
"""

import argparse
import struct
import sys

SHT_NULL, SHT_PROGBITS, SHT_SYMTAB, SHT_STRTAB = 0, 1, 2, 3
SHT_RELA, SHT_DYNAMIC, SHT_NOTE, SHT_NOBITS, SHT_REL = 4, 6, 7, 8, 9
SHF_WRITE, SHF_ALLOC, SHF_EXECINSTR = 1, 2, 4
SHN_UNDEF, SHN_ABS, SHN_COMMON = 0, 0xFFF1, 0xFFF2
STB_LOCAL, STB_GLOBAL, STB_WEAK = 0, 1, 2
STT_NOTYPE, STT_OBJECT, STT_FUNC, STT_SECTION, STT_FILE = 0, 1, 2, 3, 4

R_ARM_NONE, R_ARM_ABS32, R_ARM_REL32 = 0, 2, 3
R_ARM_CALL, R_ARM_JUMP24, R_ARM_V4BX = 28, 29, 40
R_ARM_MOVW_PREL_NC, R_ARM_MOVT_PREL = 45, 46
R_ARM_RELATIVE = 23
GOT_TYPES = {25: "R_ARM_GOTOFF32", 26: "R_ARM_GOT_BREL", 96: "R_ARM_GOT_PREL",
             95: "R_ARM_GOT_ABS", 24: "R_ARM_BASE_PREL"}

PT_LOAD, PT_DYNAMIC, PT_NOTE = 1, 2, 4
PF_X, PF_W, PF_R = 1, 2, 4
DT_NULL, DT_REL, DT_RELSZ, DT_RELENT, DT_RELCOUNT = 0, 17, 18, 19, 0x6FFFFFFA
EF_ARM_EABI5_HARD = 0x05000400

TEXT_OFF = 0x1000           # file offset of the first segment (vaddr 0)
PAGE = 0x1000
DATA_ALIGN = 0x1000         # aar.ld: the RW segment on a 4 KiB boundary
DYN_ENTRIES = 5


class LinkError(Exception):
    pass


def cstr(data, off):
    end = data.index(b"\0", off)
    return data[off:end].decode("ascii", "replace")


def sext(v, bits):
    v &= (1 << bits) - 1
    return v - (1 << bits) if v & (1 << (bits - 1)) else v


def align(v, a):
    a = max(a, 1)
    return (v + a - 1) & ~(a - 1)


class Section(object):
    def __init__(self, obj, idx, name, typ, flags, data, size, alignment):
        self.obj, self.idx, self.name = obj, idx, name
        self.typ, self.flags, self.data = typ, flags, bytearray(data)
        self.size, self.align = size, max(alignment, 1)
        self.kind = None        # 'text0', 'text', 'rodata', 'data', 'bss', 'note'
        self.vaddr = None


class Obj(object):
    def __init__(self, path):
        self.path = path
        raw = open(path, "rb").read()
        if raw[:4] != b"\x7fELF" or raw[4] != 1 or raw[5] != 1:
            raise LinkError("%s: not a little-endian ELF32 object" % path)
        (etype, machine) = struct.unpack_from("<HH", raw, 16)
        if etype != 1 or machine != 40:
            raise LinkError("%s: not an ARM relocatable object" % path)
        shoff, = struct.unpack_from("<I", raw, 32)
        shentsize, shnum, shstrndx = struct.unpack_from("<HHH", raw, 46)
        hdrs = [struct.unpack_from("<IIIIIIIIII", raw, shoff + i * shentsize) for i in range(shnum)]
        names = hdrs[shstrndx]
        self.sections = []
        self.rels = {}
        self.symbols = []
        symtab = None
        for i, h in enumerate(hdrs):
            name = cstr(raw, names[4] + h[0])
            typ, flags, off, size, link, info, alignment = h[1], h[2], h[4], h[5], h[6], h[7], h[8]
            data = b"" if typ == SHT_NOBITS else raw[off:off + size]
            self.sections.append(Section(self, i, name, typ, flags, data, size, alignment))
            if typ == SHT_SYMTAB:
                symtab = (off, size, link)
            elif typ == SHT_REL:
                ents = [struct.unpack_from("<II", raw, off + k * 8) for k in range(size // 8)]
                self.rels[info] = ents
            elif typ == SHT_RELA and (hdrs[info][2] & SHF_ALLOC):
                raise LinkError("%s: RELA relocations for %s (not expected from clang)" % (path, name))
        if symtab:
            off, size, link = symtab
            stroff = hdrs[link][4]
            for k in range(size // 16):
                st_name, st_value, st_size, st_info, st_other, st_shndx = \
                    struct.unpack_from("<IIIBBH", raw, off + k * 16)
                self.symbols.append((cstr(raw, stroff + st_name), st_value, st_size,
                                     st_info, st_other, st_shndx))


def classify(sec):
    n = sec.name
    if not (sec.flags & SHF_ALLOC):
        return None
    if n.startswith(".ARM.exidx") or n.startswith(".ARM.extab") or n == ".note.GNU-stack":
        return None
    if n == ".text.aar_start":
        return "text0"
    if n.startswith(".text"):
        return "text"
    if n.startswith(".rodata"):
        return "rodata"
    if n == ".note.aar":
        return "note"
    if sec.typ == SHT_NOBITS or n.startswith(".bss"):
        return "bss"
    if n.startswith(".data"):
        return "data"
    raise LinkError("%s: section %s is not supported" % (sec.obj.path, n))


def link(paths):
    objs = [Obj(p) for p in paths]
    kept = {"text0": [], "text": [], "rodata": [], "note": [], "data": [], "bss": []}
    for o in objs:
        for s in o.sections:
            s.kind = classify(s)
            if s.kind:
                kept[s.kind].append(s)
    if not kept["text0"]:
        raise LinkError("no .text.aar_start: the entry must be in it")
    if not kept["note"]:
        raise LinkError("no .note.aar: put AAR_NOTE() in a source")

    # globals
    glob = {}
    for o in objs:
        for (name, value, size, info, other, shndx) in o.symbols:
            bind = info >> 4
            if shndx == SHN_COMMON:
                raise LinkError("%s: COMMON symbol %s (compile with -fno-common)" % (o.path, name))
            if bind in (STB_GLOBAL, STB_WEAK) and shndx != SHN_UNDEF:
                if name in glob and bind == STB_GLOBAL and glob[name][3] == STB_GLOBAL:
                    raise LinkError("%s: %s defined twice" % (o.path, name))
                if name not in glob or bind == STB_GLOBAL:
                    glob[name] = (o, shndx, value, bind)

    # how many ABS32 relocations become R_ARM_RELATIVE
    nrel = 0
    for o in objs:
        for tidx, ents in o.rels.items():
            if o.sections[tidx].kind:
                nrel += sum(1 for (_, info) in ents if (info & 0xFF) == R_ARM_ABS32)
    reldyn_size = nrel * 8
    dynamic_size = DYN_ENTRIES * 8

    # layout: the text segment
    addr = 0
    for kind in ("text0", "text", "rodata"):
        for s in kept[kind]:
            addr = align(addr, s.align)
            s.vaddr = addr
            addr += s.size
    text_end = addr
    addr = align(addr, 4)
    reldyn_vaddr = addr
    addr += reldyn_size
    addr = align(addr, 4)
    dynamic_vaddr = addr
    addr += dynamic_size
    addr = align(addr, 4)
    note_vaddr = addr
    for s in kept["note"]:
        addr = align(addr, s.align)
        s.vaddr = addr
        addr += s.size
    note_end = addr
    seg1_size = addr
    # the data segment
    data_vaddr = align(seg1_size, DATA_ALIGN)
    addr = data_vaddr
    for s in kept["data"]:
        addr = align(addr, s.align)
        s.vaddr = addr
        addr += s.size
    data_end = addr
    bss_vaddr = addr
    for s in kept["bss"]:
        addr = align(addr, s.align)
        s.vaddr = addr
        addr += s.size
    bss_end = addr

    def sym_addr(o, symidx, where):
        name, value, size, info, other, shndx = o.symbols[symidx]
        typ, bind = info & 0xF, info >> 4
        if shndx == SHN_UNDEF:
            if name not in glob:
                raise LinkError("%s: undefined symbol %s (in %s)" % (o.path, name, where))
            go, gshndx, gvalue, _ = glob[name]
            sec = go.sections[gshndx]
            if not sec.kind:
                raise LinkError("%s: %s lies in discarded section %s" % (go.path, name, sec.name))
            return sec.vaddr + gvalue
        if shndx == SHN_ABS:
            raise LinkError("%s: absolute symbol %s cannot be relocated in a PIE" % (o.path, name))
        sec = o.sections[shndx]
        if not sec.kind:
            raise LinkError("%s: %s refers to discarded section %s" % (o.path, where, sec.name))
        return sec.vaddr + (0 if typ == STT_SECTION else value)

    dynrel = []
    textrel = 0
    for o in objs:
        for tidx, ents in sorted(o.rels.items()):
            sec = o.sections[tidx]
            if not sec.kind:
                continue
            if sec.typ == SHT_NOBITS:
                raise LinkError("%s: relocations in %s" % (o.path, sec.name))
            for (off, info) in ents:
                rtype, symidx = info & 0xFF, info >> 8
                where = "%s+0x%x" % (sec.name, off)
                p = sec.vaddr + off
                if rtype in (R_ARM_NONE, R_ARM_V4BX):
                    continue
                if rtype in GOT_TYPES:
                    raise LinkError("%s: %s at %s: compile with -fPIE -fvisibility=hidden"
                                    % (o.path, GOT_TYPES[rtype], where))
                s = sym_addr(o, symidx, where)
                word, = struct.unpack_from("<I", sec.data, off)
                if rtype == R_ARM_ABS32:
                    v = (s + word) & 0xFFFFFFFF
                    struct.pack_into("<I", sec.data, off, v)
                    dynrel.append(p)
                    if sec.kind in ("text0", "text", "rodata"):
                        raise LinkError("%s: absolute pointer in read-only %s (make the object "
                                        "writable or the reference PC-relative)" % (o.path, where))
                elif rtype == R_ARM_REL32:
                    v = (s + word - p) & 0xFFFFFFFF
                    struct.pack_into("<I", sec.data, off, v)
                elif rtype in (R_ARM_CALL, R_ARM_JUMP24):
                    if s & 1:
                        raise LinkError("%s: branch to Thumb code at %s (build with -marm)" % (o.path, where))
                    a = sext(word & 0xFFFFFF, 24) << 2
                    d = s + a - p
                    if d & 3 or not -(1 << 25) <= d < (1 << 25):
                        raise LinkError("%s: branch out of range at %s" % (o.path, where))
                    word = (word & 0xFF000000) | ((d >> 2) & 0xFFFFFF)
                    struct.pack_into("<I", sec.data, off, word)
                elif rtype in (R_ARM_MOVW_PREL_NC, R_ARM_MOVT_PREL):
                    a = sext(((word >> 4) & 0xF000) | (word & 0xFFF), 16)
                    v = (s + a - p) & 0xFFFFFFFF
                    imm = v & 0xFFFF if rtype == R_ARM_MOVW_PREL_NC else (v >> 16) & 0xFFFF
                    word = (word & 0xFFF0F000) | ((imm & 0xF000) << 4) | (imm & 0xFFF)
                    struct.pack_into("<I", sec.data, off, word)
                else:
                    raise LinkError("%s: relocation type %d at %s is not supported" % (o.path, rtype, where))
    if len(dynrel) != nrel:
        raise LinkError("internal: %d relative relocations counted, %d made" % (nrel, len(dynrel)))

    entry_obj, entry_shndx, entry_value, _ = glob.get("aar_start", (None, None, None, None))
    if entry_obj is None:
        raise LinkError("no aar_start symbol")
    entry = entry_obj.sections[entry_shndx].vaddr + entry_value

    return {
        "objs": objs, "kept": kept, "glob": glob, "entry": entry,
        "text_end": text_end, "reldyn": (reldyn_vaddr, sorted(dynrel)),
        "dynamic_vaddr": dynamic_vaddr, "note": (note_vaddr, note_end),
        "seg1_size": seg1_size, "data": (data_vaddr, data_end), "bss": (bss_vaddr, bss_end),
        "textrel": textrel,
    }


def build_image(L):
    kept = L["kept"]
    seg1 = bytearray(L["seg1_size"])
    for kind in ("text0", "text", "rodata", "note"):
        for s in kept[kind]:
            seg1[s.vaddr:s.vaddr + s.size] = s.data
    reldyn_vaddr, rels = L["reldyn"]
    for k, p in enumerate(rels):
        struct.pack_into("<II", seg1, reldyn_vaddr + k * 8, p, R_ARM_RELATIVE)
    dyn = [(DT_REL, reldyn_vaddr), (DT_RELSZ, len(rels) * 8), (DT_RELENT, 8),
           (DT_RELCOUNT, len(rels)), (DT_NULL, 0)]
    for k, (tag, val) in enumerate(dyn):
        struct.pack_into("<II", seg1, L["dynamic_vaddr"] + k * 8, tag, val)
    data_vaddr, data_end = L["data"]
    seg2 = bytearray(data_end - data_vaddr)
    for s in kept["data"]:
        seg2[s.vaddr - data_vaddr:s.vaddr - data_vaddr + s.size] = s.data
    return seg1, seg2


def write_elf(path, L):
    seg1, seg2 = build_image(L)
    kept = L["kept"]
    data_vaddr, data_end = L["data"]
    bss_vaddr, bss_end = L["bss"]
    reldyn_vaddr, rels = L["reldyn"]
    note_vaddr, note_end = L["note"]

    text_foff = TEXT_OFF
    data_foff = align(text_foff + len(seg1), PAGE) + (data_vaddr % PAGE)

    # symbol table: mapping symbols and functions/objects, locals first
    strtab = bytearray(b"\0")

    def addstr(s):
        off = len(strtab)
        strtab.extend(s.encode("ascii") + b"\0")
        return off

    locs, globs = [], []
    for o in L["objs"]:
        for (name, value, size, info, other, shndx) in o.symbols:
            typ, bind = info & 0xF, info >> 4
            if shndx in (SHN_UNDEF, SHN_ABS, SHN_COMMON) or not name or typ in (STT_SECTION, STT_FILE):
                continue
            sec = o.sections[shndx]
            if not sec.kind:
                continue
            ent = (name, sec.vaddr + value, size, info, sec.kind)
            (locs if bind == STB_LOCAL else globs).append(ent)

    shnames = bytearray(b"\0")

    def shname(s):
        off = len(shnames)
        shnames.extend(s.encode("ascii") + b"\0")
        return off

    # output sections: (name, type, flags, vaddr, foff, size, link, info, align, entsize)
    out = [None]
    text_end = L["text_end"]
    text_lo = 0
    ro = [s for s in kept["rodata"]]
    ro_lo = ro[0].vaddr if ro else text_end
    code_end = ro_lo
    out.append([".text", SHT_PROGBITS, SHF_ALLOC | SHF_EXECINSTR, text_lo, text_foff + text_lo,
                code_end - text_lo, 0, 0, 4, 0])
    if ro:
        out.append([".rodata", SHT_PROGBITS, SHF_ALLOC, ro_lo, text_foff + ro_lo,
                    text_end - ro_lo, 0, 0, 4, 0])
    out.append([".rel.dyn", SHT_REL, SHF_ALLOC, reldyn_vaddr, text_foff + reldyn_vaddr,
                len(rels) * 8, 0, 0, 4, 8])
    out.append([".dynamic", SHT_DYNAMIC, SHF_ALLOC, L["dynamic_vaddr"], text_foff + L["dynamic_vaddr"],
                DYN_ENTRIES * 8, 0, 0, 4, 8])
    out.append([".note.aar", SHT_NOTE, SHF_ALLOC, note_vaddr, text_foff + note_vaddr,
                note_end - note_vaddr, 0, 0, 4, 0])
    out.append([".data", SHT_PROGBITS, SHF_ALLOC | SHF_WRITE, data_vaddr, data_foff,
                data_end - data_vaddr, 0, 0, 8, 0])
    out.append([".bss", SHT_NOBITS, SHF_ALLOC | SHF_WRITE, bss_vaddr, data_foff + (bss_vaddr - data_vaddr),
                bss_end - bss_vaddr, 0, 0, 8, 0])
    kind_index = {"text0": 1, "text": 1}
    idx = 2
    if ro:
        kind_index["rodata"] = idx
        idx += 1
    kind_index["note"] = idx + 2
    kind_index["data"] = idx + 3
    kind_index["bss"] = idx + 4

    symtab = bytearray(16)          # the null symbol
    for (name, value, size, info, kind) in locs + globs:
        symtab.extend(struct.pack("<IIIBBH", addstr(name), value, size, info, 0, kind_index[kind]))
    first_global = 1 + len(locs)

    body = bytearray()
    pos = data_foff + len(seg2)
    pos = align(pos, 4)
    symtab_off = pos
    pos += len(symtab)
    strtab_off = pos
    pos += len(strtab)
    i_symtab = len(out)
    out.append([".symtab", SHT_SYMTAB, 0, 0, symtab_off, len(symtab), i_symtab + 1, first_global, 4, 16])
    out.append([".strtab", SHT_STRTAB, 0, 0, strtab_off, len(strtab), 0, 0, 1, 0])
    shstr_index = len(out)
    out.append([".shstrtab", SHT_STRTAB, 0, 0, 0, 0, 0, 0, 1, 0])
    for s in out[1:]:
        s[0] = shname(s[0])
    shstr_off = pos
    out[shstr_index][4] = shstr_off
    out[shstr_index][5] = len(shnames)
    pos += len(shnames)
    shoff = align(pos, 4)

    phdrs = [
        (PT_LOAD, text_foff, 0, 0, len(seg1), len(seg1), PF_R | PF_X, PAGE),
        (PT_LOAD, data_foff, data_vaddr, data_vaddr, len(seg2), bss_end - data_vaddr, PF_R | PF_W, PAGE),
        (PT_NOTE, text_foff + note_vaddr, note_vaddr, note_vaddr, note_end - note_vaddr,
         note_end - note_vaddr, PF_R, 4),
        (PT_DYNAMIC, text_foff + L["dynamic_vaddr"], L["dynamic_vaddr"], L["dynamic_vaddr"],
         DYN_ENTRIES * 8, DYN_ENTRIES * 8, PF_R, 4),
    ]
    if 52 + 32 * len(phdrs) > TEXT_OFF:
        raise LinkError("program headers do not fit before the text")

    img = bytearray(shoff + 40 * len(out))
    ident = b"\x7fELF" + bytes([1, 1, 1, 0]) + bytes(8)
    struct.pack_into("<16sHHIIIIIHHHHHH", img, 0, ident, 3, 40, 1, L["entry"], 52, shoff,
                     EF_ARM_EABI5_HARD, 52, 32, len(phdrs), 40, len(out), shstr_index)
    for k, ph in enumerate(phdrs):
        struct.pack_into("<IIIIIIII", img, 52 + k * 32, *ph)
    img[text_foff:text_foff + len(seg1)] = seg1
    img[data_foff:data_foff + len(seg2)] = seg2
    img[symtab_off:symtab_off + len(symtab)] = symtab
    img[strtab_off:strtab_off + len(strtab)] = strtab
    img[shstr_off:shstr_off + len(shnames)] = shnames
    for k, s in enumerate(out):
        if s is None:
            continue
        struct.pack_into("<IIIIIIIIII", img, shoff + k * 40, *s)
    open(path, "wb").write(img)
    return len(img)


def write_map(path, L, size):
    with open(path, "w") as f:
        f.write("image %d bytes, entry 0x%x\n" % (size, L["entry"]))
        f.write("text segment 0x0-0x%x, data 0x%x-0x%x, bss to 0x%x\n"
                % (L["seg1_size"], L["data"][0], L["data"][1], L["bss"][1]))
        f.write("R_ARM_RELATIVE: %d (%d in read-only sections)\n\n" % (len(L["reldyn"][1]), L["textrel"]))
        for kind in ("text0", "text", "rodata", "note", "data", "bss"):
            for s in L["kept"][kind]:
                f.write("%-8x %-6x %-24s %s\n" % (s.vaddr, s.size, s.name, s.obj.path))
        f.write("\n")
        for name, (o, shndx, value, bind) in sorted(L["glob"].items(),
                                                     key=lambda kv: kv[1][0].sections[kv[1][1]].vaddr + kv[1][2]):
            f.write("%08x %s\n" % (o.sections[shndx].vaddr + value, name))


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("-o", required=True)
    ap.add_argument("--map")
    ap.add_argument("objs", nargs="+")
    a = ap.parse_args()
    try:
        L = link(a.objs)
        size = write_elf(a.o, L)
        if a.map:
            write_map(a.map, L, size)
    except LinkError as e:
        sys.stderr.write("pielink: %s\n" % e)
        return 1
    print("pielink: %s, %d bytes, %d R_ARM_RELATIVE" % (a.o, size, len(L["reldyn"][1])))
    return 0


if __name__ == "__main__":
    sys.exit(main())
