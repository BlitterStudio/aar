<!--
SPDX-FileCopyrightText: 2026 Dimitris Panokostas <midwan@gmail.com>
SPDX-License-Identifier: MIT
-->

# AAR: Amiga ARM Runtime, API 0.10 (review draft 1)

Status: review draft 1, the first public draft. This is the specification of AAR, the standard that lets an AmigaOS program start a native ARM program on hardware next to or under the Amiga. It is published so that the people who write platforms (PiStorm with Emu68, a Raspberry Pi CM5 on a Zorro III card, other ARM add-ons) and the authors of apps and launchers can read it and answer the questions in section 13 before the API is frozen. The ZZ9000 is the one existing implementation. Please send comments, corrections and answers by opening an issue in [BlitterStudio/aar](https://github.com/BlitterStudio/aar/issues).

The headers pin every layout, constant, slot order and transport offset: [`include/aar/`](../include/aar) for the app side and the transport, and [`client/include/libraries/`](../client/include/libraries) for the Amiga side. If this text and a header disagree on one of those, one of them has a bug; please report it. The call reference is [`docs/aar-api.md`](../docs/aar-api.md) (app side) and [`docs/aar-client-api.md`](../docs/aar-client-api.md) (`aar.library`). The transport is explained in [`docs/transport.md`](../docs/transport.md), and [`docs/porting.md`](../docs/porting.md) is the guide for a platform implementer. The conformance suite is in [`conformance/`](../conformance). Pre-1.0 the API is `0.x`: any minor may break (3.6).

Normative words: MUST, MUST NOT, SHOULD and MAY are used in the usual way. A statement of behaviour in sections 2 to 11 that has no keyword, for example "`aar_time_us` returns monotonic microseconds", is a requirement as if it said MUST. Text that explains, gives an example or says what one platform does is non-normative. It is introduced by "Non-normative", "Note" or "For example", or it is a parenthesis that names an implementation (for example "the ZZ9000: ...").

## 1. Scope and terms

### 1.1 What the standard covers

AAR defines how an AmigaOS program starts a native ARM program, called an *app*, on hardware next to or under the Amiga, how the two exchange data, and what the app can ask the Amiga side to do for it. It defines:

1. the file an app is shipped as (ELF profile, note);
2. the interface the app sees (entry contract and call table);
3. the memory and visibility rules for buffers shared with the Amiga;
4. the lifecycle, limits and failure behaviour;
5. the Amiga-side library that starts and watches apps;
6. conformance tests.

It does not define a sandbox against hostile apps (the user chooses what to run), threads inside an app, dynamic linking or shared libraries for apps, a GUI toolkit, or how a platform gets its ARM code running. Network access is an optional group (8.9): TCP and UDP sockets over IPv4 and IPv6 through the network stack of the client. The standard defines no other network protocol and no TLS.

### 1.2 Terms

| Term | Meaning |
|---|---|
| host | The side that serves the app: AmigaOS (exec, dos.library, Intuition, P96 or CGX, AHI, input.device) on every platform, always a 68k-API AmigaOS in this version. The host runner is a PC program that stands in for it in tests; "host" in "host runner", "host tests" and "64-bit hosts" means that development PC. |
| platform | The hardware and firmware that run ARM code for the host: ZZ9000 (Zynq, Zorro III), PiStorm with Emu68, a Zorro III card with a Raspberry Pi CM5, others. |
| runtime | The platform's ARM-side code that loads apps, enforces limits and implements the call table. |
| app | One ELF image in one of the profiles, running under the runtime, in user mode unless the platform documents otherwise (4.4). |
| client | An AmigaOS task that owns one or more apps through `aar.library`, one handle per app. `aar-run` is a client. |
| handle | The client's reference to one app instance (`AARHandle`). |
| table | The `aar_api` structure the runtime passes to the app. It is the only entry into the runtime. |
| group | A set of table calls that a platform may or may not provide. |
| shared buffer | App-side memory that the host can reach, and its host address token. |
| host address token (`haddr`) | An opaque 32-bit value that names a shared buffer for the client library. It is not a pointer and not an offset the app may interpret. |
| generation | A counter that makes a handle's claim unique over time. |

### 1.3 Byte order and structure rules

- App-side structures (the table, `aar_event`, `aar_info` and so on) use the native byte order and C layout of the profile. Both profiles are little-endian. The table is never a wire image: both sides MUST be built from the same header for the same profile. Where a structure carries pointers they come last, at an offset that is a multiple of 8, so every fixed-width field has the same offset on A32 and A64.
- Client-side structures (`AARInfo`, `AARStatusInfo`, `AAREvent`, ...) use the AmigaOS m68k layout: big-endian, `LONG`/`ULONG` fields, 4-byte multiples, pointers as 32-bit `APTR`. Every such structure begins with a `size` field and only grows at the end.
- Shared buffers are plain bytes. The runtime and the library never swap bytes. Multi-byte values that the app and the client exchange through a shared buffer or a message are defined by their protocol. The app header provides `aar_bswap16/32/64` helpers. The reference tests store their shared counters big-endian so the 68k reads them as native longs.
- Any structure that is read or written by the host or stored in a shared buffer MUST use fixed-width integers, explicit padding and no pointers. In-process structures (app and runtime in the same address space) MAY contain pointers.
- The control block and queue entry fields (section 10) are big-endian, so the 68k reads them as native longs. The ARM side uses the byte-reversing accessors `aar_get_be16/32/64` and `aar_put_be16/32/64`. A 64-bit value is two words, high word first. The transport does not swap the bytes of a message, stack snapshot or debugger payload. The audio ring header and S16LE samples are little-endian (8.4).
- Sizes that can exceed 4 GiB are `uint64_t`. Per-call transfer lengths are `uint32_t` and are bounded by the platform (see `AARInfo`).

## 2. Profiles and what an app file declares

### 2.1 Profiles

| | `AAR_PROFILE_A32` (1) | `AAR_PROFILE_A64` (2) |
|---|---|---|
| ISA | ARMv7-A, A32 instruction state only (the entry point and all code are A32; Thumb-2 interworking is not required) | ARMv8-A AArch64 |
| Data model | ILP32 | LP64 |
| Float | hard-float AAPCS, VFPv3-D32 plus NEON (the Cortex-A9 `-mfpu=neon` set). VFPv4, FMA and half precision MAY be present and MUST be discovered, not assumed | AAPCS64, FP and ASIMD (mandatory in the architecture). No crypto, CRC32, LSE, dot-product or SVE assumed |
| Byte order | little-endian | little-endian |
| Typical cores | Cortex-A9 (ZZ9000). Another core only if the platform runs AArch32 at EL0 (a question in section 13) | Cortex-A72 (Pi 4, CM4), Cortex-A76 (Pi 5, CM5) |
| Toolchain | `arm-none-eabi` or Linux `arm-linux-gnueabihf` with PIC libc | `aarch64-none-elf` or `aarch64-linux-gnu` with PIC libc |

The A64 baseline assumes no optional extension: crypto and CRC32 are optional in ARMv8-A, and LSE (ARMv8.1) is absent from a Cortex-A72 although a Cortex-A76 has it. Optional instructions are discovered through `aar_info.cpu_features` (section 8.7), never by executing and trapping.

A platform implements one or more profiles. It declares them in `AARInfo.profiles`. An app image belongs to exactly one profile. An app that wants to run everywhere ships one image per profile, named `name.a64.elf` and `name.a32.elf`; `AARProbeFile` (section 9) lets a launcher pick. Given `name.elf` or `name`, `aar-run` uses that file when the platform runs it, and otherwise the first of `name.a64.elf` and `name.a32.elf` (and, for `name.elf`, `name`) that the probe accepts and the platform runs, taking the profiles the platform declares first and A64 before A32. Fat images are not defined (section 13 asks whether they should be).

### 2.2 ELF rules (both profiles)

The runtime MUST refuse an image unless all of these hold. The code is `AAR_E_INVAL`, with two exceptions: a note whose profile word differs from the ELF class gives `AAR_E_PROFILE`, and an image of a profile the platform does not run gives `AAR_E_PROFILE` or `AAR_E_INVAL` (a runtime that parses only its own ELF class cannot tell such an image from a corrupt file).

1. `e_type == ET_DYN`. The image is a position-independent executable linked at virtual address 0 and relocated by the loader.
2. `ELFCLASS`, `ELFDATA2LSB`, `EM_*` and `e_flags` match the profile:

   | | A32 | A64 |
   |---|---|---|
   | `EI_CLASS` | `ELFCLASS32` | `ELFCLASS64` |
   | `EI_DATA` | `ELFDATA2LSB` | `ELFDATA2LSB` |
   | `e_machine` | `EM_ARM` (40) | `EM_AARCH64` (183) |
   | `e_flags` | EABI version 5, `EF_ARM_ABI_FLOAT_HARD` set | 0 |

3. No `PT_INTERP`. No `DT_NEEDED`. At most 4 `PT_LOAD`. No segment is both writable and executable; an app that generates code at run time puts it in code regions (8.10), never in its image. `p_memsz >= p_filesz`. Segments do not overlap and fit inside the memory the runtime offers.
4. Relocations come from the `PT_DYNAMIC` segment, not from section headers: `DT_REL`/`DT_RELSZ`/`DT_RELENT` or `DT_RELA`/`DT_RELASZ`/`DT_RELAENT` (A32), `DT_RELA`/`DT_RELASZ`/`DT_RELAENT` (A64), and from minor 8 also `DT_RELR`/`DT_RELRSZ`/`DT_RELRENT` (both profiles). The image has exactly one `PT_DYNAMIC`, even when it has no relocations. Section headers MAY be absent.
5. Only these relocation types are allowed, with symbol index 0:

   | | A32 | A64 |
   |---|---|---|
   | Table type | `REL` (8-byte entries, addend in the target word) or `RELA` (12-byte entries) | `RELA` (24-byte entries) |
   | Packed table, from minor 8 | `RELR` (4-byte entries, addend in the target word) | `RELR` (8-byte entries, addend in the target word) |
   | Type | `R_ARM_RELATIVE` (23) | `R_AARCH64_RELATIVE` (1027) |
   | Target alignment | 4 | 8 |

   Every other type is refused. The target of every relocation (`r_offset`, or a word that a `RELR` entry names) lies inside the memory of a `PT_LOAD` segment (from `p_vaddr` up to `p_vaddr + p_memsz`), with room for the target word. No byte of the target word lies inside a relocation table that the `PT_DYNAMIC` tags name (from `DT_REL` up to `DT_REL + DT_RELSZ`, from `DT_RELA` up to `DT_RELA + DT_RELASZ`, and from `DT_RELR` up to `DT_RELR + DT_RELRSZ`): a runtime may apply the tables where they lie, and a relocation of a table word would change entries it has not read yet. Linkers do not write such a relocation.

   A `RELR` table holds `RELATIVE` relocations whose addend is the target word, as in a `REL` table, in less room. Its entries are words of the profile's size: `DT_RELRENT` is 4 on A32 and 8 on A64, `DT_RELRSZ` is a multiple of it, and `DT_RELR` is a multiple of it too. The table lies in the file bytes of a `PT_LOAD`, as the other tables do. An entry with bit 0 clear is an address: it relocates the word at that address, and the next address is the word after it. An entry with bit 0 set is a bitmap: each set bit i, from 1 to 31 on A32 and from 1 to 63 on A64, relocates the word i - 1 words past the next address, and the next address then moves on by 31 words (A32) or 63 words (A64). The first entry is an address. This is the `DT_RELR` encoding of the generic ELF ABI, as glibc, LLVM lld and GNU ld use it. An image names all three tags or none. An image with a `RELR` table declares `api_minor_required` 8 or more (2.3); one that declares less is refused with `AAR_E_INVAL`, because this is a rule of the image's structure and comes before the API test. A runtime applies the tables in the order `REL`, `RELA`, `RELR`.
6. The entry point `e_entry` is inside an executable segment. For A32 its low bit is 0.
7. Exactly one AAR note is present (2.3), in a `PT_NOTE` segment.

Non-normative: stock GNU ld `-pie --no-dynamic-linker` output and the linker script `libaar/a32/aar.ld` (with `.rel.dyn`, `.dynamic`, the note and a `/DISCARD/` of unwind tables) satisfy these rules for A32; `libaar/a64/aar.ld` does the same for A64 with `.rela.dyn`. The SDK scripts put the note and `.dynamic` first in the executable segment, right after the program headers, so a probe (9.2) finds them in the first block of the file, and the relocation tables at the end of that segment; the rules allow these anywhere in a `PT_LOAD`. GNU ld for `arm-none-eabi` writes no `RELR` table (it ignores `-z pack-relative-relocs`). `tools/aar-pack-relocs` (2.4) rewrites a linked image so that its relocations are in a `RELR` table, and shortens the file when the table ends its segment, as in the SDK's links. The portable C loader in [`loader/`](../loader) (MIT) implements these rules and 2.3 for both profiles: `aar_load_plan` checks an image and plans its segments, and `aar_load_place` copies and relocates it. A runtime may use it instead of writing its own; [`docs/porting.md`](../docs/porting.md) describes how.

### 2.3 The AAR note

An ELF note with owner name `AAR` (namesz 4 including the NUL), `n_type` 1. Name and descriptor are each padded to 4 bytes in both ELF classes. The descriptor is 40 bytes, ten little-endian `uint32_t`:

| Word | Field | Meaning |
|---|---|---|
| 0 | `magic` | `0x4E524141` (bytes `AARN`) |
| 1 | `note_version` | 1 |
| 2 | `profile` | `AAR_PROFILE_*` |
| 3 | `api_major` | major the app was built against |
| 4 | `api_minor_required` | lowest supported minor that provides the API contracts the app needs; at least `AAR_API_MINOR_OLDEST` (3.6) |
| 5 | `stack_bytes` | 0 for the default (1 MiB). Otherwise 64 KiB up to the platform maximum (at least 1 MiB), multiple of 16 |
| 6 | `min_heap_mib` | private heap committed at load, MiB |
| 7 | `groups_required` | `AAR_GROUP_*` bits. The runtime MUST refuse the load with `AAR_E_NOGROUP` if it lacks one |
| 8 | `groups_optional` | hint, for example for a launcher that wants to open a screen before start |
| 9 | `reserved` | 0 |

The heap is always dynamic. The note holds a minimum and does not fix a region.

The runtime MUST check the ELF and the note's structure before checking the app API version. Bad note magic, an unknown `note_version`, an invalid stack size or a nonzero reserved word gives `AAR_E_INVAL`. A note whose profile word differs from the ELF class gives `AAR_E_PROFILE`.

The structural rule for `stack_bytes` is the part every platform shares: 0, or a multiple of 16 of at least 64 KiB, and for A32 no more than the 4 GiB address space holds beside the image (the end of the highest `PT_LOAD` plus `stack_bytes` at most 2^32). A probe (9.2) and `aar-check` apply only that rule. A stack above the platform maximum is the runtime's to refuse, also with `AAR_E_INVAL`.

For an otherwise structurally valid image, the runtime MUST return `AAR_E_VERSION` if `api_major` differs from `AAR_API_MAJOR`, or if `api_minor_required` is outside the inclusive range `AAR_API_MINOR_OLDEST` to `AAR_API_MINOR` (3.6).

The macros in [`aar/note.h`](../include/aar/note.h) emit the note from C, so third-party builds need no assembler file. `AAR_NOTE(stack_bytes, min_heap_mib, groups_required, groups_optional)` declares `AAR_API_MINOR_APP`. `AAR_NOTE_EX` takes an explicit `api_minor_required`. Adding slots, groups, constants or structure fields raises the default requirement to that minor, with one exception: an optional capability reported only as output needs no new input or call, and older runtimes leave its bit clear. Adding an image feature alone does not raise the default either. An image that uses the feature declares that minor itself, as `tools/aar-pack-relocs` does for `RELR` (2.4). The note layout has its own version (`AAR_NOTE_VERSION`, still 1), which is not the API minor.

### 2.4 Check tool

`tools/aar-check [--profile a32|a64] <elf>...` (Python, MIT, in aar) applies sections 2.2 and 2.3, including that the float ABI matches the profile (`EF_ARM_ABI_FLOAT_HARD` for A32) and every word a `RELR` table names. The profile is inferred from the ELF class when omitted. `--expect-note <elf> STACK_BYTES MIN_HEAP_MIB GROUPS_REQUIRED GROUPS_OPTIONAL` compares the note words, and `--no-libc <map>` verifies a freestanding link (section 3.8). The exit code is 0 for a pass, 1 for a failed check and 2 for a usage error. `aar-check` also requires the section headers and compares the relocation and note sections with the segments. This is a check of build output. A runtime does not refuse an image for these.

`tools/aar-pack-relocs [--profile a32|a64] [-o OUT] <elf>` (Python, MIT, in aar) packs the relocations of a linked image's `REL` or `RELA` table into a `RELR` table and raises `api_minor_required` to 8 when it is lower. A `RELA` relocation goes into the `RELR` table after the tool writes its addend into the target word; one whose target lies past `p_filesz` with an addend other than 0 stays in a shorter `RELA` table. Every virtual address stays where it was. When the table ends the file bytes of its segment, the segment ends at the new table and the rest of the file moves down by a multiple of the largest `p_align` after it. The tool checks its output with `aar-check` and compares the relocations, with their addends, against the input. `mk/aar.mk` runs it after the link with `AAR_PACK_RELOCS=1`, and `cmake/aar.cmake` with `-DAAR_PACK_RELOCS=ON`.

## 3. App ABI

### 3.1 Calling convention

Table entries use the platform C ABI of the profile (AAPCS hard-float, AAPCS64). The runtime MAY implement an entry as a plain function or as a trap veneer (the ZZ9000 uses user-mode SVC veneers). Apps MUST NOT cache, compare or call any address except through the table, and MUST NOT assume the table memory is writable. No table call takes variable arguments. No call is reentrant: an app has one thread.

### 3.2 Entry contract

The runtime starts the app by entering `e_entry` with this state. Nothing else is guaranteed except that all other general and vector registers are 0.

| | A32 | A64 |
|---|---|---|
| Table pointer | `r0` | `x0` |
| `argc` (int) | `r1` | `w1` |
| `argv` (`char **`) | `r2` | `x2` |
| Stack pointer | top of the app stack, 8-byte aligned (`sp` points one past the last usable byte) | top of the app stack, 16-byte aligned |
| Link register | 0 | `x30 = 0`, `x29 = 0` |
| Mode | user mode (unprivileged) unless the runtime does not isolate apps (see below), A32 state, little-endian, interrupts enabled | EL0 unless the runtime does not isolate apps (see below), AArch64, little-endian |
| Float state | `FPSCR = 0` (round to nearest, FZ and DN clear). VFP and NEON enabled. `d0` to `d31` are 0 | `FPCR = 0`, `FPSR = 0` (round to nearest, FZ and DN clear). ASIMD enabled. `v0` to `v31` are 0 |
| Memory | image loaded and relocated, BSS zeroed, `argv` strings in app memory | same |

Note. The ZZ9000 sets this state by building a zeroed entry frame. The standard guarantees the zero `FPSCR`. The A32 and A64 profiles do not give bit-identical results for denormal inputs in NEON/ASIMD code: A32 NEON always flushes denormals to zero, A64 ASIMD does not unless `FPCR.FZ` is set. Apps that need identical results across profiles must set the mode themselves.

An app cannot read its mode: in user mode `MRS CPSR` returns only the APSR bits, and `CurrentEL` and `DAIF` trap at EL0. The runtime takes interrupts while the app runs, and the app cannot mask them. The mode shows in two effects. The app runs in the profile's instruction state, little-endian. On a runtime that reports `AAR_INFOF_ISOLATED`, an instruction that needs privilege faults like any undefined instruction (5.3). A runtime that does not isolate apps (4.4) MAY run them with more privilege and MUST say so in its documentation.

`argv[0]` is the program name (the ELF file name, as `aar-run` passes it). The runtime MUST support at least 16 arguments, `argv[0]` included, of up to 127 bytes each, which is 128 bytes with the NUL. `AARInfo.max_args` counts `argv[0]` and `AARInfo.max_arg_bytes` counts the NUL; they are at least 16 and 128 (`AAR_MIN_ARGS`, `AAR_MIN_ARG_BYTES`).

The runtime does not run constructors. The `crt0` supplied in `libaar` (3.8) MUST run `.preinit_array` and `.init_array` before `aar_main`, and the aar `crt0` for both profiles does. The ELF entry symbol is `aar_start`, which is `crt0`, not the app. `crt0` stores the table pointer in `aar_api_ptr`, calls `aar_main(argc, argv)` and passes the result to `exit` (libc flavor) or `aar_exit` (freestanding flavor). Returning from the entry point without exiting is undefined.

### 3.3 The table

The table is the `aar_api` structure of [`aar/app.h`](../include/aar/app.h) (call reference: [`docs/aar-api.md`](../docs/aar-api.md)). It begins with four `uint32_t` header words: `size` (bytes of the table the runtime built), `version` (`AAR_API_VERSION`; names the runtime), `groups` (the `AAR_GROUP_*` bits the runtime implements) and `platform_id` (`AAR_PLATFORM_*`, 0 for unspecified). Every later field is a function pointer, so the first slot is at offset 16 on both profiles. API 0.10 has this slot order:

1. Core, 42 slots, `exit` through `clip_write`: lifecycle and time (`exit`, `yield`, `should_stop`, `time_us`, `sleep_us`, `info`); private heap (`heap_range`, `heap_grow`, `heap_shrink`, `heap_info`); shared buffers and visibility (`shared_alloc`, `shared_free`, `publish`, `acquire`); log, files and console (`log`, the nine `file_*` calls from `file_open` through `file_list_close`, `console_write`, `console_read`); events and messages (`event_poll`, `msg_send`, `msg_poll`, `msg_wait`); further file calls (`file_delete`, `file_rename`, `dir_create`, `file_set_date`, `file_set_protect`, `file_truncate`, `volume_info`); and the host environment (`time_unix_us`, `locale_info`, `env_get`, `clip_read`, `clip_write`).
2. Optional, five slots: `ext`, `map_file`, `unmap_file`, `file_get_comment`, `file_set_comment`.
3. Groups, in this order: display (`display_open` through `display_present_poll`, eighteen slots), audio (`audio_open`, `audio_close`, `audio_stats`), GL (`gl_bind`, `gl_swap`, `gl_unbind`), services (`sha256`, `decompress`, `image_open`, `image_decode`, `image_close`, `audio_decode_open`, `audio_decode`, `audio_decode_close`) and net (`net_socket`, `net_close`, `net_connect`, `net_bind`, `net_listen`, `net_accept`, `net_send`, `net_recv`, `net_shutdown`, `net_name`, `net_set_option`, `net_get_option`, `net_poll`, `net_resolve`, fourteen slots). The input group has no slots.
4. Optional async files, three slots: `file_read_async`, `file_write_async`, `file_collect`.
5. Optional native requesters, two slots: `file_request`, `requester`.
6. Optional native menu, slot 98 (zero-based): `display_set_menu`. It is available only with both display and input, but neither group requires it.
7. Groups added by minor 7, in this order: code generation (`code_alloc`, `code_sync`, `code_sync_all`, `code_free`, slots 99 to 102 zero-based, 8.10), then block storage (`block_list`, `block_open`, `block_close`, `block_read`, `block_write`, `block_flush`, `block_read_async`, `block_write_async`, `block_collect`, slots 103 to 111, 8.11). They follow rule 2 below.
8. Optional random bytes, added by minor 10, slot 112 (zero-based): `random_bytes` (7.6). No group requires it.

The table has 113 slots in all (`AAR_API_SLOT_COUNT`), 42 of them core (`AAR_API_CORE_SLOT_COUNT`). A table of minor 6 ends at `display_set_menu` and has 99, and a table of minor 7 to 9 ends at `block_collect` and has 112. A wrapper is named after the slot, with an `aar_` prefix, except that a slot whose name is a type name gets a `get`: the slots `info`, `heap_info`, `audio_stats`, `volume_info`, `locale_info` and `display_info` are reached through `aar_get_info`, `aar_get_heap_info`, `aar_audio_get_stats`, `aar_get_volume_info`, `aar_get_locale_info` and `aar_display_get_info`, because `aar_info`, `aar_heap_info`, `aar_audio_stats`, `aar_volume_info`, `aar_locale_info` and `aar_display_info` are type names. The signatures are in the header.

Rules:

1. **Compatible changes.** Starting with the first shipped baseline, a compatible minor adds new calls only at the end of the table. Every slot available to an older accepted minor retains its offset, signature and semantics (3.6). The first 30 slots, `exit` through `msg_wait`, can stay stable without a note flag. Keeping just that prefix stable is not enough to accept an older minor whose apps could use slots beyond it.
2. **Presence.** A slot exists if `size` covers it (`AAR_API_COVERS(api, field)`). A slot that exists and is NULL means "not implemented" and the wrapper returns `AAR_E_NOSYS` (or 0, NULL or nothing for a void or pointer wrapper; `aar_exit` never returns). In addition, `groups` is authoritative for optional groups in both directions. If a group bit is set, every call of that group that `size` covers is non-NULL, except where the header marks a slot optional (`audio_stats`). If it is clear, every slot of that group is absent or NULL. `display_flip_async` and `display_latest_dropped` are present but usable only with `AAR_DISPCAP_ASYNC` and `AAR_DISPCAP_LATEST`. An app that needs a group checks `groups` once; it does not have to call and see `AAR_E_NOSYS`.
3. **Core calls** are all non-NULL in every conforming runtime: every slot from `exit` through `clip_write`. A non-NULL slot for a call that the client serves can still return `AAR_E_NOSYS`, when the client does not serve that op (7.1, 7.4). The optional slots are NULL or absent where not provided; the slots of a group follow rule 2. `display_resize` is usable only with `AAR_DISPCAP_RESIZE`.
4. **Header words.** The four `uint32_t` header fields are 16 bytes, so the first pointer is at offset 16 on both profiles with no padding. `aar_gl` (8.5) and the ZZ9000 extension table (8.8) start with two `uint32_t` for the same reason, so their first slot is at offset 8. The header's `_Static_assert`s check this for both data models.
5. **`version`** names the runtime. Apps MUST NOT gate on `version` alone. They gate on `size`, `groups` and `aar_info`; `AAR_API_AT_LEAST` is allowed only as a convenience combined with an `AAR_API_COVERS` check for each call used.

### 3.4 Types shared by all profiles

The structures are defined in `aar/app.h`, which is authoritative (reference: [`docs/aar-api.md`](../docs/aar-api.md), "Types"). Three rules hold for all of them. They use fixed-width integers only (plain `int` appears only in the signatures of table calls, as a return code or exit status). Every fixed-width field has the same offset on A32 and A64. Where a structure carries pointers they come last, at an offset that is a multiple of 8, so no padding differs. The header's `_Static_assert`s check both data models. What the spec adds beyond the header:

- `aar_info` (112 bytes). `shared_used` includes the runtime's own service buffers (4.2). `msg_capacity` is at least 32 and is 63 on the default queue (section 6). `max_files` counts open files and, separately, lists. `stall_limit_ms` is at least 10000. `cpu_features` uses the `AAR_CPU_A32_*` or `AAR_CPU_A64_*` bits of 8.7. It does not report the argument limits; the client library does (`AARInfo`). Minor 7 grew the structure from 88 bytes: `code_limit` (72) and `code_used` (80), both `uint64_t` (8.10), take the place of the four reserved words, and `time_resolution_ns` (88), `time_call_ns` (92) and `app_cores` (96), all `uint32_t` (7.3), follow, then three reserved words at 100. A runtime of minor 6 leaves them 0.
- `aar_heap_info` (24 bytes): `committed`, `limit` (after the client's cap) and `pool_free` (a snapshot), all `uint64_t`. `committed` is all the private memory the app holds: its image, its stack, its heap and its code regions (8.10), each in whole `heap_granule` units. The `limit` applies to that total, so the image, the stack and `min_heap_mib` count against it at load. A successful `heap_grow` of `n` bytes raises `committed` by `n`, and a successful `heap_shrink` of `n` bytes lowers it by `n`. The heap that `heap_range` reports is therefore smaller than `committed`.
- `aar_shared`: `bytes` and `haddr` and `flags` first, then `ptr` at offset 16. `flags` is output only (`AAR_SHAREDF_COHERENT`).
- `aar_event` (16 bytes), `aar_stat` (24 bytes, `int64_t mtime`, `uint32_t protect` at offset 20) and `aar_dirent` (260 bytes: `mode` and a 256-byte name).
- `aar_volume_info` (40 bytes), `aar_locale_info` (72 bytes) and `aar_display_info` (48 bytes) begin with a `size` that the caller sets, and the runtime MUST fill at most `size` bytes and zero the rest, as for `aar_info`. `aar_display_mode` (24 bytes) is one record of an array that the caller supplies (8.2). `aar_pointer` (8.2) has its `argb` pointer last, at offset 24 on both profiles.
- `aar_menu_entry` (8.2) is 12 bytes on A32 and 16 on A64. Its `label` pointer is at offset 8 on both profiles.
- `aar_code_region` (8.10) is `bytes` (`uint64_t`), `flags` and a reserved word, then the pointers `rw` at offset 16 and `rx` after it: 24 bytes on A32 and 32 on A64.
- `aar_block_info` (8.11) is 96 bytes on both profiles: `sector_count` (`uint64_t`), `sector_size` at 8, `flags` at 12, `max_sectors` at 16, three reserved words, and `name[64]` at 32, NUL-terminated.
- `aar_surface`, `aar_audio`, `aar_image_params` and the service result structures are described with their groups (8.2, 8.4, 8.6).
- `max_sockets` (offset 68 of `aar_info`) is the number of sockets an app may hold open at once: at least `AAR_MIN_SOCKETS` (16) when `AAR_GROUP_NET` is set, and 0 without it. `aar_sockaddr` (24 bytes) is `family` and `port` (`uint16_t`, host byte order), `scope_id` (`uint32_t`) and `addr[16]` (network byte order). `aar_pollfd` (8 bytes) is `id` (`int32_t`), `events` and `revents` (`uint16_t`). Both are in-process structures. On the transport they are the big-endian records of 9.6.

A runtime and its client library describe one platform. These values MUST be equal in `aar_info` and in `AARInfo` (9.2): `platform_id`, `groups`, `flags`, `shared_granule`, `msg_capacity`, `stall_limit_ms` and `stop_grace_ms`. `aar_info.profile` is one of the profiles in `AARInfo.profiles`. The other fields differ by design: `shared_limit`, `shared_used`, `max_files`, `max_sockets`, `code_limit` and `code_used` are per app, and `AARInfo` carries the limits of the platform itself.

For `aar_get_info` (slot `info`), the caller sets `size`, and the runtime MUST fill at most `size` bytes of the caller's structure and zero the rest. A runtime that does not know a field leaves it 0.

### 3.5 Error codes

One code space for the table and the client library. `AAR_OK` is 0. Errors are negative.

| Code | Value | Meaning |
|---|---|---|
| `AAR_E_IO` | -1 | operation failed, control block or queue corrupt, wait cancelled by stop |
| `AAR_E_INVAL` | -2 | bad argument, unknown flag, unknown format, zero or oversize length, unknown id |
| `AAR_E_NOMEM` | -3 | memory, quota, table or session limit |
| `AAR_E_BUSY` | -4 | queue full, resource in use, flip pending |
| `AAR_E_NOENT` | -5 | no such file or block store, or no further directory entry |
| `AAR_E_ACCES` | -6 | refused by the client's policy, or a write open of a read-only block store (8.11) |
| `AAR_E_NOSYS` | -7 | slot absent or NULL, codec or format not implemented, socket family or type not served |
| `AAR_E_TIMEDOUT` | -8 | file request deadline, `msg_wait` or display vblank timeout, socket connect timeout, or temporary name resolution failure |
| `AAR_E_FAULT` | -9 | bad pointer in a call (isolated runtimes only) |
| `AAR_E_NOSPC` | -10 | a result does not fit (a file too large for `map_file`, a decode output that does not fit its buffer) |
| `AAR_E_EXIST` | -11 | the object exists: an existing file opened with `AAR_FILE_EXCL`, an existing rename target without `AAR_RENAME_REPLACE`, an existing object at the path of `dir_create`, or a directory to delete that is not empty |
| `AAR_E_BADF` | -12 | bad id, or an id used for a direction it was not opened for |
| `AAR_E_PROFILE` | -13 | image profile (or note profile word) not acceptable on this platform |
| `AAR_E_NOGROUP` | -14 | image requires a group the runtime lacks |
| `AAR_E_NORESOURCE` | -15 | admission or load refused for lack of a resource; the reason is an `AAR_REASON_*` code (5.6) |
| `AAR_E_STALE` | -16 | the handle's generation no longer names a live app, or a ticket given to `file_collect` or `block_collect` is not current |
| `AAR_E_OWNER` | -17 | handle used by a task that does not own it |
| `AAR_E_VERSION` | -18 | a structurally valid image declares an app API major or minor the probe or loader does not support (2.3) |
| `AAR_E_AGAIN` | -19 | a network call would wait and the socket or the call does not wait, or a receive, accept or send timeout expired (8.9) |
| `AAR_E_INPROGRESS` | -20 | a non-blocking connect is pending |
| `AAR_E_ALREADY` | -21 | a connect is already in progress on the socket |
| `AAR_E_ISCONN` | -22 | the socket is already connected |
| `AAR_E_NOTCONN` | -23 | the socket is not connected |
| `AAR_E_CONNREFUSED` | -24 | the peer refused the connection |
| `AAR_E_CONNRESET` | -25 | the connection was reset or aborted, or written to after the peer closed it |
| `AAR_E_ADDRINUSE` | -26 | the local address is in use |
| `AAR_E_ADDRNOTAVAIL` | -27 | the address is not available on this host |
| `AAR_E_UNREACH` | -28 | the network or the host is unreachable, or the network is down |
| `AAR_E_NOHOST` | -29 | name resolution found no such host |

A platform may map its own transport status to these; the mapping is platform-private.

The codes -19 to -29 belong to the network group (8.9). A socket call can also return `AAR_E_ACCES` (client policy), `AAR_E_BADF` (not a socket id), `AAR_E_NOMEM` (no free id or native socket), `AAR_E_NOSYS` (family or type not served) and `AAR_E_TIMEDOUT` (a socket timeout or a connection timeout).

Per-call meaning is stated in the call reference ([`docs/aar-api.md`](../docs/aar-api.md)).

### 3.6 Versioning

- `AAR_API_MAJOR` changes only for a break. `AAR_API_MINOR` increments for releases that add table slots, constants, groups or image features. A compatible minor preserves the offsets, signatures and semantics of all slots available to older accepted minors, as well as the values of their constants and the layouts and meanings of their data structures.
- The call reference states, for each call and constant, the minor that introduced it ("Minimum minor"). A header also provides `AAR_API_AT_LEAST(api, minor)` for convenience; the preferred gate is still `AAR_API_COVERS`.
- Compatibility starts at the first shipped baseline, even if the major is still 0. The 0.6 draft moved table slots relative to the 0.5 draft and does not support 0.5 binaries. Version 1.0 is cut when a second platform passes conformance; from 1.0 an ABI break requires a new major.
- `AAR_API_MINOR_OLDEST` is the oldest minor of the current major whose API the runtime supports. An append-only release that preserves the contracts of all accepted minors can leave the floor unchanged. An incompatible change MUST raise the floor past the affected minors unless the runtime actually provides their ABI. The runtime MUST reject API mismatches with `AAR_E_VERSION` (2.3). `AAR_NOTE_EX` rejects a minor outside the supported range at compile time. In this draft the floor is 6 and the ceiling 10.
- Minor 7 is append-only. It adds slots after `display_set_menu`, groups, constants and fields at the end of `aar_info`, and changes no offset, signature, value or meaning that minor 6 defined, so the floor stays 6: a runtime of minor 7 loads an image that requires minor 6. An image that requires minor 7 is refused with `AAR_E_VERSION` by a runtime of minor 6. An app that uses the minor 7 calls only where the table covers them can declare minor 6 with `AAR_NOTE_EX` and run on both.
- Minor 8 adds the `RELR` relocation table to the image rules (2.2 rules 4 and 5), and no slot, group, constant or structure. It changes nothing that minors 6 and 7 defined, so the floor stays 6. An image with a `RELR` table declares minor 8; `AAR_NOTE()` still declares minor 7 (`AAR_API_MINOR_APP`, 2.3), so an app rebuilt with the minor 8 header and left unpacked loads on a runtime of minor 7. A runtime of minor 7 or older does not know the tags and refuses such an image with `AAR_E_INVAL`, not `AAR_E_VERSION`: under its rules the image is malformed (the ZZ9000 runtime refuses `DT_RELR` while it reads `PT_DYNAMIC`, before its API test). The image probe of an `aar.library` of minor 8 accepts the image, so `aar-run` reports that the platform's API is older than the image needs before it tries to load (9.2). An app that must also load on older runtimes leaves its relocations unpacked.
- Minor 9 adds one optional output bit, `AAR_DISPCAP_RENDER_AHEAD` (8.2). It changes no request, slot or structure. The floor stays 6 and the default image requirement stays 7 (2.3).
- Minor 10 appends one optional slot, `random_bytes`, and the constant `AAR_RANDOM_MAX` (7.6). It changes nothing that older minors defined. The floor stays 6 and the default image requirement stays 7 (2.3): on an older runtime the table does not cover the slot, and `aar_random_bytes` returns `AAR_E_NOSYS`.
- The client library has its own library version and revision (Exec). `AARQuery` returns the API major and minor the platform runtime implements; the library revision is not the API minor. The note layout (`AAR_NOTE_VERSION`) and the control block layout (`AAR_CB_LAYOUT_VERSION`) are versioned separately and are not the API minor either.

### 3.7 Concurrency and signals

One thread per app. A call that parks (synchronous file I/O, a native requester, console, display flip, `msg_wait`, a network call that waits, a synchronous block read, write or flush) returns when the work completes, on stop (`AAR_E_IO`), or on its own timeout if it has one. A sleep is also ended by a stop, but it has no return value (7.3). Asynchronous file and block I/O uses tickets, not callbacks or messages; `msg_wait` waits for messages only.

A stop request does not prevent calls. A call made after it that needs the client MAY complete if the client answers at once, or MAY end with `AAR_E_IO` without waiting; an app that has seen the stop SHOULD finish and exit, and MUST NOT depend on a file read or write completing. Ending a file request's wait does not cancel it (7.1), so a later call on the same entry can be `AAR_E_BUSY`.

### 3.8 libaar and the two layers

`libaar` (MIT) provides:

1. `aar/app.h`, `aar/note.h` and `aar/gl.h`, and for ZZ9000-only code `aar/ext_zz9000.h`;
2. `crt0` for each profile (`libaar/a32/crt0.S`, `libaar/a64/crt0.S`; 3.2);
3. wrappers `aar_*` that gate on `AAR_API_COVERS` and a non-NULL pointer and return `AAR_E_NOSYS`, `0`, NULL or nothing otherwise, plus the `gl*` wrappers and `aar_zz9000_gl_bind_flags`. `aar_gl_bind` and `aar_zz9000_gl_bind_flags` record the GL table they return, and the `gl*` wrappers forward to that record; a table obtained by calling the extension's `gl_bind_flags` slot directly is not recorded, so the wrappers would do nothing;
4. linker scripts for each profile (`libaar/a32/aar.ld`, `libaar/a64/aar.ld`), `mk/aar.mk` and `cmake/` toolchain files, and the SDK image `ghcr.io/blitterstudio/aar-sdk` (published on `v*` tags and manual runs only);
5. layer 1, **core**, with no libc: no `malloc`; weak `memcpy`, `memmove`, `memset`, `memcmp` for compiler-generated calls. This is the freestanding mode (build flag `AAR_FREESTANDING`), which does not declare `aar_alloc` and `aar_free`. In this layer private memory comes from `heap_range`/`heap_grow` only;
6. layer 2, **libc glue**, for a PIC newlib build: `_sbrk` over `heap_grow`/`heap_shrink`, `_write`/`_read` for fd 0 to 2 over the console, and `_open`, `_close`, `_read`, `_write`, `_lseek`, `_fstat` and `_stat` for fd 3 and above over `aar_file_*`, so `fopen` works. `O_CREAT`, `O_TRUNC` and `O_EXCL` pass straight into `AAR_FILE_CREATE`, `_TRUNCATE` and `_EXCL`. A descriptor opened with `O_APPEND` seeks to the end before every write. `_stat` and `_fstat` set `EOVERFLOW` when a size does not fit `off_t` (A32). `_stat` gives the permission bits of the owner from `aar_stat.protect` (read, write and execute allowed when `AAR_PROT_READ`, `_WRITE` and `_EXECUTE` are clear; group and other get the read and execute bits of the owner) and the date. `_fstat` knows only the descriptor, and the table has no stat on an id: it gives the size from the descriptor, a regular-file mode with the default permission bits and the date 0, whatever the path names by then. The calls of 7.1, 7.3 and 7.4 reach libc as follows: `unlink` and `remove` are `aar_file_delete`; `rename` and `_rename` are `aar_file_rename` with `AAR_RENAME_REPLACE`, so an existing target is replaced as POSIX says, which is not atomic on AmigaDOS (7.1); `mkdir`, `rmdir`, `ftruncate` and `truncate` are `aar_dir_create`, `aar_file_delete` (after a stat that refuses a file) and `aar_file_truncate`; `chmod` is `aar_file_set_protect` with the owner's read, write and execute bits mapped to the deny bits (a mode without write also denies delete) and the archive, pure, script and hold bits kept; `utime` and `utimes` are `aar_file_set_date` for the modification time; `gettimeofday` and so `time` are `aar_time_unix_us`; `times` and so `clock` count `aar_time_us` from the start of the program in `CLOCKS_PER_SEC` ticks; `getenv`, `setenv`, `unsetenv` and `putenv` use a private table that `aar_env_get` fills the first time a name is read, so a returned pointer stays valid until that name is set or unset, and what the program changes stays in the program. `link`, `fchmod`, `futimes`, `symlink`, `readlink` and `fsync` are not provided.

Layer 2 also defines newlib's `_getentropy` over `aar_random_bytes` (7.6), so `getentropy` and `arc4random` link. `getentropy` returns -1 with `ENOSYS` on a runtime without the slot. `arc4random` cannot report an error, so there it ends the app with status 137.

The private allocator `aar_alloc(bytes, align)` belongs to layer 2. The shared allocator is core. The SDK also builds a PIC C++ runtime (`libstdc++`, `libsupc++`, `libgcc_eh`) on layer 2, with a linker script (`aar-cxx.ld`) that keeps the unwind tables; the freestanding mode has no C++ runtime.

With `AAR_GROUP_NET`, layer 2 also provides the BSD socket interface over `aar_net_*` (8.9): `socket`, `connect`, `bind`, `listen`, `accept`, `send`, `recv`, `sendto`, `recvfrom`, `shutdown`, `getsockname`, `getpeername`, `setsockopt`, `getsockopt`, `poll`, `select`, `fcntl` with `O_NONBLOCK`, `getaddrinfo`, and `read`, `write` and `close` on a socket descriptor. A socket id is a file descriptor, because the runtime draws it from the id space of open files. The headers come with the SDK ([`docs/aar-developer-guide.md`](../docs/aar-developer-guide.md#networking)).

## 4. Memory model

### 4.1 Private memory

- An app has private memory: its image, stack and a heap, and with `AAR_GROUP_CODEGEN` its code regions (8.10). The platform decides where; apps are position-independent and MUST NOT assume an address.
- The heap starts at the end of the image. `aar_heap_range` returns its current base and length. `aar_heap_grow(bytes, &old_break)` extends it by a whole number of `heap_granule` units (1 MiB) and returns the old end, which MUST equal the previous end (contiguous). Existing pointers never move. New memory is zeroed. `aar_heap_shrink` returns whole granules at the top. Failure is `AAR_E_NOMEM` (limit or pool) or `AAR_E_INVAL` (zero, or not a whole number of granules).
- `heap_info` reports `committed`, `limit` and `pool_free` (3.4 defines `committed`). `limit` is the smaller of the platform's cap and the client's `AAR_TAG_PRIVATE_MIB`. The platform's cap is the most private memory one app can hold; it belongs to the platform and need not equal the pool. `pool_free` is what the platform could give this app now, a snapshot; it can be smaller than `limit - committed`. A grow fails with `AAR_E_NOMEM` when either bound is used up.
- The runtime queues `AAR_EV_LOW_MEMORY` for every running app when the pool of free private memory, the memory all apps draw on, falls below its low-water mark, and queues it again only after the pool has risen above its high-water mark. The marks are the platform's own, with 0 < low-water < high-water, and the pool with nothing committed lies above the high-water mark. An empty pool is below any low-water mark, so the event has been queued by the time a `heap_grow` fails because the pool is empty. A refusal because of the client's private limit is not a crossing. The event is delivered through `event_poll`; fields other than `type` are 0. (Non-normative: the ZZ9000 uses 32 MiB and 64 MiB.)
- `min_heap_mib` in the note is committed at load. It is a 32-bit count of MiB; the standard sets no maximum. A runtime MUST compare it with its limits without converting it to bytes in a type that can wrap, so that every value of the word is either committed or refused. A refusal for lack of memory at load is `AAR_E_NORESOURCE` with `AAR_REASON_MEMORY` (the reason is in `AARStatusInfo.reason`); `AAR_E_NOMEM` is also accepted from a load. A client treats both as not enough memory (5.6).

### 4.2 Shared buffers

A shared buffer is memory the app owns that the host can read and write.

`aar_shared_alloc(bytes, align, flags, &out)` and `aar_shared_free(p)` are declared in `aar/app.h`. `flags` MUST be 0 (a non-zero value is `AAR_E_INVAL`; `AAR_SHAREDF_COHERENT` is an output flag in `aar_shared.flags`). A pointer that is not the base of a live block is `AAR_E_INVAL` from `aar_shared_free`.

- `bytes` and `align` are rounded up to `shared_granule`. `ptr` is the app mapping. `haddr` is the host address token.
- The app passes `haddr` to the client (for example inside a message). The client resolves it with `AARSharedMap` (section 9.5). The token is meaningful only for this handle, only until `shared_free`, exit, fault or stop, and only for the whole block (not interior addresses; an interior range is described by token plus offset in the message).
- The token is 32 bits because the host is a 68k and its address space is 32-bit. On ZZ9000 it is the board-relative Zorro offset of the buffer. On a platform where the Amiga address space is the same RAM, it is the absolute Amiga address. The app MUST NOT interpret it.
- Each app has a shared limit (`shared_limit`, default 16 MiB (`AAR_SHARED_DEFAULT_MIB`), settable by the client with `AAR_TAG_SHARED_MIB`, 0 for default). The limit is a cap and reserves no memory: an allocation can fail below it because the platform's shared region is shared with other uses. `AARInfo.shared_max_mib` is the largest limit a client may ask for, and at most 4095. `AARSetTagList` refuses a larger value with `AAR_E_INVAL` (9.2). A limit the platform cannot grant when the load starts fails the load (`AAR_E_NORESOURCE` with a reason, or `AAR_E_NOMEM`). That includes a limit above `shared_max_mib` that reached the load, and a limit at or below it that the platform has no room for. A runtime MUST support at least 64 live blocks per app (`AAR_SHARED_MIN_BLOCKS`).
- The runtime itself uses shared buffers for the console and audio rings and for file payloads. They are allocated on first use and freed on close or exit, from the same memory as the app's own buffers. They are charged to `shared_used` and to the shared limit (one limit word covers both, 10.3), and they do not count toward the 64 live blocks above.

If the app has made a block's token available to the client, the app MUST stop announcing the allocation, arrange for the client to retire it, and receive the client's acknowledgement (9.5) before calling `aar_shared_free` while the app is still running. The app and client define this handshake in their own protocol. They MUST distinguish a new allocation from old announcements and acknowledgements even if a later allocation reuses the same token value.

This rule applies to an explicit free by a live app. App teardown and the platform's duty to prevent late writes after lease loss are covered by 9.5 and 5.5, respectively.

### 4.3 Visibility rules: publish and acquire

Use a message for an ordinary data hand-off (section 6). An app may also register a progress word so the client can poll for completed data. Both patterns use publish and acquire. The audio ring follows its own rules (8.4).

```c
int aar_publish(const void *p, uint64_t bytes);  /* writer: make my stores visible to the host */
int aar_acquire(const void *p, uint64_t bytes);  /* reader: drop my stale view of host-written data */
```

#### Message hand-off

App side rules:

1. After writing data that the client will read, the app MUST call `aar_publish` on the written range, and only then send the message that announces the data. `aar_publish` is a no-op plus a store barrier when `AAR_SHAREDF_COHERENT` is set for the block (or `AAR_INFOF_SHARED_COHERENT` is set for the runtime), and a cache clean otherwise.
2. After receiving a message that announces data the client wrote, the app MUST call `aar_acquire` on that range before reading it. It is a load barrier when coherent and a cache invalidate otherwise.
3. `aar_msg_send` and `aar_msg_poll`/`aar_msg_wait` are release and acquire points for ordering on the bus: all earlier stores are ordered before the message becomes visible, and loads after a received message are ordered after it. They do not clean or invalidate caches. That is why rule 1 and 2 exist.
4. The ranges are arbitrary byte ranges inside a block; the runtime rounds to `shared_granule` internally. **A granule has one writer at a time.** The app MUST NOT write into a granule that the client is writing, and vice versa, between two hand-offs.
5. The runtime provides `aar_publish`/`aar_acquire` as table calls, not as inline instructions, because user mode on AArch64 cannot invalidate by address (`DC IVAC` is privileged) and a platform with a non-coherent bridge needs privileged maintenance. The libaar wrapper returns at once when the runtime says coherent.

Client side rules (the library implements them; section 9.5):

1. The client maps a shared buffer with `AARSharedMap`. The map reports `AAR_MAPF_UNCACHED` (the 68k data cache does not hold the range) and `AAR_MAPF_COHERENT` (no maintenance is ever needed on the 68k side).
2. After writing data for the app, the client MUST call `AARSharedPublish` on the range before posting the message. It pushes dirty 68k cache lines (and is a no-op when the map is uncached or coherent).
3. Before reading data the app published, the client MUST call `AARSharedAcquire` on the range, after it has received the message. It invalidates the range in the 68k data cache.
4. The client MUST NOT write to a range it is about to acquire. On a copyback 68k cache an invalidate-by-push (`CacheClearE` with `CACRF_ClearD`) first writes dirty lines back, and a dirty line that overlaps the app's fresh data would overwrite it with stale bytes. This is the reason for the granule and ownership rules.
5. A client that always calls Publish and Acquire is correct on every platform. A client that skips them is correct only on maps that report both uncached and coherent.

#### Polling a progress word

One ARM app produces data and its Amiga client reads it. The progress word counts the completed prefix of a payload in units that the app and client agree on, such as image rows. Only the app writes the word. The word is an unsigned 32-bit big-endian value, aligned to four bytes on both mappings, and occupies a `shared_granule` of its own. The payload lies outside that granule. The same layout and ordering apply on A32 and A64. The platform MUST preserve the indivisibility of an aligned 32-bit access to the word across the two mappings.

The app initializes the word to zero and publishes it before sending one registration message by the ordinary hand-off rules. The message and the app protocol together identify the shared block, its size, the word and payload ranges, and the units and maximum count. The client maps the block after receiving the message. The count MUST NOT go backwards, wrap or reset while the registration is live. The app MUST keep all announced bytes unchanged and the block live until the client is done with them. Revocation of the shared mapping ends the registration (5.5, 9.5).

To advance the count, the app MUST, in this order:

1. Finish writing the newly completed payload range and call `aar_publish` on that range. Do not advance the count if this fails.
2. Store the new count with release ordering, using a single aligned 32-bit store of the big-endian value.
3. Call `aar_publish` on the progress word itself. The release store orders the data before the word; it does not clean the word's cache line on a non-coherent platform.

On each poll the client MUST, in this order:

1. Call `AARSharedAcquire` on the progress word's range.
2. Read the word once with a single aligned 32-bit load and acquire ordering. This ordering applies to the load of the word and the access to the payload that follows it; acquiring the word's range before the load does not replace it.
3. If the count advanced, call `AARSharedAcquire` on the newly announced payload range, then read that range. The client may see the same count again or miss intermediate counts. It MUST NOT read beyond the count it observed or read a range if its acquire failed.

The one-writer-per-granule rule still applies. In particular the client MUST NOT write to the granules it acquires for polling. Before reusing the buffer, the app waits for the client to acknowledge that it no longer needs those bytes. Freeing a registered buffer while the app remains live follows 4.2 and 9.5. No message is required for an individual count advance.

#### Cache notes

**The 68k-cache case.** A frequent question is why the client sometimes sees old data when the ARM app renders into a shared buffer and the 68k client reads it. Three different things can cause that:

- The platform's own path. On the ZZ9000 2.x firmware the Zorro master reaches DDR through the Zynq ACP, which snoops the ARM L1 caches, and non-cacheable shareable memory is also coherent for Zorro readers. The standard does not rely on this. A platform that is not coherent implements `aar_publish`/`aar_acquire` with real cache maintenance. On the ZZ9000, `publish` is a store barrier only. This was checked on the card with a test that ran plain and under load, and a negative control with the shared bit cleared made it fail.
- The 68k's own data cache. No card, including an ACP, reaches the 68k's caches. A 68040 or 68060 client that has read a line of a shared buffer once can read the old copy again from its own cache. The fix is on the client: map the range cache-inhibited (what the ZZ9000 library does for the control block, the queues and every shared buffer it maps, with `mmu.library` or, on a 68EC030, an access control register), or call `AARSharedAcquire` before each read pass. The library reports which one it did in `AARSharedMap.flags`.
- The transport's own structures. The control block and queue pair (section 10) sit in ordinary shared memory with the same mapping as an app's shared buffer. The control structures have a different writer pattern (the runtime and the client write indices and entries). See 10.5.

Non-normative: C-SHARED.11 is a seqlock test. The app rewrites the payload and the client checks for stale or torn snapshots using the sequence word before and after reading. That test is separate from polling for an immutable completed prefix. Shared-buffer tests use the mapping the library returns. On an uncached or coherent client map they do not exercise real 68k cache maintenance, and on a runtime that reports shared coherence they do not exercise ARM cache maintenance. The current API has no flag to request a deliberately cacheable client map (appendix).

### 4.4 Isolation

When `AAR_INFOF_ISOLATED` is set, the runtime validates every pointer passed to a call (`AAR_E_FAULT` for a bad one), an app fault ends only that app, and apps cannot reach firmware, other apps or the host's memory except through granted shared buffers and surfaces. When it is not set, a bad pointer is undefined behaviour, and the platform MUST document it. The standard does not require isolation (section 13 asks what each platform can do).

The address space of an app holds its image, heap and stack, the views of its code regions (8.10), the shared buffers and surfaces it owns, and what the platform documents besides. The image's text stays read-only for the app's life. An app runs generated code only from the `rx` view of a code region (or the one view of an `AAR_CODE_RWX` region); code executed from the heap, the stack or a shared buffer is undefined behaviour, and faults on a runtime that maps them without execute permission. Where `AAR_INFOF_ISOLATED` is set, every other address is unmapped for the app, and an access to it is a fault (5.3).

Non-normative: the suite checks that a bad pointer passed to a call returns `AAR_E_FAULT` (C-MEM.13) and that a fault in app code ends that app with a fault report (C-LIFE). The platform vendor is responsible for the other isolation guarantees.

## 5. Lifecycle and limits

### 5.1 States

Seen through `AARStatus` (client side):

`IDLE` (0), `CLAIMED` (7), `LOADING` (1), `STARTING` (2), `RUNNING` (3), `STOPPING` (5), `FAULTED` (6). State 4 is not defined.

| From | To | Cause |
|---|---|---|
| IDLE | CLAIMED | `AAROpen` succeeds (admission passed, handle assigned) |
| CLAIMED | LOADING | `AARLoadFile`/`AARLoadMemory` begins |
| LOADING | STARTING | `AARStart` accepted (after the load completed) |
| STARTING | RUNNING | entry reached |
| RUNNING | STOPPING | exit, stop request, fault, watchdog, lease loss, reset |
| STOPPING | IDLE or FAULTED | teardown finished. The end reason and, after a fault, the fault data are retained and readable until `AARClose` |

`AARLoadFile` and `AARLoadMemory` do not change the state: it is `LOADING` from the start of the load until `AARStart` is accepted, including after the load call has returned. A client cannot rely on observing `STARTING`, because it lasts only until the entry is reached.

After a fault a platform MAY report `FAULTED` until `AARClose` or return to `IDLE`. A client MUST treat `IDLE` and `FAULTED` alike as ended and read `end_reason` (and, for `USER_FAULT`, the fault record) to learn why. The ZZ9000 returns to `IDLE`.

This version does not define the state and end reason a platform reports after a load that fails, or after a stop request, a lease loss, a reset or a fault before the entry is reached; section 13 asks about them. Note: a client that closes the handle after any failed load and opens a new one works on every platform. The ZZ9000 ends the claim when a load fails at its end and keeps it when it refuses a load at its begin; older firmware also ended it on a refusal at the begin for lack of memory.

### 5.2 Load, start, stop

- Open claims one app instance (admission, 5.6) and returns a handle bound to the calling task. It can refuse with `AAR_E_NORESOURCE` and a reason code, or `AAR_E_NOMEM`.
- Load streams an image. The runtime parses it incrementally so that no single step stalls other work for more than about one millisecond (the ZZ9000 bounds each pass). The load call returns `AAR_E_PROFILE`, `AAR_E_NOGROUP`, `AAR_E_INVAL`, `AAR_E_VERSION`, `AAR_E_NOMEM` or `AAR_E_NORESOURCE`. The platform reports the maximum image size, which is at least 16 MiB.
- Start passes `argv`. The app runs from the entry contract (3.2).
- Stop sets `should_stop`, queues `AAR_EV_STOP`, and starts the grace period (`stop_grace_ms`, default 500). If the app has not exited when it ends, the runtime stops it by force, and the end reason is `AAR_END_FORCED`. The suite measures the forced end no earlier than the grace period and no later than the grace period plus 2 s (C-LIFE.7).
- The app's exit code is the return value of `aar_main` or the argument to `aar_exit`. By convention the AmigaDOS return codes 0, 5, 10, 20 are used. The client reads it through `AARStatus`. `aar-run` returns it to the Shell.

### 5.3 Faults and the end report

- A fault of app code (bad data or instruction access, undefined instruction, alignment) ends that app only. A fault in runtime code ends every app and the platform restarts its runtime (`AAR_END_RUNTIME_RESTART`).
- `AARStatusInfo` carries a profile-neutral fault class and the raw syndrome, so the client can print a useful line without knowing the CPU:

  | Field | A32 | A64 |
  |---|---|---|
  | `fault_class` | `AAR_FAULT_DATA`, `_FETCH`, `_ILLEGAL`, `_ALIGN`, `_OTHER` | same |
  | `fault_pc`, `fault_sp`, `fault_lr`, `fault_addr` | 32-bit in the low word, high 0 | 64-bit |
  | `fault_syndrome` | FSR, in whichever format the host CPU reports it (the short-descriptor DFSR, or the long-descriptor form when AArch32 runs under an AArch64 kernel) | ESR_EL1 (low 32 bits) |
  | `fault_pstate` | CPSR | PSTATE (low 32 bits) |

  Addresses are app virtual addresses. A client that wants a symbolised trace subtracts the load base, which `AARStatus` also reports (`load_base`).

- A fault (`AAR_END_USER_FAULT`) and a watchdog stall (`AAR_END_STALL`, 5.4) both fill the fault record. For a stall `fault_pc`, `fault_sp` and `fault_lr` are where the app was when the watchdog ended it, `fault_class` is `AAR_FAULT_NONE`, and `fault_syndrome`, `fault_pstate` and `fault_addr` are 0.

- Both ends also take a stack snapshot, if the platform can read the app's stack: up to `AAR_CB_STACK_MAX` (512) bytes from the app's `sp` upward, copied as they lie in app memory (little-endian app words, never swapped), with the app address of the first byte. Bytes the app cannot read are not copied. `AARReadStack` (9.2) returns the snapshot and `AARStatusInfo.stack_sp` and `stack_bytes` describe it; `stack_bytes` is 0 when there is none. A client may print the snapshot, or give it to a tool that lists the words that point into the app's code, which is a guess at a backtrace: the platform does not unwind the stack.

- `AAR_FAULT_ALIGN` is a fault the CPU raises because an access is not aligned. On A32 it is a data abort with fault status 00001 in the short-descriptor FSR, or 100001 when the host reports the abort in the long-descriptor or ESR form. On A64 it is a data abort with `DFSC` 100001 or a PC or SP alignment exception (`EC` 0x22, 0x26). An exclusive or atomic access that is not aligned to its size always raises it, so a runtime MUST classify that fault as `ALIGN`. Whether a plain load or store to normal memory that is not aligned faults is the platform's choice, and an app MUST NOT depend on either result. (The A64 encodings and the AArch32-on-AArch64 case are from the Arm architecture manual and have not been run on a platform; section 13 asks the platforms to confirm them.)
- End reasons (`AARStatusInfo.end_reason`): `NONE` 0, `EXIT` 1, `FORCED` 2, `USER_FAULT` 3, `STALL` 4, `STUCK_CALL` 5, `LEASE` 6, `PLATFORM_RESET` 7, `RUNTIME_RESTART` 8, `QUARANTINED` 9.

### 5.4 Watchdog

An app MUST make a table call at least every 5 seconds while it computes. The runtime MUST tolerate at least 10 seconds between calls (`stall_limit_ms`) and MAY stop an app that goes longer, with `AAR_END_STALL`. A runtime MAY end an app whose single call stays inside the runtime's own code, not parked in a declared wait, for longer than a stuck-call limit. The limit is at least 10 s and the end reason is `AAR_END_STUCK_CALL`. An app cannot cause this (every long call is a declared wait), so the suite does not test it. A call that is parked inside a declared wait does not count toward either limit. `yield`, `should_stop`, `time_us`, `msg_wait` and every file, console, network, code generation or block call count as activity.

When the runtime ends an app with `AAR_END_STALL` it fills the fault record and the stack snapshot (5.3), so that the client can say where a hang was.

Note: the ZZ9000 values (30 s stall, 10 s stuck) satisfy this. The 5 ms scheduler quantum, the 5% service floor and the "API body is unpreemptible" rule are platform behaviour; apps cannot depend on them, and `sleep_granule_us` tells them the timing granularity.

### 5.5 Leases and dead-client release

The client library keeps the app alive. Without it, the runtime would run an app for ever whose owner has gone.

1. **Lease.** The runtime stops an app whose owner has not renewed the lease within the lease period. The period while an app runs is platform-defined (ZZ9000: 10 s by default, because `AAR_TAG_LEASE_EXTENDED` is on; 2 s when the client clears it). While `CLAIMED` or `LOADING` it is longer and is extended by load progress (ZZ9000: 30 s). The end reason is `AAR_END_LEASE`.
2. **Renewal.** The library MUST renew the lease from an interrupt or timer context that does not depend on the owner task, so that a requester or file dialog that blocks the owner for minutes does not stop the app. On the ZZ9000 this is the vertical-blank server.
3. **Dead owner.** If the owning task exits without `AARClose`, or the owning task's last `CloseLibrary` happens, the library MUST release the handle and stop the app. It MUST detect a dead task without relying on a task address alone, because Exec can reuse an address (the ZZ9000 library compares task address, name pointer, node type, CLI task number and the allocated signal bit, and checks about once a second). A client can observe the release through the base API in two ways. Calls on the old handle return `AAR_E_STALE` and no longer `AAR_E_OWNER`. The claim's admission resources are free again (a new claim succeeds, and a platform with a ceiling has the slot back). The suite allows 10 s for the release (C-LIFE.20). The runtime stops the app before it reuses the app's memory (rule 5). The base API has no call that shows that the app has stopped; a platform MAY offer one in its extension (the ZZ9000: the claim list).
4. **Stale handles.** A handle names its app by an index and a generation (10.2); the transport carries a 32-bit word, while the client API passes an `AARHandle` pointer. Every request names the handle. A request that reaches the platform (stop, load, start, map, doorbell) with a handle whose generation no longer names a live app fails with `AAR_E_STALE` and changes nothing. The library then treats the handle as revoked for every later call. The calls that only read or write the claim's shared memory (`AARStatus`, `AARGetMessage`, `AARSendMessage`, `AARServiceNext`, `AARServiceReply`, `AARPostEvent`, `AARAudioRead`, `AARSharedPublish`, `AARSharedAcquire`) MAY succeed until the library has seen that answer. The end reason in the status says why the platform ended the app. Rule 5 keeps those writes from harming another app.
5. **Late writes.** After a lease loss, a platform that shares memory with the client MUST NOT reuse that memory for another app while the old client could still write to it. The ZZ9000 keeps the app's control block, queues and shared buffers allocated ("quarantine") until the old client's next stale request or an explicit release. Other platforms may use other means; the requirement is the outcome.
6. **Reset.** A platform reset ends every app with `AAR_END_PLATFORM_RESET`.

### 5.6 Concurrent apps

`AARInfo.max_apps` is 0 when the number of loaded apps is bounded only by platform resources, including a process-record table that the platform sizes at start from memory (the ZZ9000: 231 records on a board with 590 MiB for apps). A platform whose limit is a fixed number that does not follow from resources reports that number in `max_apps` and refuses the next open with `AAR_REASON_LIMIT`. A client treats 0 as no stated ceiling and finds the limit by the refusal. A client does not see slot or index numbers: each `AAROpen` returns its own opaque handle (10.2). Admission refuses with `AAR_E_NORESOURCE` and a reason that the library can print:

- `AAR_REASON_MEMORY` (1): platform memory for the app's record and stack.
- `AAR_REASON_TABLES` (2): address-space translation tables.
- `AAR_REASON_HOSTHEAP` (3): shared memory for the control block and queues.
- `AAR_REASON_LIMIT` (4): a platform ceiling.

A load that cannot get a resource answers the same way (4.1). A refused open leaves nothing allocated. CPU load may slow apps down and never causes an admission refusal.

**Sharing the CPU.** The standard does not define a scheduler. A platform that runs several apps SHOULD give runnable apps CPU in proportion to their weight (`AAR_TAG_WEIGHT`, default 1). The standard states no tolerance; the suite accepts a work ratio within 30 percent of the weight ratio for two compute-bound apps. A platform MUST NOT let an app that is parked in a wait consume CPU: a compute-bound app beside a parked app keeps at least 90 percent of the work it does alone (the suite's bound). Note: a platform keeps its own service work ahead of apps; the standard does not require it. The ZZ9000 uses weighted fair share by virtual run time: the app furthest behind runs next.

A platform can schedule separate apps on separate cores. Each app still has
one thread (3.7). `max_apps` describes admission, so a client cannot use it to
infer how many apps will run in parallel. On the ZZ9000 all apps share core 1.

## 6. Messages and waiting

- A message is exactly 32 bytes (`AAR_MSG_BYTES`), opaque to the runtime and the library. It travels in one queue entry (10.4). Each direction is a FIFO that holds at least `msg_capacity` messages (at least 32) and never drops or reorders. `msg_capacity` is a minimum: the client library takes messages off the queue into an inbox of its own, so the first `AAR_E_BUSY` can come later (the reference library's inbox holds 64). An app MUST NOT depend on the exact number. The default queue has 64 entries and a message post keeps one entry free for the call in flight (`AAR_MSG_RESERVE`), so `msg_capacity` is 63 (`AAR_MSG_CAPACITY`); a queue of depth `d` holds `d - 1`.
- `aar_msg_send(msg)` copies 32 bytes toward the host. On a full queue it returns `AAR_E_BUSY` and never blocks. `AARSendMessage` is the same toward the app and returns `AAR_E_BUSY` when full.
- `aar_msg_poll(msg)`: returns 1 and copies one message, or 0 when empty, or a negative code. `AARGetMessage` returns `AAR_E_BUSY` when no message from the app is queued.
- `aar_msg_wait(timeout_us)`: parks until a host-to-app message is queued. Returns `AAR_OK` with the message still queued, `AAR_E_TIMEDOUT` if the timeout passes with the ring empty, `AAR_E_IO` on a stop request. A message already queued is reported first, so a stop never hides one. Timeout 0 only tests the ring. A parked app is exempt from the stall watchdog. A runtime without the wait still has to provide the call; it may implement it as a sleep-and-poll loop.
- Message content is the protocol of the app and its client. A convention is recommended but not required: word 0 is a type, and the protocol documents one byte order, little-endian or big-endian, that the app and the client both use for every multi-byte value they send, 64-bit values included. Little-endian values need no swap in the app; big-endian values need none on the 68k. The reference tests use little-endian `uint32_t` words in both directions. A shared buffer has its own layout and may use a different order: the reference tests store their shared counter big-endian, and a progress word polled as in 4.3 is always big-endian.
- Notification to the client: see 9.4.
- Ordering with shared buffers: section 4.3.
- Messages remain readable by the client after the app has exited, until `AARClose`. The client drains them before closing.

## 7. Files, console, log, time

The client serves these operations (section 9.6), using dos.library for file I/O and native UI for requesters.

### 7.1 Files

- Paths are AmigaDOS paths, at most 255 bytes plus NUL (`AAR_PATH_MAX`). An empty path, or one longer than that, is `AAR_E_INVAL` for `file_open`, `file_stat` and `file_list_open`. The limit is the app interface's: a client's filesystem may accept less (names of 30 characters on an OFS volume), and the call then fails with that filesystem's error. The client decides the root and the policy. The runtime passes a path to the client unchanged after checking its length. A client that serves apps it does not trust SHOULD apply this default, which is the one `aar-run` applies:
  - Relative paths resolve under a root directory chosen by the client (the Shell's current directory, the directory of the app image, or the root given to the serving loop, `aar_serve_config.root`).
  - A path that would leave the root through `..`, a leading `/` or a link is refused with `AAR_E_ACCES`.
  - A path with a volume or assign prefix (`:`) is refused unless the client allows it (`AAR_SERVEF_ABS_PATHS`). Allowing those does not relax the check on relative paths.

  This is path hygiene, not a security boundary. A client is not required to apply it and a platform is not judged on it. A refused path is `AAR_E_ACCES`.

  Once the client asks the app to stop, it refuses every request that would create, truncate or write a file. The call then returns a negative code (`AAR_E_ACCES` from the client, or `AAR_E_IO` when the runtime ends the wait first) and the file is not changed by a request the client refused.
- File ids are small integers, at least 3 (`AAR_FD_BASE`). At least 16 files and, in a separate table, 16 directory lists can be open (`max_files`). A bad id is `AAR_E_BADF`.
- Flags work as `O_CREAT`, `O_TRUNC` and `O_EXCL` do in POSIX: `AAR_FILE_READ` 1, `AAR_FILE_WRITE` 2, `AAR_FILE_CREATE` 4 (create the file if it is missing; an existing file keeps its contents), `AAR_FILE_TRUNCATE` 8 (empty an existing file; it does not create) and `AAR_FILE_EXCL` 16 (with `AAR_FILE_CREATE`: fail with `AAR_E_EXIST` if the file exists, leaving it untouched). The old create-or-replace is `AAR_FILE_CREATE | AAR_FILE_TRUNCATE`. At least one of read and write is required; `CREATE` and `TRUNCATE` need `WRITE`; `EXCL` needs `CREATE`. Any other combination or bit is `AAR_E_INVAL`. An id remembers how it was opened. `file_write` through an id opened without `AAR_FILE_WRITE`, and `file_read` through an id opened without `AAR_FILE_READ`, fail with `AAR_E_BADF` and change nothing; the runtime or the client may do the check. A missing file without `CREATE` is `AAR_E_NOENT`. The client applies create, truncate and exclusive create as part of the one open request, so a libc `open` passes its flags straight through. Seek: `AAR_SEEK_SET/CUR/END`.
- AmigaDOS has no atomic exclusive create. A client that serves files through dos.library applies `AAR_FILE_EXCL` by checking and then creating inside its single serving loop. That is exclusive against the other apps the client serves, not against other Amiga programs that create the same file at the same moment. A client on a host with an atomic exclusive create (the host runner with POSIX `open`) passes the flag on and gets full exclusion. On the ZZ9000, `AAR_FILE_READ` opens with `MODE_OLDFILE`, `AAR_FILE_WRITE` with `MODE_READWRITE`, `AAR_FILE_CREATE | AAR_FILE_TRUNCATE` with `MODE_NEWFILE`.
- `file_read`: `*out_n` is the byte count obtained. A short read with `AAR_OK` is end of file. `file_write`: a short write means the client stopped early; the caller may retry with the rest or treat it as an error.
- `file_seek` returns the new position (`AAR_SEEK_SET`, `AAR_SEEK_CUR`, `AAR_SEEK_END`). A position before the start of the file is `AAR_E_INVAL` and leaves the position unchanged. A position past the end of the file may be refused: a platform MAY return `AAR_E_INVAL` (AmigaDOS handlers refuse it on a file opened for reading), and if it accepts the position a read there returns `AAR_OK` with 0 bytes. This version does not say what a write there does, so an app that wants to extend a file writes the data and does not seek past the end.
- A transfer is served in chunks of the platform's choice. A request waits 30 seconds for the client, counted from when it is posted, and then ends with `AAR_E_TIMEDOUT`. As the app measures it with `aar_time_us` the wait ends between 29 and 36 seconds after the call started. A shorter limit does not conform. A transfer of several chunks waits for each chunk's request in turn, so a whole call can last longer. After a timeout the id MUST NOT be reused for the rest of the app's life, so a late reply cannot be taken for a later call. A stop ends the wait with `AAR_E_IO`. Ending the wait does not cancel a published request or release its borrowed storage (9.6). A later call may return `AAR_E_BUSY` while that storage or request slot is still borrowed; consuming the matching late completion permits reuse.
- `file_stat`: `size`, `mtime` (Unix seconds, 0 when the filesystem has none), `mode` (1 file, 2 directory). `file_list_next` returns names of at most 255 bytes, `AAR_E_NOENT` at the end.
- `aar_stat.protect` holds the Amiga protection bits as `FIB_Protection` reports them, at the positions of `AAR_PROT_*`: `AAR_PROT_DELETE` 1, `EXECUTE` 2, `WRITE` 4, `READ` 8, `ARCHIVE` 16, `PURE` 32, `SCRIPT` 64 and `HOLD` 128. Bits 0 to 3 are set to deny, as AmigaDOS does: a file that cannot be written has `AAR_PROT_WRITE` set.
- The calls below use the path rules and the policy of `file_open`, so an empty or over-long path is `AAR_E_INVAL` and a refused path `AAR_E_ACCES`. Like every call that creates, truncates or writes, they are refused after a stop. Each parks the app (9.6), and a client that does not serve one answers `AAR_E_NOSYS`.
- `file_delete(path)` removes a file or an empty directory. A missing object is `AAR_E_NOENT`, a directory that is not empty `AAR_E_EXIST`, a delete-protected object `AAR_E_ACCES` and an object in use `AAR_E_BUSY`.
- `file_rename(from, to, flags)` renames within one volume; a pair of paths on different volumes is `AAR_E_INVAL`. An existing `to` is `AAR_E_EXIST` unless `flags` has `AAR_RENAME_REPLACE` (1), which deletes the target first; that is not atomic on AmigaDOS. The client finds out that the two are on one volume before it deletes anything, so a pair on different volumes leaves both objects as they were. When `from` and `to` name the same object (the client compares the objects, for example with `SameLock`, not the strings), the call returns `AAR_OK` and changes nothing, with or without the flag. Any other flag bit is `AAR_E_INVAL`, and a missing `from` is `AAR_E_NOENT`.
- `dir_create(path)` makes one directory. An existing object is `AAR_E_EXIST` and a missing parent `AAR_E_NOENT`.
- `file_set_date(path, mtime)` sets the modification time to `mtime`, in Unix seconds UTC as `aar_stat.mtime` reports it. A time that the filesystem cannot represent is `AAR_E_INVAL`.
- `file_set_protect(path, protect)` sets the protection bits. A bit that no `AAR_PROT_*` constant names is `AAR_E_INVAL`. A mask of known bits that the client cannot store is `AAR_E_NOSYS`, and the protection does not change; after `AAR_OK`, `file_stat` reports the mask that was set.
- `file_truncate(fd, size)` sets the length of a file that was opened with `AAR_FILE_WRITE` to `size` bytes. It shortens the file, or extends it with zero bytes. An id that was not opened for writing is `AAR_E_BADF`.
- `volume_info(path, &out)` describes the volume that holds `path`: `block_bytes`, `total_bytes`, `free_bytes`, and `AAR_VOLF_READONLY` (1) in `flags`.
- `file_get_comment(path, buf, bytes, &n)` reads a file or directory comment as native bytes, without converting its encoding. It copies up to `bytes` bytes and writes the full length to `*n` on `AAR_OK` or `AAR_E_NOSPC`. It returns `AAR_E_NOSPC` if the comment did not fit. It writes no terminator. The caller may pass NULL for `buf` only with `bytes == 0`, and must provide `n`. An existing object with no comment returns `AAR_OK` and a length of zero. If the native file information does not distinguish a missing comment from an unsupported comment field, both read as empty.
- `file_set_comment(path, data, bytes)` replaces the comment on a file or directory. `bytes` counts native bytes, at most `AAR_FILE_COMMENT_MAX` (79), with no embedded NUL. A length of zero clears the comment and permits NULL `data`. A longer comment, an embedded NUL, or NULL data with a nonzero length returns `AAR_E_INVAL`.
- Both comment calls are optional. They use the path policy and client wait of `file_open`; a missing object returns `AAR_E_NOENT`. A client or filesystem that reports the operation is unsupported returns `AAR_E_NOSYS`. A stop refuses comment writes like other file mutations.
- `aar_map_file` (optional, with `aar_unmap_file`): reads a whole file into a read-only buffer that the runtime owns, valid until `aar_unmap_file`, exit or fault. The ZZ9000 implements it with a shared buffer and counts it against the shared limit (its file size limit is 16 MiB; a larger file is `AAR_E_NOSPC`). A platform MAY return `AAR_E_NOSYS`; an app can always use `file_read`. The call stays optional in 0.9.

**Asynchronous transfers (optional).** `file_read_async(fd, buf, len, &ticket)` and `file_write_async(fd, buf, len, &ticket)` start a transfer at the current position of an open id, subject to the same read/write access checks as their synchronous equivalents. All three async slots are available together or absent/NULL together. A client that cannot perform nonblocking file I/O completes a flagged request with `AAR_E_NOSYS`, without doing the transfer.

- Submit does not wait for I/O or for queue room. On `AAR_OK` it returns a nonzero ticket unique for the life of the app; on error it does not change `*ticket`. A NULL buffer is valid only for length zero, which makes no native request. NULL `ticket` or a NULL buffer with nonzero length is `AAR_E_INVAL`. A bad or wrong-access id is `AAR_E_BADF`. A stop refuses new transfers with `AAR_E_IO`.
- One accepted ticket is retained per app, even after completion, until it is collected. A second submission is `AAR_E_BUSY`. `file_collect(ticket, &status, &n)` does not park: `AAR_E_BUSY` means poll again, `AAR_E_STALE` means that nonzero ticket is not current, and a zero ticket or either missing output returns `AAR_E_INVAL`. These returns leave the outputs untouched. `AAR_OK` consumes the ticket and returns the transfer result in `*status` and the confirmed byte count in `*n`, including bytes transferred before an error. A short successful read means EOF. A successful write does not promise durability.
- Keep the buffer allocated and unchanged until terminal collection. Do not read the destination until then. On `AAR_OK` from collect the buffer can be reused even if `*status` is negative. A runtime may advance multi-chunk I/O only during calls to collect; poll on later loop iterations. A published chunk has a 30-second completion timeout. A stop or timeout can end the transfer with `AAR_E_IO` or `AAR_E_TIMEDOUT`, without cancelling native I/O already submitted. Its effects on the file or cursor can outlive the terminal result; only confirmed bytes are counted.
- `file_read`, `file_write`, `file_seek`, `file_truncate` and `file_close` on the same id return `AAR_E_BUSY` while the ticket exists and, after an early terminal collection, until native work on that id is done. Other ids may temporarily contend for a shared transport staging buffer. Input, message and display calls stay independent of the transfer. A client MUST continue serving unrelated work while a flagged request is outstanding.

**Native requester (optional).** `aar_file_request(flags, title, initial_path, path, capacity)` shows the client's native file requester. The mode is Open for `flags == 0`, Save As for `AAR_FILE_REQUEST_SAVE` (1), or Open with multiple selection for `AAR_FILE_REQUEST_MULTI` (2). The modes cannot be combined. `title` is UTF-8 and `initial_path` uses native path bytes. Each is either NULL or a NUL-terminated string of at most 255 bytes before the NUL. NULL and empty strings both select the client's default for the corresponding input. `path` is a writable buffer with a positive `capacity` in bytes. Invalid modes, overlong inputs, NULL `path` or zero capacity return `AAR_E_INVAL`.

The call returns `1` on selection. A single selection writes the complete native path followed by a NUL. In multiple selection mode it writes a nonempty list of NUL-terminated native paths followed by one extra NUL. Each path is at most `AAR_PATH_MAX` bytes before its NUL. A multiple selection is limited to `AAR_FILE_REQUEST_MULTI_MAX` (16,384) bytes including the extra NUL. The client's ordinary path policy applies to each path; a refusal returns `AAR_E_ACCES` for the selection. A selection does not open or create a file or grant additional access. The call returns `0` on user cancellation, `AAR_E_NOSPC` when the selection does not fit the output and `AAR_E_NOSYS` when the runtime or client cannot serve the request. Older implementations may return `AAR_E_INVAL` for the multiple selection mode. Cancellation and errors leave the app's output unchanged. There is no capability bit.

The call parks with no file I/O timeout while the client waits for the user's choice. A stop ends the wait promptly with `AAR_E_IO`. A published request retains its borrowed storage under the usual service rules (9.6).

### 7.2 Console and log

- `console_write(buf, len, &n)` writes every byte or returns an error: it never drops bytes and parks when the client's buffer is full. The runtime buffers console output, so a `console_write` of up to 1024 bytes into an empty buffer MUST return without waiting for the client. `console_read(buf, len, &n)` parks until the client has input and returns `AAR_OK` with `*n == 0` at end of input. A stop ends the wait with `AAR_E_IO`.
- The client chooses the console and when to open it. For example, a Shell launch can use `Output()` and `Input()`, and a Workbench launch can use a console window. The client also decides how Ctrl-\ and keyboard EOF behave. (Non-normative: on AmigaOS 3.2 Ctrl-\ does not end console input; use a redirected handle instead.)
- File descriptors 0, 1 and 2 are the console in the libc flavor. `isatty` returns 0.
- `aar_log(msg, len)` is a lossy diagnostic channel, separate from stdout, for the platform's debug output and for the client, which receives the records through `AARSetLogSink` (9.2). Records over 1024 bytes are truncated (a truncated record is delivered, not dropped) and the platform MAY rate-limit (the ZZ9000: 32 per second to the client, 8 per second to its UART). A record that the platform discards before the client receives it, for any reason (a rate limit, no free queue entry, a full SQ), is a dropped record and is counted in `log_dropped` (`AAR_CB_LOG_DROPPED`, 10.4). A separate limit on another sink, such as the ZZ9000's UART, is not a drop.

### 7.3 Time

- `aar_time_us()` returns monotonic microseconds, non-decreasing, from an epoch the platform chooses. It is not wall-clock time; `aar_time_unix_us` is. Resolution SHOULD be 1 ms or finer.
- Minor 7 reports the clock in `aar_info` (3.4). `time_resolution_ns` is the tick of the source behind `aar_time_us`, in nanoseconds. `time_call_ns` is the typical cost of one `aar_time_us` call as measured on the platform, in nanoseconds. `app_cores` is the number of CPU cores the platform runs apps on. Each is 0 when the runtime does not know it, and a runtime of minor 6 leaves all three 0. An app that emulates a clock or paces a frame loop can use them to decide how often to read the time. The standard promises no user-mode timer read: `aar_time_us` is the portable clock, and an app that reads a timer register itself depends on its platform. (Non-normative: the ZZ9000 reads the Cortex-A9 global timer, which counts at half the 666.67 MHz CPU clock, so `time_resolution_ns` is 3, and `app_cores` is 1. The global timer shares its 4 KiB page with the GIC CPU interface, whose reads have side effects, so the page cannot be mapped for an app.)
- `aar_sleep_us(us)` parks for at least `us` microseconds of the platform clock and returns nothing. It ends early only for a stop: if a stop is requested while the app sleeps, or is already pending when the call is entered, the call returns at once and `aar_should_stop()` is 1 (3.7). The sleep reports no code for it; the app reads `aar_should_stop` or the `AAR_EV_STOP` event. `sleep_granule_us` is the platform's timer tick. With no other app competing for the CPU, a sleep SHOULD end no later than `us` plus four granules (each at least 1 ms) plus 10 ms.
- `aar_time_unix_us(&us)` returns wall-clock time as `int64_t` microseconds since 1970-01-01 00:00:00 UTC. The client serves it (9.6): it reads `DateStamp`, adds 2922 days, the span from 1970-01-01 to the AmigaDOS epoch of 1978-01-01, and applies the UTC offset it knows (7.4). When `AAR_LOCALEF_OFFSET_KNOWN` is clear in `aar_locale_info`, the client did not know the user's offset and the value can be off by it. A runtime MAY fetch the time once and answer later calls from that base plus the `aar_time_us` that has passed. The value can step when the user sets the clock, so an app measures intervals with `aar_time_us`. The call returns `AAR_E_NOSYS` when the client does not serve it and `AAR_E_IO` on a stop.

### 7.4 Locale, environment and clipboard

These are core calls. The client serves them (9.6), each parks the app, a client that does not serve one answers `AAR_E_NOSYS`, and a client MAY refuse one by policy with `AAR_E_ACCES`.

- `aar_get_locale_info(&out)` fills an `aar_locale_info`; the caller sets `size` (3.4). `utc_offset_min` is the offset in minutes east of UTC. `locale.library` keeps `loc_GMTOffset` in minutes west, so the client negates it. `AAR_LOCALEF_OFFSET_KNOWN` (1) in `flags` says that `utc_offset_min` is the user's setting. `language` is the Amiga language name without `.language`, for example `english` or `deutsch`. `country` is the vehicle registration code that `loc_CountryCode` holds: its non-zero bytes, most significant byte first, as text (for example `D` or `GB`). Both are NUL-terminated and empty when unknown. `decimal_point` and `group_separator` are UTF-8 and NUL-terminated.
- `aar_env_get(name, buf, bytes, &n)` reads the value of `ENV:<name>` as the bytes that are stored (the client uses `GetVar` with `GVF_GLOBAL_ONLY`). `*n` is the length of the value without a NUL, and the value is NUL-terminated when it fits. When `bytes <= *n` the call returns `AAR_E_NOSPC` with `*n` set, so a call with `bytes` 0 finds the length. An unset variable is `AAR_E_NOENT`, and a `name` of 0 or more than 255 bytes is `AAR_E_INVAL`.
- `aar_clip_read(unit, type, buf, bytes, &n)` reads the clipboard `unit` in `type`. `AAR_CLIP_TEXT` (1) is UTF-8 text without a NUL; the client converts it from the FTXT charset, ISO-8859-1 unless a `CSET` chunk says otherwise (`CHRS` chunks hold the text itself). `AAR_CLIP_IFF` (2) is one IFF FORM, passed through unchanged. `*n` is the full size of the clip in that type, and the call copies `min(bytes, *n)` bytes. It returns `AAR_E_NOSPC` when they did not all fit, with `*n` set. An empty clipboard, or one with no data of that type, is `AAR_E_NOENT`. A `unit` of `AAR_CLIP_UNITS` (256) or more, or an unknown `type`, is `AAR_E_INVAL`. Units 0 to 255 are those of `clipboard.device`, and unit 0 is the primary clipboard.
- `aar_clip_write(unit, type, data, bytes)` replaces the clip of `unit` with `bytes` bytes of `data` in `type`, with the same units, types and `AAR_E_INVAL`. A text character that the client's charset cannot represent becomes `?`.

### 7.5 Native message requester

`aar_requester(title, text, buttons, &choice)` shows a message with the given buttons in the client's native UI. `title`, `text` and `buttons` are NUL-terminated UTF-8 strings. A NULL or empty `title` uses the client's default. `text` MUST be nonempty. `buttons` MUST contain one to `AAR_REQUESTER_MAX_CHOICES` (8) nonempty labels in display order, separated by `|`. The byte limits before the NUL are `AAR_REQUESTER_TITLE_MAX` (127), `AAR_REQUESTER_TEXT_MAX` (511) and `AAR_REQUESTER_BUTTONS_MAX` (255, including separators). When the runtime provides the slot, it MUST return `AAR_E_INVAL` for missing text, labels or output storage, empty text or labels, or an input past these limits. The client MUST treat the text and labels as literal strings, including percent signs.

On a choice, the call returns `AAR_OK` and writes the selected label's position to `*choice`, starting at 1. The client MUST NOT add a Cancel button. Intuition reports its last button as 0; the client reports it as the number of labels, including when there is only one. The requester parks with no timeout. On stop, the client MUST close the dialog and the wait ends promptly with `AAR_E_IO`. No error changes `*choice`.

The `requester` slot is optional. A runtime that does not provide it leaves the slot absent or NULL, so the wrapper returns `AAR_E_NOSYS`. A client that does not provide the service replies `AAR_E_NOSYS` (9.6). There is no capability bit.

### 7.6 Random bytes

`aar_random_bytes(buf, len)` fills `buf` with `len` random bytes that are fit for cryptographic keys, nonces and seeds. `len` is 1 to `AAR_RANDOM_MAX` (256). Minor 10 added the call. An app that needs more bytes calls again, or seeds a generator of its own.

- The bytes MUST come from a cryptographically secure generator whose seed holds at least 256 bits of entropy. A clock, a counter, a serial number, an address or a constant MUST NOT count toward that entropy, although a runtime MAY mix them in.
- A runtime without such a source MUST leave the slot absent or NULL, so the wrapper returns `AAR_E_NOSYS`. It MUST NOT provide the call with weaker bytes.
- A runtime MUST NOT return an error-free result from a source that failed its own checks or is not seeded yet. A failed source is `AAR_E_IO`. The call MAY park the app until the source is seeded; a stop ends that wait with `AAR_E_IO`.
- An app MUST NOT be able to derive the bytes that another app received, and a restart of the runtime MUST NOT repeat an earlier sequence. Apps MAY share one generator.
- A NULL `buf`, a `len` of 0 and a `len` above `AAR_RANDOM_MAX` are `AAR_E_INVAL`. On any error the contents of `buf` are unspecified and an app MUST NOT use them.

The `random_bytes` slot is optional and there is no capability bit. The platform MUST document its source. In the libc layer, `getentropy` is this call and fails with `ENOSYS` where the slot is missing (3.8).

## 8. Optional groups

### 8.1 Discovery

A group is present if its bit is set in `aar_api.groups` (and in `aar_info.groups`) and the table covers its slots. Groups: `AAR_GROUP_DISPLAY` (1<<0), `AAR_GROUP_INPUT` (1<<1), `AAR_GROUP_AUDIO` (1<<2), `AAR_GROUP_GL` (1<<3), `AAR_GROUP_SERVICES` (1<<4), `AAR_GROUP_NET` (1<<5), and from minor 7 `AAR_GROUP_CODEGEN` (1<<6) and `AAR_GROUP_BLOCK` (1<<7); `AAR_GROUPS_DEFINED` (0xFF) is their union. The input group has no table slots. It adds the input events to `event_poll`. The code generation and block storage groups are served by the runtime alone, with no client op, so a client library reports them in `AARInfo.groups` as the platform declares them. Bits 8 to 27 are reserved for later versions of the standard. A platform MUST NOT set one in `aar_api.groups`, `aar_info.groups` or `AARInfo.groups`. Bits 28 to 31 are for experiments of a platform (`AAR_GROUPS_EXPERIMENTAL`). A platform that does not have a group the note lists in `groups_required` refuses the load with `AAR_E_NOGROUP`, whether the bit is defined, reserved or experimental. Bits of `groups_optional` that a runtime does not know are ignored, because the word is a hint. The client learns the same set from `AARInfo.groups` before it loads anything, so a launcher can refuse early (the note's `groups_required` does it at load). A set bit says that the platform has the calls of the group; for `AAR_GROUP_NET` the client can still refuse them by policy (8.9). An app that cannot run without code regions or block stores lists `AAR_GROUP_CODEGEN` or `AAR_GROUP_BLOCK` in `groups_required`, so that a platform without the group refuses the load early with `AAR_E_NOGROUP`; an app with a fallback lists it in `groups_optional` and tests `groups` at run time.

Capabilities inside a group are reported in a small per-group structure obtained through the group's open call or `aar_info`; a missing capability is `AAR_E_NOSYS` from the call that needs it.

### 8.2 Display (`AAR_GROUP_DISPLAY`)

`aar_surface` (`aar/app.h`) holds `id`, `width`, `height`, `pitch`, `format` (as requested), `layout`, `caps` and a reserved word, then `front` and `back` (the app mapping, NULL if the app does not draw that buffer) at offset 32 on both profiles. `caps` is `AAR_DISPCAP_ASYNC` 1, `AAR_DISPCAP_LATEST` 2, `AAR_DISPCAP_CLUT8` 4, the caps for the flags listed below (bits 3 to 8, and bit 10 from minor 7), `AAR_DISPCAP_PRESENT_FEEDBACK` (bit 9) and `AAR_DISPCAP_RENDER_AHEAD` (bit 11, minor 9). Cap bits may be carried in the 16-bit `flags` of a `DISPLAY_OPEN` reply; the runtime supplies `AAR_DISPCAP_PRESENT_FEEDBACK` itself. The calls are `aar_display_open(w, h, format, flags, &surface)`, `aar_display_flip`, `aar_display_flip_async` (only with `AAR_DISPCAP_ASYNC`), `aar_display_flip_idle` (1 shown, 0 pending, negative error), `aar_display_refresh`, `aar_display_vsync`, `aar_display_set_palette`, `aar_display_close`, `aar_display_latest_dropped`, `aar_display_get_info`, `aar_display_modes`, `aar_display_resize`, `aar_display_set_title`, `aar_display_pointer`, `aar_display_wait_vblank`, `aar_display_last_present_us`, `aar_display_present` and `aar_display_present_poll`.

`aar_display_vsync` is a pacing hint. It returns `AAR_OK` once the runtime has done what it can to line the app up with the display refresh, which may be nothing (the ZZ9000 yields once), or `AAR_E_INVAL` when no display is open. A platform MAY wait for the next vertical blank; an app MUST NOT depend on it. An app that wants display pacing opens with `AAR_DISPLAY_VSYNC`.

- Width and height are 1 to 4096 (`AAR_DISPLAY_MAX_DIM`; a platform may allow more). Formats: `AAR_FMT_RGB565` 1, `AAR_FMT_BGRA8888` 2, `AAR_FMT_CLUT8` 3 (optional, `AAR_DISPCAP_CLUT8`). A `format` value other than 1, 2 or 3 is `AAR_E_INVAL`. A defined format that the platform does not provide (`AAR_FMT_CLUT8` when `AAR_DISPCAP_CLUT8` is not granted) is `AAR_E_NOSYS`. `layout` gives the real byte order and the app MUST store pixels by `layout`: `RGB565_BE/LE`, `BGR565_BE/LE`, `BGRA8888`, `RGBA8888`, `CLUT8`. `pitch` is in bytes and can exceed `width * bytes_per_pixel`.
- One display per app. The client chooses the Amiga screen or window (P96, CGX, a mode id) and binds a bitmap to the surface through the service queue (section 9.6). The memory is the memory of the client's bitmap, mapped for the app by the runtime. The app writes `back`, flips, and then calls `refresh` before writing again, except for the early handoff below. When a flip has completed (`aar_display_flip` returned `AAR_OK`, or `aar_display_flip_idle` returned 1) and `aar_display_refresh` has run, `front` is NULL or names the buffer that holds the frame just presented, and `back` names the buffer to draw the next frame into. `back` has no promised content: it may hold the frame before the last, or an older one. With `AAR_DISPCAP_LATEST` granted no flip completes, and `front` is not promised to hold any particular frame. `pitch` and `layout` are those of the `DISPLAY_OPEN` reply and apply to both `front` and `back`. When the reply names one buffer only, the app draws into runtime memory of the same size and each flip copies it to the client's bitmap byte for byte: row `y` of the copy holds the bytes of row `y` of `back`, at `pitch` bytes per row, with no conversion.
- A flip publishes the surface. Before the host sees the frame, the runtime cleans the presented range. The app needs no `aar_publish` for a surface.
- With `AAR_DISPCAP_RENDER_AHEAD`, a successful `aar_display_flip_async` or `aar_display_present` with `AAR_PRESENT_ASYNC` immediately releases the pre-submission `front` for drawing the next frame. The app MUST leave the submitted `back` untouched. A rejected submission transfers no ownership. This applies only to pixel flips without a GL binding. The app MUST still wait for `aar_display_flip_idle` to return 1 and refresh before submitting again. After successful completion, refresh MUST return the submitted page as `front` and the released page as `back`, preserving what the app wrote there. If presentation failed and `back` differs, discard the speculative frame. A feedback timeout alone does not release a page.
- The runtime MAY grant `AAR_DISPCAP_RENDER_AHEAD` only for an unscaled window with `AAR_DISPCAP_ASYNC`, no LATEST request and two non-overlapping writable mappings of the same pitch and layout. Neither page is scanned out directly. On the service queue the client MUST grant the bit in the open or resize reply before the runtime can expose it. The app checks the returned caps again after resize. Two pointers or `AAR_DISPCAP_ASYNC` alone do not grant early access.
- `AAR_DISPLAY_VSYNC` (1): flip waits for the display backend's acknowledgement, subject to its timeout. `AAR_DISPLAY_LATEST` (2) replaces a pending frame instead of waiting (ZZ9000 "mailbox" mode); `aar_display_latest_dropped()` returns the cumulative count of replaced frames and is valid only with `AAR_DISPCAP_LATEST` in the granted caps. LATEST is a request: without that cap the open fell back to plain VSYNC.

The flags below are requests: the caps in `aar_surface.caps` say what took effect, and a display that cannot do one opens without it.

- `AAR_DISPLAY_WINDOW` (1<<2), cap `AAR_DISPCAP_WINDOW` (1<<3): the surface is shown in a window on the default public screen. The client falls back to a screen of its own when it cannot (for the screen's depth or format) and then does not set the cap.
- `AAR_DISPLAY_RESIZABLE` (1<<3), cap `AAR_DISPCAP_RESIZE` (1<<4): the user can resize the window. It needs `AAR_DISPLAY_WINDOW`. With the cap the client sends `AAR_EV_RESIZE` (8.3) and `aar_display_resize` works.
- `AAR_DISPLAY_POINTER_ABS` (1<<4), cap `AAR_DISPCAP_POINTER_ABS` (1<<5): mouse events carry the pointer position (8.3).
- `AAR_DISPLAY_TEXT_INPUT` (1<<5), cap `AAR_DISPCAP_TEXT_INPUT` (1<<6): the client sends `AAR_EV_TEXT` (8.3).
- `AAR_DISPLAY_CLOSE_REQUEST` (1<<6), cap `AAR_DISPCAP_CLOSE_REQUEST` (1<<7): the client sends `AAR_EV_CLOSE_REQUEST` when the close gadget is used, in place of the stop that the gadget sends otherwise. The cap is granted only for a display that has a window with a close gadget (`AAR_DISPCAP_WINDOW`); a client whose display is a screen has no gadget to send it from.
- `AAR_DISPLAY_SCALE` (1<<7), cap `AAR_DISPCAP_SCALED` (1<<8): the client shows the surface scaled to its screen or window and keeps the aspect ratio.
- `AAR_DISPLAY_PALETTE_SYNC` (1<<8), cap `AAR_DISPCAP_PALETTE_SYNC` (1<<10), minor 7: palette changes take effect with the next flipped frame. The client grants the cap in the cap bits of the `DISPLAY_OPEN` reply, as it does the others. A runtime of minor 6 does not know the flag and refuses the open with `AAR_E_INVAL`, so an app passes it only to a table that covers the minor 7 slots. With the cap, a palette change made by `aar_display_set_palette` takes effect together with the frame of the next flip or present (`aar_display_flip`, `aar_display_flip_async`, a LATEST flip, or `aar_display_present` of a buffer flip), never before that frame is shown. Several calls between two flips apply in call order with that frame. Without the cap, or without the flag, a palette change behaves as in minor 6: it takes effect when the client handles it and can tear against the pixels on screen. A palette change in the middle of a frame is out of scope. The runtime MUST deliver every palette change made before a flip call to the client before that flip's request, in queue order (9.6). The client MUST hold the palette requests it receives until the next flip and apply them just before it shows that frame. A runtime that completes flips without sending them to the client (9.6) MUST either apply the palette changes with that frame itself or clear the cap in `aar_surface.caps`. An emulator that fades the palette, as a VGA DAC fade does, uses the flag so that each step appears with its frame.

The pointer position, text input and close request are opt-in because they change what the app receives. Wheel input and focus changes need no flag: the client sends `AAR_EV_WHEEL` and `AAR_EV_ACTIVE` whenever it can produce them (8.3).

- `aar_display_get_info(id, &out)` fills an `aar_display_info`; the caller sets `size` (3.4). `width` and `height` are the current surface size, `refresh_mhz` the refresh rate of the mode shown in millihertz (0 when unknown), `screen_width` and `screen_height` the size of the Amiga screen the surface is on. `flags`: `AAR_DISPINFO_WINDOW` (1) the surface is in a window on a public screen, `AAR_DISPINFO_SCALED` (2) the client scales it, `AAR_DISPINFO_ACTIVE` (4) the window or screen has input focus. An id that is not the open display is `AAR_E_INVAL`.
- `aar_display_modes(out, max, &n)` lists the modes the client can show as `aar_display_mode` records: `width`, `height`, `refresh_mhz` (0 unknown), `formats` (the bit `1u << AAR_FMT_*` for each format the mode can show) and `flags` (`AAR_MODEF_PREFERRED`, 1: the client's preferred mode, its native size). It needs no open display. `*n` is the number of modes the client has in all, and at most `max` records are written; when the client has more, the call returns `AAR_E_NOSPC` with `*n` set.
- `aar_display_resize(id, w, h, &out)` changes the surface size. The app calls it after `AAR_EV_RESIZE`, normally with the size in the event. It parks while the client reallocates the bitmap and is answered as `aar_display_open` is, so `*out` is refreshed and the app MUST use the new `front` and `back` from then on. The client keeps showing the old frame until the next flip. It returns `AAR_E_NOSYS` without `AAR_DISPCAP_RESIZE`, `AAR_E_BUSY` while a flip is pending, and `AAR_E_INVAL` for a width or height outside 1 to `AAR_DISPLAY_MAX_DIM`. The resize replaces the app's mappings of the display's buffers before it writes `*out`, so the runtime MUST return `AAR_E_INVAL`, before anything changes, when any byte of `*out` lies inside the app's mapping of one of the display's buffers (minor 7 made this check a requirement).
- `aar_display_set_title(id, title)` sets the title that the client shows, in the title bar of the window or, without one, of the screen. `title` is UTF-8 and NUL-terminated, at most 255 bytes; the client converts it to its charset. A longer title is `AAR_E_INVAL`.
- `aar_display_pointer(id, mode, image)` sets the mouse pointer while it is over the display: `AAR_POINTER_DEFAULT` 0, `AAR_POINTER_HIDDEN` 1, `AAR_POINTER_BUSY` 2 or `AAR_POINTER_CUSTOM` 3. Only `CUSTOM` uses `image`, an `aar_pointer`, which it requires: `width` and `height` each 1 to `AAR_POINTER_MAX_DIM` (64), the hot spot (`hot_x`, `hot_y`) inside the image, and `argb` pointing at `width * height` pixels of `0xAARRGGBB` in host order, where alpha 0 is transparent. The runtime copies the pixels before it returns. Any other mode, or a bad image, is `AAR_E_INVAL`.
- `aar_display_wait_vblank(timeout_us)` parks until the next vertical blank of the display's screen and returns `AAR_OK`. It returns `AAR_E_TIMEDOUT` after `timeout_us` microseconds, `AAR_E_INVAL` for a `timeout_us` of 0 or when no display is open, `AAR_E_NOSYS` where the platform and the client cannot see a vertical blank, and `AAR_E_IO` on a stop. The blank is that of the display's own output: the chipset's vertical blank, which `timer.device` counts, is a native screen's and not an RTG board's, so a client with no source for the board's blank answers `AAR_E_NOSYS`. The runtime MAY serve it itself; otherwise it sends `DISPLAY_VBLANK` to the client (9.6). `aar_display_vsync` remains the pacing hint described above.
- `aar_display_last_present_us()` returns the `aar_time_us` value at which the runtime observed its most recent flip or GL swap acknowledgement, and 0 before the first. The runtime answers it from its own record; it sends no request.

#### Per-frame present feedback

When the surface has `AAR_DISPCAP_PRESENT_FEEDBACK`, `aar_display_present(id, flags, &frame_id)` submits a tracked frame. Flags are 0 for a synchronous buffer flip, `AAR_PRESENT_ASYNC` for an asynchronous buffer flip (requires `AAR_DISPCAP_ASYNC`), or `AAR_PRESENT_GL` for a swap on the bound GL surface. Buffer ownership, LATEST replacement and GL pacing follow the untracked calls.

An accepted submission returns `AAR_OK` and a nonzero opaque ID unique within the app instance. A rejection writes zero and leaves the frame unsubmitted. A bad surface ID, bad flags, NULL ID pointer or missing required GL binding returns `AAR_E_INVAL`; an unsupported presentation path returns `AAR_E_NOSYS`. The runtime reserves room for the eventual result before changing frame ownership. If it cannot reserve room, it returns `AAR_E_BUSY`. A full result queue never blocks or rejects an untracked frame.

`aar_display_present_poll(&out)` returns 1 and consumes one `aar_present_result`, or returns 0 and leaves `out` unchanged when none is ready. It returns `AAR_E_INVAL` for a NULL output pointer and `AAR_E_NOSYS` without the slot. It neither waits nor drives the backend. Results identify the submission by `frame_id`; their order need not match submission order. Each accepted submission has exactly one terminal outcome:

- `AAR_PRESENT_ACKNOWLEDGED`: the backend reached its presentation acknowledgement boundary. Handoff to a window system can be that boundary; the outcome does not promise the frame reached physical scanout.
- `AAR_PRESENT_REPLACED`: a newer LATEST frame replaced this frame before acknowledgement.
- `AAR_PRESENT_UNCONFIRMED`: acknowledgement could not be established. `reason` is `AAR_PRESENT_REASON_TIMEOUT`, `AAR_PRESENT_REASON_CANCELLED`, or `AAR_PRESENT_REASON_BACKEND`. It is `AAR_PRESENT_REASON_NONE` for the other outcomes.

`completed_us` is the time at which the runtime observed that transition on the `aar_time_us` clock. In particular, making a buffer writable after an acknowledgement timeout does not acknowledge the present. A display close or GL unbind cancels pending submissions that can no longer reach the backend. Completed results, including cancellations, stay collectible after close while the app lives. Untracked flip and swap calls do not create results.

A runtime MUST resolve a tracked frame even if the application submits no
more frames. An application can yield or sleep between polls to let the
runtime advance the backend.

#### Native menus

`aar_display_set_menu(surface_id, entries, count)` replaces the native menu
strip on the open surface. `count == 0` removes the strip
without reading `entries` (pass NULL). The client owns the native menu objects
and the installation; the app's array and labels need only live for the call.
The optional slot requires both `AAR_GROUP_DISPLAY` and `AAR_GROUP_INPUT`.
There is no menu capability bit: use the wrapper and handle `AAR_E_NOSYS` if
the slot, active display or client cannot provide native menus.

`aar_menu_entry` has a `uint16_t id`, then `uint8_t kind, flags, shortcut,
reserved[3]` and a `const char *label`. Reserved bytes are zero. The strip has
at most `AAR_MENU_MAX_ENTRIES` (32) entries. A top-level group starts with
`AAR_MENU_TITLE` (1) and contains at least one `AAR_MENU_ITEM` (2). There are no
submenus. A title, like an `AAR_MENU_SEPARATOR` (3), has zero `id`, `flags`
and `shortcut`. A separator has NULL `label`; titles and items have nonempty,
NUL-terminated UTF-8 labels of at most `AAR_MENU_LABEL_MAX` (63) bytes before the
NUL. The encoded strip, including record headers (9.6), fits within
`AAR_MENU_MAX_BYTES` (1024). The client may convert valid labels to its native
character set.

An item has a nonzero `id`. IDs are unique within the strip and identify the
same command for the app's lifetime, including in events posted from an
earlier strip. The optional `shortcut` is zero or an ASCII letter or digit;
shortcuts are unique across the strip, ignoring case. Amiga clients use the
native command-key shortcut. The only item flags are `AAR_MENU_DISABLED` (1),
`AAR_MENU_CHECKABLE` (2) and `AAR_MENU_CHECKED` (4); `CHECKED` requires
`CHECKABLE`. The check mark reflects the installed description. An activation
reports a command and does not toggle the check mark; the app sets a new
description to change it.

An invalid surface ID or malformed description is `AAR_E_INVAL`. The client
MUST replace the strip atomically and MUST leave the existing strip unchanged
if the request fails while the app is running. The call may park until a native
menu interaction ends, with no fixed deadline. Stop or claim loss ends the
app's wait; a client inside a blocking native menu call may have to wait for
that call to return before it can service requests or remove the strip.
Success means the requested strip is in effect.
An unprocessed native selection from the old strip MUST NOT be interpreted
against the new strip. Events already posted to the app retain their IDs.
Closing the display or ending its claim removes the strip. Resizing the same
window does not remove it.

The Amiga reference client offers this service only on its own public display
window when it also owns that window's input. It returns `AAR_E_NOSYS` on
private screens, headless or redirected displays, replacement display tables
and host-owned windows. In the presence of a strip, the right mouse button is
reserved for the native menus and is not reported in raw mouse events. The
client resets its tracked right-button state on attach and detach and restores
its normal right-button capture on removal.

### 8.3 Input (`AAR_GROUP_INPUT`) and events

`event_poll` is core and always returns lifecycle events: `AAR_EV_STOP` 5, `AAR_EV_LOW_MEMORY` 8. With `AAR_GROUP_INPUT` it also returns `AAR_EV_KEY_DOWN` 1, `KEY_UP` 2, `MOUSE` 3, `JOY` 4, `RESIZE` 6 (only with `AAR_DISPCAP_RESIZE`), `BREAK` 7, `TEXT` 9 (only with `AAR_DISPCAP_TEXT_INPUT`), `WHEEL` 10, `CLOSE_REQUEST` 11 (only with `AAR_DISPCAP_CLOSE_REQUEST`), `ACTIVE` 12 and `MENU` 13 (native menus only). `WHEEL` and `ACTIVE` are sent whenever the client can produce them. An app MUST ignore an event type it does not know.

- `code`: Amiga raw key (up bit removed); `AAR_BREAK_CTRL_D/E/F` (4, 5, 6) for `BREAK`; the button that changed for `MOUSE`; the port for `JOY`; a Unicode code point for `TEXT`; 1 or 0 for `ACTIVE`. `dx`, `dy`: mouse deltas or position, joystick axes -1, 0, 1, wheel steps, or the new size for `RESIZE`. `buttons`: key qualifiers, the `AAR_MOUSE_*` bits, or the `AAR_JOY_*` bits. `time_ms`: a timestamp in milliseconds that the client chooses (the library does not change it).
- `MOUSE`: `code` is 0 for motion only, and otherwise the button whose state changed: 1 left, 2 right, 3 middle. `buttons` holds the state of the buttons: `AAR_MOUSE_LEFT` 1, `AAR_MOUSE_RIGHT` 2, `AAR_MOUSE_MIDDLE` 4. With `AAR_DISPCAP_POINTER_ABS` every `MOUSE` event has `AAR_MOUSE_ABSOLUTE` (1<<15) in `buttons`, and `dx`, `dy` are the pointer position relative to the surface's top-left pixel instead of deltas. The position can lie outside the surface while a button is held.
- `JOY`: `code` is the port: 0 and 1 are the Amiga game ports, and 2 and up are other devices that the client numbers. `dx`, `dy` are the axes. `buttons`: `AAR_JOY_BUTTON1` 1 (fire, CD32 red), `AAR_JOY_BUTTON2` 2 (CD32 blue), `AAR_JOY_BUTTON3` 4 (CD32 green), `AAR_JOY_BUTTON4` 8 (CD32 yellow), `AAR_JOY_PLAY` 16 (CD32 play/pause), `AAR_JOY_FORWARD` 32 (CD32 right shoulder), `AAR_JOY_REVERSE` 64 (CD32 left shoulder).
- `TEXT`: `code` is a Unicode code point from 1 to 0xFFFF and `buttons` the qualifiers.
- `WHEEL`: `dx` is horizontal steps (positive to the right), `dy` vertical steps (positive down, towards the user), `buttons` the qualifiers. The client converts wheel input (the NewMouse raw keys 0x7A and 0x7B, 0x7C and 0x7D, or `IDCMP_EXTENDEDMOUSE`) to this event and does not also send it as raw keys.
- `CLOSE_REQUEST`: the close gadget was used. It replaces the stop that the gadget sends otherwise.
- `ACTIVE`: `code` is 1 when the display gained input focus and 0 when it lost it.
- `MENU`: selection of an enabled native menu item by mouse or shortcut. `code` is the nonzero app-assigned command ID from the installed strip, `time_ms` is the client timestamp, and `dx`, `dy`, `buttons` and `reserved` are zero. No event is sent for a disabled item or a cancelled menu. These events use the ordinary input FIFO and drop rules.
- `RESIZE`: `dx`, `dy` are the new inner size in pixels. The app answers with `aar_display_resize` (8.2).
- Events are delivered in order; the client posts them with `AARPostEvent`, as unsolicited completion-queue entries (10.4). `AARPostEvent` passes the event to the app as given: `type`, `code`, `dx`, `dy`, `buttons` and `time_ms` arrive unchanged and the reserved word arrives as 0. The only change is the mouse merge below, where the merged event carries the sums and the `time_ms` of the latest motion. An `AAR_EV_STOP` posted with `AARPostEvent` is an event only: it does not set the stop request and does not stop the app, which `AARStop` does. A runtime delivers one `AAR_EV_STOP` for a stop request even if the client also posted one.
- Mouse motion is never lost without a count. A client library either merges it (it sums `dx` and `dy`, saturating at the `int16_t` range, while `buttons` and `code` are unchanged, and keeps the `time_ms` of the latest motion; for an absolute event, with `AAR_MOUSE_ABSOLUTE` in `buttons`, it keeps the position of the latest event instead of summing) or counts the refused event in `AAR_CB_EVENTS_DROPPED`. The reference `aar.library` merges while the completion queue is full or an event is already pending and posts the merged event as soon as there is room, so it counts a refused event only for a non-motion event or a change of buttons; another library MAY count motion instead of merging. Any other event that finds the queue full is dropped (the new event, never an old one) and counted.
- The runtime keeps at least 64 events in order. Once it holds that many that the app has not taken, it MAY discard each further input event except mouse motion, which it merges as the client does (and queues as soon as the app takes an event). It MUST NOT discard `AAR_EV_STOP` or `AAR_EV_LOW_MEMORY`, so it reserves room for them. An event the runtime discards is not counted in `AAR_CB_EVENTS_DROPPED`, which counts only events the client could not post; API 0.9 has no client-readable count of the runtime's drops. An app that polls once per frame does not lose input; the default completion queue holds 64 entries shared with completions and messages.
- The call never blocks. An app that has nothing to do uses `aar_msg_wait`, `aar_sleep_us` or `aar_yield`, not a spin.

### 8.4 Audio (`AAR_GROUP_AUDIO`)

`aar_audio` (`aar/app.h`) is filled by `aar_audio_open(rate, channels, &out)`: `frames` (capacity, a power of two), `rate`, `channels` (granted) and `flags` (none defined, 0), then three pointers at offset 16 on both profiles: `samples` (interleaved S16LE), `read_frame` (the consumer advances: the runtime, or on the AHI route the client library) and `write_frame` (the app advances). `aar_audio_close()` detaches the stream. `aar_audio_stats` (`aar_audio_get_stats`) carries a `size` that the caller sets and a cumulative `underruns` count.

- The app requests a rate and channel count. The runtime writes the granted pair into `out`. Valid requests are 22050, 44100 or 48000 Hz, stereo; other combinations return `AAR_E_INVAL`. A platform with audio MUST support 22050 Hz. The granted rate may differ from the requested rate.
- The ring is shared between the app and its consumer: the runtime, or on the AHI route the client library. Indices are free-running `uint32_t` counters that wrap; capacity is a power of two. The app writes ahead of `*read_frame` but never more than `frames` ahead. The app stores samples before a release store of `write_frame` and reads `read_frame` with an acquire load; it does not call `aar_publish` for the ring. The platform MUST give every consumer, the 68k client included, a mapping on which this order holds (coherent, or non-cacheable), and the library maps the ring accordingly. `channels` MUST be 2. The consumer of the ring counts underruns in the ring header (the word at 0x44): one count each time it needed frames and the ring held fewer, that is, once per starved period for a platform mixer that plays in periods and once per `AARAudioRead` that returns fewer frames than asked for on the AHI route. The unit is the consumer's, not a number of frames. The count is cumulative from open, never decreases, and `aar_audio_get_stats` (slot `audio_stats`, which may be NULL and then returns `AAR_E_NOSYS`) returns the same value as the ring word when present.
- The ring is one shared buffer; `AAR_OP_AUDIO_OPEN` returns its token, byte size and `frames` (9.6). Unlike the control block it is little-endian, because the app, the runtime and the S16LE samples are, and the client library swaps the words it reads. Header (`AAR_AUDIO_RING_*` in `transport.h`): `write_frame` at 0x00 (the app), `rate` at 0x04, `channels` at 0x08 and `format` at 0x0C (`AAR_AUDIO_FORMAT_S16LE`, value 1, the only sample format in API 0.9; the runtime writes these three at open), `read_frame` at 0x40 and `underruns` at 0x44 (the consumer), samples from 0x80. Each index has its own line and one writer. The three pointers of `aar_audio` point into one mapping of the ring in the app's address space. If `ring` is the address of its first byte, `write_frame` is `ring`, `read_frame` is `ring + 0x40` and `samples` is `ring + 0x80`.
- Route is the client's decision (`AAR_TAG_AUDIO_ROUTE`). A platform with the audio group MUST support the route `AHI`: the runtime allocates the ring, names it in the `AUDIO_OPEN` request with route 1, does not play the ring itself and leaves `read_frame` to the client, which reads PCM with `AARAudioRead`. The route `PLATFORM` (the platform's own mixer or fabric) is optional: a platform without one completes `AUDIO_OPEN` for it with `AAR_E_NOSYS`, and `aar_audio_open` returns that. On the route `PLATFORM` the suite measures that the runtime advances `read_frame` at the granted rate within 25 percent over one second (C-AUDIO.5, C-AUDIO.16 and C-AUDIO.17).
- Only a few streams can exist across all apps; the open call returns `AAR_E_BUSY`.

**ZZ9000 note (non-normative):** The runtime grants 22050, 44100 and 48000 Hz stereo at the requested rate. The ring holds 8192 frames at 22050 Hz and 16384 frames at 44100 or 48000 Hz. Apps should read `rate` and `frames` from `aar_audio`. Two streams can be open across all apps. On the card route, 48000 Hz needs no rate conversion. A 22050 or 44100 Hz stream needs one of the fabric's two converter slots, and the open returns `AAR_E_BUSY` if neither slot is free.

### 8.5 GL (`AAR_GROUP_GL`)

- `const aar_gl *aar_gl_bind(uint32_t surface_id)` binds the app's one GL context to the open surface and returns a table of GL 1.1 entry points. `aar_gl_swap()` flushes the GL front end and passes the frame to the platform to copy and flip. It parks as `aar_display_flip` does, but it MAY return before the frame is visible (a pipelined present). A platform keeps at most two swapped frames in flight, the frame passed in by this swap included. Without `AAR_DISPCAP_LATEST`, when a swap returns every frame passed in by an earlier swap except the most recent one is visible, so an app that needs its last frame visible without drawing another calls `aar_gl_swap` twice more. With `AAR_DISPCAP_LATEST`, a newer frame can replace a pending frame before it becomes visible. A pipelined platform SHOULD also present a queued frame when the app next parks (`aar_yield`, `aar_sleep_us`, `aar_msg_wait`) and at `aar_gl_unbind`. A frame still queued when the app ends MAY never be shown. `aar_gl_unbind()` releases the context.
- The context has a depth buffer of at least 16 bits (`glGetIntegerv(GL_DEPTH_BITS)` returns 16 or more), because no call selects a pixel format. `GL_DEPTH_TEST`, `glDepthFunc`, `glDepthMask` and `glDepthRange` work as in GL 1.1. A platform that cannot provide such a buffer does not set `AAR_GROUP_GL`.
- `aar_gl` ([`aar/gl.h`](../include/aar/gl.h)) starts with `uint32_t size; uint32_t version;`. The full table has 127 pointers (`AAR_GL_SLOT_COUNT`), starting at offset 8 on both profiles. `size` is the compatibility version: test every field past `Build2DMipmaps` with `AAR_GL_COVERS(gl, field)`. `version` is the GL ABI revision the runtime implements: `AAR_GL_VERSION_V0` (fields through `Build2DMipmaps`), `AAR_GL_VERSION_ARRAYS` (adds the `Pointer`, `ClientState`, `DrawArrays/Elements` and `LockArrays` entries) or `AAR_GL_VERSION_11` (adds 51 fields through `PopAttrib`). The source revision of a GL module is not in the table; the ZZ9000 offers it in its extension (8.8).
- The 51 fields of `AAR_GL_VERSION_11` follow `UnlockArrays`, in this order: `ClearDepth`, `ColorMask`, `PolygonOffset`, `StencilFunc`, `StencilOp`, `StencilMask`, `ClearStencil`, `MultMatrixf`, `LoadMatrixd`, `MultMatrixd`, `GetDoublev`, `GetBooleanv`, `ActiveTextureARB`, `MultiTexCoord2fARB`, `MultiTexCoord2fvARB`, `Normal3f`, `Normal3fv`, `NormalPointer`, `Lightf`, `Lightfv`, `LightModelf`, `LightModelfv`, `LightModeli`, `Materialf`, `Materialfv`, `ColorMaterial`, `Fogf`, `Fogfv`, `Fogi`, `LineWidth`, `PointSize`, `Color3ub`, `Vertex2i`, `Vertex2fv`, `TexCoord2i`, `Rectf`, `GetTexLevelParameteriv`, `IsTexture`, `CopyTexImage2D`, `CopyTexSubImage2D`, `ClipPlane`, `GenLists`, `NewList`, `EndList`, `CallList`, `CallLists`, `DeleteLists`, `ListBase`, `TexEnvfv`, `PushAttrib` and `PopAttrib`. The `gl*` wrappers have the classic names. A platform whose renderer lacks a feature leaves its field NULL; the wrapper then does nothing, or returns 0 for a value, and an app that depends on the feature tests the field with `AAR_GL_COVERS`.
- Version 2 tables may append four optional slots, in this order: `RasterPos2i`, `Bitmap`, `DrawPixels` and `IsList`. `PopAttrib` remains the last field that `size` MUST cover for this version. Test `AAR_GL_COVERS` and the non-NULL pointer for each optional slot; `version` alone does not identify it.
- `RasterPos2i` takes signed integer coordinates. It transforms and clips the position and, when valid, captures the raster colour. For a valid position, `Bitmap` places the set bits relative to its origin, with the raster colour, then applies the raster advance. An empty bitmap, including `Bitmap(0, 0, 0, 0, 0, -1, NULL)`, advances without reading memory or drawing. An invalid raster position suppresses both pixel drawing and bitmap advance. Width and height are signed GL sizes for both `Bitmap` and `DrawPixels`.
- An exposed `DrawPixels` slot MUST accept `GL_RGBA`/`GL_UNSIGNED_BYTE` and `GL_LUMINANCE`/`GL_UNSIGNED_BYTE` for colour drawing with alpha testing, and `GL_DEPTH_COMPONENT`/`GL_UNSIGNED_SHORT` for depth drawing. Luminance samples become `(L,L,L,1)`. The depth format supports depth-only uploads with `GL_DEPTH_TEST` enabled, `GL_ALWAYS`, depth writes on and all colour writes off. `Bitmap` and `DrawPixels` use the corresponding GL unpack state. An isolated runtime MUST validate the input range implied by this state and the command before reading it, reporting bad ranges as `GL_INVALID_VALUE` without drawing or faulting the app. A platform MUST document limitations of its fixed-function pixel path. Unsupported fragment-state combinations are rejected with `GL_INVALID_OPERATION` and no drawing.
- Where `Bitmap` and display list compilation and replay are provided, compilation MUST capture bitmap data and unpack interpretation at the call. Replay uses those captured bits with the raster position and colour at execution. `IsList` returns the GL boolean `1` for a defined list and `0` otherwise. `GenLists` only reserves names; a name is defined after `EndList` and ceases to be defined after `DeleteLists`.
- The context is not promised a stencil buffer. `glGetIntegerv(GL_STENCIL_BITS)` reports its depth, 0 for none, and without one the stencil calls have no effect. The group stays a GL 1.1 subset through API 0.x.
- Integer parameters are `int32_t`/`uint32_t`. Perspective, Ortho, Frustum and DepthRange use `double`. `gluPerspective` takes four doubles. There is no stdcall and no GL header from Khronos or any other vendor.
- An isolated runtime MUST validate client-array pointers at draw time. For a bad range it MUST NOT draw, MUST make the next `glGetError` return `GL_INVALID_VALUE` and MUST NOT fault or stop the app. The `gl*` entries return nothing the app could use for this, so `glGetError` is the app's only signal; `AAR_E_FAULT` is the runtime's own status for the failed call.
- Platform-specific GL bind flags are not part of the portable bind. The ZZ9000 extension (8.8) exposes them through `aar_zz9000_gl_bind_flags(surface_id, flags)`. The wrapper also records the returned table for the `gl*` wrappers (3.8).
- Each platform has its own GL implementation. The ZZ9000's is MiniGL on RasterIX, licensed `PolyForm-Noncommercial-1.0.0 OR GPL-3.0-or-later` and not part of this standard.

**ZZ9000 raster note (non-normative):** The pixel path captures the current colour without raster lighting and does not apply texturing. Bitmap and colour draws support scissor, depth test/write, alpha test, blending and colour masks, except partial RGB writes on RGB565. Pixel drawing rejects active stencil testing and per-fragment fog without modifying the buffers. A depth upload requires depth testing with `GL_ALWAYS`, depth writes enabled, all effective colour writes masked off, and stencil testing, alpha testing, blending and fog disabled. A stencil attachment with testing disabled is left untouched.

### 8.6 Services (`AAR_GROUP_SERVICES`)

Synchronous buffer-in, buffer-out helpers for functions a platform may do faster than the app: `aar_sha256`, `aar_decompress(algorithm, ...)`, image decode sessions (`aar_image_open/decode/close`) and audio decode sessions (`aar_audio_decode_open/decode/close`). All buffers are app memory valid for the call. Widths: byte counts of whole buffers are `uint64_t` (`aar_sha256`, `aar_decompress`, `aar_service_result`); per-call chunk sizes in the decode sessions are `uint32_t` (`aar_image_result`, `aar_audio_decode_result`). `aar_image_params` has its tile pointer last, at offset 24 on both profiles. Algorithm and codec numbers are `AAR_COMPRESS_*` (`DEFLATE_RAW` 1, `ZLIB` 2, `GZIP` 3, `LZ4_BLOCK` 4, `LZMA_ALONE` 5, `LZMA2` 6, `LH1` 7, `LH5` 8, `LH6` 9, `LH7` 10), `AAR_IMAGE_*` (`JPEG` 1, `PNG` 2, `WEBP` 4) and `AAR_AUDIO_*` (`MP3` 1, `FLAC` 2, `VORBIS` 3) in `aar/app.h` (`AAR_COMPRESS_NONE` is never valid). A runtime supports at least four sessions per kind per app (`AAR_MIN_DECODE_SESSIONS`). A further one is `AAR_E_NOMEM`, and the runtime closes sessions still open at exit. A platform may implement any subset; per-algorithm availability is `AAR_E_NOSYS` from the call. The group is an accelerator: apps can always bring their own codecs.

**Compressed formats.** `aar_decompress` takes one complete stream in `src` and writes the plain bytes to `dst`. The inputs are: `DEFLATE_RAW`, RFC 1951; `ZLIB`, RFC 1950; `GZIP`, RFC 1952; `LZ4_BLOCK`, one LZ4 block without a frame header; `LZMA_ALONE`, the 13-byte `.lzma` header (properties byte, 32-bit dictionary size, 64-bit plain size or all ones when unknown) followed by the LZMA stream; `LZMA2`, one byte holding the LZMA2 dictionary-size property followed by the raw LZMA2 chunk stream (the data of an `.xz` LZMA2 filter, without the `.xz` container); `LH1`, `LH5`, `LH6` and `LH7`, the compressed data of an LHA file of that method without the LHA header. Every stream except LHA ends itself. For those, `dst_bytes` may be larger than the plain size, `bytes_written` is the plain size, `bytes_consumed` is the length of the stream, and a destination that is too small, or a stream that is cut, is an error that writes nothing past `dst_bytes`. An LHA stream has no end marker, so `dst_bytes` MUST be exactly the plain size and the decoder produces that many bytes; `bytes_consumed` is at most `src_bytes`, and a caller does not rely on its value.

**Image sessions.** A session decodes into the caller's tile buffer (`tile`, `stride` bytes per row, `rows` rows, `tile_bytes` at least `stride * rows`), in `AAR_FMT_BGRA8888`. In API 0.9 the tile buffer MUST hold the whole image. An app MUST pass 0 in `aar_image_params.flags`. A runtime MAY accept bits it defines (the ZZ9000 accepts a fit bit and a preserve-aspect bit, listed in the appendix). `aar_image_decode(session, src, src_bytes, flags, out)` takes `src` non-NULL and `flags` bit 0, which means that the input ends with this call. Any other bit is `AAR_E_INVAL`. A call with `src_bytes` 0 is valid only with bit 0 set: it asks the decoder to emit what it still holds, which is how the app drains after the last input. The result has `image_width` and `image_height` 0 until the header is parsed. `bytes_consumed` is how much of `src` the decoder took, and the app submits the rest again. `bytes_written` is informational, and an app MUST NOT rely on its exact value. In the result `flags`, bit 0 means the header is known, bit 1 that more output is pending (call again with `src_bytes` 0 and bit 0 set), and bit 2 that the output was scaled (not used in 0.9). The image is complete after a call with bit 0 set that consumed all its input and returned bit 1 clear; the tile buffer then holds the image. The tile position and a session state are not reported in 0.9. Constants for these bits are planned for a later minor (appendix).

**Lossy decoders** (JPEG, WebP) are not bit exact across platforms. A platform MAY use a faster IDCT or a cheaper chroma upsampling than the reference (libjpeg with its accurate integer IDCT, libwebp). The suite accepts a difference of at most 6 per colour channel for JPEG and 3 for WebP on its test images. The standard promises no bound for other images. PNG decode is exact. MP3 and Vorbis decoders are not bit exact either: the suite accepts a root-mean-square error of at most 64 against the reference PCM (C-SERVICES.7), and FLAC decode must be exact.

### 8.7 CPU features

`aar_info.cpu_features` lists optional instruction support so an app can pick a code path without trapping:

| A32 bit | meaning | A64 bit | meaning |
|---|---|---|---|
| 0 | VFPv4/FMA | 0 | CRC32 |
| 1 | integer divide | 1 | LSE atomics |
| 2 | half-precision convert | 2 | AES |
| | | 3 | SHA1/SHA2 |
| | | 4 | dot product |
| | | 5 | FP16 arithmetic |

### 8.8 Platform extensions

`const void *aar_ext(uint32_t platform_id, uint32_t ext_id)` returns a pointer to a size-first, append-only extension table owned by the platform, or NULL. It is the only place for features that exist on one platform: ZZ9000 GL bind options, ZZ9000 mailbox presentation internals, a Pi's hardware video overlay. An app that uses an extension is not portable and SHOULD say so in its documentation. `aar_api.platform_id` tells the app which platform it is on. Platform ids are allocated in the standard's repository (`AAR_PLATFORM_ZZ9000` is 1).

The ZZ9000 table is `aar_ext_zz9000` in [`aar/ext_zz9000.h`](../include/aar/ext_zz9000.h), returned by `aar_ext(AAR_PLATFORM_ZZ9000, AAR_EXT_ZZ9000_MAIN)`. Two `uint32_t` words (`size`, `reserved`) come first, so the first slot is at offset 8 on both profiles. It holds `gl_bind_flags` (NULL when the GL group is absent), `build_id` (resident firmware source revision) and `gl_build_id` (GL module source revision), the strings NUL-terminated or NULL. Test fields with `AAR_EXT_ZZ9000_COVERS`.

The ZZ9000 bind flags are `AAR_ZZ9000_GL_BIND_DIRECT_PRESENT` 1, `_SYNC_PRESENT` 2,
`_SYNC_RIX_FEED` 4, `_INLINE_RIX_FEED` 8 and `_STENCIL4` 16, defined in
`aar/ext_zz9000.h`. `_STENCIL4` requires an exact four-bit stencil attachment.
If the runtime cannot provide it for the requested surface, the bind MUST
return NULL. On success `glGetIntegerv(GL_STENCIL_BITS)` returns 4. The extension
does not guarantee stencil support on all ZZ9000 configurations and does not
change the portable bind or add a table slot.

### 8.9 Network (`AAR_GROUP_NET`)

The group gives an app stream and datagram sockets over IPv4 and IPv6. The client serves them with its own network stack (9.6). The group is optional. A runtime that sets `AAR_GROUP_NET` implements all fourteen slots, `net_socket` through `net_resolve` (3.3), and reports `aar_info.max_sockets` of at least `AAR_MIN_SOCKETS` (16). Without the group `max_sockets` is 0. The constants and the call signatures are in `aar/app.h`; the call reference is [`docs/aar-api.md`](../docs/aar-api.md#network-group).

- Ids. The runtime chooses socket ids from the id space of its open files, from `AAR_FD_BASE` up (7.1), so an id never names a file and a socket at the same time. A `file_*` call on a socket id and a `net_*` call on a file id return `AAR_E_BADF`, as does an id that is not open. At most `max_sockets` sockets are open at once, accepted sockets included. `net_socket` and `net_accept` return `AAR_E_NOMEM` when the runtime has no free id or the client no native socket. `net_close` frees the id whatever the client's result is. If the close was never submitted and returns `AAR_E_BUSY`, the id stays open.
- Policy. The client MAY refuse any network request with `AAR_E_ACCES`, and a client that does not serve the group answers `AAR_E_NOSYS` (9.6). The group bit says that the platform has the calls, not that the user allows them, so an app treats `AAR_E_ACCES` from `net_socket` as "no network". Like the path rules of 7.1 this is policy, not a security boundary. The reference client refuses every network request unless it is told to serve the group. `aar_serve` needs `AAR_SERVEF_NET` in its configuration, and `aar-run` sets it only with its `NET` switch, so an app that `aar-run` starts has no network by default. A program that embeds `aar_serve` MAY also refuse single connects, binds, addressed sends and name lookups with the `net_policy` hook of `aar_serve_hooks` ([`docs/aar-serve-api.md`](../docs/aar-serve-api.md), [`client/run/README.md`](../client/run/README.md)).
- Creating. `net_socket(family, type, flags)` returns the id. `family` is `AAR_AF_INET` or `AAR_AF_INET6`, `type` is `AAR_SOCK_STREAM` or `AAR_SOCK_DGRAM`, and `flags` is 0 or `AAR_SOCKF_NONBLOCK`. Any other value is `AAR_E_INVAL`. A family or type that the client's stack cannot serve is `AAR_E_NOSYS` (for example IPv6 on Roadshow).
- Waiting. A call that would wait parks the app: a connect that is not finished, an accept with no pending connection, a send without room, a receive without data, a poll with a timeout, and a resolve. A call does not park when the socket has `AAR_SO_NONBLOCK` set, or when it passes `AAR_NETF_DONTWAIT` (send and receive only). It returns `AAR_E_AGAIN` instead, and a connect returns `AAR_E_INPROGRESS`. A new socket, and a socket that `net_accept` returns, starts with `AAR_SO_NONBLOCK` 0, unless `net_socket` got `AAR_SOCKF_NONBLOCK`. A parked call ends when the socket is ready, when the socket's timeout option expires, or on a stop. `AAR_SO_RCVTIMEO_MS` limits a receive or an accept and `AAR_SO_SNDTIMEO_MS` a send or a connect; 0 means no limit. Expiry is `AAR_E_AGAIN` for a receive, an accept and a send, and `AAR_E_TIMEDOUT` for a connect. A stop ends the call with `AAR_E_IO` (3.7). The runtime applies no timeout of its own to a network request, unlike the 30 seconds of a file request (7.1), and the parked app is not stalled (5.4).
- Connect. `net_connect(s, to)` on a stream socket starts the connection and returns `AAR_OK` on success or the error of the attempt (`AAR_E_CONNREFUSED`, `AAR_E_TIMEDOUT`, `AAR_E_UNREACH`) on failure. A non-blocking connect MAY return `AAR_OK` immediately. If the attempt is pending, a non-blocking connect returns `AAR_E_INPROGRESS`. The socket then reports `AAR_POLL_OUT` when the attempt has ended, and the app reads the result with `net_get_option` and `AAR_SO_ERROR`: 0 for success, or an `AAR_E_*` code. The read clears it. A connect while one is in progress is `AAR_E_ALREADY`, and a connect on a connected socket is `AAR_E_ISCONN`. On a datagram socket `net_connect` sets the default peer and never parks.
- Bind, listen and accept. `net_bind(s, addr)` gives the socket a local address: `AAR_E_ADDRINUSE` when the address is in use and `AAR_E_ADDRNOTAVAIL` when it is not an address of this host. `net_listen(s, backlog)` starts a stream socket listening. `net_accept(s, peer)` returns the id of the accepted socket and, when `peer` is not NULL, writes the address of the peer.
- Send. `net_send(s, buf, len, flags, to, &n)` writes the number of bytes it took to `*n`. It may take fewer than `len`, and a platform may cap one request at the size of its staging buffer, so an app that must send everything calls again with the rest. A `len` of 0 is valid. `flags` is 0 or `AAR_NETF_DONTWAIT`; `AAR_NETF_PEEK` is for `net_recv`. After the peer has reset or closed a stream, a send returns `AAR_E_CONNRESET`. A datagram that is larger than the stack accepts is `AAR_E_NOSPC`. `to` addresses a datagram. On a connected stream socket a runtime MAY ignore it or return `AAR_E_ISCONN`, as POSIX does (`EISCONN`), so an app passes NULL there.
- Receive. `net_recv(s, buf, len, flags, from, &n)` writes the bytes it got to `buf` and their number to `*n`. On a stream socket `AAR_OK` with `*n` 0 means that the peer has closed the connection. On a datagram socket one call takes one datagram, truncated to `len`; the rest of it is discarded. `from` gets the address of the sender (datagram) or of the peer (stream). With `AAR_NETF_PEEK` the bytes stay queued.
- Shutdown and names. `net_shutdown(s, how)` takes `AAR_SHUT_RD`, `AAR_SHUT_WR` or `AAR_SHUT_RDWR`. `net_name(s, which, &out)` gives the local address (`AAR_NAME_LOCAL`) or the peer's (`AAR_NAME_PEER`); the peer of an unconnected socket is `AAR_E_NOTCONN`.
- Options. `net_set_option(s, option, value)` and `net_get_option(s, option, &value)` take `AAR_SO_NONBLOCK`, `AAR_SO_REUSEADDR`, `AAR_SO_KEEPALIVE`, `AAR_SO_BROADCAST`, `AAR_SO_RCVBUF`, `AAR_SO_SNDBUF`, `AAR_SO_RCVTIMEO_MS`, `AAR_SO_SNDTIMEO_MS`, `AAR_SO_ERROR`, `AAR_SO_NREAD` and `AAR_TCP_NODELAY`. Values are `uint32_t`, and a boolean is 0 or 1. `AAR_SO_ERROR` and `AAR_SO_NREAD` are get-only: `AAR_SO_ERROR` is the pending error as an `int32_t` `AAR_E_*` code, 0 for none, and reading it clears it; `AAR_SO_NREAD` is the number of bytes that a receive returns without parking. An unknown option, or an attempt to set one of those two, is `AAR_E_INVAL`. If the native stack does not support setting an option to a valid value, `net_set_option` returns `AAR_E_NOSYS` and leaves the option unchanged. A platform MAY round a buffer size, and the get returns the effective value.
- Poll. `net_poll(fds, n, timeout_us, &ready)` takes `n` records of 0 to `AAR_NET_POLL_MAX`; with `n` 0 it only waits for the timeout. `events` holds `AAR_POLL_IN`, `AAR_POLL_OUT` or both, and any other bit is `AAR_E_INVAL`. The call sets `revents` of every record. `AAR_POLL_IN` means that a receive or an accept would not park: there is data, the stream has ended, or a connection is pending. `AAR_POLL_OUT` means that a send would not park, or that a connect that did not park has finished. `AAR_POLL_ERR` is a pending error, `AAR_POLL_HUP` means that the peer has closed, and `AAR_POLL_NVAL` an id that is not an open socket. The last three are reported whether or not they were asked for. A record with a negative id is skipped and gets 0. `*ready` is the number of records with a nonzero `revents`. A `timeout_us` of 0 only tests, and `AAR_NET_WAIT_FOREVER` has no limit. The wait of a poll does not depend on `AAR_SO_NONBLOCK`. A stop ends it with `AAR_E_IO`.
- Resolve. `net_resolve(host, family, out, max, &n)` takes a host name of 1 to `AAR_NET_HOST_MAX` bytes, or a numeric IPv4 or IPv6 address, which is parsed without asking a name server. `family` is 0 for any, `AAR_AF_INET` or `AAR_AF_INET6`, and `max` is 1 to `AAR_NET_RESOLVE_MAX`. It writes at most `max` addresses with port 0 to `out` and their number to `*n`. A name with no host is `AAR_E_NOHOST`, and a temporary failure of the name service is `AAR_E_TIMEDOUT`. The call parks, and a stop ends it with `AAR_E_IO`. The client MUST NOT look names up in the task that serves the app (the Amiga's `gethostbyname` blocks: the reference client runs it in a worker process).
- App end. When the app ends, or the claim is released (5.5), the client closes every native socket of the app, and the runtime frees the ids. An app that exits without closing its sockets leaves nothing open on the host.

An address is an `aar_sockaddr`: `port` in host byte order, `addr` in network byte order, and for `AAR_AF_INET` only `addr[0]` to `addr[3]` are used and the rest is zero. `scope_id` names the interface of a link-local IPv6 address and is 0 otherwise. A client whose stack is IPv4 only (Roadshow is) answers `net_socket` with `AAR_AF_INET6` with `AAR_E_NOSYS`. Pass `AAR_AF_INET` to `net_resolve` to request only IPv4 addresses. With family 0, try the returned addresses in order.

### 8.10 Code generation (`AAR_GROUP_CODEGEN`)

The group lets an app write machine code at run time and execute it, as a JIT compiler or a dynamic recompiler does. It is optional and minor 7 added it. The runtime serves it alone: there is no client op and no transport request. A runtime that sets `AAR_GROUP_CODEGEN` implements all four slots, `code_alloc` through `code_free` (3.3), and reports `aar_info.code_limit`. Without the group `code_limit` and `code_used` are 0. The call reference is [`docs/aar-api.md`](../docs/aar-api.md#code-generation-group).

- Allocation. `aar_code_alloc(bytes, flags, &region)` allocates a code region. `flags` is exactly one of `AAR_CODE_DUAL` and `AAR_CODE_RWX`; any other value is `AAR_E_INVAL`, and so is a `bytes` of 0. The runtime rounds `bytes` up to a whole number of `heap_granule` units and zeroes the memory. On `AAR_OK` it writes the granted size to `region.bytes`, the granted mode to `region.flags`, and the two views to `region.rw` and `region.rx`.
- Dual mapping. With `AAR_CODE_DUAL` the region has two views of the same pages at different addresses (`rw != rx`). `rw` is writable and never executable, and `rx` is executable and never writable. Every platform that sets the group MUST grant `AAR_CODE_DUAL`.
- One view. With `AAR_CODE_RWX` the region has one view that is writable and executable, and `rw == rx`. A platform MAY refuse it with `AAR_E_NOSYS`, for example to keep every page either writable or executable. An app that asks for it falls back to `AAR_CODE_DUAL` on `AAR_E_NOSYS`.
- Quota. Code regions are private memory. Their bytes count in `aar_heap_info.committed` and against `aar_heap_info.limit` (3.4), and `aar_info.code_used` reports them separately. `aar_info.code_limit` is the most code memory the app may hold, and is at most the private limit. An allocation over either limit, or one the pool cannot satisfy, is `AAR_E_NOMEM`. A runtime supports at least `AAR_MIN_CODE_REGIONS` (4) live regions per app; an allocation beyond the platform's number of regions is `AAR_E_NOMEM`.
- Synchronising. After writing instructions through `rw`, the app MUST call `aar_code_sync(rx, bytes)` on the `rx` range it wrote before it executes any of that range. When the call returns, the range is visible to instruction fetch on whichever core runs the app, now or after the scheduler moves it. The range MUST lie inside the `rx` view of one live region; a range that does not, or a `bytes` of 0, is `AAR_E_INVAL`. The same holds for an `AAR_CODE_RWX` region, whose `rx` is its one view. Code that the app changes after its last sync, a patched branch for example, needs another sync before it runs. Executing a range that was written and not synced has an undefined result.
- Cost. A JIT calls `aar_code_sync` once per translated block, which is often shorter than 256 bytes, so the call MUST be cheap: a runtime MUST NOT do a cache-wide clean or invalidate for a small range. (Non-normative: on ARM the work is to clean the data cache to the point of unification over the range, invalidate the instruction cache and the branch predictor for it, then DSB and ISB.)
- All of a region. `aar_code_sync_all(&region)` does the same for every byte of the region, for an app that has flushed its translation cache and rewritten much of it. `region->rx` MUST be the base of a live region; otherwise the call is `AAR_E_INVAL`.
- Freeing. `aar_code_free(&region)` unmaps both views, returns the memory to the private budget and zeroes `*region`. A `region->rx` that is not the base of a live region is `AAR_E_INVAL`. The call zeroes `*region` after it has unmapped the region that `region->rx` names, so the runtime MUST return `AAR_E_INVAL` and free nothing when any byte of `*region` lies inside the `rw` view or the `rx` view of that region. A descriptor kept inside a different region is valid. The runtime frees every region when the app exits, stops or faults.
- Isolation. Code regions are private to the app. They are never shared buffers, have no host address token and are not visible to the client. A fault in generated code (an undefined instruction, a write to an `rx` view, a fetch from an `rw` view) is an app fault and ends only that app (5.3). The image's text stays read-only, generated code lives only in code regions (4.4), and the ELF rule that no segment is both writable and executable (2.2) is unchanged.

Non-normative: the A32 cache maintenance by address (`DCCMVAU`, `ICIMVAU`, `BPIMVA`) is privileged, so on A32 the slot is a trap into the runtime. On A64, where the operating system sets `SCTLR_EL1.UCI`, the slot may be a plain user-mode function that does the maintenance inline; the call stays in the API, so an app calls it on every platform. The ZZ9000 grants `AAR_CODE_DUAL` and implements the slot as a trap.

### 8.11 Block storage (`AAR_GROUP_BLOCK`)

A block store is a named, fixed-size array of sectors that the platform keeps on its own storage, for example a hard disk image of an emulated PC. The group is optional and minor 7 added it. The runtime serves it alone: the client takes no part, and the sectors never cross the transport. A runtime that sets `AAR_GROUP_BLOCK` implements all nine slots, `block_list` through `block_collect` (3.3). The call reference is [`docs/aar-api.md`](../docs/aar-api.md#block-storage-group).

- What a store is. What a name refers to is defined by the platform. The user decides which stores exist and which of them are read-only; an app can open only the stores the platform lists, never a raw device, a partition or an arbitrary path. The platform documents how the user creates and exposes stores. A platform MUST NOT expose its boot data as a writable store.
- Names. A name is 1 to `AAR_BLOCK_NAME_MAX` (63) bytes of `A` to `Z`, `a` to `z`, `0` to `9`, `.`, `_` and `-`, and does not start with `.`. Names are compared without regard to ASCII case. Any other name is `AAR_E_INVAL`, and a valid name that names no store is `AAR_E_NOENT`.
- Records. `aar_block_info` describes a store: `sector_count`, `sector_size` (bytes, a power of two, at least 512), `flags`, `max_sectors` (the most sectors one read or write moves, at least `AAR_MIN_BLOCK_SECTORS`, 128) and the NUL-terminated `name`. `AAR_BLOCKF_READONLY` says the user made the store read-only. `AAR_BLOCKF_IN_USE` says the store is open for writing now, by any app or by the platform.
- Listing. `aar_block_list(out, max, &n)` works like `aar_display_modes`: it sets `*n` to the number of stores and writes `min(max, *n)` records. When `max` is smaller than the number of stores it returns `AAR_E_NOSPC` with `*n` set. A `max` of 0 with a NULL `out` only counts. The order is unspecified but stays the same while no store is added, removed or changed.
- Opening. `aar_block_open(name, mode, info)` takes `AAR_BLOCK_READ` or `AAR_BLOCK_READ | AAR_BLOCK_WRITE` as `mode`; any other mode is `AAR_E_INVAL`. It returns a block id of 0 or more, from an id space of its own that is separate from files and sockets, or a negative code. `info` may be NULL; otherwise the call fills it with the store's record, in which `AAR_BLOCKF_IN_USE` reflects this open. A write open is exclusive against every other open of the store, by any app or by the platform's own use, and is `AAR_E_BUSY` while another open exists. A read open while a writer holds the store is `AAR_E_BUSY`; readers share a store. A write open of a store with `AAR_BLOCKF_READONLY` is `AAR_E_ACCES`. A runtime allows at least `AAR_MIN_BLOCK_OPEN` (4) open stores per app, and an open beyond its limit is `AAR_E_NOMEM`.
- Reading and writing. `aar_block_read(id, sector, count, buf)` and `aar_block_write(id, sector, count, buf)` move `count` sectors starting at `sector`. `count` is 1 to `max_sectors`, and `sector + count` is at most `sector_count`, computed without wrapping; anything else is `AAR_E_INVAL`. An id that is not open is `AAR_E_BADF`, and so is a write through an id opened without `AAR_BLOCK_WRITE`. `buf` has no alignment rule. An error of the medium is `AAR_E_IO`. Both calls park the app. A stop while the app is parked MAY end the call with `AAR_E_IO`; a write that was in progress then completes or does not, and no sector is promised to be whole beyond what the medium itself promises.
- Flushing and closing. `aar_block_flush(id)` returns when every write on this id that has completed is on the medium. `aar_block_close(id)` flushes and then closes the id.
- Asynchronous transfers. `aar_block_read_async` and `aar_block_write_async` take the arguments of the synchronous calls and a `ticket`. They check them as the synchronous calls do and return an error at once, with no ticket, or return `AAR_OK` with a nonzero ticket. `buf` is borrowed until a terminal `aar_block_collect`: the app MUST NOT read or change it before then. An app has at most one pending block ticket. A ticket counts as pending until a terminal `aar_block_collect` consumes it, even when the transfer has already finished; a second asynchronous submission before that is `AAR_E_BUSY`. `aar_block_collect(ticket, &status)` returns `AAR_E_BUSY` while the transfer runs, and `AAR_E_STALE` for a ticket that is unknown or already consumed. `AAR_OK` consumes the ticket and writes the result of the transfer, `AAR_OK` or its error, to `*status`. Closing an id with a pending ticket waits for the transfer to finish first, and the ticket can still be collected.
- App end. When the app exits, stops or faults, the runtime flushes and closes every store the app has open.
- Fallback. Without the group an app can keep a disk image in an AmigaDOS file and use `aar_file_seek` and `aar_file_read` (7.1).

Non-normative: on the ZZ9000 a store is a preallocated image file in a folder on the FAT32 partition of the card's SD card, and the firmware's documentation says how to create one.

## 9. The Amiga client library: `aar.library`

### 9.1 Conventions

- A normal Exec library, name `aar.library`, version = API major (0 until the API reaches 1.0), revision = implementation revision. Vectors are register-based (`a6` base), listed in an `.fd` file, with the usual `clib`, `pragma`, `inline` and `proto` headers generated from it. The library MUST open on every platform that implements the standard.
- Calls return a `LONG` in `d0`: `AAR_OK` (0) or a negative `AAR_E_*`. The exceptions are calls that return a mask or a pointer, noted below.
- Structures use the 68k layout of section 1.3 and begin with `size`.
- `aar.library` is a thin, portable interface. How it reaches the ARM side is up to the platform (section 10).

### 9.2 Calls

The contract is in the aar repository: [`client/fd/aar_lib.fd`](../client/fd/aar_lib.fd) (standard vectors start at -30), [`client/include/libraries/aar.h`](../client/include/libraries/aar.h) (structures with 68k offsets, tags, `AAR_NOTIFY_*`), [`client/include/libraries/aar_zz9000.h`](../client/include/libraries/aar_zz9000.h) (the ZZ9000 extension) and [`docs/aar-client-api.md`](../docs/aar-client-api.md) (every call for client authors). Where this section and those files differ, please report it as an issue. The 27 standard vectors:

```
AARQuery(info)(a0)
AAROpen(handlep,port,reason)(a0/a1/a2)
AARClose(handle)(a0)
AARProbeFile(path,info)(a0/a1)
AARProbeMemory(data,length,info)(a0/d0/a1)
AARSetTagList(handle,tags)(a0/a1)
AARLoadFile(handle,path)(a0/a1)
AARLoadMemory(handle,data,length)(a0/a1/d0)
AARStart(handle,argv,argc)(a0/a1/d0)
AARStop(handle)(a0)
AARStatus(handle,status)(a0/a1)
AARSendMessage(handle,message)(a0/a1)
AARGetMessage(handle,message)(a0/a1)
AARMessageSignal(handle)(a0)
AARSharedMap(handle,haddr,bytes,flags,map)(a0/d0/d1/d2/a1)
AARSharedUnmap(handle,map)(a0/a1)
AARSharedPublish(handle,map,offset,length)(a0/a1/d0/d1)
AARSharedAcquire(handle,map,offset,length)(a0/a1/d0/d1)
AARServiceNext(handle,req)(a0/a1)
AARServiceReply(handle,req)(a0/a1)
AARPostEvent(handle,event)(a0/a1)
AARAudioRead(handle,dst,frames,got)(a0/a1/d0/a2)
AARSharedToken(handle,ptr,bytes,token)(a0/a1/d0/a2)
AARExt(platform_id,ext_id)(d0/d1)
AARSetLogSink(handle,sink,user)(a0/a1/a2)
AARReadStack(handle,buf,bytes,got)(a0/a1/d0/a2)
AARReadProfile(handle,buf,max_samples,got,lost)(a0/a1/d0/a2/a3)
```

| Call | Behaviour |
|---|---|
| `AARQuery(AARInfo *)` | Fills `AARInfo`: API major and minor, `platform_id`, `profiles`, `groups`, `max_apps` (5.6), `max_image_bytes`, `max_args`, `max_arg_bytes`, `shared_granule`, `msg_capacity`, `stall_limit_ms`, `stop_grace_ms`, `shared_default_mib`, `shared_max_mib`, `weight_max`, `queue_depth`, `flags` and eight platform words. Needs no handle and starts nothing. |
| `AAROpen(AARHandle **, struct MsgPort *notify_port, ULONG *reason)` | Claims an app instance for the calling task (admission, 5.6). `notify_port` may be NULL. `reason` may be NULL; on `AAR_E_NORESOURCE` it receives an `AAR_REASON_*` code. The task's first open allocates one signal bit, which all of that task's handles share (a bit per handle would stop a task at about 12 handles). |
| `AARClose(handle)` | Stops the app if it is running and releases the claim. Only the owner may close. |
| `AARProbeFile/Memory(src, AARImageInfo *)` | Reads the note without loading and reports profile, `api_major`, `api_minor_required`, groups, stack, min heap, `note_version` and the image length. Lets a launcher choose between `.a32` and `.a64` images and fail early. No handle. It applies the structural image rules of 2.2 and 2.3, with or without section headers. It checks API compatibility against the library, not the platform, and returns `AAR_E_VERSION` for an otherwise structurally valid image whose API the library does not support. It does not check the platform's profiles, groups, stack maximum or memory limits. It returns `AAR_E_NOENT` when the file cannot be opened, `AAR_E_IO` when it cannot be read, and `AAR_E_INVAL` for a malformed image, including a note whose profile word differs from the ELF class. It never returns `AAR_E_PROFILE`. On failure it leaves the caller's structure unchanged; no probed fields are available. |
| `AARSetTagList(handle, tags)` | Sets options before the load: `AAR_TAG_PRIVATE_MIB` (cap on private memory, 0 for the pool), `AAR_TAG_SHARED_MIB` (shared limit, 0 for the default), `AAR_TAG_WEIGHT` (CPU share weight, 0 for the default 1; `AAR_E_NOSYS` where the platform has no weighting), `AAR_TAG_AUDIO_ROUTE`, `AAR_TAG_LEASE_EXTENDED` (on by default), `AAR_TAG_CLIENT_CAPS`, `AAR_TAG_PROFILE_HZ` (samples per second of the app's pc, 0 for none, at most `AAR_PROFILE_HZ_MAX` (10000); a platform without a profiler accepts it and grants 0, and a platform may grant a lower rate, which `AARStatusInfo.profile_hz` reports). Returns `AAR_E_BUSY` once a load has begun, `AAR_E_INVAL` for an out-of-range value (limits above 4095 MiB), `AAR_E_NOSYS` for an option the platform cannot support (a missing `PLATFORM` audio route shows at `aar_audio_open`, not here). Launcher policy (root directory, absolute paths, console redirection, screen mode) is configuration of the serving loop (`aar_serve`, 9.6) and not a library option. |
| `AARLoadFile(handle, path)`, `AARLoadMemory(handle, data, length)` | Loads the image. Maximum size reported by `AARQuery` (at least 16 MiB). Waits are progress-aware: a load that keeps making progress is not timed out; one that stalls is, after about 5 s. The result codes are those of 5.2. |
| `AARStart(handle, argv, argc)` | Starts with up to `max_args` strings (`argv[0]` included) of up to `max_arg_bytes`. The first is the program name. |
| `AARStop(handle)` | Requests a stop of the generation this handle loaded. |
| `AARStatus(handle, AARStatusInfo *)` | Snapshot: state, generation, end reason, exit code, fault data, load base, profile, the stack snapshot (`stack_sp`, `stack_bytes`) and the profiler's counters (`profile_hz`, `profile_samples`, `profile_dropped`). |
| `AARSendMessage`, `AARGetMessage` | 32 bytes. `AAR_E_BUSY` when the queue toward the app is full or no message from the app is queued. |
| `AARMessageSignal(handle)` | Returns the signal mask (`ULONG`) of the handle's owner task, shared by all of that task's handles; 0 if the handle is invalid. Set when an app of that task sends a message, exits, faults, or queues a service request; after the signal the client checks each of its handles. |
| `AARSharedMap`, `Unmap`, `Publish`, `Acquire` | 9.5. |
| `AARServiceNext`, `AARServiceReply`, `AARPostEvent`, `AARAudioRead` | 9.6. |
| `AARSharedToken(handle, ptr, bytes, &token)` | The token of a range of client memory inside the platform's shared aperture, the reverse of `AARSharedMap`. The client uses it to name its own memory to the app in a reply: the surfaces of a `DISPLAY_OPEN` reply (8.2, 9.6). For the base of a range that `AARSharedMap` mapped, the token equals `map.haddr`. `AAR_E_INVAL` for NULL, zero bytes or an address outside the aperture; `AAR_E_NOSYS` where the platform cannot name host memory to the app. |
| `AARExt(platform_id, ext_id)` | Returns a platform extension table (size-first, append-only) or NULL. No handle. The ZZ9000 table: claim list, administrative release, stats, lease pause (`aar_zz9000.h`). |
| `AARSetLogSink(handle, sink, user)` | Installs the function that receives the app's log records (`AAR_OP_LOG`), one call per record, in the owner task, from inside `AARServiceNext` or `AARGetMessage`. A new handle has none, and a record that arrives while there is none is dropped. It needs no platform support and works the same on every platform. |
| `AARReadStack(handle, buf, bytes, &got)` | Copies the stack snapshot of a fault or stall end (5.3), at most `bytes` bytes, and sets `got`. With `bytes` 0 it only sets `got` to the size of the snapshot. `AAR_E_NOENT` when there is none. |
| `AARReadProfile(handle, buf, max_samples, &got, &lost)` | Copies the pc samples that the platform has written since the previous call, at most `max_samples`, as big-endian 64-bit app addresses, oldest first. `lost` is how many were overwritten in the platform's ring before the call took them. With `max_samples` 0 it only sets `got` to the number waiting. `AAR_E_NOSYS` when the platform granted no profile. |

The reference `aar.library` also provides the optional
[`AARDebug(handle, info)`](../docs/aar-client-api.md#aardebug) in vector 28
(`a0/a1`, library revision 3 or later). It uses the optional A32 debugger
channel (10.3). Neither the vector nor the channel is required for conformance.

Vector 29 of the reference library is optional too:
[`AARLoadFileEx(handle, path, progress, user)`](../docs/aar-client-api.md#aarloadfileex)
(`a0/a1/a2/a3`, library revision 4 or later). It behaves like `AARLoadFile`.
If `progress` is not NULL, the owner task calls it with `user`, the number
of bytes read and the file size, first at zero after load admission and then
after each successful full read. Reading the last byte does not imply that
the platform accepted the image. This call needs no app or transport change.

### 9.3 Handle ownership

A handle belongs to the task that called `AAROpen`. Only that task can use or close it; another task gets `AAR_E_OWNER`. If the owner exits without `AARClose`, the library releases the handle (5.5). A task may hold as many handles as admission allows. Closing the last `aar.library` base of a task closes all its handles.

### 9.4 Notification

- Every owner task has one signal bit, allocated at its first `AAROpen` and freed when the task closes its last `aar.library` base (`CloseLibrary`), not at its last `AARClose`. The mask `AARMessageSignal` returns is valid until then. It is set when one of the task's apps has sent a message, ended (exit or fault), or queued a service request, and the handles of a task share it. A client with several handles checks them all after the signal, or gives each handle its own notify port, whose `AAREvent` names the handle.
- If a `notify_port` was given, the library posts one `AAREvent` (188 bytes, never replied; its `handle` field names the handle) there at a time. It is posted only after the previous one has been taken off the port. Events coalesce: the type is `AAR_NOTIFY_MESSAGE` if a message is waiting, else `AAR_NOTIFY_COMPLETE` or `AAR_NOTIFY_FAULT` when the app has ended, else `AAR_NOTIFY_REQUEST`.
- Order of use: take the event off the port, then drain messages with `AARGetMessage` until `AAR_E_BUSY`. Before `AARClose`, drain the port and then the message ring.
- The library SHOULD wake the owner from the platform's doorbell where there is one, and from a timer or vertical-blank poll of the queue indices where there is not (10.6). The ZZ9000 library polls at the vertical blank and visits only handles with work. That is client-side work, or an armed owner whose group the platform's event counts (10.6) say has changed.

### 9.5 Shared buffers on the client

`struct AARSharedMap` (32 bytes: `size`, `base`, `bytes`, `haddr`, `flags`, `granule`, `reserved[2]`; `reserved[0]` belongs to the library) has no typedef, because the call of the same name would clash with it. The `flags` argument of the call is reserved (pass 0); `map.flags` reports `AAR_MAPF_UNCACHED` or `AAR_MAPF_COHERENT`.

- `AARSharedMap(handle, haddr, bytes, flags, &map)`: turns a token plus a byte count into a 68k pointer. It MUST check the range against the platform's shared aperture and SHOULD check it against the handle's current generation where the platform can tell. The library does not check that the range lies inside one live block of the app: the client side has no list of blocks. A client that maps more than the block named in the message gets whatever lies behind it, and MUST NOT write outside the block. It sets the map cache-inhibited when it can (ZZ9000: `mmu.library` or an access control register) and reports `AAR_MAPF_UNCACHED`; where the platform is coherent end to end it reports `AAR_MAPF_COHERENT`. Failure: `AAR_E_INVAL`, `AAR_E_NOMEM`, `AAR_E_NOSYS` (cannot map), `AAR_E_STALE`.
- `AARSharedUnmap(handle, &map)`: releases the mapping. A map is valid only while the allocation is live, and ends at Unmap, `AARClose`, or the end of the app. A platform need not pin the allocation on map. After `AARStatus` reports an end state the client MUST unmap and MUST NOT write through a map, because the memory can belong to another app. The library SHOULD revoke maps where the platform allows.
- `AARSharedPublish`, `AARSharedAcquire(handle, &map, offset, length)`: rules in 4.3. The library rounds to `granule`. They are no-ops when the map is uncached or coherent and are cheap to call anyway.
- `AARSharedToken` accepts an address only if it lies in the platform's shared aperture. Where the aperture is not ordinary Amiga memory (the ZZ9000: the card's memory), the pixel memory of a bitmap that the platform's own display driver allocated is in it and `AllocVec` memory is not. A platform MUST document which Amiga memory is in its aperture. A client-side allocator for shared memory is planned for a later minor (appendix).

To retire a live allocation under 4.2, the client MUST prevent new maps and new users of that allocation, including those prompted by queued or delayed announcements. It MUST finish or cancel in-flight maps and accesses, then unmap every outstanding view of the block with `AARSharedUnmap`. Only then may it acknowledge retirement. The client MUST continue to ignore announcements for the retired allocation even if a later allocation has the same token.

### 9.6 Services: how the app's files, console, display, input and audio calls reach the client

The app's service calls become *requests* in the app's queue pair (section 10.4); most of them park the app until the client replies. `aar.library` decodes a request entry into an `AARServiceReq`.

`AARServiceReq` is 96 bytes ([`client/include/libraries/aar.h`](../client/include/libraries/aar.h)): `size`, `op`, `id`, `result`, `arg[6]`, `out[6]`, `buf`, `buf_off`, `buf_len`, the entry's `flags` (in), `reply_flags` (out: `AAR_DISPCAP_*` for `DISPLAY_OPEN`, `AAR_CFLAG_*`), `ptr` (the library-mapped `buf + buf_off`, NULL when `buf` is 0) and `reserved[2]`.

| Op | Code | In (`arg[]` and buffer) | Out (`out[]` and buffer) |
|---|---|---|---|
| `AAR_OP_FILE_OPEN` | 0x10 | path in buf; arg0 fd chosen by the runtime, arg1 flags (`AAR_FILE_*`) | result |
| `FILE_CLOSE` | 0x11 | arg0 fd | |
| `FILE_READ` | 0x12 | arg0 fd, arg1 length; entry flags may include `AAR_FILEF_ASYNC` (1) | bytes go to buf; out0 count |
| `FILE_WRITE` | 0x13 | arg0 fd, arg1 length; bytes come from buf; entry flags may include `AAR_FILEF_ASYNC` (1) | out0 count |
| `FILE_SEEK` | 0x14 | arg0 fd, arg1 and arg2 offset (high, low), arg3 whence | out1 and out2 position (high, low) |
| `FILE_STAT` | 0x15 | path in buf | out0 and out1 size, out2 and out3 mtime (high, low), out4 mode, out5 protection bits (`AAR_PROT_*`) |
| `LIST_OPEN` | 0x16 | path in buf; arg0 list id | |
| `LIST_NEXT` | 0x17 | arg0 list id | name goes to buf; out0 mode; `AAR_E_NOENT` at the end |
| `LIST_CLOSE` | 0x18 | arg0 list id | |
| `FILE_DELETE` | 0x19 | path in buf | |
| `FILE_RENAME` | 0x1A | buf holds `from`, a NUL, `to` and a NUL; arg0 flags (`AAR_RENAME_*`) | |
| `DIR_CREATE` | 0x1B | path in buf | |
| `FILE_SET_DATE` | 0x1C | path in buf; arg0 and arg1 mtime (high, low), an int64 of Unix seconds | |
| `FILE_SET_PROTECT` | 0x1D | path in buf; arg0 protection bits (`AAR_PROT_*`) | |
| `FILE_TRUNCATE` | 0x1E | arg0 fd, arg1 and arg2 size (high, low) | |
| `VOLUME_INFO` | 0x1F | path in buf | out0 blocks total, out1 blocks used, out2 bytes per block, out3 flags (`AAR_VOLF_*`) |
| `CONSOLE_WRITE` | 0x20 | the bytes sit in a console buffer named by buf, buf_off and buf_len | out0 count consumed |
| `CONSOLE_READ` | 0x21 | buf_len is the room; the client fills it | out0 count (0 at end of input) |
| `FILE_GET_COMMENT` | 0x22 | NUL-terminated path in buf; arg0 output capacity, at most 79 and at most buf_len | comment bytes in buf, no terminator; out0 full length on `AAR_OK` or `AAR_E_NOSPC` |
| `FILE_SET_COMMENT` | 0x23 | buf contains path, a NUL, then the comment bytes; the remaining length is the comment size (0 to 79) | |
| `FILE_REQUEST` | 0x24 | arg0 requester mode, arg1 input byte count, arg2 output capacity (capped by mode); buf starts with title, a NUL, initial path and a NUL; buf_len is the greater of arg1 and arg2 | result 1: selection in buf, out0 offset of its last NUL; result 0 or negative: no writes to buf |
| `AAR_OP_REQUESTER` | 0x25 | no arguments; buf contains the title, a NUL, text, a NUL, labels and a NUL | `AAR_OK`: out0 (`AAR_R_REQUESTER_CHOICE`) is the 1-based choice; no writes to buf |
| `DISPLAY_OPEN` | 0x30 | arg0 to arg3: width, height, format, flags | out0 surface id, out1 pitch, out2 layout, out3 to out5 front, back and spare tokens; the reply's entry `flags` carry `AAR_DISPCAP_*`. A reply with no back token names one buffer. A client granting `AAR_DISPCAP_RENDER_AHEAD` MUST read only the submitted page, and only between receipt of a flip request and its completion (8.2). With `AAR_DISPCAP_WINDOW` or `AAR_DISPCAP_SCALED` the client presents the off-screen surface at each flip. If the client can identify its screen's scanout on the runtime's output, it MAY also set `AAR_DISP_REPLY_SCANOUT` (bit 15) and put that scanout token in out5 instead of a spare buffer. The runtime uses it only to recognize vertical blanks, never maps it into the app, and retains the source across a surface resize |
| `DISPLAY_FLIP` | 0x31 | arg0 id, arg1 flags (`AAR_FLIPF_ASYNC`: the app does not wait) | replied when shown; out0 to out4: front, back, pitch, layout, dropped (cumulative frames replaced in latest mode). A platform that owns the display buffers may complete a flip itself, so the client sees no entry (the ZZ9000 LATEST mode) |
| `DISPLAY_PALETTE` | 0x32 | arg0 id, arg1 first, arg2 count; colours in buf as big-endian `0x00RRGGBB` words. Does not park the app. The runtime keeps buf valid and unchanged until completion; queued updates may coalesce if the latest value per changed index wins and untouched indices are preserved. With `AAR_DISPCAP_PALETTE_SYNC` granted, every update the app made before a flip reaches the client before that flip's request, and the client holds it and applies it just before it shows the flipped frame (8.2). | |
| `DISPLAY_CLOSE` | 0x33 | arg0 id | |
| `DISPLAY_INFO` | 0x34 | arg0 id | out0 width, out1 height, out2 `refresh_mhz`, out3 screen width, out4 screen height, out5 flags (`AAR_DISPINFO_*`) |
| `DISPLAY_MODES` | 0x35 | buf is the room | records of 24 bytes in buf, six big-endian words in `aar_display_mode` order; out0 records written, out1 modes the client has in all |
| `DISPLAY_RESIZE` | 0x36 | arg0 id, arg1 width, arg2 height | as `DISPLAY_OPEN` (out0 to out5; the reply's entry `flags` carry `AAR_DISPCAP_*`) |
| `DISPLAY_TITLE` | 0x37 | arg0 id; the title in buf, NUL-terminated, at most 255 bytes, UTF-8 (the client converts it) | |
| `DISPLAY_POINTER` | 0x38 | arg0 id, arg1 mode, arg2 width, arg3 height, arg4 `hot_x`, arg5 `hot_y` (int32); for `AAR_POINTER_CUSTOM` the pixels in buf as big-endian `0xAARRGGBB` words | |
| `DISPLAY_VBLANK` | 0x39 | arg0 id, arg1 `timeout_us` | completes at the next vertical blank, or with `AAR_E_TIMEDOUT` |
| `DISPLAY_MENU` | 0x3A | arg0 surface ID (`AAR_A_DISPLAY_MENU_ID`); entry flags and other args zero; input-only strip in buf | no outputs; zero buffer length with no token clears the strip |
| `AUDIO_OPEN` | 0x40 | arg0 rate, arg1 channels, arg2 route (`AAR_AUDIO_ROUTE_PLATFORM` 0, `AAR_AUDIO_ROUTE_AHI` 1); the runtime allocates the audio ring as a shared buffer first and names it in buf, buf_len | out0 granted rate, out1 granted channels, out2 ring token (echoes buf), out3 ring bytes, out4 frames; the ring is freed on close |
| `AUDIO_CLOSE` | 0x41 | | |
| `TIME_UNIX` | 0x50 | | out0 and out1 Unix microseconds (high, low; an int64), out2 flags (`AAR_LOCALEF_OFFSET_KNOWN` when the value is exact UTC) |
| `LOCALE_INFO` | 0x51 | buf is the room | a 64-byte record in buf (below) |
| `ENV_GET` | 0x52 | name in buf, NUL-terminated; buf_len is the room for the value | the value bytes in buf; out0 the full length of the value |
| `CLIP_READ` | 0x58 | arg0 unit, arg1 type (`AAR_CLIP_*`), arg2 byte offset into the clip; buf is the room | bytes in buf; out0 full size of the clip, out1 bytes written |
| `CLIP_WRITE` | 0x59 | arg0 unit, arg1 type, arg2 byte offset, arg3 total size; the bytes in buf; entry `flags` `AAR_CLIPF_LAST` (1) on the final chunk | out0 bytes taken |
| `AAR_OP_NET_SOCKET` | 0x60 | arg0 id chosen by the runtime, arg1 family, arg2 type, arg3 flags (`AAR_SOCKF_*`) | |
| `NET_CLOSE` | 0x61 | arg0 id | |
| `NET_CONNECT` | 0x62 | arg0 id; address record in buf | |
| `NET_BIND` | 0x63 | arg0 id; address record in buf | |
| `NET_LISTEN` | 0x64 | arg0 id, arg1 backlog | |
| `NET_ACCEPT` | 0x65 | arg0 id, arg1 id for the accepted socket | the peer's address record goes to buf |
| `NET_SEND` | 0x66 | arg0 id, arg1 data length, arg2 flags (`AAR_NETF_*`); the bytes are in buf, after an address record when the entry flags have `AAR_NET_ENTRY_ADDR` | out0 count |
| `NET_RECV` | 0x67 | arg0 id, arg1 data length, arg2 flags (`AAR_NETF_*`); entry flags may have `AAR_NET_ENTRY_ADDR` | the bytes go to buf, after the sender's address record when the entry flags have `AAR_NET_ENTRY_ADDR`; out0 count |
| `NET_SHUTDOWN` | 0x68 | arg0 id, arg1 how (`AAR_SHUT_*`) | |
| `NET_NAME` | 0x69 | arg0 id, arg1 which (`AAR_NAME_*`) | an address record goes to buf |
| `NET_SET_OPTION` | 0x6A | arg0 id, arg1 option, arg2 value | |
| `NET_GET_OPTION` | 0x6B | arg0 id, arg1 option | out0 value |
| `NET_POLL` | 0x6C | arg0 count, arg1 `timeout_us`; poll records in buf | the client writes `revents` back into buf; out0 records with a nonzero `revents` |
| `NET_RESOLVE` | 0x6D | arg0 family, arg1 max; the host name in buf, NUL-terminated | address records go to buf from offset 0; out0 count |

`DISPLAY_MENU` is served only with both display and input available. A menu
buffer is a sequence of records with no leading count, padding or label
terminators. Each starts with `AAR_MENU_REC_BYTES` (6) bytes in the order
`kind:u8, flags:u8, id:BE16, shortcut:u8, label_bytes:u8`, followed by exactly
`label_bytes` raw UTF-8 bytes. The client MUST validate the full strip and
label encoding before changing native state. A separator has zero label
bytes; the nonempty labels of titles and items contain no NUL. Size limits and
strip grammar are in 8.2. The client never writes to the request's buffer.

`AAR_OP_MSG` (1), `AAR_OP_EVENT` (2) and `AAR_OP_LOG` (3) are not requests (10.4). The argument and result word indices are the `AAR_A_*` and `AAR_R_*` constants in `transport.h`. The display caps of the `DISPLAY_OPEN` reply travel in `reply_flags`. The code generation (8.10) and block storage (8.11) groups have no ops: the runtime serves them without the client.

**Which requests park the app.** `CONSOLE_WRITE`, `DISPLAY_PALETTE`, `DISPLAY_FLIP` with `AAR_FLIPF_ASYNC`, and `FILE_READ` or `FILE_WRITE` with `AAR_FILEF_ASYNC` return without waiting for completion. Other requests park. `AAR_OP_MSG`, `AAR_OP_EVENT` and `AAR_OP_LOG` never park the app. A call can also wait for a reason other than its own request (a full console buffer or a flip still pending).

For `FILE_REQUEST`, the entry flags are zero. The client MUST check the mode and framing before using the input: arg1 covers exactly two NUL-terminated strings of at most 255 bytes each, with no bytes after the second NUL in that span; arg2 is in 1..256 for single-file Open or Save As, or 1..`AAR_FILE_REQUEST_MULTI_MAX` for multiple selection; `buf_len` is `max(arg1, arg2)`. On selection the client writes the complete result within arg2 bytes. Before copying a result to the app, the runtime MUST check that out0 plus one fits the requested output capacity, and that the byte at out0 is NUL. For a single path, out0 MUST be in 1..255 and at the first NUL. For multiple selection, the span before out0 MUST contain one or more NUL-terminated paths of 1..255 bytes each and end immediately after the last path's NUL. A malformed selection returns `AAR_E_IO` without copying. On cancellation or error the client MUST NOT overwrite the buffer, and a client without the requester service replies `AAR_E_NOSYS`.

For `AAR_OP_REQUESTER`, entry flags and argument words are zero. `buf_len` is the exact length of `title\0text\0buttons\0`, at most 896 bytes. An empty wire title asks for the default. Before displaying a requester the client MUST check the flags, argument words, framing, UTF-8 encoding and the limits and label syntax in 7.5. The buffer contains exactly three NUL-terminated strings with no trailing bytes and is input only. Malformed input returns `AAR_E_INVAL`; a client without the service replies `AAR_E_NOSYS` to a valid request. On `AAR_OK` the runtime MUST check that out0 is in 1..N, where N is the number of supplied labels, before changing `*choice`. An out-of-range choice on success or an unexpected positive result returns `AAR_E_IO`. The request borrows its input under the usual service rules even if a stop has ended the app's wait.

A clip moves in chunks: the runtime sends as many `CLIP_READ` or `CLIP_WRITE` requests as its staging buffer needs, in order, with the byte offset increasing from 0. The client replaces the clip only when the `CLIP_WRITE` that carries `AAR_CLIPF_LAST` completes, so a write sequence that does not reach it changes nothing. A read sequence reads one consistent clip: the client may cache it from offset 0 until offset 0 is requested again. The `LOCALE_INFO` record holds big-endian words and NUL-terminated strings: `utc_offset_min` (int32) at 0x00, `flags` at 0x04, `language[32]` at 0x08, `country[8]` at 0x28, `decimal_point[4]` at 0x30, `group_separator[4]` at 0x34, and zero from 0x38 to 0x3F (`AAR_LOCALE_REC_*`). The runtime builds `aar_volume_info` from the `VOLUME_INFO` reply: `block_bytes` is out2, `total_bytes` is out0 times out2, `free_bytes` is out0 minus out1, times out2, and `flags` is out3.

A network request (8.9) carries an address as one 24-byte big-endian record in buf: `family` (u16), `port` (u16), `scope_id` (u32), then 16 address bytes in network order (`AAR_AF_INET`: 4 bytes and 12 zero bytes). A poll record is 8 bytes: `id` (int32), `events` (u16), `revents` (u16). A send with an address has `AAR_NET_ENTRY_ADDR` in the entry flags, and its buf starts with the record and continues with the data. A receive with `from` sets the same flag, and the client writes the sender's record first and the data from offset 24; `arg1` counts only the data. A resolve overwrites the host name in buf with its records. The runtime parks the app for every network request and applies no timeout of its own. The client keeps every native socket non-blocking and, while it holds a request that waits, goes on serving the display, input, audio and every other request. It replies when the socket is ready, when the socket's timeout option expires, or with `AAR_E_IO` when the app is stopped, and it does so promptly, because the request still borrows its buffers (the rule below). For a call that would wait, the client replies at once if the socket has `AAR_SO_NONBLOCK` or, for a send or receive, if the request has `AAR_NETF_DONTWAIT`. The reply is `AAR_E_AGAIN`, or `AAR_E_INPROGRESS` for a pending connect. The runtime frees a socket id when it sends `NET_CLOSE`, whatever the reply says. The layouts and the argument indices are in [`docs/transport.md`](../docs/transport.md).

- Messages are queue entries too (`AAR_OP_MSG`) but are handled by `AARGetMessage` and `AARSendMessage`, not by `AARServiceNext`. Events (`AAR_OP_EVENT`) and log records (`AAR_OP_LOG`) take no completion either.
- Messages use the credits and backpressure rules in 10.4; a full receiver returns `AAR_E_BUSY`, without dropping a message.
- `AARServiceNext(handle, &req)` returns `AAR_OK` with a request, or `AAR_E_BUSY` when none is waiting. The handle's signal tells the client when to call it. `AARServiceReply(handle, &req)` posts the completion entry; it resumes the app only if the app is parked for that request. Non-parking requests still require completion to release their staging storage.
- Payloads are shared buffers named by token. The client reaches them through a shared mapping. The reference library caches platform mappings so that requests can reuse them. A cached mapping does not keep an allocation live (9.5). A published request borrows every range the client may still access, including runtime staging storage. Those ranges MUST remain allocated and MUST NOT be repurposed until the completion with the original `op` and `id`, or a terminal release after client quiescence. Request input remains unchanged unless the operation defines a concurrent ring/stream protocol; output ranges cannot be reused for another operation while borrowed. A timeout, cancelled wait or missed doorbell is not a completion. Wrong-id, wrong-op and duplicate replies cannot release another request's storage. `AARServiceReply` returns `AAR_E_INVAL` for such a reply and changes nothing: the app is not resumed and no storage is released. The completion of a request the app has already given up on (a timeout, 7.1) is still accepted and releases the storage.
- Request completion does not by itself end a longer-lived resource session. An AHI consumer may retain the audio ring after AUDIO_OPEN completes. Failed AUDIO_CLOSE, including failure before publication, MUST retain the ring while that consumer can access it; release requires confirmed close/quiescence or terminal claim release. Expiry alone is not proof that the consumer has stopped.
- `AARPostEvent(handle, const aar_event *)` pushes an input event (key, mouse, joystick, stop request) as an unsolicited completion-queue entry; it takes the app's event structure from `aar/app.h`. Mouse motion is merged or counted as in 8.3 (the reference library merges, and the dispatcher posts a merged event as soon as there is room); a full queue that drops an event counts it in `AARStatusInfo.events_dropped`. `AARAudioRead(handle, dst, frames, &got)` copies PCM that the app has written, for the AHI route; `frames` 0 returns the frames available.
- The SDK provides the MIT-licensed serving loop `aar_serve.c`. The reference launcher `aar-run` opens a handle, sets tags, loads and starts the app, serves it until it ends, then closes the handle. Other Amiga programs can use the loop or write their own. A client that serves only some ops MUST complete the others with `AAR_E_NOSYS` itself, because every request needs a completion to release its storage; `aar_serve` does this for the groups its configuration leaves out. A client SHOULD also answer an op code it does not know with `AAR_E_NOSYS`. A request without a completion leaves the app parked until it stops or its own wait ends.
- `aar_serve` serves the network ops only when its configuration has `AAR_SERVEF_NET`, and refuses each with `AAR_E_ACCES` otherwise; `aar-run` sets the flag with its `NET` switch, which is off by default. It keeps its native sockets non-blocking, runs name lookups in a worker process, and closes the app's sockets when the app ends ([`docs/aar-serve-api.md`](../docs/aar-serve-api.md)).

### 9.7 Status structure

`AARStatusInfo` is 160 bytes and `AAREvent` 188 bytes (`struct Message`, `type` `AAR_NOTIFY_*`, `handle`, then an `AARStatusInfo`); `AARMessage` is 32 opaque bytes; `AARInfo` is 128 bytes and `AARImageInfo` 48. The layouts, with their 68k offsets, are in [`client/include/libraries/aar.h`](../client/include/libraries/aar.h), checked by the aar CI on 64-bit and 32-bit hosts and in the m68k toolchain.

## 10. The transport contract and implementing the standard on a platform

A platform provides the ARM runtime (loader, table, limits), the host-side transport, and `aar.library` on top of the transport. The library's code above the transport is shared. The transport is the same on every platform: per app one control block and one request/completion queue pair in shared memory, large payloads as shared-buffer tokens, and a doorbell. The layouts are pinned in [`aar/transport.h`](../include/aar/transport.h) as byte offsets (not C structures), with a reference producer and consumer model that the firmware, the library and the host tests share; [`docs/transport.md`](../docs/transport.md) explains them. Where this section and the header differ, the header and its test (`tests/transport_model_test.c`) are right.

### 10.1 What a platform supplies

1. Shared memory that the ARM runtime and the client both reach. It is allocated per app at admission (control block and queues) and per buffer on use (4.2). Its coherency is the platform's job, or the platform provides real `publish`/`acquire` (4.3).
2. A doorbell in each direction (10.6): a hint that something changed. Queues stay authoritative, so a platform that can only poll is correct.
3. A client mapping: a way for the library to turn a token into a 68k pointer and to learn its cache mode (`resolve`, 9.5).

### 10.2 Handles and admission

Claim is a platform control call that must reply (ZZ9000: a mailbox call). It either refuses with `AAR_E_NORESOURCE` and an `AAR_REASON_*` code (5.6), or returns the handle and the tokens of the control block and queue pair. A handle is a `uint32_t`: the process-record index in the low 16 bits and a generation in the high 16 bits (`aar_handle_make`, `aar_handle_index`, `aar_handle_generation`). Handle 0 is invalid, and generation 0 is never issued. A platform that reuses an index advances the generation with `aar_handle_next_gen` (1 to 0xFFFF, then 1 again), so every issued handle is non-zero. That is the transport word. The client API takes a pointer: a NULL pointer, a closed handle or any pointer that is not a live handle of the library is `AAR_E_STALE`, and nothing is changed. Only `aar_handle_check` at the transport returns `AAR_E_INVAL` for word 0 or generation 0. The index selects a process record that the platform allocates at admission; the count of live apps is bounded by resources, not by a constant. The generation changes each time an index is reused, so a stale handle is detected: `aar_handle_check` returns `AAR_E_INVAL` for handle 0 or generation 0 and `AAR_E_STALE` for a generation that is not the live one, and a request that names a stale handle changes nothing. A generation wraps after 65,535 reuses of one index. A platform need not retire the index at the wrap: a handle word that old names the live app again. The library does not use a handle after it has learned of its release or revocation, so only a program that keeps a raw handle word across that many claims is affected.

Recommended order: process record and translation tables first, then the control block and queues from shared memory; the commit for the image and the shared limit are reserved when the load begins. Everything reserved is released on every failure path.

### 10.3 Control block

The control block is 4 KiB (`AAR_CB_BYTES`), zero-filled at admission, with layout version `AAR_CB_LAYOUT_VERSION` (1). The layout is a set of byte offsets in `aar/transport.h` (`AAR_CB_*`), not a C structure; [`docs/transport.md`](../docs/transport.md) lists every word. Every word has exactly one writer. Each queue index and the lease counter sits at the start of its own 64-byte line, so two writers never share a line. 64-bit values are two words, high word first. The platform writes the magic last (`aar_cb_init`), so a reader that sees it sees the rest, and a client checks the block with `aar_cb_check` before it uses it.

| Offset | Contents | Writer |
|---|---|---|
| 0x000 header | magic, layout version, size, handle, profile | platform, at admission |
| 0x040 lifecycle | state, end reason, exit code, flags (`AAR_CBF_DISPLAY`, `_AUDIO`, `_GL`, `_CONSOLE`), load progress (64-bit, advances at every step), lease period, message-consumed counter at 0x05C | platform |
| 0x080 requests | stop request, client present | client |
| 0x0C0 lease and client accounting | lease counter (its own line), events dropped, CQ full | client |
| 0x100 fault record | class, syndrome, pstate, pc, sp, lr, addr, load base (64-bit values) | platform |
| 0x140 limits | private cap (MiB), shared limit (MiB), weight, profile rate (Hz); 0 selects the default (for the profile rate, off); set before the load begins | client writes, platform reads at load begin |
| 0x180 accounting | shared bytes used, private bytes committed (64-bit), SQ full count, log records dropped | platform |
| 0x1C0 to 0x33F queues | per queue a descriptor line (platform, at admission), a tail line (the producer) and a head line (the consumer); SQ at 0x1C0, 0x200, 0x240, CQ at 0x280, 0x2C0, 0x300 | as stated |
| 0x340 stack snapshot | app address of the first byte (64-bit), size in bytes (written last, 0: none); the bytes themselves at 0x400, at most 512 | platform, with the fault record |
| 0x380 profile | granted rate (written last, 0: no profile), token and size of the sample ring, ticks dropped | platform, at load begin |
| 0x3C0 profile head | count of samples written, one word, modulo 2^32 | platform |
| 0x600 to 0x87F live debugger (optional) | version, stop signal, capability mask, reply sequence, result, byte count and data; command sequence and arguments in a separate line | platform for version, signal, capabilities and reply; client for command |

There is one shared-limit word: `AAR_CB_SHARED_MIB` limits all shared (host-visible) memory, including the runtime's own service buffers, and there is no separate host-visible limit word. The four queue counters have fixed writers: events dropped and CQ full are written by the client (its own tally of what it could not post, not of what the runtime later discards), SQ full and log dropped by the platform.

The stack snapshot (`AAR_CB_STACK_*`) is written for `AAR_END_USER_FAULT` and `AAR_END_STALL` before the state and the end reason change; the fault record is written for both too (5.3). The profile words (`AAR_CB_PROFILE_*`) describe a ring of big-endian 64-bit app pcs in a shared buffer that the platform allocates when the load begins, if the client asked for a rate in `AAR_CB_PROFILE_HZ` and the platform has a profiler. Sample number `n` is at byte `(n mod count) * 8` of the buffer, `count` being the ring size in bytes over 8, a power of two. The head is one 32-bit word, the number of samples written modulo 2^32, stored after the sample with a release barrier; a reader works in modular arithmetic and treats a head more than 2^31 ahead of what it has taken as corrupt. The platform may already be writing the slot of the next sample, which holds the oldest one, so a reader trusts only the `count - 1` newest samples (those with index at least the head, read after the copy, minus `count - 1`); older ones it had not taken, or took while the head moved past them, are lost, and it counts them itself. The word at 0x380 is written last, so a reader that reads a rate other than 0 may use the token and the size. A platform without a profiler leaves them 0. [`docs/transport.md`](../docs/transport.md) lists every word.

An optional A32 debugger uses [`aar/debug.h`](../include/aar/debug.h) and
the [debug channel](../docs/transport.md#live-debugger-optional). It does not
change the app ABI, lease or terminal-state rules.

### 10.4 Queue pair

The submission queue (SQ) carries entries from the app side to the client; the completion queue (CQ) carries entries from the client to the app. Each holds `depth` entries of `AAR_ENTRY_BYTES` (64) bytes. `depth` is a power of two from 64 (`AAR_QUEUE_DEPTH_MIN`, the least that keeps `msg_capacity` at least 32) to 4096 (`AAR_QUEUE_DEPTH_MAX`); the default is 64. The indices are free-running `uint32_t` that wrap: used entries are `tail - head`, the slot of index `n` is `n & (depth - 1)`, and a count above `depth` means the block is corrupt (`AAR_E_IO`). Every reader of the indices MUST apply this rule. The client library fails the call with `AAR_E_IO`, and a serving loop stops the app; the runtime fails the call or wait that found it with `AAR_E_IO`. A conforming writer never produces such a count, so the rule is checked against the reference model (`tests/transport_model_test.c`), not by the conformance suite. The producer writes the tail and the consumer writes the head. A queue is described by a descriptor in the control block (10.3): the token of the shared buffer that holds the ring, the byte offset of the first entry in that buffer (token plus offset), the depth and the entry size. The default pair is one 4 KiB-aligned shared buffer holding the control block, then the SQ ring at offset 0x1000, then the CQ ring (offset 0x2000 at depth 64, `0x1000 + depth * 64` in general), 0x3000 bytes in all at depth 64.

Ordering. Producer: read the consumer's head, run an acquire barrier, check for room, write the entry, run a release barrier, write the tail. Consumer: read the tail, run an acquire barrier, read the entry, run a release barrier, write the head. The release barrier before the head write is needed because ARMv7 and ARMv8 may reorder a load with a later store to a different address: without it the producer could see the freed slot and overwrite an entry the consumer is still reading. The producer's acquire after it reads the head covers the other side. On the 68k the barriers are no-ops. The reference model in `transport.h` (`aar_queue_*`) implements these rules with caller-supplied barrier hooks.

The app is single-threaded, so at most one service request parks it at a time. Non-parking console writes, palette updates and asynchronous flips can leave additional requests in flight (9.6). A message post keeps one entry free for a service call (`AAR_MSG_RESERVE`), so `msg_capacity` is `depth - 1`: 63 at the default depth.

For client-to-app message credits, the platform writes `AAR_CB_MSG_CONSUMED` (0x05C), the free-running count of messages the app has taken from its inbox, not merely moved out of the CQ. The client posts only while `posted - consumed < msg_capacity`, otherwise returning `AAR_E_BUSY`. The CQ and runtime inbox together then contain at most `msg_capacity` unread messages, so the pump can always reach a completion. `aar_cb_post_msg` implements the client-side rule.

The app-to-client direction uses SQ backpressure: when the client library's inbox (the messages it has taken off the SQ and holds for `AARGetMessage`) is full, it leaves the next message in the SQ rather than popping and dropping it. The app observes the unchanged head and eventually gets `AAR_E_BUSY`. A request behind that message waits until the client takes messages; the client must keep draining messages while serving an app that uses them.

The entry layout is pinned in `transport.h` (`AAR_ENTRY_*`); all fields are big-endian (1.3). The first 16 bytes hold `op` (`uint16`), `flags` (`uint16`, per op, 0 when none is defined), `id` (`uint32`, chosen by the producer and echoed in the completion), `result` (`int32`, in completions) and a reserved word; the last 48 bytes are the body. The producer clears the whole slot before it writes, so reserved bytes are 0. A request body holds `arg[6]`, then `buf` (a shared-buffer token), `buf_off` and `buf_len`; a completion body holds `out[6]`; a message entry carries the 32 message bytes unswapped; an event entry carries the `aar_event` fields, each big-endian, and has no matching request.

Operation codes: `AAR_OP_NONE` 0 (never valid), `AAR_OP_MSG` 1 (either queue), `AAR_OP_EVENT` 2 (CQ only, unsolicited, id 0), `AAR_OP_LOG` 3 (SQ only), the file ops 0x10 to 0x1F, console 0x20 and 0x21, display 0x30 to 0x39, audio 0x40 and 0x41, the host environment ops 0x50 to 0x52, 0x58 and 0x59, and the network ops 0x60 to 0x6D (table in 9.6). A request is an SQ entry that expects a completion with the same `op` and `id`; MSG, EVENT and LOG take no completion. `AAR_OP_LOG` is one-way and lossy: `buf`, `buf_off` and `buf_len` name one record (at most `AAR_LOG_MAX` bytes, never wrapping) in a shared log buffer that the app side may overwrite once the client has consumed the entry. A post that finds a queue full does not block: the platform counts a full SQ in `AAR_CB_SQ_FULL` and a dropped log record in `AAR_CB_LOG_DROPPED`, and the client counts a full CQ in `AAR_CB_CQ_FULL` and a dropped event in `AAR_CB_EVENTS_DROPPED`. A full SQ is a request or log post that finds no free entry. A message post refused because only the reserve (`AAR_MSG_RESERVE`) is left is not a full SQ and is not counted: the app sees `AAR_E_BUSY`. The runtime input queue retains at least 64 events (8.3); the default CQ also has 64 entries shared with completions and messages.

### 10.5 Visibility of the control structures

On the ZZ9000 the control block and queues come from the ordinary host-visible heap with the normal write-back shareable mapping, which the Zorro master reaches coherently through the ACP. The ARM side orders data before the index with barriers and needs no cache maintenance; the 68k side maps them cache-inhibited. A platform that is not coherent MUST map these structures non-cacheable on the ARM side or use real `publish`/`acquire` internally. The ZZ9000 checked this on the card with a probe of the control structures' own writer pattern (64-entry by 64-byte rings plus a control block, written and read from both ARM cores and read and written cache-inhibited by the Amiga), which ran with zero errors on both sides; a negative control with the shared bit cleared failed at once.

### 10.6 Doorbell

A doorbell is a coalescing hint. The client rings it after posting a completion entry or freeing submission space; the runtime rings it after posting a submission entry. A missed or merged ring MUST NOT lose an entry, because the receiver always re-reads the queue indices. On the ZZ9000 the client-to-ARM ring is a mailbox write that names the handle (one per handle, coalesced in the library). The ARM-to-client direction is a vertical-blank poll, narrowed by event counts.

**Event counts (optional).** A platform MAY publish monotonically increasing 32-bit counts that a client reads as a hint: a global count and group counts (on the ZZ9000, 64 bytes, big-endian, one group per 32 records, 15 groups), each bumped after the platform makes a queue entry or an end visible, with the visible store first. Counts only increase, so the client never clears anything the platform could be setting. A client that sees the global count unchanged MAY skip every armed handle with nothing pending; a client that ignores the counts is still correct, because the queues stay authoritative. On the ZZ9000 the QUERY reply carries the block's board offset (0: none). No Amiga interrupt is defined; on the ZZ9000 the vertical-blank poll with event counts costs one card read per blank when nothing happened.

### 10.7 What a library port implements

[`docs/porting.md`](../docs/porting.md) is the implementer's guide for all of section 10: what a platform provides, the reference loader [`loader/`](../loader), the entry contract, the transport and the conformance run.

The internal transport interface (not part of the standard; named here so implementers can reuse the library core):

| Operation | Purpose |
|---|---|
| `claim(&handle, &control, &queues, &reason)` | admission; returns the handle and the tokens, or a refusal with a reason |
| `release(handle)` | free the record, tables, control block and queues after teardown |
| `load_begin/chunk/end(handle, ...)` | stream the image through a shared buffer, with progress in the control block |
| `start(handle, argv)`, `stop(handle)` | control calls (ZZ9000: mailbox) |
| `status(handle)` | read the control block |
| `queue_post/pop(handle, queue, entry)` | produce and consume entries with the barriers of 10.4 |
| `resolve(token, bytes, &ptr, &flags)` | shared aperture; sets the 68k cache mode |
| `cache_publish/acquire(ptr, len)` | 68k data cache maintenance, or no-op |
| `lease_renew(handle)` | called from the timer or interrupt context |
| `doorbell_ring(handle)`, `doorbell_arm(handler)` | the doorbell of 10.6, where the platform can raise an interrupt or signal |

As a worked example, this is how the ZZ9000 meets each part of the standard (non-normative). Section 13 asks the Emu68/PiStorm and CM5 developers how each row looks on their platform.

| | ZZ9000 |
|---|---|
| Profile | A32 (Cortex-A9, core 1) |
| Host reaches app memory | host-visible heap through a Zorro III window, board offset as token |
| Control block and queues | host-visible heap, ordinary write-back shareable mapping, ACP |
| Coherency | ACP, coherent for the bus. The 68k cache is the client's |
| `aar.library` | thin library over the mailbox claim and doorbell and the queue pair |
| Doorbell | mailbox write to the ARM side; vertical-blank poll back |
| Display | P96 on the card, surface in VRAM |
| Audio | card audio fabric or AHI |
| GL | MiniGL on RasterIX |

The ZZ9000 mailbox opcodes are private to its firmware and library; they are not part of the standard.

## 11. Conformance

### 11.1 What passing means

A platform conforms to a profile at a given API major.minor when:

1. it passes every test of a MUST rule (a rule without a keyword counts as MUST, see Normative words) for that profile and every group it declares;
2. it does not declare a group it does not pass;
3. the suite is run with the platform's own `aar.library`, the unmodified conformance payloads, and results are written in the standard format (`AAR-CONF <id> PASS|FAIL|SKIP <detail>` per test, plus the suite version and the platform's `AARInfo` dump);
4. every SKIP has a reason, and SKIP is allowed only for tests of an undeclared group, tests marked SHOULD, and the MUST audio tests that judge the optional route `PLATFORM` when `AUDIO_OPEN` for that route returns `AAR_E_NOSYS` (the reason starts with "no PLATFORM route", 8.4).

The host runner (SDL) passes the suite for the core group and serves as the reference for app semantics. It does not count as a platform.

### 11.2 The suite

The suite is in aar [`conformance/`](../conformance) (MIT). It tests API 0.10. A row marked `todo` in the catalogue is not tested yet and says why, for example C-TABLE.26 (the order and offsets of all 113 slots); [`conformance/README.md`](../conformance/README.md) says how to build and run it.

- [`conformance/TESTS.md`](../conformance/TESTS.md) lists every test id, grouped in areas (C-ELF, C-ENTRY, C-TABLE, C-MEM, C-SHARED, C-MSG, C-QUEUE, C-FILE, C-CON, C-TIME, C-HOST, C-LIFE, C-CLIENT, C-DISPLAY, C-INPUT, C-AUDIO, C-GL, C-SERVICES, C-NET, C-CODEGEN, C-BLOCK, C-FREE). Each row gives the spec section, MUST, SHOULD or MAY, group (core, display, audio, gl, services, input, net, or the `zz9000` extension), profile, and who judges it: payload, runner, operator, or none. A row judged by none says why (no observable effect, or nothing in the API to see it with). The rows for concurrent apps (admission, release, CPU share; 5.6) are in C-QUEUE: they use the claim and the queue pair of section 10. C-LIFE holds the rows for one app.
- The payloads are ARM apps (`conf_<area>.elf`) that judge their area from the inside and print `AAR-CONF <id> PASS|FAIL|SKIP <detail>`, then `AAR-CONF-END <area> pass= fail= skip=`. The runner passes facts in argv words (`info:<key>=<n>`, `conf:peer=1`), and peer steps use `CONF-<AREA>-*` message keywords.
- The runner `aar-conf` is an m68k program that uses only `aar.library` and `libaarserve.a`. Its options are `DIR PROFILE TO ONLY ROOT INTERACTIVE`. It dumps `AARInfo` (`AAR-CONF-INFO` lines), runs the payloads, plays the client side, judges the runner tests, and ends with `AAR-CONF-SUMMARY pass= fail= skip= verdict=CONFORMS|DOES-NOT-CONFORM|PARTIAL` (`PARTIAL` for an `ONLY` run).
- `conformance/negative/` holds the corpus: the images (A32 and A64) for C-ELF, generated by `gen_negative.py`, with a `MANIFEST` of the allowed refusals.
- The tests judged by an operator and the requester tests judged by the runner need a person. Without `INTERACTIVE` they are `SKIP manual`; the requester tests also need an exact `ONLY` id. Because C-LIFE.24 (reset) is a MUST, a run without an operator cannot say CONFORMS.
- The host runner and qemu run the payloads marked `.host` and `.qemu`, and a `SKIP host:` line is allowed only there. CI builds all payloads for both profiles and runs the runner's m68k build.
- Rules 4 and 5 of 5.5 (stale handles, late writes) can only be provoked through a platform's own administrative call, because the standard has no call that revokes a claim or pauses a lease. A platform that has such calls puts them in its extension table (8.8) and runs the tests under its platform group (the ZZ9000: C-LIFE.22 and C-LIFE.23). A platform without them says in its conformance report that these two rules are not tested. Section 13 asks whether the platforms can offer one common extension for this.

The suite has been run on a ZZ9000 (A32). A64 has no platform yet: its payloads run under qemu in aar CI, and the `aar-conformance-bundle` CI artifact holds the runner, the A32 and A64 payloads and the corpus for a platform developer to run (`PROFILE=a64`).

### 11.3 Questions the suite raised

Writing the suite exposed 66 questions about the specification. Their numbers
and resolutions are recorded at the end of [`conformance/TESTS.md`](../conformance/TESTS.md).
The table below gives the sections that resolve them.

| Section | Questions |
|---|---|
| Normative words, 11.1 | 1 |
| 2.2, 2.4 | 39, 61; 39 |
| 3.2 | 3, 33 |
| 3.3, 3.4, 3.5 | 32; 35, 55; 10, 15, 37 |
| 3.7 | 30, 57 |
| 4.1, 4.2 | 5, 26, 34, 40, 55, 60; 29, 60 |
| 4.3, 4.4 | 7; 6, 41 |
| 5.1 to 5.6 | 13, 27; 60; 11; 12; 28, 42, 58; 19, 31, 60 |
| 6 | 47 |
| 7.1, 7.2, 7.3 | 2, 9, 10, 36, 37, 56, 57; 44, 46; 20, 30 |
| 8.1 to 8.6 | 4; 15, 16, 50, 65; 17, 48, 63; 18, 51, 52; 53, 54, 66; 38, 64 |
| 9.2, 9.4, 9.5, 9.6 | 23, 25, 33, 39, 49, 52, 59; 59; 43, 49; 17, 22, 44, 45, 50 |
| 10.2 to 10.4 | 14, 24; 63; 8, 47, 62 |
| 11.2 | 21, 28 |

Questions 7, 28, 38, 49 and 63 also have a proposal for a later minor (appendix). Questions 11, 28, 41, 44, 49, 52 and 65 also put a question to the other platforms (section 13). The firmware-internal host tests of the ZZ9000 stay ZZ9000 regression tests. The suite is the black-box check that a second platform runs.

## 12. Licensing and repository

- MIT licenses the specification text, `aar/*.h`, `libaar` sources, `crt0`, linker scripts, the note macros, `aar-check`, the Docker or toolchain recipes, the host runner, the `aar.library` headers, `.fd` files and stubs, the portable client core, `aar_serve.c`, `aar-run`, the reference loader, and the conformance payloads and runner.
- Each platform's implementation keeps its own licence: the ZZ9000 firmware and `zz9k.library` code stay GPL-3.0-or-later. The boundary stays the table (app side) and the library vectors (client side): an app links only MIT `libaar`; a client calls `aar.library` through its vectors and does not link GPL code. No firmware object and no GL front-end object is linked into an app.
- The standard is in a separate repository, `BlitterStudio/aar` (public, MIT), so platform developers who do not want the ZZ9000 firmware tree (GPL, bitstreams, BSP) can adopt the standard. Contents: `include/aar/`, `libaar/`, `loader/`, `client/` (headers, `.fd`, the reference library core and transport interface), `conformance/`, `host-runner/`, `tools/`, `templates/`, `docs/`, `spec/`, `mk/`, `cmake/`, `docker/` and `tests/`. The ZZ9000 firmware repository pins it by commit.

## 13. Open questions for other platform developers

### Emu68 and PiStorm

1. Where does the app run: a separate Cortex-A72 core, or time-sliced on the core that runs the JIT? What isolation (EL0, MMU) is practical? Can the runtime report `AAR_INFOF_ISOLATED`? What is mapped in an app's address space (4.4), which address range is never mapped, and on a platform that cannot isolate, does an access to an unmapped address still trap, and where (5.3)?
2. Is shared memory Amiga RAM, with the token equal to the Amiga address? Does the allocator have a region that is guaranteed below 4 GiB and visible at the same address to the 68k side?
3. Does Emu68 keep guest memory in big-endian byte order in RAM? The standard assumes shared buffers are plain bytes that the app swaps itself (1.3), and the reference tests store their shared counters big-endian so the 68k reads them as native longs. Does the same convention hold?
4. Cache behaviour: is `CacheClearE`/`CacheClearU` a no-op or an instruction-cache flush only? Can `AARSharedMap` always report coherent and uncached? Is there an `mmu.library` at all, or another way to map a range cache-inhibited (the ZZ9000 client refuses to open when neither `mmu.library` nor an access control register can do it)?
5. Is there a way for a 68k library function to enter ARM-native code, and for native code to `Signal` a 68k task, without a bus transport? Is a 68k stub library with native bodies acceptable?
6. Float and NEON state: the JIT uses ARM vector registers for 68k FPU emulation. Who saves and restores them around an app, and is the zero-FPCR entry contract compatible?
7. Can the Cortex-A72 run AArch32 at EL0 on your platform? If so, should the A32 profile be supported so ZZ9000 apps run unchanged, or is A64 only simpler?
8. Display and audio: which P96 driver and which AHI driver should `aar_serve.c` expect? Is the surface memory the P96 bitmap itself? Does the platform have its own mixer for the audio route `PLATFORM`, or `AHI` only (8.4)? What memory can a client pass to `AARSharedToken`: any Amiga RAM, or only memory the display driver or `aar.library` allocated (9.5)?
9. Lease and dead-client detection currently rely on a vertical-blank server. Is that available with Emu68 timing?

### Raspberry Pi CM5 on a Zorro III card

1. Linux or bare metal? On Linux, is the runtime a daemon and an app a normal user process started with the table pointer in `x0`, so isolation comes from the kernel? What is mapped in an app's address space, and which address range is never mapped (4.4)?
2. Which memory does the Zorro bridge reach: CM5 RAM over PCIe, or memory on the card? What does the bridge guarantee for coherency? `publish`/`acquire` must be real maintenance if CM5 inbound DMA is not coherent. DC IVAC is not available at EL0, so it must be a runtime call (as designed).
3. Size of the Zorro III aperture and what the token encodes. Can `max_image_bytes` and `shared_max_mib` be large, given 16 GiB RAM? What memory can a client pass to `AARSharedToken` (9.5)?
4. Interrupts: which Amiga interrupt line signals the host, and can the library wake the owner immediately?
5. A32 profile: does your kernel run AArch32 at EL0 on the Cortex-A76? If it does not, the plan is A64 only.
6. Boot and update: who loads the runtime, and how does `AARQuery` report that it is up?
7. Does the platform have its own audio mixer for the route `PLATFORM`, or `AHI` only (8.4)?

### Everyone

1. Image packaging: one ELF per profile named by convention, or a small container with both? Is a naming rule enough?
2. Names and prefixes: the standard is `AAR`, the app-side prefixes are `aar_` and `AAR_`, the Amiga library is `aar.library` with calls `AAR*`, and the launcher is `aar-run`. An Aminet search found no existing use of `aar.library`, `armrt`, `arm.library` or `armrun`. Does any of it clash with a name you use or plan?
3. GL: each platform must provide its own implementation. The group stays a GL 1.1 subset in the 0.x versions (8.5). Is the group wanted at all on your platform?
4. Services group: which algorithms should a second platform plan to provide? Is the whole-image tile buffer of the image sessions (8.6) acceptable for 0.7?
5. Sandboxing expectations: is "trusted app, user mode where possible" acceptable everywhere?
6. How many apps a platform admits (resource-bound with refusal reasons, or a ceiling), whether a weight tag is enough for CPU sharing, and whether more than one app may use display or audio at once.
7. Network: the optional group `AAR_GROUP_NET` (8.9) answers it, with the calls served by the client through the service queue. Wall-clock time is answered too: `aar_time_unix_us`, 7.3. Is the network group wanted on your platform, and can the client's stack there serve it as 8.9 describes (stream and datagram sockets, non-blocking, with name lookups outside the serving task)?
8. Can your platform release a claim from outside the owner and pause lease renewal for a test (5.5, 11.2)? If so, say how; we would then propose one optional extension for both in a later minor.
9. A `console_write` of up to 1024 bytes into an empty buffer returns without waiting for the client (7.2). Is 1024 bytes a number every platform's console buffer can hold?
10. Input rates: the runtime keeps at least 64 events and the client merges mouse motion (8.3, 10.4). Does your platform need event batching, further coalescing or a separate event ring?
11. The A64 baseline assumes no crypto, CRC32, LSE, dot-product or SVE (2.1). Does it match your cores? Can you confirm the A64 encodings given for `AAR_FAULT_ALIGN` (5.3), and for AArch32 under an AArch64 kernel, where the alignment status is 100001?
12. Lifecycle edges (5.1): which state and end reason should a platform report after a load that fails, and after a stop request, a lease loss, a reset or a fault before the app's entry is reached? Should a load refused at its begin leave the claim usable for another load?
13. Code generation and block storage (8.10, 8.11): can your platform map an app's code region twice, writable and executable at different addresses, and clean and invalidate the caches for a short range without a cache-wide flush? Does your kernel set `SCTLR_EL1.UCI`? Where would block stores live, and how would a user create and expose them?
14. Random bytes (7.6): what entropy source does your hardware have, how is it conditioned and checked, and how soon after power-on is it seeded?

## Appendix: Planned for a later minor

These are changes that would alter a header. They are not part of API 0.10 and are listed so that reviewers can comment on them now. Names are proposals.

- A flag in the `flags` argument of `AARSharedMap` that asks for a cacheable map (4.3), for example `AAR_MAPREQ_CACHEABLE`; the library MAY answer `AAR_E_NOSYS`. The rule that a non-zero `flags` is `AAR_E_INVAL` then changes for that bit. It lets the suite test the Acquire path on a platform whose maps are normally uncached.
- An optional standard extension of `aar.library` for "release a claim from outside the owner" and "pause the lease" (5.5, 11.2), so that the suite can test rules 4 and 5 of 5.5 on every platform. Section 13 asks whether the platforms can offer it.
- Image stream constants: `AAR_IMAGE_FEED_EOF` (bit 0 of the `flags` of `aar_image_decode`) and `AAR_IMAGE_RESULT_HEADER`, `AAR_IMAGE_RESULT_PARTIAL` and `AAR_IMAGE_RESULT_SCALED` (bits 0 to 2 of the result `flags`) in `aar/app.h` (8.6). It is also open whether `aar_image_result` gains the session state, the tile position (`tile_y`) and the rows decoded (`tile_rows`) so that a tile buffer can be smaller than the image. Constants for the `aar_image_params.flags` bits that the ZZ9000 accepts today are planned as well: bit 0, fit the image to the tile buffer, and bit 1, preserve the aspect ratio when fitting.
- `LONG AARSharedAlloc(AARHandle *, ULONG bytes, ULONG flags, struct AARSharedMap *)` and `AARSharedFree`, the client-side twin of `aar_shared_alloc`, so that a client never needs to guess which memory is in the aperture (9.5). New `.fd` entries and a library minor.
- A platform-written word in the accounting line of the control block (for example `AAR_CB_EVENTS_LOST` at 0x198; blocks are zero-filled, so a reader that does not know the word reads 0) and an `AARStatusInfo.events_lost` field, so that a client can read the events the runtime discarded (8.3).

## Changes

**API 0.10** adds one optional slot after `block_collect`, `random_bytes`, and the constant `AAR_RANDOM_MAX` (7.6); `AAR_API_SLOT_COUNT` becomes 113. `libaar` implements `getentropy` and `arc4random` on it (3.8). C-TABLE.37 tests the call.

**API 0.9** adds `AAR_DISPCAP_RENDER_AHEAD` for asynchronous pixel flips in a window (8.2). C-DISPLAY.28 checks page ownership.

**API 0.8** adds the `RELR` relocation table to the image rules (2.2 rules 4 and 5): a table of addresses and bitmaps that holds the `RELATIVE` relocations of an image in about one bit each, where a `REL` table takes 8 bytes. An image with one declares `api_minor_required` 8; a runtime of minor 7 refuses it with `AAR_E_INVAL` (3.6). No slot, group, constant or structure changes. The header adds `AAR_API_MINOR_APP` (7), the minor `AAR_NOTE()` declares, so unpacked apps built with the 0.8 header still load on runtimes of minor 7 (2.3). `tools/aar-pack-relocs` (2.4) packs a linked image, `aar-check` and the reference loader check and apply `RELR` tables, and C-ELF.20, C-ELF.45 and C-ELF.46 test them.

**API 0.7** adds 13 slots to `aar_api` (`AAR_API_SLOT_COUNT` 112) after `display_set_menu`: the four slots of the new optional group `AAR_GROUP_CODEGEN` (bit 6), `code_alloc`, `code_sync`, `code_sync_all` and `code_free` (8.10), and then the nine slots of the new optional group `AAR_GROUP_BLOCK` (bit 7), `block_list` through `block_collect` (8.11). `AAR_GROUPS_DEFINED` becomes 0xFF and the reserved group bits are 8 to 27. The groups bring the types `aar_code_region` and `aar_block_info` and the constants `AAR_CODE_*`, `AAR_MIN_CODE_REGIONS`, `AAR_BLOCK_*`, `AAR_BLOCKF_*`, `AAR_MIN_BLOCK_OPEN` and `AAR_MIN_BLOCK_SECTORS`. Both are served by the runtime and add no transport op. `aar_info` grows from 88 to 112 bytes with `code_limit`, `code_used`, `time_resolution_ns`, `time_call_ns` and `app_cores` (3.4, 7.3). The display group gains the request flag `AAR_DISPLAY_PALETTE_SYNC` (bit 8) and the cap `AAR_DISPCAP_PALETTE_SYNC` (bit 10), which the client grants in the `DISPLAY_OPEN` reply, so that palette changes are shown with the next flipped frame (8.2). The release only appends: `AAR_API_MINOR` is 7, `AAR_API_MINOR_OLDEST` stays 6, and images that require minor 6 keep loading (3.6).

**API 0.6** adds 43 slots to `aar_api` (`AAR_API_SLOT_COUNT` 99). Twelve are core slots after `msg_wait` (`AAR_API_CORE_SLOT_COUNT` 42): `file_delete`, `file_rename`, `dir_create`, `file_set_date`, `file_set_protect`, `file_truncate`, `volume_info`, `time_unix_us`, `locale_info`, `env_get`, `clip_read` and `clip_write`. Two optional slots after `unmap_file` read and write native file comments. Nine are display slots after `display_latest_dropped`: `display_info`, `display_modes`, `display_resize`, `display_set_title`, `display_pointer`, `display_wait_vblank`, `display_last_present_us`, `display_present` and `display_present_poll`. Fourteen are the slots of the new optional network group after `audio_decode_close`: `net_socket` through `net_resolve` (8.9). Three optional slots after the network group submit and collect asynchronous file transfers, followed by the optional `file_request` (7.1), `requester` (7.5) and `display_set_menu` (8.2) slots. The display group gains six request flags and their caps (window, resize, absolute pointer, text input, close request, scaled surface), a runtime cap for present feedback, and the events `TEXT`, `WHEEL`, `CLOSE_REQUEST`, `ACTIVE` and `MENU`; `AAR_EV_RESIZE` is now sent; the `MOUSE` and `JOY` fields are specified, with `AAR_MOUSE_ABSOLUTE`. `aar_stat.reserved` becomes `protect`. `aar_gl` grows to 123 slots (`AAR_GL_VERSION_11`). The new group `AAR_GROUP_NET` (bit 5) adds the error codes -19 to -29, `aar_info.max_sockets` (taken from the reserved words), the types `aar_sockaddr` and `aar_pollfd`, and the transport ops 0x60 to 0x6D. The rest of the transport gains the ops 0x19 to 0x1F, 0x22 to 0x25, 0x34 to 0x3A, 0x50 to 0x52, 0x58 and 0x59. `FILE_STAT` returns the protection bits in out5. `AAR_FILEF_ASYNC` flags an existing `FILE_READ` or `FILE_WRITE` for deferred service.

The optional `aar_gl` raster and list tail adds `RasterPos2i`, `Bitmap`, `DrawPixels` and `IsList` (127 slots in the full table). It changes neither the existing layout nor the minimum size of a version 2 table; availability is per slot (8.5).

Probe and load report `AAR_E_VERSION` for a structurally valid image with an unsupported app API (2.3, 3.6). The API remains 0.6 and the note format remains version 1.

The rules for freeing a client-visible shared block while the app runs are in 4.2 and 9.5.

The reference client adds the optional `AARDebug` vector for inspection of a
live A32 app. The app API and control block layout version are unchanged
(9.2, 10.3).

**Review draft 1** (API 0.5): the first public draft. It specifies the app side (profiles, image rules, table, groups), the Amiga client library and the transport contract, and it settles the 66 questions that writing the conformance suite raised (11.3). Open questions for the other platforms are in section 13, and the changes planned for a later minor are in the appendix.
