#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Tests of tools/aar-pack-relocs on images built by tests/aar_check_test.py.

Each packed image is loaded in memory next to its input, both at the same
base, with every relocation applied: the two memories must be the same apart
from the relocation tables, the dynamic table and the note's minor. The images
have dense runs of targets (bitmaps), gaps (new addresses), targets in the
bss, and both places of the table: before the dynamic table (the file keeps
its size) and at the end of the text segment, as the SDK's linker scripts put
it (the file shrinks by whole pages).

No pytest. Run: python3 tests/aar_pack_relocs_test.py
"""
import importlib.machinery
import importlib.util
import os
import random
import struct
import subprocess
import sys
import tempfile

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
PACK = os.path.join(ROOT, "tools", "aar-pack-relocs")
sys.path.insert(0, os.path.join(ROOT, "tests"))

import aar_check_test as corpus  # noqa: E402  (the image builder)


def load_module(name, path):
    loader = importlib.machinery.SourceFileLoader(name, path)
    spec = importlib.util.spec_from_loader(name, loader)
    module = importlib.util.module_from_spec(spec)
    loader.exec_module(module)
    return module


pack_tool = load_module("aar_pack_relocs", PACK)
tool = pack_tool.tool

FAILURES = []
COUNT = [0]
BASE = 0x40000000


def expect(name, cond, detail=""):
    COUNT[0] += 1
    if not cond:
        FAILURES.append("%s %s" % (name, detail))


def parse(blob):
    img = tool.Image(blob)
    img.parse_tables()
    loads = tool.check_segments(img)
    dyn = [p for p in img.phdrs if p[0] == tool.PT_DYNAMIC][0]
    return img, loads, dict(tool.read_dynamic(img, dyn[2], dyn[4])), dyn


def targets_of(n, word, seed):
    """n distinct aligned offsets into the data: runs of neighbours (bitmaps)
    and gaps longer than one bitmap (new addresses)."""
    rng = random.Random(seed)
    out, at = [], 0
    while len(out) < n:
        for _ in range(rng.randint(1, 80)):
            if len(out) == n:
                break
            out.append(at)
            at += word * rng.choice((1, 1, 1, 2, 3))
        at += word * rng.randint(70, 200)
    return out


def image(profile, kind, n, *, dyn_first, bss=0, bss_addend=0, minor=7, seed=1,
          spare=0, negative=False):
    """An image with n relocations of kind (rel or rela) at distinct targets,
    bss of them in the bss tail (addend bss_addend), the rest in the file
    bytes of the data segment with distinct addends. `spare` DT_NULL entries
    end the dynamic table, as GNU ld leaves some. With `negative`, every
    seventh file-backed A64 RELA entry has a negative addend."""
    a64 = profile == "a64"
    word = 8 if a64 else 4
    offs = targets_of(n - bss, word, seed)
    data_len = offs[-1] + word if offs else word
    blob = bytearray(corpus.build(
        profile, reloc_kind=kind, reloc_count=n, data_len=data_len,
        load1_memsz=data_len + 16 * word, dyn_first=dyn_first, data_align=4096,
        dt_extra=[(0, 0)] * spare, note=corpus.note_bytes(profile, minor=minor)))
    img, loads, tags, _ = parse(bytes(blob))
    data_vaddr = loads[1][0]
    data_off = loads[1][1]
    tag, ent = (tool.DT_REL, 8) if kind == "rel" else (tool.DT_RELA, 24 if a64 else 12)
    table = tool.vaddr_to_off(loads, tags[tag], n * ent)
    fmt = "<Q" if a64 else "<I"
    rel_type = tool.R_AARCH64_RELATIVE if a64 else tool.R_ARM_RELATIVE
    order = list(range(n))
    random.Random(seed).shuffle(order)  # linkers sort, the packer must not need it
    for i, k in enumerate(order):
        if k < n - bss:
            target, addend = data_vaddr + offs[k], 0x1000 + 0x40 * k
            if negative and k % 7 == 0:
                addend = -8 - 0x40 * k
        else:
            target, addend = data_vaddr + data_len + word * (k - (n - bss)), bss_addend
        at = table + i * ent
        if a64:
            struct.pack_into("<QQq", blob, at, target, rel_type, addend)
        elif kind == "rela":
            struct.pack_into("<III", blob, at, target, rel_type, addend)
        else:
            struct.pack_into("<II", blob, at, target, rel_type)
        if k < n - bss:
            # REL: the addend is the word; RELA: junk the packer overwrites.
            struct.pack_into(fmt, blob, data_off + offs[k],
                             addend if kind == "rel" else 0xA5A5A5A5)
    return bytes(blob)


def load(blob):
    """(memory from 0 to the span with the image placed at BASE and relocated,
    the PT_DYNAMIC range, the relocation table ranges)."""
    img, loads, tags, dyn = parse(blob)
    a64 = img.profile == "a64"
    word, fmt = (8, "<Q") if a64 else (4, "<I")
    span = max(v + m for v, _, _, m, _ in loads)
    mem = bytearray(span)
    for vaddr, off, filesz, _, _ in loads:
        mem[vaddr:vaddr + filesz] = blob[off:off + filesz]
    mask = (1 << (8 * word)) - 1
    ranges = []

    def add(target, addend=None):
        old, = struct.unpack_from(fmt, mem, target)
        struct.pack_into(fmt, mem, target, ((old if addend is None else addend) + BASE) & mask)

    for kind, tag, size_tag in (("rel", tool.DT_REL, tool.DT_RELSZ),
                                ("rela", tool.DT_RELA, tool.DT_RELASZ),
                                ("relr", tool.DT_RELR, tool.DT_RELRSZ)):
        if tag not in tags:
            continue
        ranges.append((tags[tag], tags[size_tag]))
        off = tool.vaddr_to_off(loads, tags[tag], tags[size_tag])
        data = blob[off:off + tags[size_tag]]
        if kind == "relr":
            for _n, target in tool.relr_targets(data, word):
                add(target)
            continue
        st = img.lay[kind]
        for i in range(len(data) // st.size):
            fields = st.unpack_from(data, i * st.size)
            add(fields[0], fields[2] if kind == "rela" else None)
    return mem, (dyn[3], dyn[4]), ranges


def run_pack(blob, extra=()):
    with tempfile.TemporaryDirectory() as root:
        src = os.path.join(root, "in.elf")
        dst = os.path.join(root, "out.elf")
        with open(src, "wb") as fh:
            fh.write(blob)
        proc = subprocess.run([sys.executable, PACK] + list(extra) + ["-o", dst, src],
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                              universal_newlines=True, check=False)
        out = None
        if os.path.exists(dst):
            with open(dst, "rb") as fh:
                out = fh.read()
        return proc.returncode, out, proc.stdout + proc.stderr


def check_same_load(name, before, after):
    mem_a, dyn_a, tabs_a = load(before)
    mem_b, dyn_b, tabs_b = load(after)
    expect(name + ": the span does not grow", len(mem_b) <= len(mem_a))
    img, _, _, _ = parse(before)
    # The note's descriptor follows its 12-byte header and the 4-byte name;
    # api_minor_required is its fifth word.
    minor_at = [p[3] for p in img.phdrs if p[0] == tool.PT_NOTE][0] + 12 + 4 + 16
    # The builder's text segment starts at file offset 0, so it holds the ELF
    # and program headers, which packing rewrites.
    headers = [(0, img.lay["ehdr"].size), (img.phoff, img.phnum * img.phentsize)]
    skip = [dyn_a, dyn_b, (minor_at, 4)] + tabs_a + tabs_b + headers
    a = bytearray(mem_a)
    b = bytearray(mem_b) + bytes(len(mem_a) - len(mem_b))
    for start, size in skip:
        a[start:start + size] = bytes(len(a[start:start + size]))
        b[start:start + size] = bytes(len(b[start:start + size]))
    first = next((i for i in range(len(a)) if a[i] != b[i]), None)
    expect(name + ": loads to the same memory", first is None,
           "first difference at 0x%x" % (first or 0))


def pack_cases():
    for profile, kind in (("a32", "rel"), ("a32", "rela"), ("a64", "rela")):
        for dyn_first in (False, True):
            name = "%s %s, table %s" % (profile, kind,
                                         "last in the text" if dyn_first else "before .dynamic")
            blob = image(profile, kind, 2000, dyn_first=dyn_first, bss=3)
            rc, out, text = run_pack(blob)
            expect(name + ": exit 0", rc == 0, text)
            if rc != 0:
                continue
            expect(name + ": aar-check passes", tool_check(out), text)
            check_same_load(name, blob, out)
            img, loads, tags, _ = parse(out)
            expect(name + ": DT_RELR present", tool.DT_RELR in tags)
            expect(name + ": no REL left", tool.DT_REL not in tags and tool.DT_RELA not in tags,
                   str(tags))
            note = tool.find_aar_notes(img)[0][5]
            expect(name + ": minor raised to 8", struct.unpack_from("<I", note, 16)[0] == 8)
            if dyn_first:
                old_data = [p for p in parse(blob)[0].phdrs if p[0] == tool.PT_LOAD][1]
                new_data = [p for p in img.phdrs if p[0] == tool.PT_LOAD][1]
                moved = old_data[2] - new_data[2]
                expect(name + ": the data segment moves down by whole pages",
                       moved > 0 and moved % 4096 == 0 and len(out) < len(blob) and
                       new_data[3] == old_data[3],
                       "%d -> %d, moved %d" % (len(blob), len(out), moved))
                # The text segment ends at the RELR table.
                text = [l for l in loads if l[4] & 1][0]
                expect(name + ": text ends at the RELR table",
                       text[0] + text[2] == tags[tool.DT_RELR] + tags[tool.DT_RELRSZ])
            else:
                expect(name + ": file size kept (up to the section names)",
                       abs(len(out) - len(blob)) < 64, "%d -> %d" % (len(blob), len(out)))
            # Packing again is refused.
            rc2, _, text2 = run_pack(out)
            expect(name + ": a packed image is refused", rc2 == 1 and "already" in text2, text2)

    # RELA targets in the bss with an addend stay RELA.
    for profile in ("a32", "a64"):
        name = "%s rela, bss targets with an addend" % profile
        blob = image(profile, "rela", 600, dyn_first=True, bss=4, bss_addend=0x77)
        rc, out, text = run_pack(blob)
        expect(name + ", no room for the tags: refused",
               rc == 1 and "PT_DYNAMIC has room" in text, text)
        blob = image(profile, "rela", 600, dyn_first=True, bss=4, bss_addend=0x77,
                     spare=3)
        rc, out, text = run_pack(blob)
        expect(name + ": exit 0", rc == 0, text)
        if rc == 0:
            _, _, tags, _ = parse(out)
            ent = 24 if profile == "a64" else 12
            expect(name + ": 4 stay RELA", tags.get(tool.DT_RELASZ) == 4 * ent, str(tags))
            expect(name + ": aar-check passes", tool_check(out), text)
            check_same_load(name, blob, out)

    # Signed A64 RELA addends go into the target words as their 64-bit pattern.
    name = "a64 rela, negative addends"
    blob = image("a64", "rela", 300, dyn_first=True, negative=True)
    rc, out, text = run_pack(blob)
    expect(name + ": exit 0", rc == 0, text)
    if rc == 0:
        expect(name + ": aar-check passes", tool_check(out), text)
        check_same_load(name, blob, out)

    # A minor 8 image keeps its minor; the note is not touched.
    blob = image("a32", "rel", 50, dyn_first=True, minor=8)
    rc, out, text = run_pack(blob)
    expect("minor 8 image: exit 0", rc == 0 and "raised" not in text, text)

    # Nothing to pack: the file is written unchanged.
    blob = corpus.build("a32", no_reloc_tags=True)
    rc, out, text = run_pack(blob)
    expect("no relocation table: exit 0, unchanged", rc == 0 and out == blob, text)

    # Refusals.
    rc, out, text = run_pack(corpus.build("a32", wx=True))
    expect("an image aar-check refuses", rc == 1 and "aar-check" in text, text)
    rc, out, text = run_pack(corpus.build("a32", reloc_count=2))
    expect("two relocations of one word", rc == 1 and "two relocations" in text, text)
    rc, _, text = run_pack(b"", ["--profile", "a16"])
    expect("usage: bad profile", rc == 2, text)
    proc = subprocess.run([sys.executable, PACK], stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, universal_newlines=True, check=False)
    expect("usage: no image", proc.returncode == 2)


def minor7_cases():
    """An image whose note says what AAR_NOTE() emits (AAR_API_MINOR_APP, 7)
    passes the rules of a runtime of minor 7 unpacked; packed it declares 8,
    which such a runtime refuses."""
    for profile, kind in (("a32", "rel"), ("a64", "rela")):
        blob = image(profile, kind, 300, dyn_first=True, minor=tool.AAR_API_MINOR_APP)
        rc, out, text = run_pack(blob)
        saved = tool.AAR_API_MINOR
        tool.AAR_API_MINOR = 7  # the rules as a runtime of minor 7 applies them
        try:
            expect("%s: an unpacked image passes a runtime of minor 7" % profile,
                   tool_check(blob))
            expect("%s: a packed image is refused by a runtime of minor 7" % profile,
                   rc == 0 and not tool_check(out), text)
        finally:
            tool.AAR_API_MINOR = saved


def tool_check(blob):
    try:
        pack_tool.validate(blob, None)
    except pack_tool.PackError:
        return False
    return True


def encoder_cases():
    """relr_encode, decoded by aar-check's relr_targets, gives back the targets."""
    rng = random.Random(7)
    for word in (4, 8):
        bits = 8 * word - 1
        sets = [[], [0], [word * bits], [0, word * bits], [0, word * (bits + 1)],
                list(range(0, word * 400, word))]
        for _ in range(200):
            at, targets = rng.randrange(0, 64) * word, []
            for _ in range(rng.randint(1, 300)):
                targets.append(at)
                at += word * rng.choice((1, 1, 2, bits - 1, bits, bits + 1, 500))
            sets.append(targets)
        for targets in sets:
            words = pack_tool.relr_encode(targets, word)
            data = b"".join(struct.pack("<Q" if word == 8 else "<I", w) for w in words)
            got = [t for _n, t in tool.relr_targets(data, word)]
            expect("relr_encode round trip (word %d, %d targets)" % (word, len(targets)),
                   got == targets)


def main():
    encoder_cases()
    pack_cases()
    minor7_cases()
    if FAILURES:
        sys.stderr.write("\n".join(FAILURES) + "\n")
        raise SystemExit("%d of %d aar-pack-relocs cases failed" % (len(FAILURES), COUNT[0]))
    print("aar-pack-relocs tests passed (%d cases)" % COUNT[0])


if __name__ == "__main__":
    main()
