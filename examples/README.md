# Complete AAR examples

These programs show AAR features in apps that do a job. Most run as ARM apps
through `aar-run` and also as native programs on the
[SDL host runner](../host-runner/README.md). Two add a native Amiga window
that runs an ARM worker: the waveform viewer and the expander. For one call
at a time, see the [templates](../templates/README.md).

## Where each feature is shown

| Feature | Example |
| --- | --- |
| Window, keyboard, mouse and joystick events, resize, close request | Notes, Breakout, Snake |
| Native menus, file and message requesters, clipboard, text events | Notes |
| Software drawing in the granted surface layout, fixed-step game loop | Breakout, Snake, Fire |
| Asynchronous flip and present feedback | Breakout |
| 8-bit palette, latest-frame mode, vertical blank pacing | Fire |
| Platform info, display modes, locale, environment, clock, heap | SysInfo |
| Custom pointer, absolute pointer, wheel | Image viewer |
| PCM ring at the granted rate, audio statistics | Breakout, Snake, Player |
| Asynchronous file reads and writes | File copier, waveform worker, Image viewer, Player |
| Create folder, date, protection, comment, replace by rename | File copier |
| Folder listing and volume space | SysInfo |
| Image and audio decode sessions, decompression, hashing | Image viewer, Player, Expander |
| TCP, UDP, polling, name lookup | Network tail |
| Shared buffers, messages, a native client with its own window | Waveform viewer, Expander |
| GL with client arrays, display lists, fog and lighting | GL scene |
| One program tested with SDL2 and run on AAR | Snake |
| Freestanding, C++, faults, the message queue, GL conformance | [Templates](../templates/README.md) |

## Build and run

The root Makefile builds every example for each profile, and `make check`
runs `aar-check` on each ELF. One app is one target:

```sh
make check-a32-notes      # build/a32/notes.elf
make check-a64-snake      # build/a64/snake.elf
```

Copy the ELFs to the Amiga. From a Shell in their directory:

```text
Stack 32768
C:aar-run notes.elf todo.txt
C:aar-run breakout.elf
```

