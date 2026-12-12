# MiniGL conformance probe

`mgl-conformance.elf` tests texture environments, alpha testing and blending
through `aar_gl_bind` and the `gl*` wrappers. Its note requires
`AAR_GROUP_DISPLAY` and `AAR_GROUP_GL`; a runtime without either group refuses
the load with `AAR_E_NOGROUP`. The [host runner](../host-runner/README.md#gl)
executes the probe against the host's OpenGL implementation. It reports
pixel differences from MiniGL, and exits 2 with `--no-gl` or if it cannot
open a display and bind GL.

The matching 68k executable is `mgl-conformance` from
`amiberry-minigl-library`. Both probes compile the shared
`mgl_conformance_matrix.h`. Set `MGL_CONFORMANCE_MATRIX_DIR` to the AAR
checkout's `templates` directory if the repositories are not siblings.

Build the Arm app with the normal SDK build, then copy it to the Amiga. The
`AAR_SYSROOT_A32` variable names the PIC newlib sysroot (the SDK image sets it):

```text
make build-a32-mgl-conformance
aar-run RAM:mgl-conformance.elf
```

The ELF is `build/a32/mgl-conformance.elf`; `build-a64-mgl-conformance` builds
the A64 image for a platform that runs one.

From the AAR repository root with `amiberry-minigl-library` checked out beside
it, build the 68k app against the installed-kit library. Run it from an Amiga
Shell after installing `minigl.library` and `MINIGL.ZZM`.

```text
make -C ../amiberry-minigl-library \
  MGL_CONFORMANCE_MATRIX_DIR="$(pwd)/templates" \
  all importlib mgl-conformance
mgl-conformance
```

Each probe writes one `MGL` line for each combination of texture environment,
format and draw path, followed by `MGL summary`. The `pass` and `fail`
counts add up to 112 cases per group. `first-fail` gives the first
mismatched input and its actual and expected RGBA values. The Arm app
prints `MGL identity` and `MGL start` first and waits 150 ms after each log
line. It reads the firmware and GL module revisions from the ZZ9000
extension table (`aar_ext(AAR_PLATFORM_ZZ9000, AAR_EXT_ZZ9000_MAIN)`) and
reports `unavailable` for an absent revision. Use `-v` to print every failure
or `-vv` to print every case. The Arm probe returns 1 for a mismatch, 2 if
it cannot open the display or bind GL, and 0 if all matrix cases pass.

On the Arm probe, `--surface-readback` also logs one RGB565 surface pixel
after the swap. This is diagnostic output; the matrix compares pixels
returned by `glReadPixels`. To log a GL pixel from the SDL surface on the
host, enable `--dump-front` and pass the probe flag after `--`:

```sh
./build-host/mgl-conformance --headless --dump-front frame.bin -- --surface-readback
```

Use the [raster and display-list fixture](../conformance/README.md#raster-and-display-list-fixture)
to check raster positions, bitmaps, pixel uploads and display lists. The
texture-environment matrix does not exercise those calls.

## Probe profile

The probe checks one documented profile. It is not an AAR or OpenGL minimum and
does not claim conformance for every OpenGL implementation. It assumes at least
4 bits per texture component and at least 5 bits of fragment alpha; the
MiniGL backend provides 8. Cases compare all four components within 8.

The section numbers below are from the OpenGL 2.1 specification,
<https://registry.khronos.org/OpenGL/specs/gl/glspec21.pdf>.

### Texture precision

For an unsized internal format the GL chooses the
component resolutions (GL 2.1 section 3.8.1). The half-alpha texel is
`aa883388`, exactly representable in 4 bits per component, so any storage of
at least that precision holds it unchanged.

### Alpha-test rounding

The reference 0.5 converts with rounding to nearest
(sections 4.1.4 and 2.14.9). At 8 bits that is 127.5, a tie, and rounding it
up or down are both valid. The fragment alphas the fixtures produce are 255,
136, 119 and 63, none near the tie, so every width of 5 bits or more gives
the same result.

### Texture formats

Expected values follow tables 3.21 and 3.22 (section 3.8.13). With an RGB or
luminance texture, `GL_REPLACE` takes colour from the texture and keeps the
incoming fragment alpha for the alpha test and blending. An alpha texture
keeps the fragment colour in every environment except `GL_DECAL`. Its alpha
replaces the fragment alpha under `GL_REPLACE` and multiplies it under
`GL_MODULATE`, `GL_BLEND` and `GL_ADD`.

OpenGL leaves `GL_DECAL` undefined for luminance, luminance-alpha and alpha
textures. For those cases the matrix expects MiniGL's result: the `GL_DECAL`
formula for RGBA, applied to the texel expanded to RGBA, where an alpha texel
expands to white with its alpha.

### RGB565 alpha

The Arm app reads from an `AAR_FMT_RGB565` framebuffer, which has no alpha
channel. `glReadPixels` returns A as 1.0 (section 4.3.2), so the probe expects
255 for alpha even when a fragment was discarded. Fragment alpha still
affects the alpha test and blending. The 68k probe does not declare its pixel
format.
