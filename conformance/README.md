# AAR conformance suite

This suite checks whether a platform implements the AAR standard
([specification section 11](../spec/aar.md#11-conformance)). Version 0.3
of the suite tests API 0.10.

| Path | Content |
|---|---|
| [`TESTS.md`](TESTS.md) | The catalogue: one row per test id, with its spec section, requirement level, group, profile, judge and check. It also lists untested rules and spec questions |
| `payloads/` | The payloads: ARM apps (`conf_<area>.c`) that judge one area from the inside. `conf.h` is the protocol they print their results with |
| `runner/` | The runner `aar-conf`: an AmigaOS m68k program that uses only `aar.library` and the serving loop (`libaarserve.a`). `aar-conf.c` is the core (options, verdict, payload runs); each area has its file `r_<area>.c` for its runner-judged tests. It runs the payloads, judges the client-side tests, and writes the report. `conf_catalogue.h` is generated from `TESTS.md` at build time and is not in git |
| `tools/` | `conf_catalogue.py` reads `TESTS.md`, generates the runner's header and checks the ids against the sources; `check_results.py` checks one payload's output or a whole report; `conf_bundle.py` assembles the downloadable bundle (below) |
| `negative/` | The image corpus of C-ELF: malformed and accepted images (`<profile>/<name>.aarimg`) and the `MANIFEST` the runner reads, all made by `gen_negative.py` from the builder of `tests/aar_check_test.py`. Copy the directory next to the payload directories (`<DIR>/negative`) |
| `tests/qemu_run.sh` | Runs payloads under qemu user mode with the loader of `libaar/tests/loader.c` |

## What passing means

A platform conforms to a profile at an API major.minor when (spec 11.1):

1. it passes every MUST test of that profile and of every group it declares;
2. it does not declare a group it does not pass;
3. the suite ran with the platform's own `aar.library` and the unmodified
   payloads, and the results are in the standard format (below), with the
   suite version and the platform's `AARInfo` dump;
4. every SKIP has a reason and is for an undeclared group or a SHOULD test,
   or for a MUST audio test that covers the optional `PLATFORM` route.
   The catalogue lists C-AUDIO.1 through C-AUDIO.9 and C-AUDIO.16 through
   C-AUDIO.18 for this exception. The reason starts with `no PLATFORM route`
   when opening that route returns `AAR_E_NOSYS` (spec 8.4).

The [host runner](../host-runner/README.md) checks app semantics with the
payloads that build for it. It does not count as a platform. Checks that need
a real client, such as retiring shared views before the app frees a block
(C-SHARED.29), print `SKIP host: ...` there. The qemu fixture allows that
reason too. A platform report never allows it. Use the actual target for
native menus and dialogs, hardware input, and platform-specific rendering
and playback. Live GDB is an optional launcher feature outside this suite;
see the [`aar-run` manual](../client/run/README.md#live-gdb).

Tests that ask a person to reset the machine, listen, look or provide input
are judged by `operator`. The runner skips them with reason `manual` unless
you pass `INTERACTIVE`:

- A test that shows something prints what to look for or do, and waits for Return,
  so that you are looking when it starts. It runs, and the question (`y/n`) comes
  right after it. Such tests include C-DISPLAY.17 (a picture for 5 seconds), C-DISPLAY.30 (a
  window title and four mouse pointers, 12 seconds), C-DISPLAY.31 (resizing a window by hand
  for 25 seconds), C-DISPLAY.39 (four colour bars that must stay steady while the palette
  changes with every frame, 8 seconds),
  C-INPUT.11 (a grey screen for 12 seconds in which to use the keyboard, mouse and joystick),
  C-INPUT.17 (a window for 20 seconds in which to press each mouse button, turn the wheel and
  type) and C-AUDIO.12 (a tone for 2 seconds).
- C-INPUT.11 also prints what the app saw. If no event is a key press, a mouse move, a
  button or a joystick movement, it says so and offers to repeat the 12 seconds once.
  A yes does not count when the app saw no such event: the test fails with "operator
  confirmed but the app saw no key or mouse event". The app's evidence decides.
- C-LIFE.24 is a procedure that you do before the run (start two apps, reset the machine,
  boot, start the suite). The runner prints the text and, at the start of the run, asks
  whether you did it and whether it behaved as described.

`ONLY` with one operator id runs only that test and its question, for example
`ONLY=C-INPUT.11 INTERACTIVE`. Without `INTERACTIVE` it is `SKIP manual`. A SHOULD
operator test that is skipped does not affect the verdict. A MUST operator test
(C-LIFE.24) that is skipped does, so a platform's report must include the operator's
run of it.

The native file chooser and message dialog tests also need an operator.
The runner judges them from the app's result; run each with `INTERACTIVE`
and its exact `ONLY` id. See [C-FILE](TESTS.md#c-file-files-section-71).

### Native menus

Run this row on the Amiga with the display and input groups available and
the built-in display able to open a public Workbench window:

```text
aar-conf ONLY=C-DISPLAY.37 INTERACTIVE
```

Use the same `DIR`, `PROFILE` and `TO` options as for a full run. The row
skips in full and area runs, without `INTERACTIVE`, or if the native menu
call is unavailable. The test window opens as soon as the runner prints the
instructions. Follow its numbered title. Activate it by left-clicking inside
if needed. Use the main Return key, not keypad Enter; tap it rather than
holding it. Press Escape in the test window if a visual check fails.

1. Hold the right mouse button, find **Project** and release over **Open**.
   Press Return once.
2. Press **Right Amiga+O**.
3. Hold the right mouse button and select **Project → Show Mark** once.
4. Open **Project** again: **Show Mark** must still be unchecked. Release
   outside the items, then press Return to let the app update the strip.
5. Open **Project**: **Show Mark** must now be checked and **Save** must be
   disabled. Try selecting **Save** with the mouse, then press **Right Amiga+S**.
   Press **Right Amiga+O** and Return to confirm.
6. Right-click once inside the cleared window. The **Project** menu must not
   appear. The app will reinstall the strip, then close the window without
   clearing it.
7. Activate the reopened window. Try **Right Amiga+O** and right-click once
   inside it. The **Project** menu must not appear. Press Return to confirm
   that neither step 6 nor step 7 showed **Project**, or Escape to fail.

The app checks menu events in order: Open (`0x1234`) by mouse and by shortcut,
Show Mark (`0x8765`), then Open again after replacement. It rejects Save
(`0x5678`), unexpected or duplicate menu events, nonzero fields other than
type, code and time, and raw right-button input while the menu is attached.
It requires a right-button press and release, in order, after clear and in
the reopened window. It cannot see the menu's appearance or tell how an
Open event was generated, so follow the specified mouse and keyboard steps
and press Return only when the visual checks pass. The app has a 90-second
deadline, and the runner asks it to stop after 100 seconds even if a service
call is still pending. Read the row's `PASS`, `FAIL` or `SKIP` line; a failed
SHOULD row does not set a failure return code.

### CD32 pad

Run the row for the physical port with a CD32 pad connected:

```text
aar-conf ONLY=C-INPUT.20 INTERACTIVE
aar-conf ONLY=C-INPUT.21 INTERACTIVE
```

`C-INPUT.20` selects Amiga port 0 (the usual mouse port); `C-INPUT.21` selects
port 1. Run them separately, moving the pad between ports. Use the same `DIR`,
`PROFILE` and `TO` options as for a full run. Each row requires its exact
`ONLY` id. Full and area runs skip the rows, even with `INTERACTIVE`, so they
do not opt any port into `ReadJoyPort`, which drives the selected port's pins.

Start with all buttons released. When the grey screen opens, press and release
red, blue, green, yellow, play, forward and reverse one at a time within 30
seconds. Check the row's `PASS`, `FAIL` or `SKIP` line, since a failed SHOULD
row does not set a failure return code. `PASS` requires the app to see all
seven separate press and release pairs on the selected port. The report names
any missing presses and any observed presses with no matching release.

### Unimplemented tests

A test judged by `none` has no result line; the catalogue records why the
suite does not run it. An applicable `todo` test with another judge reports
`SKIP suite: not implemented in this version`. A full report with such a
skip for a MUST test of a declared group or core cannot say `CONFORMS`.

## Building

From the repository root in the SDK image, use these targets to build the
Arm payloads through `mk/aar.mk`:

```sh
make                  # build/a32/conf_*.elf, and build/a64/conf_*.elf with the A64 compiler
make check            # also runs aar-check on every payload and checks the catalogue
make check-runtime    # runs the payloads under qemu user mode (needs qemu and Linux cross gcc)
```

The runner needs the m68k cross compiler from the firmware SDK. From the
repository root, build it with [`client/tests/m68k_check.sh`](../client/tests/m68k_check.sh):

```sh
docker run --rm -v "$PWD:/src:ro" \
  amigadev/crosstools@sha256:9c81fcd973058fb37f1ca5b1c608c65473dc1dd657ab5c8533e7b43b80f01cf3 \
  sh -c 'cp -r /src /w && cd /w && sh client/tests/m68k_check.sh'
```

The script generates `conf_catalogue.h` and links every `conformance/runner/*.c`
against `libaarserve.a`. Set `AAR_CONF_OUT` to keep the executable; otherwise
the script removes it with its temporary build files. See the bundle steps below
for the copy-out command.

Build and run the [host tests](../host-runner/README.md#build) from the
repository root. Use `ctest --test-dir build-host -R '^conf_'` for the
marked payloads and catalogue checks, or `-R '^glpixels$'` for the GL
pixel fixture.

## The bundle

Every run of the CI workflow builds the suite for platform developers and uploads
it as the artifact `aar-conformance-bundle` (the `conf-bundle` job). It is the
directory below, ready to copy to the platform, with the m68k runner built from
the pinned cross compiler and the payloads of both profiles, each checked by
`aar-check`:

```
aar-conf
a32/conf_<area>.elf       (20 payloads)
a64/conf_<area>.elf       (20 payloads)
negative/MANIFEST
negative/a32/*.aarimg
negative/a64/*.aarimg
MANIFEST.txt
```

`MANIFEST.txt` holds the suite version, the commit it was built from, the run
commands (the full run, `INTERACTIVE`, `ONLY` for every area, `PROFILE=a64` for an
A64 platform) and the sha256 of every other file. Check them with
`grep -E '^[0-9a-f]{64}  ' MANIFEST.txt | sha256sum -c`.

To make the bundle yourself:

1. Run `make conf-bundle` in the SDK image. It stages the payloads and the corpus
   (set `BUNDLE=<dir>`).
2. Run `AAR_CONF_OUT=<dir>/aar-conf sh client/tests/m68k_check.sh` in the m68k image.
   It adds the runner.
3. Run `python3 conformance/tools/conf_bundle.py manifest <dir> --commit <sha>`. It
   writes the manifest.

[`tests/bundle_test.py`](tests/bundle_test.py) tests the assembly. The
[porting guide](../docs/porting.md) explains how to qualify a platform.

## Running on a platform

Copy `aar-conf` and the payload directories to the Amiga. The payloads of a
profile are in a directory named after it:

```
aar-conf
a32/conf_time.elf
a32/conf_...elf
a64/...
negative/MANIFEST
negative/a32/ok-stack0.aarimg
negative/a32/...
negative/a64/...
```

The CI workflow builds this tree and uploads it as the artifact
`aar-conformance-bundle` (above). Then, from a Shell with at least 32 KiB of
stack:

```
Stack 32768
aar-conf DIR=<directory that holds a32 and a64> PROFILE=a32 TO=RAM:conf-a32.txt
```

| Option | Meaning |
|---|---|
| `DIR` | Directory with the `a32` and `a64` payload directories. Default `PROGDIR:` |
| `PROFILE` | `a32` or `a64`. Default: A32 if the platform lists it, else A64. Run the suite once per profile the platform declares |
| `TO` | Also write the report to this file |
| `ONLY` | Run only the ids that start with this text, for example `C-TIME` or `C-FILE.4`. The verdict is then `PARTIAL` |
| `ROOT` | The directory the payloads' relative file paths resolve under and where the runner prepares fixtures. Default `T:aar-conf` |
| `INTERACTIVE` | Ask the operator for the operator tests |
| `BLOCK` | `<rw store>,<ro store>`: the block stores C-BLOCK may use (see [Block group](#block-group)). The ro part is optional |

A full report returns 0 for `CONFORMS` and 10 for `DOES-NOT-CONFORM`.
An `ONLY` run returns 10 if a selected MUST test fails, otherwise 0.
Read the row's result even when the command returns 0: a skipped test or a
failed SHOULD test in a partial run does not cause a nonzero return.
The watchdog and timeout tests account for most of the full run's several minutes.

### Network group

Run `aar-conf ONLY=C-NET` to check the network group. On the Amiga, these
tests need a running `bsdsocket.library` stack with IPv4 loopback and a
`localhost` entry. The payload opens its own sockets on `127.0.0.1`; it does
not need a second machine or server. The runner enables networking for the
loopback tests and leaves it off for the policy test.

If the platform does not declare `AAR_GROUP_NET`, the runner reports
`SKIP group not declared`. A standalone `conf_net` payload also reports
`SKIP` when the group is absent. To run it with the SDL host runner, use
`conf_net --headless --net`.

The host can also exercise IPv6 when its socket stack supports it. The
reference Amiga client uses an IPv4 stack, so the suite accepts
`AAR_E_NOSYS` for an IPv6 socket there. Run the platform test to check its
actual client stack and policy.

### Code generation group

Run `aar-conf ONLY=C-CODEGEN` to check the code generation group. The payload
writes small functions into code regions and calls them, in the instruction
set of the profile. C-CODEGEN.13 and C-CODEGEN.14 end the app on purpose with
a store to the executable view and a call into the writable view; the second
applies only where `AARInfo.flags` has `AAR_INFOF_ISOLATED`. C-CODEGEN.15 runs
the payload four times to check that exit and fault free the regions.

If the platform does not declare `AAR_GROUP_CODEGEN`, the runner reports
`SKIP group not declared`.

### Block group

C-BLOCK needs stores that the platform lists, and the user exposes them
(spec 8.11). Name two of them with `BLOCK`:

```text
aar-conf ONLY=C-BLOCK BLOCK=<rw store>,<ro store>
```

The rw store must be writable, at least 8 sectors, and hold nothing you want
to keep: the tests overwrite it. The ro store must be listed with
`AAR_BLOCKF_READONLY`; the tests only read it. Name one when the platform can
make a store read-only: without it C-BLOCK.6 checks only that a write on a
read open is `AAR_E_BADF`. Without `BLOCK`, C-BLOCK.1, C-BLOCK.2 and C-BLOCK.9 run and the
other rows report `SKIP no store`, which a platform that declares the group
cannot have in a conforming report. Pass `BLOCK` to the full run as well.

If the platform does not declare `AAR_GROUP_BLOCK`, the runner reports
`SKIP group not declared`. With the SDL host runner, start the payload with
`--block-dir <directory>` and the app arguments `conf:block=<rw>` and
`conf:block-ro=<ro>` (see the
[host runner](../host-runner/README.md)).

### Audio routes

The standard run checks PCM on the AHI route and measures consumption on the
optional `PLATFORM` route. The rate tests request 44100 and 48000 Hz, inspect
the actual grant, and check reopening after a 22050 Hz stream. See
[C-AUDIO](TESTS.md#c-audio-audio-group-sections-84-96) for the accepted
fallbacks and skips. The host runner checks its SDL stream. It cannot
qualify AHI playback or a platform mixer.

### Optional ZZ9000 stencil fixture

Build just the GL payload with `make check-a32-conf_gl`, then copy
`build/a32/conf_gl.elf` to the Amiga. On a ZZ9000 with stencil-capable
firmware and FPGA image, run:

```text
aar-run RAM:conf_gl.elf conf:variant=stencil4
```

This requires a four-bit attachment and reads back rendered pixels with
`glReadPixels` to check masked clears and draws that fail stencil, fail depth,
or pass both. On a ZZ9000 configuration without stencil support, run
`aar-run RAM:conf_gl.elf conf:variant=stencil4-unsupported` instead. That
variant requires the stencil bind to return NULL. Both variants check that
an ordinary bind still works without stencil. Look for
`AAR-CONF ZZ9000-STENCIL4 PASS` and a summary with `fail=0`;
neither variant runs in the default suite.

### Raster and display-list fixture

Build `conf_gl.elf` as above and run `aar-run RAM:conf_gl.elf conf:variant=pixels`
on the platform whose renderer you want to check. This runs only C-GL.18
through C-GL.23: raster position and bitmap advance, RGBA and luminance
colour, depth-only upload, bitmap data captured in a list, and list lifetime.
The default run accepts missing optional slots; this fixture fails if any
slot it needs is missing. Expect `AAR-CONF-END C-GL pass=6 fail=0 skip=0`.

The host runner runs the same fixture against the host OpenGL driver in the
`glpixels` CTest. A pass there does not establish that the target implements
these slots or draws the same pixels.

## Reading the result

The report is plain text, one fact per line. Lines that start with `#` are
comments: the console output of the payloads and diagnostics.

Example report excerpt:

```
AAR-CONF-SUITE 0.3 a32
AAR-CONF-INFO api_major=0
AAR-CONF-INFO groups=0x17
...
AAR-CONF C-TIME.1 PASS 200000 reads and a sleep, 20311 us in all
AAR-CONF C-TIME.2 PASS smallest step 1 us in 52 steps
AAR-CONF C-GL.1 SKIP group not declared
AAR-CONF-SUMMARY pass=41 fail=0 skip=359 verdict=DOES-NOT-CONFORM
```

- `AAR-CONF-SUITE <version> <profile>` is the first line.
- `AAR-CONF-INFO key=value` is the `AARInfo` of the platform (`AARQuery`), plus the
  library version.
- `AAR-CONF <id> PASS|FAIL|SKIP <detail>`: one line for every selected test of
  the profile, in the order of `TESTS.md`. Rows judged by `none` have no
  result line. The detail says what was measured or why the test failed or
  was skipped.
- `AAR-CONF-SUMMARY pass=N fail=N skip=N verdict=CONFORMS|DOES-NOT-CONFORM|PARTIAL`
  ends the report. The verdict follows [What passing means](#what-passing-means).
  An `ONLY` run always says `PARTIAL`.

`python3 conformance/tools/check_results.py report <file>` validates a report: the
suite line, the `AARInfo` lines, one line per test, a summary whose counts match,
and a verdict that is the one the rules give. Add `--require-conforms` to make a
non-conforming report an error. The report goes into the pull request or the
platform's documentation.

## How a payload works

A payload is an AAR app with the usual `aar_main`. It prints one line per test id
through the console (`aar_console_write`, no libc needed) with the helpers of
`payloads/conf.h`:

```c
struct conf_test t;
conf_begin(&t, "C-AREA.1");
conf_check(&t, value == expected, "value differs from expected");
conf_end(&t);                      /* prints AAR-CONF C-AREA.1 PASS|FAIL ... */
...
return conf_finish("C-AREA");      /* prints AAR-CONF-END, returns 0 or 10 */
```

The runner starts the payload with `argv` = the file name, `alpha`, `beta gamma`,
`conf:peer=1` and some `info:<key>=<n>` words that carry the client's `AARInfo`
(groups, platform id, message capacity, stall limit, stop grace, argument limits).
It serves the payload with `aar_serve` and a console of its own that captures the
text, and relays every `AAR-CONF` line. It fails every id that the catalogue says
the payload prints and that did not arrive (judged by `payload`, impl `yes`, group
declared, profile matching). A payload that crashed, was refused or hung therefore
cannot pass by silence. A payload must print the end line last; the runner checks
that the counts in it match the lines, and that the exit code read through
`AARStatus` is 0 when nothing failed and 10 otherwise (C-LIFE.3).

A payload asks the runner for help by sending a 32-byte message with an ASCII
keyword. The core handles `CONF-STOP-NOW` (`payloads/conf_proto.h`); areas add
their own keywords and handlers in `payloads/conf_<area>.h` and
`runner/r_<area>.c`. When a test needs the runner and there is none
(`conf:peer=1` is missing in a run by hand, the host runner or the qemu loader), it
prints `SKIP host: <reason>`. See [CONTRIBUTING.md](CONTRIBUTING.md) for the peer
interface.

## Adding tests

Use [CONTRIBUTING.md](CONTRIBUTING.md) to add a payload test, a runner-judged
test or an operator procedure. Add its row to [TESTS.md](TESTS.md) and run
`python3 conformance/tools/conf_catalogue.py check` to check the catalogue
against the sources.