Use a launcher and runtime that support AAR API 0.7: `AAR_NOTE()` records
`AAR_API_MINOR_APP` of the headers an example is built with, the newest minor
whose calls an app can use (7), and a runtime of minor 6 refuses the image. See the
[aar-run manual](../client/run/README.md#platform-notes) for the ZZ9000
requirements. The two native clients need `m68k-amigaos-gcc`:
`sh examples/waveform/build-viewer.sh` and
`sh examples/expander/build-expander.sh` write `build/m68k/`.

The host runner builds the same apps and tests them:

```sh
cmake -S host-runner -B build-host
cmake --build build-host
ctest --test-dir build-host -R '^(notes|breakout|fire|waveform|sysinfo|filecopy|nettail|snake|imageview|player|expander|glscene)$' --output-on-failure
./build-host/notes -- todo.txt
```

The host runner has files and SHA-256. It has no image, audio or
decompression codec, so those calls answer `AAR_E_NOSYS` there. The apps that
need a codec have a `--check` mode that prints what it could establish.

All programs use the same exit codes: 0 for success, 5 when a stop or a
cancel ended them, 10 for wrong usage or input, 20 for a runtime failure.
Notes is the exception: a stop also ends it with 0.

## Notes

[Source](notes/notes.c). Edit a small text file. If the startup path does not
exist, Notes starts a new document with that name. With no argument, it
starts untitled. It takes Amiga Workbench document arguments: use aar-run
as the default tool of the document's project icon and set its `APP`
ToolType to `notes.elf`. See [Workbench ToolTypes](../client/run/README.md#workbench-tooltypes)
for file roots and permissions. Notes accepts up to 64 KiB of ASCII text,
including tabs and LF or CRLF line endings. It writes LF.

| Key | Action |
| --- | --- |
| Arrows, Backspace, Delete, Enter, Tab | Move, delete or insert a line break or tab |
| Shift+Left/Right | Beginning or end of line |
| F1 | Open |
| F2 | Save |
| F3 | Save As |
| F4 | Copy document |
| F5 | Paste |
| F10 | Quit |

The app shows `aar_display_set_menu`, `aar_file_request`, `aar_requester`,
`AAR_EV_TEXT`, resize and close events, and the AAR clipboard. Typing needs
the `AAR_DISPCAP_TEXT_INPUT` grant. The fallback path prompt accepts ASCII;
press Enter to submit or Esc to cancel. A dirty document asks for
confirmation before Open or Quit.

Save As refuses an existing path. When saving an existing document, Notes
writes a temporary file before moving the original to a backup and
installing the new copy. This sequence is not an atomic replace. Use it for
files that only this editor is changing; it cannot protect against power
loss or concurrent writers.

## Breakout

[Source](breakout/breakout.c). Clear the bricks with the ball and paddle.
Move with Left/Right, A/D or the joystick. Press Space or the fire button to
serve. Press P to pause, R to reset and Escape to quit.

The loop advances the game in fixed time steps and limits catch-up after a
stall. It draws into the software surface and presents the frame. When the
display grants `AAR_DISPCAP_ASYNC` and `AAR_DISPCAP_PRESENT_FEEDBACK`, it
presents with `aar_display_present` and `AAR_PRESENT_ASYNC`, keeps polling
input while `aar_display_flip_idle` reports a pending flip, and refreshes the
buffer mapping only when the buffer can be written again. The status line
shows the outcome of the last completed frame,
`AAR_PRESENT_ACKNOWLEDGED`, `AAR_PRESENT_REPLACED` or
`AAR_PRESENT_UNCONFIRMED`, and how long after its submission the frame was
acknowledged, from the result's `completed_us` and the app's own clock. A
display without these caps gets the blocking flip. Sound effects use the
granted PCM rate, and the game remains playable if audio cannot open. No
external assets are needed.

The window apps share the [pixel and font helpers](common/canvas.h) for the
32-bit surface layouts.

## Fire

[Source](fire/fire.c). `fire` is the classic fire effect on an 8-bit palette
display. It opens 320x240 with `AAR_FMT_CLUT8` and `AAR_DISPLAY_LATEST`, sets
a 109-colour ramp from black through red and yellow to white with
`aar_display_set_palette`, and takes its heat buffer from `aar_alloc`. Each
frame spreads the heat upward and is drawn as palette indices into the back
buffer. Up and Down change the width of the burning row, Space toggles the
burn, Esc quits.

The latest-frame mode lets a flip replace a frame that is still pending.
When the display grants `AAR_DISPCAP_LATEST`, a corner count shows the frames
`aar_display_latest_dropped` has seen. `aar_display_vsync` is a pacing hint
that may do nothing, so the loop also sleeps to hold 60 frames a second. A
display without an 8-bit mode ends the program with exit 20.

`fire --check` opens the display, sets the palette, draws one frame and
prints `fire: layout <n> palette set 109 colours`.

## Snake: one game on SDL2 and on AAR

[examples/sdlport](sdlport/) is the pattern for a program that starts on
SDL2 and is then brought to AAR. `game.c` holds the rules and the drawing
calls and includes nothing that belongs to a platform. `platform.h` is the
small interface a platform provides: start and stop, events polled into
neutral keys, time, sleep, a tone and text drawing. `platform_sdl.c`
implements it with SDL2 and `platform_aar.c` with AAR. `main.c` holds the one
loop both use.

On a PC with SDL2:

```sh
cmake -S examples/sdlport -B build/snake-sdl
cmake --build build/snake-sdl
./build-snake-sdl/snake
```

Test and tune the game there with the usual SDL tools. Then build the same
core as an AAR app:

```sh
make check-a32-snake      # build/a32/snake.elf
```

`aar-run snake.elf` runs it on the Amiga. Arrows or WASD steer, P pauses,
Space restarts after a game over, Esc quits. The AAR backend also runs on
the host runner, so three builds share one game.

`snake --demo` plays a scripted game without waiting on real time and
prints `snake score=2 length=5 steps=360` on every backend. CI builds the
SDL2 and the AAR versions and checks that line. The directory has its own
[README](sdlport/README.md) with both build lines.

## SysInfo

[Source](sysinfo/sysinfo.c). `sysinfo` shows five pages: the platform (API
version, profile, groups, CPU features, limits), the display (modes and the
open display), locale and environment, clock and memory, and the current
folder with its volume space. Keys 1 to 5 or Left and Right change the page.
The wheel or Up and Down scrolls a long page. Esc, Q or the close gadget
quits.

`sysinfo --text [NAME ...]` prints the same report to stdout. Each NAME is an
environment variable added to the locale page.

The pages call `aar_get_info`, `aar_display_modes`, `aar_display_get_info`,
`aar_get_locale_info`, `aar_env_get`, `aar_time_unix_us`, `aar_time_us`,
`aar_heap_range`, `aar_get_heap_info`, `aar_get_volume_info` and the folder
listing of `aar_file_list_open`, `aar_file_list_next` and
`aar_file_list_close`.

## File copier

[Source](filecopy/filecopy.c). `filecopy SOURCE DEST [REPLACE]` copies one
file while a window shows both paths, the bytes done, a progress bar and the
rate. DEST is a file path, an existing folder, or a new folder whose name
ends in `/` or `:`, which the copier creates. An existing destination file
is refused without REPLACE. With REPLACE the copy is written to a temporary
file and renamed over the target.

The copy runs through `aar_file_read_async` and `aar_file_write_async`, one
transfer at a time, with `aar_file_collect` polled between frames. A client
that answers `AAR_E_NOSYS` gets synchronous 16 KiB steps instead, and the
status line says so. The copy keeps the modification time, protection and
comment of the source. It shows `aar_dir_create` too.

Esc cancels and removes the partial destination. Ctrl-C also tries to, but
the client refuses changes after a stop, so the copier then reports the path
of what it left behind.

## Network tail

[Source](nettail/nettail.c). `nettail HOST:PORT` follows the lines of a TCP
service. `nettail --udp [PORT]` listens for UDP datagrams on a port, 9000 by
default. The window lists the lines with local time stamps from
`aar_time_unix_us` and the separators of `aar_get_locale_info`, the sender
of each datagram, a status line and counters. R reconnects or rebinds, C
clears, Esc quits. `--console` prints to stdout without a window.

```text
C:aar-run nettail.elf NET --console 192.168.1.10:9100
C:aar-run nettail.elf NET --udp 9000
```

It calls `aar_net_resolve`, opens a nonblocking `aar_net_socket`, completes
`aar_net_connect` through `aar_net_poll` and `AAR_SO_ERROR`, and uses
`aar_net_recv`, `aar_net_bind` and `aar_net_close`. A poll comes before
every receive, so the window never waits on the network. The network group
is optional in the note. Without permission (`AAR_E_ACCES`) the window says
that the app needs `NET` on aar-run or `--net` on the host runner.

## Image viewer

[Source](imageview/imageview.c). Choose **Project > Open** to select one or
more pictures. The viewer detects PNG, JPEG or WebP from the file header,
so the file name does not need an extension. Left and Right step through
the list and wrap at either end. Space also advances. **Slideshow** sets
manual advance or an interval of 2, 5, 10 or 30 seconds.

**View > Fullscreen** or Tab opens a private screen. Tab or Esc returns to
the window without reloading the picture. The fullscreen view has no
menu bar; the slideshow and navigation keys keep working there. Use the
wheel, `+` / `-` or **View > Zoom In / Zoom Out** to zoom. Fit and Zoom In
can enlarge pictures beyond their original size without stretching them.
A left drag pans when the client provides absolute pointer positions.
`0` fits the picture, F switches between fit and actual size, and Esc
closes the window.

The window requests VSYNC. With `AAR_DISPCAP_RENDER_AHEAD`, the viewer
draws the next frame while the client copies the last one. Otherwise
it waits for each flip before drawing again.

From a Shell, use `imageview [IMAGE ...]` as the app and its arguments, or
open the window without arguments. The Open requester follows the
launcher's file access settings. For a trusted copy of this app, `ABS=YES`
lets it open pictures outside its launch drawer. An older client or
runtime that does not support multiple selection opens one picture at a
time through the requester.

A platform without a decoder answers `AAR_E_NOSYS`. `imageview --check IMAGE`
prints the format and size it found, then the decode result or the reason a
decoder is unavailable.

## Audio player

[Source](player/player.c). `player SONG` plays a FLAC, MP3 or Ogg Vorbis
file. It opens a decode session with `aar_audio_decode_open` and feeds the
file in 32 KiB pieces through asynchronous reads, keeping what the decoder
did not consume. The PCM goes into the audio ring at the rate the decoder
reports; a mono stream is written to both channels. The window shows the
codec, rate, channels, time played and the underrun count from
`aar_audio_get_stats`. Space pauses the feed and Esc quits. The player ends
when the decoder is done and the ring is empty. A consumer that plays in
periods can leave the last partial period queued (the ZZ9000 leaves 508
frames), so the player also ends half a second after the queue stops
shrinking.

`player --check SONG` decodes the whole file without audio and prints the
codec, rate, channels, frames and bytes consumed. A platform without a
decoder answers `AAR_E_NOSYS`.

## Expander

[Worker](expander/worker.c), [client](expander/expander.c),
[protocol](expander/protocol.h). `expander expander-worker.elf INPUT [OUTPUT]`
expands a gzip or zlib file into an Amiga window with a progress bar. The
output name defaults to INPUT without `.gz`. An existing output is refused.

The worker reads the input with asynchronous transfers and calls
`aar_decompress` with `AAR_COMPRESS_GZIP` or `AAR_COMPRESS_ZLIB`, growing the
destination until the output fits. It then publishes the result in a shared
block in slices. Each slice is published before the big-endian progress word
at the start of the block is raised, so the client gets no message per
slice. At each wake the client acquires the word, and when it grew, acquires
the new range and writes it with DOS `Write`. This is the
[polling pattern](../docs/aar-developer-guide.md#polling-for-completed-data)
of the shared-buffer guide. One MAP message and one END message frame the
transfer, and the client sends RELEASE after it has unmapped.

Build with `make check-a32-expander-worker` and
`sh examples/expander/build-expander.sh`. `expander-worker --check INPUT`
decompresses without a client and prints the output size and its SHA-256
through `aar_sha256`. A platform without a decompressor answers
`AAR_E_NOSYS`.

## GL scene

[Source](glscene/glscene.c). `glscene` draws a textured, lit cube above a
fogged ground grid: a texture through `glTexImage2D` with `GL_LINEAR`, one
light through `glLightfv` and `glMaterialfv`, depth testing and face
culling, a grid through client arrays with `glDrawArrays`, a static object in
a display list, and a caption through `glBitmap` with the shared font.
Arrow keys orbit, `+` and `-` zoom, Space stops and starts the motion, Esc
quits.

A renderer may leave a slot empty. Each optional call is checked with
`AAR_GL_COVERS` and a non-NULL pointer first; without one the scene drops
that part and still draws. After every frame the program reads
`glGetError`, and an error ends it with the frame and the code.
`glscene --check` draws three frames and prints the error count with the GL
vendor, renderer and version.

The host runner uses the PC's OpenGL, which accepts more than the target
renderer. Run `--check` on the Amiga to see what the card's GL reports.

## Waveform viewer

The [native Amiga program](waveform/viewer.c) draws a waveform in an Intuition
window. The [ARM worker](waveform/worker.c) reads a mono or stereo 16-bit PCM
RIFF/WAVE file through the client. It computes the minimum and maximum sample
values across both channels for up to 512 columns.

The worker reads the file through `aar_file_read_async` and
`aar_file_collect`, so the Amiga window stays responsive while a read is
pending. A client without asynchronous transfers is served with
synchronous reads, and the worker says so in its log.

From the repository root, build both programs and generate a sample:

```sh
make check-a32-waveform-worker
sh examples/waveform/build-viewer.sh
python3 examples/waveform/make-demo.py build/demo.wav
```

Use `check-a64-waveform-worker` on an A64 target. Copy
`build/m68k/waveform-viewer`, `build/a32/waveform-worker.elf` (or its A64
counterpart), and `build/demo.wav` to one Amiga directory. Change to that
directory, then run:

```text
Stack 32768
waveform-viewer waveform-worker.elf demo.wav
```

WAV paths are relative to the launching directory. Escape or Ctrl-C cancels
an active scan and leaves the window open. Close the window to quit.

The two programs use the [same protocol](waveform/protocol.h). The worker
sends the shared buffer token once. It publishes each completed range
before announcing it. The Amiga client acquires that range, then copies the
peaks into private memory so it can redraw after the worker ends. The client
unmaps the buffer before acknowledging release or requesting stop. See the
[shared-buffer guide](../docs/aar-developer-guide.md#shared-buffers) for the
ownership rules. The viewer waits on window input and the
[`aar_serve` signals](../docs/aar-serve-api.md), so the work does not run in
the window's drawing code.

On the SDL host runner, export the worker's peaks as CSV without an Amiga:

```sh
cmake -S host-runner -B build-host
cmake --build build-host --target waveform-worker
python3 examples/waveform/make-demo.py build-host/demo.wav
./build-host/waveform-worker --headless --no-gl --root build-host -- --csv demo.wav > build-host/peaks.csv
```

CSV export uses the same WAV parser and peak calculation. It does not open
the native viewer or use the shared buffer protocol.

## GLQuake porting case study

The [AAR GLQuake handoff](https://github.com/bubbob42/RadeonGL-GLQuake/issues/2)
contains a RasterIX performance patch. It shows how the port reduces
lightmap uploads, culls world surfaces before submission and batches drawing.
The patch applies to Marcus Gerards' AAR port based on `2dd8e005`, not the
public 68k `main` branch. It does not include that base port, a compiled
ELF or Quake game data.
