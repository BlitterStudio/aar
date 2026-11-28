# Clang-linked A32 fixture

Reflector offered this fixture for [AAR issue #63](https://github.com/BlitterStudio/aar/issues/63).
The supplied archive declares the fixture MIT-licensed; its C source and
Python linker credit `bubbob42`. See [LICENSE](LICENSE). The checked-in ELF
and map are the originals from that archive.

Apple Clang compiles `fixture.c` and `pielink.py` links it, without GNU ld,
libaar, or startup objects. The image is a little-endian A32 EABI5 hard-float
`ET_DYN` (`e_flags = 0x05000400`). Its `PT_DYNAMIC` names four
`R_ARM_RELATIVE` entries in one REL table. `AAR_NOTE(0, 0, 0, 0)` emits a
40-byte version-1 descriptor for A32 and API 0.6, with default stack, no
minimum heap, and no requested groups.

`make check-tool` checks the original ELF with `aar-check`; the placement
case in `make check-loader-host` checks the note fields and the four data
and function pointers at app base `0x20000000`. The original linker map
names the targets. Neither test rebuilds nor executes the A32 payload.

## Rebuilding

The submitted image was built on arm64 macOS 27.0.1 with Apple Clang 21.0.0
(`clang-2100.4.1.1`), targeting `armv7a-none-eabihf` with
`-mcpu=cortex-a9 -marm -mfpu=neon -mfloat-abi=hard`. The supplied linker ran
on Python 3.9.6 and uses only the standard library. The AAR headers came from
revision `525c23ec4372ff34cb6da5a2096c460d3a9d1a9a` (API 0.6).

From the repository root, with that Clang and those headers available:

```sh
make -C tests/data/aar-clang-fixture AAR=/path/to/aar-at-525c23e
cmp tests/data/aar-clang-fixture/aar-clang-fixture.elf \
    tests/data/aar-clang-fixture/build/aar-clang-fixture.elf
```

The recipe contains the original compiler flags and writes the rebuilt ELF
and map under `build/`, leaving the originals untouched. `AAR` defaults to
this checkout for builds that do not need to reproduce the original bytes.

The original ELF is 9,080 bytes. SHA-256:

```
f36ffc828fc2d025f9e5e8cf14be9320891c2476067d189f33b54a9159d8a924
```
