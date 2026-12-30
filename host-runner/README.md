# aar-host

`libaar-host` runs a native build of an AAR app using SDL2. It builds from
the app's source and does not load an Arm ELF. The app includes `aar/app.h`,
defines `aar_main`, and links this
library. The library provides `main()`, libaar's own `aar_*` and `gl*` wrappers
(`libaar/src/aar.c` and `gl.c`, which need no libc), the `aar_alloc` and
`aar_free` of the libc flavor, and an `aar_api` table with the groups listed
below. It does not link the Arm `crt0`, `syscalls.c` or `freestanding.c`. It
always links the host C library, so `AAR_FREESTANDING` has no effect on the
runner: an app that calls `malloc` runs on the host but fails to link for a
target in freestanding mode. `freestanding_unit` compiles libaar's `aar.c` and
`gl.c` with the macro set, and its `freestanding.c` by inclusion, to test the
wrappers over a fake table and the `mem*` routines.

The runner advertises `AAR_GROUP_DISPLAY`, `AAR_GROUP_INPUT`,
`AAR_GROUP_AUDIO`, `AAR_GROUP_SERVICES` and `AAR_GROUP_NET` in `aar_api.groups`
and `aar_info.groups`. It adds `AAR_GROUP_GL` when it can create an OpenGL
compatibility context (see [GL](#gl)). Otherwise `gl_bind`, `gl_swap` and
`gl_unbind` are NULL, `aar_gl_bind` returns NULL, and the `gl*` wrappers do
nothing. Unavailable services return `AAR_E_NOSYS` (see [Services](#services)).
Network calls return `AAR_E_ACCES` until you enable them with `--net`
(see [Network](#network)). It adds `AAR_GROUP_CODEGEN` when the host can map
code regions (see [Code generation](#code-generation)) and `AAR_GROUP_BLOCK`
with `--block-dir` (see [Block storage](#block-storage)); without them their
slots are NULL.

For a game, use this runner to exercise the frame loop, input mappings,
PCM generation and GL code. Check pacing, controller ports and rendered
pixels again on the target. For a tool or productivity app, exercise file
and console workflows and the fallback when native menus or requesters are
unavailable. The SDL window cannot test the Amiga dialogs or menu events.
This runner does not qualify a target for
[AAR conformance](../conformance/README.md#what-passing-means).

## Build

Linux (CI uses this):

```sh
sudo apt-get install cmake libsdl2-dev python3
# for the GL tests: Mesa (llvmpipe) for EGL and GLX, and a virtual X server
sudo apt-get install libegl1 libegl-mesa0 libgl1 libgl1-mesa-dri libglx-mesa0 \
  xvfb xauth
cmake -S host-runner -B build-host
cmake --build build-host
ctest --test-dir build-host --output-on-failure
```

macOS: `brew install cmake sdl2 pkg-config python3`, then the same cmake
commands. Windows: install SDL2 and a GCC or Clang toolchain (MSYS2 MinGW, for
example), then the same commands. The sources avoid POSIX-only calls without a
Windows fallback. CI itself is Ubuntu only. MSVC is not supported, because
libaar's `aar.c` uses the GCC atomic builtins.

A third-party app in its own CMake project:

```cmake
add_subdirectory(path/to/aar/host-runner)
aar_host_executable(myapp SOURCES myapp.c)
```

`myapp.c` defines `aar_main`. Do not define `main`. `AAR_NOTE` expands to
nothing on non-Arm hosts. Define `AAR_HOST` when building a native app for
an Arm host, so that its `AAR_NOTE` also expands to nothing.

CTest runs the native templates, marked conformance payloads, GL tests,
contract fixtures and unit tests listed in [CMakeLists.txt](CMakeLists.txt).
The Python drivers default to SDL's dummy video and audio drivers. GL
tests that need a context use `--headless` with SDL's offscreen driver
(EGL, with Mesa llvmpipe if needed), or a real window for `glwindow`.
On Linux, `glwindow` uses `xvfb-run` when no display is available. If a
required context is unavailable, the test exits 77 and CTest reports a
skip. Set `AAR_TEST_REQUIRE_GL=1` to make that a failure.

CTest registers a payload when both `conformance/payloads/conf_<area>.host`
and the matching C source exist. The test runs with `--headless`. Add a
`Runner options: <options>` line to the marker to supply more runner
options. For example, `conf_net.host` adds `--net`. A marker cannot make
block stores, so `conf_block` runs without them and skips its store tests;
`conf_block_stores` runs it again with a `--block-dir` of two stores it
creates and the app arguments `conf:block=rw.img` and `conf:block-ro=ro.img`.

## Run

```text
./pixels --root . --scale 2
./filter --root "$PWD" -- in.bin out.bin
./console -- one
./pixels --headless --frames 2 --dump-front frame.bin
./mgl-conformance --scale 2
./mgl-conformance --headless --dump-front frame.bin
./mgl-conformance --no-gl
```

`argv[0]` passed to `aar_main` is this program's name. Arguments after the
runner options, or after `--`, are the app's arguments.

## Options

| Option | Meaning |
| --- | --- |
| `--root DIR` | Root for relative app paths. Default `.`. |
| `--env DIR` | Serve `aar_env_get` from the files of `DIR`, one file per variable, as `ENV:` holds them. Without it the call reads the environment of the runner. |
| `--abs` | Allow a path that contains `:`. The root check does not apply. |
| `--scale N` | Window scale, 1..8. The surface stays at the app's size. A GL window ignores it. |
| `--headless` | No visible window. SDL's dummy audio driver, and the offscreen video driver when GL is wanted (see "GL"), else the dummy video driver. |
| `--no-gl` | Leave the GL group out, as on a host without GL. |
| `--net` | Allow the network calls. Without it every `aar_net_*` call returns `AAR_E_ACCES`. |
| `--block-dir DIR` | Offer the block group, with the files of `DIR` as block stores (see [Block storage](#block-storage)). The runner exits with code 10 when it cannot read `DIR`. |
| `--no-async-files` | Take a ticket for `aar_file_read_async` and `aar_file_write_async` and complete it with `AAR_E_NOSYS`, as a client without nonblocking file I/O does. Use it to test an app's synchronous fallback. |
| `--frames N` | Set the stop flag after N presented frames. |
| `--input FILE` | Scripted input events, injected before `aar_main`. |
| `--audio-null` | Consume PCM on `aar_yield` instead of opening SDL audio. |
| `--audio-frames N` | Stop after N consumed PCM frames. |
| `--audio-dump FILE` | Write consumed S16LE stereo frames (`--audio-null`). |
| `--msg-script FILE` | Inject host-to-app messages. |
| `--msg-out FILE` | Record app-to-host messages as 64 hex digits per line. |
| `--dump-front FILE` | Write the last presented surface, raw bytes, `pitch * height`. |
| `--help` | Print the option list. |

Runner paths (`--root`, scripts, dumps) are host paths. App paths go through
the file API. The environment variable `AAR_HOST_SELFTEST=1` runs the runner's
own conversion, input and SHA-256 self-tests instead of the app.

On exit the runner prints `aar-host: exit=<code> flips=<n> audio_frames=<n>`
to stderr.

### Input script

```text
# comment
key down 0x22 8
key up 34
mouse 2 -1 1
mouse 40 20 0x8000
mousebtn 1 down
joy 1 -1 0 1
break 4
wheel 1 -2 8
text 0x20ac
active 1
close
lowmem
resize 320 240
stop
```

`key` takes an Amiga raw code and optional qualifier bits. `mouse` takes the
buttons word as it is, so `0x8000` (`AAR_MOUSE_ABSOLUTE`) makes `dx` and `dy` a
position. `break` is `AAR_EV_BREAK` (`4`, `5`, `6` for Ctrl-D/E/F). `wheel`,
`text`, `active` and `close` enqueue `AAR_EV_WHEEL`, `AAR_EV_TEXT`,
`AAR_EV_ACTIVE` and `AAR_EV_CLOSE_REQUEST`, and `resize` enqueues
`AAR_EV_RESIZE`. `stop` sets the stop flag and latches `AAR_EV_STOP`. `lowmem`
latches an `AAR_EV_LOW_MEMORY` at once, for an app that does not exhaust the
heap. `text`, `close` and `resize` reach the app only while its display has the
cap for them (`AAR_DISPCAP_TEXT_INPUT`, `AAR_DISPCAP_CLOSE_REQUEST`,
`AAR_DISPCAP_RESIZE`), as the events of the window do. The script is queued
before `aar_main` runs, so an app that polls before it opens the display loses
those events.

### Message script

Without `--msg-script`, `aar_msg_send` loops back into the queue
`aar_msg_poll` reads. With a script, lines are host-to-app messages and sends
are recorded instead of fed back. A line is 64 hex digits, a quoted string
padded with NULs to 32 bytes, or `stop`. `stop` requests stop once every
injected message has been sent back. Both queues hold `AAR_MSG_CAPACITY` (63)
messages, the capacity of a 64-slot queue with one slot kept free, and
`aar_info.msg_capacity` says so; a full send returns `AAR_E_BUSY`.

`aar_msg_wait` returns `AAR_OK` at once when a message is queued, and
`AAR_E_TIMEDOUT` when its timeout passes. It sleeps in 1 ms slices and keeps
pumping the runner, and SIGTERM, Ctrl-C, or a window close ends it with
`AAR_E_IO`. A queued message is reported before a stop. In loopback mode only
the app's own sends queue messages, so a wait on an empty queue runs to its
timeout.

## Keys

SDL scancodes become Amiga raw codes. Key-up is `AAR_EV_KEY_UP`; the up bit is
not stored in `code`. Qualifiers are Amiga `IEQUALIFIER` bits in `buttons`:
left/right shift `0x0001`/`0x0002`, caps `0x0004`, control `0x0008`, left/right
alt `0x0010`/`0x0020`, left/right Amiga (GUI) `0x0040`/`0x0080`, numeric pad
`0x0100`, repeat `0x0200`.

Ctrl-D/E/F (raw `0x22`/`0x12`/`0x23`) also enqueue `AAR_EV_BREAK` with codes
`4`/`5`/`6`, on key-down only. Ctrl-C sets the stop flag and latches one
`AAR_EV_STOP`. A window close does the same unless the display has
`AAR_DISPCAP_CLOSE_REQUEST` (see [window events](#mouse-wheel-text-and-window-events)).
Unmapped scancodes are ignored. The queue holds 256 ordinary events and drops
the newest when full, except mouse motion, which is merged. `AAR_EV_STOP` and
`AAR_EV_LOW_MEMORY` are separate latches: a full queue cannot drop them, and
`aar_event_poll` delivers them before queued input. It never blocks.

| SDL | Raw | SDL | Raw |
| --- | --- | --- | --- |
| `` ` `` | `0x00` | A S D F G H J K L | `0x20`–`0x28` |
| 1–0 | `0x01`–`0x0A` | `;` `'` | `0x29` `0x2A` |
| `-` `=` `\` | `0x0B` `0x0C` `0x0D` | ISO `\` | `0x30` |
| keypad 0 | `0x0F` | Z–M | `0x31`–`0x37` |
| Q–P | `0x10`–`0x19` | `,` `.` `/` | `0x38`–`0x3A` |
| `[` `]` | `0x1A` `0x1B` | keypad `.` 7 8 9 | `0x3C`–`0x3F` |
| keypad 1 2 3 | `0x1D`–`0x1F` | space backspace tab | `0x40`–`0x42` |
| keypad 4 5 6 | `0x2D`–`0x2F` | keypad enter, return, esc, del | `0x43`–`0x46` |
| arrows up down right left | `0x4C`–`0x4F` | F1–F10 | `0x50`–`0x59` |
| keypad `-` `/` `*` `+` | `0x4A` `0x5C` `0x5D` `0x5E` | shifts, caps, ctrl, alts, GUI | `0x60`–`0x67` |

Both Control keys are raw `0x63`.

## Mouse, wheel, text and window events

Mouse button codes are 1, 2, 3 for left, right, middle. `buttons` holds the
state of all three (bits 0, 1, 2), and `code` is 0 for a motion. Motion is
deltas in window pixels. With `AAR_DISPLAY_POINTER_ABS` granted every mouse
event, a button change too, carries `AAR_MOUSE_ABSOLUTE` in `buttons`, and `dx`
and `dy` are the position in surface pixels: the window position divided by
`--scale` and rounded down, or with `AAR_DISPLAY_SCALE` the position SDL
reports for the logical size. The position can lie outside the surface, with a
button held or not, and a motion event reports it even when the pointer did not
move.

When 256 events are queued, relative motion deltas accumulate in one
pending event (saturating at the `int16_t` range). For absolute motion,
that pending event keeps the last position. It joins the queue as soon as
the app takes an event. A button change or other ordinary event that finds
the queue full is dropped. Later events cannot overtake the pending motion.

`AAR_EV_WHEEL` is sent for `SDL_MOUSEWHEEL` and needs no flag: `dx` is positive
to the right and `dy` positive towards the user, which undoes SDL's direction
and its flipped direction, and `buttons` holds the qualifiers. `AAR_EV_TEXT` is
sent with `AAR_DISPCAP_TEXT_INPUT`: the UTF-8 of `SDL_TEXTINPUT` becomes one
event per code point, and a code point above U+FFFF or a byte sequence that is
not UTF-8 is dropped. The raw key events are still sent. The runner starts SDL
text input when the cap is granted and stops it when not.

`AAR_EV_ACTIVE` is sent when the window of the display gains or loses input
focus, once per change, and `AAR_DISPINFO_ACTIVE` reports the state. A hidden
headless window never has focus. With `AAR_DISPCAP_CLOSE_REQUEST` the close
of the window is `AAR_EV_CLOSE_REQUEST` and does not stop the app (the
`SDL_QUIT` that SDL sends after the last window closes is swallowed); Ctrl-C
and SIGTERM stop it as before. `AAR_EV_RESIZE` is described under "Display".

SDL game controllers are the joystick ports 2 and up, in the order they are
opened, up to four, with hot plug. The d-pad gives `dx` and `dy`, or else the
left stick with a dead zone of half its range. `buttons`: A is
`AAR_JOY_BUTTON1`, B `AAR_JOY_BUTTON2`, X `AAR_JOY_BUTTON3`, Y
`AAR_JOY_BUTTON4`, start `AAR_JOY_PLAY`, the right shoulder `AAR_JOY_FORWARD`
and the left shoulder `AAR_JOY_REVERSE`. An event is sent for each change of
the state, and a controller that is unplugged with a button held sends a
neutral state. A raw SDL joystick that is not a game controller keeps the older
mapping: joystick 0 is Amiga port 1 (the game port), joystick 1 is port 0,
`dx`/`dy` are `-1`, `0`, or `1`, and fire is button 0 in `buttons` bit 0.

SDL controllers test the app's input handling. On AmigaOS, the client can
read physical CD32 pads on ports 0 and 1 when the user opts in with
`CD32=<ports>` in `aar-run`. Test on those ports if the app depends on their
mapping, and check Amiga keyboard and mouse behavior there as well.

## Differences from a target

### Info

`aar_get_info` reports `profile` from the data model of the host
(A64 on a 64-bit host, A32 on a 32-bit one), `platform_id` 0
(`AAR_PLATFORM_NONE`), `AAR_INFOF_SHARED_COHERENT`, a 1 MiB heap granule, a
4 KiB shared granule, `msg_capacity` 63, a 1 ms sleep granule, a stall limit
of 10000 ms (the minimum, though the runner has no watchdog), a stop grace of
0 (the runner never forces a stop), no CPU features, a shared limit of 16 MiB
and 16 files and 16 sockets. With the code generation group `code_limit` is
8 MiB, the private limit, and `code_used` counts the live code regions.
`time_resolution_ns` is the tick of SDL's performance counter (1 on Linux,
where it counts nanoseconds; 100 on a Windows host with a 10 MHz counter),
`time_call_ns` is 0 because the runner does not measure it, and `app_cores`
is 1. `aar_ext` returns NULL for every extension.

### Time

Headless vsync does not wait for a 50/60 Hz blank. A windowed
renderer uses SDL vsync when the driver provides it. `aar_sleep_us` is
host-clock sleep, not a platform tick.

`aar_time_unix_us` reads the host's wall clock (`clock_gettime` with
`CLOCK_REALTIME`, `GetSystemTimeAsFileTime` on Windows), in microseconds
since 1970 UTC. It can change when the system clock is adjusted. Use
`aar_time_us` for elapsed time.

### Random bytes

`aar_random_bytes` returns bytes from the operating system's generator:
`getentropy`, or `BCryptGenRandom` on Windows.

### Log

`aar_log` is printed immediately, truncated to `AAR_LOG_MAX`, with
a line end added. There is no rate limit.

### Display

Pitch is `width * bytes per pixel`; apps must use
`surface.pitch`. Layouts: RGB565 is `AAR_LAYOUT_RGB565_BE`, 32-bit is
`AAR_LAYOUT_BGRA8888`, 8-bit is `AAR_LAYOUT_CLUT8`. Palette entries are
`0x00RRGGBB`. There is one display, up to `AAR_DISPLAY_MAX_DIM` square. The
surface grants `AAR_DISPCAP_ASYNC`, `AAR_DISPCAP_CLUT8` and
`AAR_DISPCAP_PRESENT_FEEDBACK`.
`AAR_DISPLAY_LATEST` is granted (`AAR_DISPCAP_LATEST`) and uses three
buffers. A flip replaces the pending frame, counts it in
`aar_display_latest_dropped`, and `aar_display_flip_idle` stays 1. Without
it an async flip stays pending until `aar_yield` or `aar_display_vsync`, and
a flip or a refresh in the meantime is `AAR_E_BUSY`. `aar_display_flip_idle`
and `aar_display_vsync` without a display are `AAR_E_INVAL`.

The host shows the surface in an SDL window, so `AAR_DISPLAY_WINDOW` is
granted whenever it is asked for. The other flags of API 0.6 are granted as
asked, except that `AAR_DISPLAY_RESIZABLE` needs `AAR_DISPLAY_WINDOW`. A flag
bit above `AAR_DISPLAY_PALETTE_SYNC` is `AAR_E_INVAL`.

An `AAR_DISPLAY_WINDOW` surface grants `AAR_DISPCAP_RENDER_AHEAD` without
`AAR_DISPLAY_LATEST`, `AAR_DISPLAY_SCALE` or a `--scale` above 1. After
`aar_display_flip_async` or an `AAR_PRESENT_ASYNC` present succeeds, the app
can draw the next frame into the old `front`. Leave the submitted `back`
untouched. Wait for idle and refresh before submitting again or resizing.
If the refreshed `back` is not the page you drew into, redraw the frame.
Use this only for software pixels. While GL is bound, refresh and resize
omit the cap.

`AAR_DISPLAY_PALETTE_SYNC` is granted (`AAR_DISPCAP_PALETTE_SYNC`) when asked
for. The runner then keeps `aar_display_set_palette` changes until the next
flip or present and converts that frame, and the frames after it, with them.
After an async flip, a change belongs to the flip after it, even while the
first frame is still pending. In latest mode a frame that replaces a pending
one also takes that frame's changes. Without the flag a change applies to the
next frame the runner converts, which can be a frame flipped before the
change. Tests can read the palette that converts shown frames with
`aar_host_display_palette` from `aar_host.h`.

The SDL window has no native Amiga menu strip. `aar_display_set_menu`
returns `AAR_E_NOSYS`, and the input script cannot generate `AAR_EV_MENU`.
Check keyboard and mouse controls here. Test native menu installation,
selections and shortcuts on a target with the built-in public window.

`AAR_DISPLAY_RESIZABLE` makes the window resizable. When SDL reports a new
window size the app gets `AAR_EV_RESIZE`, with the size divided by `--scale`
(at least 1, at most `AAR_DISPLAY_MAX_DIM`). The event is sent once per size:
not for the size the app last set or was last told, so the resize that
`aar_display_resize` itself makes is silent. `aar_display_resize` allocates
new zeroed buffers, makes the window the surface size times `--scale`, and
keeps showing the old frame (and keeps it for `--dump-front`) until the next
flip. A pending flip is `AAR_E_BUSY`. In latest mode a pending frame of the old
size is dropped. An allocation that fails is `AAR_E_NOMEM`.

`AAR_DISPLAY_SCALE` calls `SDL_RenderSetLogicalSize` with the surface size, so
the frame fills the window and keeps its aspect ratio, with bars at the sides.
A GL window is not scaled. `aar_display_get_info` reports
`AAR_DISPINFO_SCALED` for a software window that is scaled by the flag or by
`--scale`, and not for a GL window.

`aar_display_get_info` reports the surface size, `AAR_DISPINFO_WINDOW` always,
`AAR_DISPINFO_ACTIVE` while the window has focus, the desktop size of the
window's display as the screen, and its refresh rate in millihertz. SDL gives
whole hertz, so the rate is a multiple of 1000, and 0 when the video driver does
not know one. SDL's offscreen driver (`--headless` with GL) has none; its dummy
driver (`--headless --no-gl`) says 60 Hz.

`aar_display_modes` lists the SDL display modes of the window's display (of the
first display while none is open), without duplicates, each for all three
formats. The desktop mode is the preferred one (`AAR_MODEF_PREFERRED`) and is
added when SDL's list lacks it. `aar_display_set_title` calls
`SDL_SetWindowTitle` and the title stays when a bind replaces the window.

`aar_display_pointer` sets the process-wide SDL cursor. It hides the
cursor with `SDL_ShowCursor(SDL_DISABLE)` or uses SDL's wait-arrow cursor
for busy. A driver without system cursors, such as the dummy one, accepts
the call and shows nothing. SDL copies the ARGB pixels for a custom
cursor. Closing the display restores the default cursor.

`aar_display_wait_vblank` is an estimate from the clock. The runner takes the
refresh rate of the display and treats the multiples of its period after the
last presented frame (after the open, before the first) as the blanks. The
call returns at the next one, or after the timeout with `AAR_E_TIMEDOUT` when
that comes first, and then completes a pending async flip as `aar_yield`
does. It is not synchronised to the hardware, and it is `AAR_E_NOSYS` where the
display has no known rate. `aar_display_last_present_us` records the last
successful presentation acknowledgement, and is 0 before the first one after
an open. Replacement, cancellation and detected backend failure do not change it
or count toward `--frames`.

`aar_display_present(id, flags, &frame_id)` opts one frame into feedback.
`flags=0` is a synchronous pixel flip; `AAR_PRESENT_ASYNC` uses ordinary async
flipping, including LATEST when granted; `AAR_PRESENT_GL` swaps a bound GL
surface. Pixel tracking is not available while GL is bound. The results share
one bounded queue per app. When it fills, a tracked submission returns
`AAR_E_BUSY` without committing or replacing a frame; ordinary flips and swaps
do not use the queue.

`aar_display_present_poll` does not pump SDL. It returns one terminal result per
accepted ID, including if a tracked LATEST frame is replaced by an untracked
flip. A pending frame that can no longer be shown is cancelled, for example
on close, stop, a resize in LATEST mode or a successful bind replacing the
software renderer. Unread results can be polled after close and IDs are not
recycled on reopen. The terminal timestamp uses `aar_time_us()`: an
acknowledgement means handoff to SDL's renderer or GL swap, or to the runner's
image sink for headless software. It is not a measurement of physical scanout,
refresh or vblank.

### GL

The group is present when the runner finds an OpenGL compatibility context with
a depth buffer of at least 16 bits and every GL 1.1 entry point of the table,
which spec 8.5 asks of a platform that sets `AAR_GROUP_GL`. It looks once at
startup, with a hidden window and a throwaway context, and says why on stderr
when it finds none. The dummy video driver cannot make a context and gets no
message. `--no-gl` skips the look and keeps the group out.

A surface has a software window or a GL window. The software window shows the
converted surface through an SDL renderer. `aar_gl_bind(id)` needs the open
surface: another id, a second bind before `aar_gl_unbind`, and a context that
cannot be made all return NULL. A bind destroys the software window, opens a
window with an OpenGL pixel format at the same position, and creates the
context. The window has the size of the surface, so `--scale` does not apply
while GL is bound: an app's `glViewport` is in surface pixels. The pixel format
is RGB with no alpha, double buffered, with 24 bits of depth and 8 of stencil,
or else 24 of depth, or else 16. `aar_gl_unbind` deletes the context, makes the
software window again and shows the surface. `aar_display_close` with a context
bound releases it first. The window changes in a bind and an unbind, so it may
flicker.

`aar_gl_swap` and tracked GL presents call `SDL_GL_SwapWindow` and acknowledge
a successful handoff on return. The swap keeps the binding's pacing: the runner
requests a swap interval of one with a window and zero headless.
It then runs the host pump, so window input and a close request reach an app
whose loop only swaps, polls events and checks `aar_should_stop`. After a stop
the swap presents nothing.
GL draws into the window, and the surface's own buffers are left as the app set
them. With `--dump-front` a swap captures the back buffer before the handoff and
stores it on success in the surface layout (RGB565 or BGRA8888; CLUT8 is not
written), so that the dump and `aar_display_refresh` show the GL frame.
That costs a readback per frame, so it is off otherwise.

`aar_display_resize` with a context bound: when the window already has the new
size, as after the user dragged it, the context stays on that window. Otherwise
the runner makes a window with the same pixel format at the new size, makes
the context current on it, and destroys the old one. The context keeps its
textures and state. A new window is needed because SDL's offscreen driver does
not resize the framebuffer of an existing window. The window may flicker, and
`glViewport` is up to the app after the resize. A bind or an unbind after a
resize makes its window at the new size.

The table has `version` `AAR_GL_VERSION_11` and the full `size`. A slot
points at a wrapper in the runner and not at the host function, because the
calling convention of the host's GL is not the app's (stdcall on 32-bit
Windows), and a slot whose entry the host lacks can stay NULL. The wrappers
are in `src/hostgl.c`, listed in two macros, one for the entry points a GL 1.1
host must have and one for optional ones; a slot that `aar/gl.h` appends is one
line in one of them, and a build check fails until it is there.

GLU is not linked. `Perspective` calls the host's `glFrustum`.
`Build2DMipmaps` takes `GL_TEXTURE_2D`, `GL_UNSIGNED_BYTE` and the formats
`GL_RGBA`, `GL_RGB`, `GL_LUMINANCE_ALPHA`, `GL_LUMINANCE` and `GL_ALPHA`. It
scales a size that is not a power of two to the power of two that GLU picks,
builds the levels with a box filter, uploads them, and returns 0, or `100900`
(enum), `100901` (size) or `100902` (memory) without touching GL. It honours
the unpack alignment, row length and skip settings. `ClientActiveTextureARB`
uses `glClientActiveTextureARB` or else `glClientActiveTexture`, and
`LockArrays` and `UnlockArrays` use the EXT entry points. When the host has
none of them the slot is NULL and the `gl*` wrapper of libaar does nothing.

`--headless` picks SDL's offscreen video driver, which makes contexts through
EGL. Mesa's llvmpipe is enough, so a machine without a GPU or a display can run
a GL app. No SDL renderer is made for the hidden window, because nothing would
show it. When the offscreen driver or EGL is missing, the runner says so on
stderr, falls back to the dummy video driver, and the GL group is absent. Many
SDL builds for Windows and macOS have no EGL in the offscreen driver, so there
GL needs a window.

SDL uses the host's OpenGL implementation. It can accept enums, formats
and texture sizes that the target renderer rejects. The runner has no
mode that restricts it to the target's capabilities. The
[MiniGL matrix](../templates/mgl-conformance-README.md) compares pixels
against the results of the OpenGL texture functions, and against MiniGL's
choice for `GL_DECAL` on the formats for which OpenGL leaves the result
undefined.
The probe reports differences and exits 1 if any case fails. `glconf`
checks only the groups its checker selects for their specified results.

For raster positions, bitmaps, pixel uploads and display lists, check that
the GL table covers each optional slot you use and that its pointer is
non-NULL. `glpixels` runs the
[strict raster and display-list fixture](../conformance/README.md#raster-and-display-list-fixture)
on the host. Run the same fixture on the intended renderer before relying
on those calls. Passing on the host does not establish target support or
matching pixels.

The host also exposes differences in the other direction. Mesa's `glGenLists`
reserves names with dummy display lists that its `glIsList` counts as
defined. The runner forwards the native result. C-GL.23 starts with a deleted
name so it can check the undefined, defined, and deleted states independently
of the driver's reservation behavior.

### Audio

The runner uses an 8192-frame S16LE stereo ring and grants the requested
rate: 22050, 44100 or 48000 Hz. `aar_audio_get_stats` counts an underrun
when the SDL callback cannot fill its buffer from the ring. `--audio-null`
drains queued frames when the runner pumps, without real-time pacing or
underrun counting. Use it to compare PCM output, not to measure playback.

The ring follows [spec section 8.4](../spec/aar.md#84-audio-aar_group_audio)
and lives in process memory shared with the SDL callback. Read `rate` and
`frames` from the returned `aar_audio`: a target may grant a different
supported rate or refuse an optional rate, and the ring size can differ.
Check timing and underruns on the target with the intended audio route.
The host runner does not exercise AHI or a card's mixer.

### Shared buffers

`aar_shared_alloc` takes ordinary process memory under
a 16 MiB limit, in 4 KiB granules, and at most 64 app blocks. The memory is
zeroed. `haddr` is a synthetic token from a 32-bit space that starts at
`0x033F0000`, aligned to the block's alignment; the lowest free range is
reused after a free. The token is not an address in the process.
`aar_host_shared_resolve(haddr, offset, bytes, &p)` (header `aar_host.h`)
turns it back into the memory, as the client side of a real platform would.
The host is coherent, so `aar_publish` and `aar_acquire` are fences and
`AAR_SHAREDF_COHERENT` is set. An alignment is rounded up to the granule and
must then be a power of two.

The resolver lets a native test look up a token; the runner has no separate
`aar.library` client to map and retire views. Test the publish, unmap,
acknowledge and free sequence on the target, as
[C-SHARED.29](../conformance/TESTS.md#c-shared-shared-buffers-and-visibility-sections-42-43-95-103-105)
does.

### Files

Relative app paths are resolved from `--root`. An AmigaDOS parent step
(a leading `/` or an extra `/` between components) or `..` cannot step
above that root. A path containing `:` returns `AAR_E_ACCES` unless
`--abs` passes it as a native path. Host paths do not emulate AmigaDOS
volumes or assigns. The root check is lexical and does not confine
symlinks or junctions, so use trusted apps and test directories.

`aar_map_file` reads at most 16 MiB into a runtime-owned shared block,
which counts against the shared limit. A larger file gives `AAR_E_NOSPC`
and an empty file gives `AAR_E_NOMEM`. `aar_file_list_next` uses the native
directory enumeration. On POSIX it classifies entries through the open
directory with `fstatat`, so classification still works if that directory
or a parent is renamed. On Windows it uses the attributes from
`FindFirstFile` and `FindNextFile`.

The async file calls use a background SDL worker on the same stream
as the synchronous calls. Submission copies writes into private staging memory;
collection copies back only the bytes read. These calls never wait for disk I/O,
though staging costs memory and a copy proportional to the transfer. Zero-byte
requests use neither staging nor the worker.

One ticket can be outstanding. Operations on its file id return `AAR_E_BUSY`
until collection. If a stop arrives before the worker reports a result, the
ticket can be collected with `AAR_E_IO` and zero confirmed bytes. The app can
then reuse its buffer, but the file id stays busy until the worker releases
the stream; file contents or position may still change in the meantime. New
async submissions after a stop are refused with `AAR_E_IO`. Runner shutdown
waits for any outstanding native operation before closing the streams. As with
synchronous writes, success means the bytes were accepted by stdio, not that
they are durable on disk.

The path-based calls added in API 0.6 resolve paths as `aar_file_open` does.
After a stop request, `aar_file_delete`, `aar_file_rename`, `aar_dir_create`,
`aar_file_set_date`, `aar_file_set_protect` and `aar_file_truncate` return
`AAR_E_ACCES`. A synchronous `aar_file_open` or `aar_file_write` can still
complete (spec 3.7).

`aar_file_get_comment` and `aar_file_set_comment` return `AAR_E_NOSYS`
without writing anything. The runner does not store AmigaDOS comments in
extended attributes or side files. Conformance rows C-FILE.53 and C-FILE.55
accept that result.

`aar_file_request` and `aar_requester` return `AAR_E_NOSYS`. Use the host
runner to test your fallback, such as taking a file path as an argument.
Use `aar-run` on AmigaOS to test the native file chooser and message dialog.

`aar_file_delete` is `unlink` or `rmdir`. A directory that is not empty is
`AAR_E_EXIST`. An object in use is `AAR_E_BUSY`, as a locked object is on
AmigaDOS: a file or directory that an open id holds, or a directory that an
open listing reads. The check is by identity (device and inode, or volume and
file index on Windows), so a hard link to the file counts, and the listing of
a parent directory does not hold a child. A delete-protected object is
`AAR_E_ACCES`.
`aar_file_rename` is `rename`, or `MoveFileEx` on Windows. Two paths that name
the same object (the same device and inode, so a hard link counts, or the same
file index on Windows) are `AAR_OK` and nothing changes, with or without the
flag. An existing other target is `AAR_E_EXIST` without `AAR_RENAME_REPLACE`;
the runner checks before the rename, so another process can create the target
between the check and the rename. With the flag a file can replace a file.
For a target other than a symbolic link, delete protection gives `AAR_E_ACCES`
and an in-use target (as for `aar_file_delete`) gives `AAR_E_BUSY`.
On POSIX a directory can replace an empty directory; a file and a directory
cannot replace each other, and replacing a non-empty directory returns
`AAR_E_EXIST`. Moving a directory into itself or moving across file systems
returns `AAR_E_INVAL`. On Windows `MoveFileEx` cannot replace a directory.
Replacing one directory with a different directory returns `AAR_E_NOSYS`
after the protection and in-use checks, leaving both directories unchanged.
`aar_file_set_date` sets the modification time (`utimensat` on POSIX,
`SetFileTime` on Windows) and leaves the access time alone. It refuses a
negative time or one outside the host API's range with `AAR_E_INVAL`. It
reads the time back and answers `AAR_E_INVAL` when the filesystem kept
another value (ext4 ends in 2446, FAT keeps two-second steps); the file then
has that other value. `aar_file_stat` on Windows reads the modification
time as UTC and the full 64-bit size from native file metadata.

`aar_file_truncate` flushes the stream of the id and calls `ftruncate`
(`_chsize_s` on Windows), so it shortens or zero-extends the file and leaves
the position alone. It also clears the stream's end-of-file flag, so a read
after an extension returns the new bytes without a seek.

`aar_get_volume_info` is `statvfs` of the path: the fragment size as
`block_bytes`, the blocks as `total_bytes`, the blocks available to a user as
`free_bytes`, and `AAR_VOLF_READONLY` for a read-only mount
(`GetDiskFreeSpaceEx` on Windows). The path must exist. Use `.` for the root.

POSIX has three owner permission bits where AmigaDOS has eight protection
bits. `aar_stat.protect` and `aar_file_set_protect` map the owner's r, w and x
bits to `AAR_PROT_READ`, `AAR_PROT_WRITE` and `AAR_PROT_EXECUTE` with the sense
of AmigaDOS: a clear permission bit is a set protection bit. A directory has no
`AAR_PROT_EXECUTE`, and its x bit is left alone. `AAR_PROT_DELETE` is reported
when `AAR_PROT_WRITE` is, so a file that cannot be written cannot be deleted
either, whatever the directory allows. A mask that `aar_file_set_protect`
accepts reads back from `aar_file_stat` as it was set. A mask of known bits
that the host cannot store is `AAR_E_NOSYS` before anything changes: one with
`AAR_PROT_ARCHIVE`, `PURE`, `SCRIPT` or `HOLD` (the host has nowhere to keep
them), one where `AAR_PROT_DELETE` and `AAR_PROT_WRITE` differ, and
`AAR_PROT_EXECUTE` for a directory. A bit that no constant names is
`AAR_E_INVAL`. A file made by the host usually has no x bit and so reports
`AAR_PROT_EXECUTE`. On Windows the read-only attribute is `AAR_PROT_WRITE` and
`AAR_PROT_DELETE` together, and nothing else is stored: only a mask of 0 or of
both is accepted, and `aar_file_stat` reports neither `AAR_PROT_READ` nor
`AAR_PROT_EXECUTE`.

### Locale, environment and clipboard

`aar_get_locale_info` reports the UTC offset that the time zone of the host has
now, daylight saving included, in minutes east of UTC, and always sets
`AAR_LOCALEF_OFFSET_KNOWN`. The language is the ISO 639-1 code of `LC_ALL`,
else `LC_MESSAGES`, else `LANG` (on Windows the user locale when none is set),
as an Amiga language name spelled without accents: `english`, `deutsch`,
`francais`, `espanol`, `italiano`, `nederlands`, `svenska`, `dansk`, `norsk`,
`suomi`, `portugues` and `polski`. Any other language, and the `C` and `POSIX`
locales, give an empty string. The country is the vehicle registration code
(what `loc_CountryCode` holds) of the territory part of that name, when it is a
two-letter ISO 3166 code. The runner has a table for the common countries where
the two differ (`DE` is `D`, `AT` `A`, `FR` `F`, `IT` `I`, `ES` `E`, `US`
`USA`, `BE` `B`, `SE` `S`, `NO` `N`, `FI` `FIN`, `PT` `P`, `CA` `CDN`, `AU`
`AUS`, `IE` `IRL`, `LU` `L`, `HU` `H`, `JP` `J`, `RU` `RUS`, `SI` `SLO`, `EE`
`EST`, `IN` `IND`, `CN` `CHN`, `MX` `MEX`, `AR` `RA`, `KR` `ROK`); any other
code is passed through, which is right for `GB`, `CH`, `NL`, `DK`, `PL` and
others, and wrong for the few that the table lacks. A name without a two-letter
territory gives an empty country. The decimal point and group separator are those of the numeric locale
(`LC_ALL`, `LC_NUMERIC`, `LANG`), read with `localeconv` without changing the
locale of the process. A locale that the host does not have, and the `C`
locale, give `.` and an empty separator, and so does a separator that is not
valid UTF-8 or is longer than three bytes.

`aar_env_get` reads the environment of the runner process. With `--env DIR` it
reads the file `DIR/<name>` instead and returns its bytes as they are, as
`ENV:` holds a variable; a `/` in a name is a subdirectory, and the process
environment is not visible. A name that leaves `DIR` (a `..` or empty component,
a leading `/`, a `:` or a `\`) is `AAR_E_ACCES`, and a directory is
`AAR_E_NOENT`. A value that does not fit gives `AAR_E_NOSPC` with the full
length, and the part that fits is copied.

`aar_clip_read` and `aar_clip_write` use the SDL text clipboard, for unit 0 and
`AAR_CLIP_TEXT` only. An empty clipboard is `AAR_E_NOENT`. For another unit or
`AAR_CLIP_IFF`, a read is `AAR_E_NOENT` and a write `AAR_E_NOSYS`; a unit of 256
or more and an unknown type are `AAR_E_INVAL` first. A write ends the text at a
NUL byte, because SDL takes a C string. Without a video subsystem the calls
are `AAR_E_NOSYS`. SDL's dummy and offscreen video drivers keep the text inside
the process.

### Console

`printf` uses the host C library. On a target, newlib routes fd
1 and fd 2 through the console calls. `aar_console_write` writes stdout;
`aar_console_read` reads stdin and returns `AAR_OK` with zero bytes at end
of input.

### Heap

`aar_heap_grow` and `aar_heap_shrink` commit and release whole 1 MiB granules
inside a reserved 8 MiB arena. The range does not move. Growth
past that limit, or when the arena could not be reserved, returns
`AAR_E_NOMEM`. A zero or non-MiB size is `AAR_E_INVAL`. `aar_get_heap_info`
reports the commit, that limit, and the uncommitted remainder as `pool_free`.
`aar_alloc` and `aar_free` use the host `malloc`; an app that uses
`malloc` directly never touches the arena. The arena is the pool for
`AAR_EV_LOW_MEMORY`. The event is queued when the free pool falls below
1 MiB (low-water mark), and again only after it has risen above 2 MiB
(high-water mark). An app that grows the heap until `AAR_E_NOMEM` gets one
event; the input script can also enqueue one. Code regions count against the
same 8 MiB and in `committed`, so heap and code together cannot pass it.

### Code generation

The runner sets `AAR_GROUP_CODEGEN` when, at start, it can map a test region
twice, once writable and once executable, and read back through the second
view what it wrote through the first. The host OS decides:

| Host | `AAR_CODE_DUAL` | `AAR_CODE_RWX` |
| --- | --- | --- |
| Linux | `memfd_create`, mapped twice with `mmap` | one `mmap` with write and execute |
| BSD | `shm_open`, mapped twice with `mmap` | one `mmap` with write and execute |
| macOS | `mach_vm_remap` of a writable allocation, then `mprotect` to read and execute | x86-64: one `mmap`; arm64: `AAR_E_NOSYS` |
| Windows | one section from `CreateFileMapping`, two `MapViewOfFile` views | `VirtualAlloc` with `PAGE_EXECUTE_READWRITE` |

A host whose policy refuses such mappings (an SELinux rule against executable
shared memory, or arbitrary code guard on Windows) runs without the group. An
`AAR_CODE_RWX` mapping the host refuses is `AAR_E_NOSYS`; macOS on arm64
allows writable code only with `MAP_JIT`, which the API does not use. The
macOS paths have not been run in CI.

Regions are whole 1 MiB granules, zeroed, at most eight, and charged to the
private limit. `aar_code_sync` is `__builtin___clear_cache` on the range
(`FlushInstructionCache` on Windows), which does nothing on x86 and cleans and
invalidates by address on Arm. The runner unmaps the regions an app leaves
when it exits. A fault in generated code ends the process, as any fault does
here.

### Block storage

`--block-dir DIR` sets `AAR_GROUP_BLOCK`. A store is a regular file in `DIR`
whose name follows the store name rules (1 to 63 bytes of `A` to `Z`, `a` to
`z`, `0` to `9`, `.`, `_` and `-`, not starting with `.`) and whose size is a
nonzero multiple of 512 bytes. The store has the file's name and size; the
runner lists no other file and opens nothing outside `DIR`. Names match
without regard to ASCII case. Where two files differ only in case, the first
in byte order is the store and the other is not listed. A store is
`AAR_BLOCKF_READONLY` when its file has no owner write permission (the
read-only attribute on Windows) or the runner cannot write it. To make a
store, create a file of the size you want, for example
`truncate -s 64M disk.img`, and `chmod a-w` it to make it read-only.

Sectors are 512 bytes, and one read or write moves at most 256. An app can
have 8 stores open, with ids 0 to 7. A write open excludes any other open of
the store; readers share. Each open holds an advisory lock on the file until
it closes, shared for reading and exclusive for writing (`flock` on POSIX,
`LockFileEx` on Windows), so two runners on one `--block-dir` exclude each
other too, and `AAR_BLOCKF_IN_USE` in `aar_block_list` also shows a store
another runner has open for writing. A program that ignores these locks can
still change the file. On a file system without these locks, both read and
write opens return `AAR_E_IO`. `aar_block_flush` is `fsync`
(`FlushFileBuffers` on Windows), and the runner flushes and closes every
store the app leaves open when it exits.

The async calls move the sectors before they return, so `aar_block_collect`
never returns `AAR_E_BUSY`. The ticket still counts as pending until it is
collected, so a second submission before that is `AAR_E_BUSY`.

### Services

SHA-256 is implemented, including an empty buffer.
`aar_decompress`, `aar_image_open` / `aar_image_decode` / `aar_image_close`,
and `aar_audio_decode_open` / `aar_audio_decode` / `aar_audio_decode_close`
return `AAR_E_NOSYS`, which the services group allows for unavailable codecs.

### Network

The runner advertises `AAR_GROUP_NET` even when networking is disabled.
Without `--net`, every network call returns `AAR_E_ACCES`, as without `NET`
in `aar-run`. With `--net`, apps can connect to and listen on the host network
beyond loopback. The runner uses BSD sockets on Linux and macOS and Winsock
on Windows. IPv6 sockets are IPv6 only; opening one returns `AAR_E_NOSYS` if
the host lacks IPv6 support. The reference Amiga client uses IPv4
`bsdsocket.library` and also returns `AAR_E_NOSYS` for an IPv6 socket. Test
both disabled networking and IPv4 operation if the app can run offline or
on an IPv4-only target.

The runner allows 16 sockets alongside 16 files. A file call on a socket id
or a network call on a file id returns `AAR_E_BADF`. The runner closes sockets
the app leaves open when it exits.

The runner continues to handle input, display and audio during a network
wait. A stop request ends a parked call with `AAR_E_IO`. The runner sets no
extra network deadline. If a connect wait expires, `aar_net_connect` returns
`AAR_E_TIMEDOUT`; the native attempt can still finish, so close the socket to
cancel it.

Socket buffer sizes and address reuse follow the host. For example, Linux
reports larger buffer sizes than requested, and Windows allows some binds to
an in-use port when `AAR_SO_REUSEADDR` is set. On systems without a peer
half-close notification, `aar_net_poll` may only report `AAR_POLL_HUP` after
the app reads the last queued bytes. A stream send can succeed before the
host stack reports a lost connection.

Numeric addresses never go to DNS. Other names use the host resolver and
return addresses in its order, without duplicates. A stopped lookup can
return to the app before the host resolver finishes.

### Isolation and debugging

The app and runner share one process. A bad pointer can crash the process
instead of returning `AAR_E_FAULT`, and the `isolate` template does not run
here. Debug a native build with the host's debugger. The runner does not
load an Arm ELF or implement the target's live debug channel; use
[`aar-run` with GDB](../client/run/README.md#live-gdb) on a supported A32
runtime to debug the target build.
