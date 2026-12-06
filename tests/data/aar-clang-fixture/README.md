# Clang-linked A32 fixture

Reflector offered this fixture for [AAR issue #63](https://github.com/BlitterStudio/aar/issues/63).
The supplied archive declares the fixture MIT-licensed; its C source and
Python linker credit `bubbob42`. See [LICENSE](LICENSE). The checked-in ELF
and map are the originals from that archive.

Apple Clang compiles `fixture.c` and `pielink.py` links the object without
GNU ld, libaar or startup objects. The image is a little-endian A32 EABI5
hard-float `ET_DYN` (`e_flags = 0x05000400`). Its `PT_DYNAMIC` describes
one REL table with four `R_ARM_RELATIVE` relocations. `AAR_NOTE(0, 0, 0, 0)`
emits a 40-byte version-1 descriptor for A32 and API 0.6, with the
default stack size, no minimum heap and no requested groups.

`make check-tool` checks the supplied ELF with `aar-check`.
`make check-loader-host` checks the note and verifies that the loader
relocates four pointers to the data and function addresses recorded in
the original map, with the app placed at `0x20000000`. Neither check
rebuilds or executes the A32 payload.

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

The Makefile uses the original compiler flags and writes the rebuilt ELF and
map to `build/` without changing the originals. `AAR` defaults to this
checkout. Use the original headers and compiler to compare the bytes.

The original ELF is 9,080 bytes. SHA-256:

```
f36ffc828fc2d025f9e5e8cf14be9320891c2476067d189f33b54a9159d8a924
```
