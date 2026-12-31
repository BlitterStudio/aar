<!--
SPDX-FileCopyrightText: 2026 Dimitris Panokostas <midwan@gmail.com>
SPDX-License-Identifier: MIT
-->

# AAR developer guide

AAR lets an AmigaOS client run an ARM app on an attached platform. The client
streams the ELF, and the runtime checks it and passes the app a function
table. Apps use core services such as files and messages, and request the
optional service groups they need. The client handles requests that need
AmigaOS, and the runtime reclaims the app's resources when it ends.

Apps are trusted programs. A runtime may isolate them from each other and from
the platform (`AAR_INFOF_ISOLATED`), which protects against ordinary bugs. It
is not a sandbox: the user chooses what code to run, and the app still
receives the services and the shared buffers it asks for.

The public headers are in `include/aar/`: `app.h` (the table, the types, the
wrappers), `note.h` (`AAR_NOTE`), `gl.h` (the GL table and wrappers) and
`ext_zz9000.h` (ZZ9000-only extras). The call reference is
[aar-api.md](aar-api.md). `transport.h` is for platform implementers and is
described in [transport.md](transport.md); an app does not include it. The
normative text is the [specification](../spec/aar.md).

## First app

Build the Hello template for the platform you plan to use. For the ZZ9000,
use A32. From the repository root in a POSIX shell with Docker:

```sh
docker build -f docker/Dockerfile -t aar-sdk .
mkdir -p build
docker run --rm --mount "type=bind,source=$PWD/build,target=/out" aar-sdk sh -ec '
  cmake -S "$AAR_SDK/cmake/example" -B /out/quickstart-a32 \
    -DCMAKE_TOOLCHAIN_FILE="$AAR_SDK/cmake/aar-toolchain-a32.cmake"
  cmake --build /out/quickstart-a32 --target hello
'
```

CMake checks the resulting `build/quickstart-a32/hello.elf` with `aar-check`.
For an A64 target, use `aar-toolchain-a64.cmake` and a separate build
directory. Copy the ELF to `RAM:hello.elf` on an Amiga with a matching
runtime and [aar-run](../client/run/README.md#platform-notes). In the
Amiga Shell:

```text
Stack 32768
aar-run RAM:hello.elf
```

The app logs `hello aar` and exits with status 0. If you already have the
cross toolchain and sysroot, use [Make or CMake](#building) without Docker.
To start on a PC, use the [native runner](#running-on-a-pc) instead of
building an ARM ELF.

For a game, start with the [display and input loop](#porting-an-sdl-style-game-loop).
For an editor or utility, start with the
[window, document and save workflow](#building-a-windowed-productivity-app).

## Profiles

An app image belongs to exactly one profile.

| | A32 (`AAR_PROFILE_A32`) | A64 (`AAR_PROFILE_A64`) |
|---|---|---|
| Instruction set | ARMv7-A, A32 state only | ARMv8-A AArch64 |
| Data model | ILP32 | LP64 |
| Floating point | hard-float AAPCS, VFPv3-D32 and NEON | AAPCS64, FP and ASIMD |
| Byte order | little-endian | little-endian |
| Typical cores | Cortex-A9 (ZZ9000) | Cortex-A72 and Cortex-A76 class |
| Toolchain triplet | `arm-none-eabi` | `aarch64-none-elf` |

Optional instructions (VFPv4, integer divide, half precision on A32; CRC32,
LSE, AES, SHA, dot product, FP16 on A64) are never assumed. Read
`aar_info.cpu_features` through `aar_get_info` and pick a code path; do not
execute an instruction and trap. An app that wants to run everywhere ships one
image per profile, for example `name.a32.elf` and `name.a64.elf`. There are no
fat images, and a launcher picks the file that fits its platform; `aar-run` does
this for `name.elf` and `name` (see its
[manual](../client/run/README.md#profile-files)).

Structures that the app and the host share are built from fixed-width
integers, and every fixed-width field has the same offset on A32 and A64. A
structure that contains pointers puts them last, so no padding differs between
the profiles. Use `uint64_t` for sizes that can exceed 4 GiB and `uintptr_t`
for pointer arithmetic, and never assume `long` is 32 bits.

## Lifecycle

The client, an AmigaOS task, opens one app instance and gets a handle. It
streams the ELF, then starts it with an argument list. The runtime checks the
note, applies the relocations, zeroes BSS, and enters at `e_entry`. The ELF
entry symbol is `aar_start`, which is crt0. It stores the table pointer through
`aar_crt0_bind`, runs the `.preinit_array` and `.init_array` functions (C++
globals and `constructor` functions work), calls `aar_main(argc, argv)`, and
passes the result to `exit` (libc flavor) or `aar_exit` (freestanding flavor).
Returning from the entry point itself, without exiting, is undefined.

Stop is Ctrl-C, the client's stop call, or the client closing its handle. The
app sees `aar_should_stop` become true and gets an `AAR_EV_STOP` event. The
grace period (`aar_info.stop_grace_ms`) runs, and then the runtime stops the
app by force (`AAR_END_FORCED`). Read the platform's reported value; the
[lifecycle rules](../spec/aar.md#52-load-start-stop) define the default. The app's
exit code is the return value of `aar_main` or the argument of `aar_exit`.

A fault in app code (a bad data or instruction access, an undefined
instruction, an alignment fault) ends that app only and leaves a profile-neutral
fault class, the raw syndrome and the registers for the client to read.
A fault in runtime code ends every app and the platform restarts its runtime.
A platform reset ends every app. The end reason and the fault record stay
readable until the client closes its handle: `AAR_END_EXIT`, `_FORCED`,
`_USER_FAULT`, `_STALL`, `_STUCK_CALL`, `_LEASE`, `_PLATFORM_RESET`,
`_RUNTIME_RESTART` and `_QUARANTINED`. The client keeps the app alive with a
lease that it renews from an interrupt or timer context. If the owning task dies
without closing its handle, the library releases the handle and stops the app.

Teardown is ordered and idempotent: new calls are blocked, waits and work that
hold app pointers are cancelled, display, audio, GL and decoder resources are
released, mappings and shared buffers are released, and only then is the end
reason published. Close display, audio and other resources when the app
no longer needs them so another app can claim them.

## Watchdog

Call the API at least every 5 seconds during a long computation. Read
`aar_info.stall_limit_ms` for the platform's limit. The minimum stall and
stuck-call limits and their end reasons are defined in
[spec section 5.4](../spec/aar.md#54-watchdog).
A call parked in a declared wait counts toward neither limit.
`aar_yield` is enough to count as activity. `aar_sleep_us`, file
calls, console reads, a flip wait and `aar_msg_wait` are already inside an API
call, and `aar_should_stop` and `aar_time_us` count too. A loop that only polls
them is not a stall. A loop that only touches app memory is.

A watchdog end (`AAR_END_STALL`) reports where the app was: the client reads `pc`,
`sp` and `lr` and a stack snapshot, as for a fault (see [Debugging](#debugging)).

**ZZ9000 note.** Its watchdog and scheduler choices are platform behaviour,
not app guarantees; see [spec section 5.4](../spec/aar.md#54-watchdog).

## Memory

### Private memory

An app has private memory: its image, its stack and a heap. The platform decides
where it is, so apps are position-independent and must not assume an
address. The heap starts at the end of the image. `aar_heap_range` reports its
current base and length. `aar_heap_grow` extends it by a whole number of
`heap_granule` units (1 MiB) and returns the old end, where the heap ended
before the call. The new memory starts there, so the heap stays contiguous.
Existing pointers never move and new memory is zeroed. `aar_heap_shrink`
returns whole granules at the top. A failed growth is `AAR_E_NOMEM`, and in the
libc flavor it makes `malloc` return NULL. It does not fault.

`min_heap_mib` in the ELF note is committed at load; a refused admission is
`AAR_E_NOMEM` from the load call. `aar_get_heap_info` reports what is
committed, the effective limit (the smaller of the platform's cap and the
client's private-memory cap) and what is still free. The runtime keeps a
system reserve. When the free pool crosses below its low-water mark it sends
`AAR_EV_LOW_MEMORY` through `aar_event_poll`, once per crossing; another event
comes only after the pool has risen above its high-water mark and fallen again.

**ZZ9000 note.** Each app has its own virtual window and its memory is mapped from
1 MiB frames of the card's pool. The heap grows upward and the stack is at the
top of the window. Firmware memory, other apps' private frames and device
mappings are not user mappings.

### Shared buffers

Memory that the Amiga side must read or write is a shared buffer, allocated
with `aar_shared_alloc` (see the next section). Shared buffers are accounted
separately from private memory, up to 16 MiB per app by default
(`AAR_SHARED_DEFAULT_MIB`). The client can change that limit at load. It is a
cap and reserves nothing, so an allocation can still fail below it while the
platform's shared region is busy. `aar_get_info` reports `shared_limit` and
`shared_used`. The runtime itself uses shared buffers for the console, the audio
ring and file payloads. They are charged to `shared_used` but do not count
toward the 64 live blocks (`AAR_SHARED_MIN_BLOCKS`) that an app is promised.

### Isolation

On a runtime with `AAR_INFOF_ISOLATED`, user code may access its private memory,
its granted shared buffers and its own surfaces. Any other access takes an app
fault and ends only that app. The runtime also validates every pointer that an
app passes to a call: a bad pointer returns `AAR_E_FAULT` (or, for a GL draw
call, an invalid-value error), so do not use a bad pointer to probe memory. On a runtime without the flag a bad pointer is undefined behaviour and the platform
documents what happens. Your image's code stays read-only. Code you generate
at run time goes into code regions, the only place it may run from (see
[Generated code](#generated-code)).

## Shared buffers

A shared buffer is app memory that the host can read and write. It is how bulk
data, such as pixels or a file image, moves between the app and the Amiga side.
Large payloads never travel inside a message. A message is 32 bytes, so it
holds a token and a range.

```c
aar_shared buf;

if (aar_shared_alloc(1u << 20, 64, 0, &buf) != AAR_OK)
    return 1;
/* buf.ptr is my mapping, buf.haddr is the token the Amiga side uses. */
```

`aar_shared.haddr` is an opaque 32-bit token. It is not a pointer, and the app
must not interpret it. It names the allocated block, only for this app, and only
until `aar_shared_free`, exit, fault or stop. To describe part of a block, send
the token and an offset. The block is rounded up to `shared_granule`.

### Retiring a buffer while the app runs

Before freeing a block whose token you gave the client, stop announcing it
and ask the client to retire it. For example, give each allocation an ID and
include it in announcements, a `RETIRE` request, and a `RETIRED` reply. A
replacement can have the same token but has a new ID, so old announcements and
replies cannot be mistaken for messages about the replacement.

On retirement, the client rejects new maps and new users of that allocation,
including work from queued or late announcements. It finishes or cancels any
maps, reads and writes already in progress, then unmaps every view with
`AARSharedUnmap`. Only then does it send `RETIRED`. Wait for the matching
reply before calling `aar_shared_free`. A map need not keep the block
allocated. See [spec 4.2](../spec/aar.md#42-shared-buffers) and
[9.5](../spec/aar.md#95-shared-buffers-on-the-client).

### The visibility problem

When the app writes data and the Amiga reads it (or the other way round), three
things can make the reader see old bytes:

1. The CPU may reorder its own stores, so a flag can become visible before the
   data it announces.
2. The ARM side may hold the data in a cache that the host cannot see, on a
   platform whose bus is not coherent.
3. The 68k has its own data cache, which no ARM-side card can reach. A 68040 or
   68060 client that has read a line of the buffer once can read the old copy
   again from its own cache.

Publish and acquire handle cache visibility. A message or an ordered progress
word tells the reader when it can use the data.

### Handing off data with a message

**Writing for the host.** Finish writing the data. Call `aar_publish(ptr,
bytes)` on the range you wrote. Only then send the message that tells the host
the data is there.

```c
render(buf.ptr, used);
aar_publish(buf.ptr, used);                  /* data is visible to the host */
uint32_t msg[8] = { MSG_FRAME, buf.haddr, 0, (uint32_t)used };
aar_msg_send(msg);                           /* now say so */
```

**Reading what the host wrote.** Wait for the message that announces the data.
Then call `aar_acquire(ptr, bytes)` on that range, and only then read it.

```c
if (aar_msg_poll(msg) == 1 && msg[0] == MSG_INPUT_READY) {
    aar_acquire((const uint8_t *)buf.ptr + msg[2], msg[3]);
    consume((const uint8_t *)buf.ptr + msg[2], msg[3]);
}
```

**One writer per granule.** A granule is the unit `shared_granule` reports. Do
not write into a granule that the client is writing, and the client must not
write into one you are writing, between two hand-offs. Split a buffer into
granule-aligned halves if both sides need to write.

**Messages order the bus, not the caches.** `aar_msg_send` is a release point:
every earlier store is ordered before the message becomes visible. A message you
receive is an acquire point: loads after it are ordered after it. That orders
the data against the flag, but it does not clean or invalidate a cache. That is
what `aar_publish` and `aar_acquire` do.

**Why they are table calls.** User mode on A64 cannot invalidate a cache line by
address, and a platform with a non-coherent bridge needs privileged maintenance.
The calls are no-ops with a barrier on a coherent platform. Always call them;
skipping them requires a buffer that reports `AAR_SHAREDF_COHERENT`.

**Surfaces are the exception.** A display flip publishes the surface itself.
Before the host sees the frame the runtime cleans the presented range. A
surface needs no `aar_publish`.

### What the client does

The Amiga client library maps a shared buffer with a call that reports whether
the 68k cache holds the range and whether the map is coherent.
Before it posts a message that announces data it wrote, it calls its publish
function (which pushes dirty 68k cache lines). After it receives a message that
announces data you wrote, it calls its acquire function (which invalidates the
range in the 68k data cache) before reading. It must not write into a range it
is about to acquire, because on a copyback cache an invalidate-by-push would
write a stale dirty line over your fresh bytes. That is the reason for the
granule rule. A client that always calls publish and acquire is correct on every
platform.

### Polling for completed data

If your app renders an image a row at a time, the client can poll for finished
rows instead of receiving a message per row. Use a shared buffer with room
for the progress word at offset zero and start the pixels at offset
`shared_granule`. Publish the initial zero word and send the buffer token and
size once. The two sides agree on the pixel offset, row stride and total row
count. The client maps the block after it receives the
message.

On the app side, finish rows up to `ready_rows` and publish just the new rows.
`published_rows` is the count from the preceding update. `pixels` is a
`uint8_t *` and `progress` is a `uint32_t *`. The release store uses the same
code on A32 and A64, including the byte swap to big-endian.

```c
/* ready_rows > published_rows; pixels points at the payload */
int rc = aar_publish(pixels + (uint64_t)published_rows * stride,
                     (uint64_t)(ready_rows - published_rows) * stride);
if (rc != AAR_OK)
    return rc;
__atomic_store_n(progress, aar_bswap32(ready_rows), __ATOMIC_RELEASE);
rc = aar_publish(progress, sizeof *progress);
if (rc != AAR_OK)
    return rc;
published_rows = ready_rows;
```

On the Amiga, acquire the word's range before each poll, then load it with
acquire ordering. `aar_get_be32` from `<aar/transport.h>` makes one aligned
word load and decodes big-endian; it does not include a barrier. On the
ordered m68k path, the example uses a compiler acquire fence after the load.
Validate the image layout against `map.bytes` before polling.

```c
LONG rc = AARSharedAcquire(handle, &map, 0, sizeof(uint32_t));
if (rc != AAR_OK)
    return rc;
uint32_t ready_rows = aar_get_be32(map.base);
__atomic_signal_fence(__ATOMIC_ACQUIRE);
if (ready_rows < read_rows || ready_rows > total_rows)
    return AAR_E_INVAL;
if (ready_rows != read_rows) {
    ULONG offset = pixel_offset + read_rows * stride;
    ULONG bytes = (ready_rows - read_rows) * stride;
    rc = AARSharedAcquire(handle, &map, offset, bytes);
    if (rc != AAR_OK)
        return rc;
    consume_rows((const uint8_t *)map.base + offset, bytes);
    read_rows = ready_rows;
}
```

The app leaves published rows unchanged until the client is finished. Before
the app reuses the buffer for another image or frees it, use the
[retirement handshake](#retiring-a-buffer-while-the-app-runs). The client
stops starting polls and waits for any poll or row reader already running to
finish before it unmaps. Use a new registration for the next image.
See [spec 4.3](../spec/aar.md#polling-a-progress-word) for the polling rules.

For the ZZ9000's ACP path and cache-inhibited client mapping, see the
[transport's ZZ9000 note](transport.md#visibility-of-the-control-structures).

## Messages

A message is exactly `AAR_MSG_BYTES` (32) opaque bytes, delivered in order in
each direction. The runtime and the library never look inside. The content is
your protocol. A convention that works is that word 0 is a type and both sides
use one byte order for every value they send. Write that order down in the
header the app and the client share. With big-endian words the 68k reads native
longs and the app swaps with `aar_bswap32`; with little-endian words the client
swaps instead. The [Expander](../examples/expander/protocol.h) and
[Waveform](../examples/waveform/protocol.h) protocols are big-endian and read
and write the words a byte at a time, so the same code runs on both sides.

- `aar_msg_send(msg)` copies 32 bytes toward the host. A full queue is
  `AAR_E_BUSY` and the call never blocks. `aar_info.msg_capacity` messages fit
  (at least 32).
- `aar_msg_poll(msg)` returns 1 and copies one message, 0 when the queue is
  empty, or a negative code. It never blocks.
- `aar_msg_wait(timeout_us)` parks the app until a host-to-app message is queued
  or the timeout passes. `AAR_OK` means a message is queued and the next
  `aar_msg_poll` returns it. `AAR_E_TIMEDOUT` means the queue was empty at the
  timeout. A timeout of 0 only tests. A stop request ends the wait with
  `AAR_E_IO`, but a message that is already queued is reported first, so a stop
  never hides one. A parked app is not counted by the stall watchdog.

A server loop waits instead of spinning:

```c
while (!aar_should_stop()) {
    int rc = aar_msg_wait(500000u);

    if (rc == AAR_E_TIMEDOUT)
        continue;               /* idle work, then wait again */
    if (rc != AAR_OK)
        break;                  /* stop, or a corrupt queue */
    while (aar_msg_poll(message) == 1)
        handle(message);
}
```

`aar_msg_wait` returns `AAR_OK` without taking the message, so drain with
`aar_msg_poll`. The client can still read the app's messages after the app has
exited, until it closes its handle, and drains them before it does.

## Events

`aar_event_poll(out, max, &n)` copies up to `max` queued events and never
blocks. It always delivers the two lifecycle events: `AAR_EV_STOP` (a stop was
requested) and `AAR_EV_LOW_MEMORY` (the free pool crossed below its low-water
mark). A runtime with `AAR_GROUP_INPUT` also delivers `AAR_EV_KEY_DOWN`,
`AAR_EV_KEY_UP`, `AAR_EV_MOUSE`, `AAR_EV_JOY`, `AAR_EV_BREAK` and the display
events of the [reference](aar-api.md): `AAR_EV_RESIZE`, `AAR_EV_TEXT`,
`AAR_EV_WHEEL`, `AAR_EV_CLOSE_REQUEST`, `AAR_EV_ACTIVE` and `AAR_EV_MENU`.
Ignore an event type you do not know. `code` may be the Amiga raw key
without the up bit, an `AAR_BREAK_*` value, the mouse button that changed,
the joystick port, a code point or the app's native menu command ID. `dx`
and `dy` are mouse deltas or position, or joystick axes in -1, 0 and 1.
`buttons` holds the key qualifiers, the `AAR_MOUSE_*`
bits or the `AAR_JOY_*` bits. Ask for the optional behaviour (window, resize,
absolute pointer, text input, close request, scaling) with the
`AAR_DISPLAY_*` flags of `aar_display_open`; the granted `AAR_DISPCAP_*` caps
say what you got. Without text input, map raw keys
yourself. The runtime keeps at least 64 events. When the completion queue is
full, the client drops the newest event and counts the drop. The client
coalesces mouse motion before it posts.

Ctrl-D, Ctrl-E and Ctrl-F in the display window are raw keys and also
`AAR_EV_BREAK` with codes 4, 5 and 6. They are not console end of input.

Poll once per frame or loop and honour `AAR_EV_STOP`. An app that has nothing to
do waits with `aar_msg_wait` or `aar_sleep_us`, or yields with `aar_yield`; it
does not spin on `aar_event_poll`.

### Native menus

Ask for `AAR_DISPLAY_WINDOW` and pass the open surface ID to
[`aar_display_set_menu`](aar-api.md#aar_display_set_menu). The Amiga client
can install native menus only on a public window it owns and reads input
from. There is no menu capability bit. If the call returns `AAR_E_NOSYS`,
keep the same commands available through your own UI, including on the
SDL host runner. A display window by itself does not guarantee menu support.

```c
enum { CMD_OPEN = 1, CMD_SAVE = 2, CMD_SHOW_GRID = 3 };

static int set_project_menu(uint32_t surface, int can_save, int show_grid)
{
    const aar_menu_entry entries[] = {
        { .kind = AAR_MENU_TITLE, .label = "Project" },
        { .kind = AAR_MENU_ITEM, .id = CMD_OPEN, .shortcut = 'O', .label = "Open" },
        { .kind = AAR_MENU_ITEM, .id = CMD_SAVE, .shortcut = 'S', .label = "Save",
          .flags = can_save ? 0 : AAR_MENU_DISABLED },
        { .kind = AAR_MENU_SEPARATOR },
        { .kind = AAR_MENU_ITEM, .id = CMD_SHOW_GRID, .label = "Show Grid",
          .flags = AAR_MENU_CHECKABLE | (show_grid ? AAR_MENU_CHECKED : 0) }
    };
    return aar_display_set_menu(surface, entries, sizeof(entries) / sizeof(entries[0]));
}
```

Dispatch `AAR_EV_MENU` by `event.code`, not by the position or label of the
item. Mouse and command-key selection use the same ID. Keep each ID tied to
one command for the app's lifetime: events already in the FIFO may arrive
after a replacement. On `CMD_SHOW_GRID`, change your app's state and call
`set_project_menu` again to update the check mark. The native menu does not
toggle it for you. Entries and labels can be local; the call copies them
before it returns. It may wait for an active native menu interaction to end.

Clear with `aar_display_set_menu(surface, NULL, 0)`. While the strip is
attached, AmigaOS uses the right mouse button for menus; clear it before
relying on raw right-button input. Closing the display also removes its strip;
install a new one if you open another window.

## Files

The app does not see the disk. Every file call goes through the client, which
serves it with dos.library and its own AmigaDOS rights. Paths are AmigaDOS
paths, at most 255 bytes plus a NUL. The client chooses the root. The
recommended default, which aar-run follows, is:

- Relative paths resolve under the Shell's current directory, the app
  image's directory for Workbench, or the Workbench `ROOT` override.
- A path that would leave the root through `..` or a leading `/` is refused
  with `AAR_E_ACCES`.
- A path with a volume or assign prefix (a `:`) is refused unless the client
  allowed absolute paths.

The root constrains path resolution. It does not sandbox the app.

These rules are the client's, for the paths that reach the `aar_file_*`
calls. In the libc flavor, `open`, `stat` and the other POSIX calls first
resolve a path against a working directory that the app sets with `chdir`, and
a leading `/` there means the client's root (see
[The libc layer](#the-libc-layer)). The `aar_file_*` calls take paths as they
are.

At least 16 files and, in a separate table, 16 directory lists can be open.
Ids are small integers from `AAR_FD_BASE` (3), chosen by the runtime, and a bad
id is `AAR_E_BADF`. A call waits up to 30 seconds for the client
(`AAR_E_TIMEDOUT`), and after a timeout that id is not reused for the rest of
the app's life. A stop ends the wait with `AAR_E_IO`. A short `aar_file_read`
with `AAR_OK` is end of file. `aar_file_stat` gives size, a 64-bit
modification time in Unix seconds (0 when the filesystem has none), a mode and
the protection bits. Delete, rename, make directories, set the date and
protection, truncate and ask for volume space with `aar_file_delete` and its
siblings (see the [reference](aar-api.md)). `aar_time_unix_us` gives the wall
clock, and `aar_get_locale_info`, `aar_env_get` and `aar_clip_read` the user's
locale, environment variables and clipboard.
If supported, `aar_map_file` loads a file into a runtime-owned read-only
buffer. Fall back to file reads on `AAR_E_NOSYS`. Put data files under the
root, and do not hard-code a volume unless the launcher permits absolute
paths.

For a user-selected file, use [`aar_file_request`](aar-api.md#aar_file_request)
with `0` for Open or `AAR_FILE_REQUEST_SAVE` for Save As. This optional call
waits for the user without the file I/O timeout. Open the path yourself
after a return of `1`; `0` means the user cancelled, and `AAR_E_NOSYS` means
you need another way to choose a path.

### Load large files with few requests

Every file request is a round trip to the client, so a few large reads are
much faster than many small ones. `fread` and `fseek` are slow for archives and
other files read out of order: newlib reads in buffer-sized pieces and can drop
the buffer on a seek. Use `open`, `read` and `lseek`, or `aar_file_open`,
`aar_file_read` and `aar_file_seek`, with a cache of your own.

If the file fits comfortably in memory, read it once into one buffer and parse
it there. Use [`aar_get_heap_info`](aar-api.md#aar_get_heap_info) to choose the
limit: the room left is the smaller of `limit - committed` and `pool_free`.
The FBNeo port reads a file whole when it is no larger than 128 MiB or a
quarter of that room, whichever is less. It keeps the contents until the game
has loaded, because the emulator opens the same archive several times.

For a larger file, put a small block cache behind your read and seek
functions. FBNeo's cache works like this:

- It holds four blocks and replaces the least recently used one.
- A read outside the cached blocks loads 1 MiB, aligned to 1 MiB. If it
  continues where the last load ended, it loads 4 MiB.
- A read of 4 MiB or more goes straight into the caller's buffer.
- A seek only changes the position kept by the cache. The file itself is
  moved only when the next load needs it.

If a library reads the file, connect the cache through the library's I/O
callbacks, such as the libretro VFS interface, minizip's `ioapi` or SDL's
`SDL_RWops`. The rest of the port can stay as it is. If the app probes for
many optional files, remember which paths are missing, and forget an entry when
the app creates that path.

**ZZ9000 note.** On an A4000, replacing stdio with one read of the whole
archive cut the load of a 1.4 MB FBNeo game from 23.4 to 1.1 seconds. A 73 MiB
set loaded in 27.4 seconds whole and 30.0 seconds in blocks, but reading it
whole used 57 MiB more memory at the peak. Use blocks to save memory.

These reads wait for the client, and all threads of the app wait with them. To
load during play, use the asynchronous calls below.

### Stream files without stalling the app

Open the file before entering the frame loop. Use `aar_file_read_async` for
an asset you want to load during play, or `aar_file_write_async` for a save
while the UI stays active. Only one transfer per app may be outstanding.
Keep the buffer alive and untouched. On each later frame, call
`aar_file_collect`; on `AAR_E_BUSY`, handle input and render as usual, then
poll again. `AAR_OK` from collect returns the I/O status and confirmed byte
count separately. For a read, use the bytes only after collection.
For continuous data such as music or video, use two buffers: play from one
while the next read fills the other.

The calls are optional. If submission returns `AAR_E_NOSYS`, or a client
reports that status on collection, schedule the synchronous fallback
outside the interactive loop. Before retrying a failed write, account for
partial changes to the file: some bytes, including an unconfirmed final
chunk after a stop or timeout, may have reached disk. Wait for terminal
collection before closing a normal transfer. `aar_msg_wait` does not wait
for file tickets.

[`examples/waveform/worker.c`](../examples/waveform/worker.c) reads its
input this way and falls back to `aar_file_read` when the client answers
`AAR_E_NOSYS`.

## Native message requester

Use [`aar_requester`](aar-api.md#aar_requester) when the user needs to choose
from a short list of buttons. For example, pass `"Keep|Discard"` as the labels
and read `choice` only on `AAR_OK`: 1 means Keep and 2 means Discard.
Include a Cancel label yourself if your app needs one, and handle it like
any other choice. The call parks until the user chooses or the client
stops the app. On `AAR_E_NOSYS`, use another way to get the choice.

## Console and log

In the libc flavor, `printf`, `puts` and `write` of fd 1 or 2 go to the console
through `aar_console_write`. It writes every byte or returns an error; when the
client's buffer is full the call parks until the client has taken it. No byte is
dropped. A stop cancels the wait with `AAR_E_IO`. `read` of fd 0 and
`aar_console_read` park for client input and return success with zero bytes at
end of input. `isatty` returns 0.

`aar_log` is a different channel: a lossy diagnostic record of at most 1024
bytes, separate from stdout, for the platform's debug output and for the client.
Use `aar_log` for traces and stdout for the user. The ZZ9000 rate limits are
recorded in [C-CON.10](../conformance/TESTS.md#c-con-console-and-log-section-72-104).

In a Shell launch, aar-run uses the Shell's input and output handles. On
Workbench it opens a window for both launcher output and the app console.
On AmigaOS 3.2, Ctrl-\ does not end keyboard input, even for `Type *`. To
provide end of input, redirect a file (`aar-run app.elf <file`). To stop a
keyboard-fed app, press Ctrl-C. If a line read is pending, aar-run prints
`press Return to finish.` because it cannot cancel that read.

## Networking
[`nettail`](../examples/README.md#network-tail) is a complete client, a TCP
tail and a UDP listener, built on the calls of this section.

The network group, `AAR_GROUP_NET`, gives an app TCP and UDP sockets over IPv4
and IPv6 (the `aar_net_*` calls and, in the libc flavor, the BSD socket
functions over them). It is optional. Require it in the note when the app is
useless without a network, and list it as optional when the app has an
offline mode:

```c
AAR_NOTE(0, 0, AAR_GROUP_DISPLAY | AAR_GROUP_INPUT, AAR_GROUP_NET)
```

At run time test `groups` for `AAR_GROUP_NET` before the first call, as for
any group. `aar_info.max_sockets` is the number of sockets the app may keep
open, at least 16.

### Running with network access

The client decides whether an app may use the network. `aar-run` gives it
none unless the `NET` switch is on:

```text
aar-run RAM:app.elf NET
```

Without it every network call returns `AAR_E_ACCES`: `aar_net_socket` fails
and `socket` returns -1 with `errno` set to `EACCES`. Treat that as "no
network" and carry on offline. A client that does not serve the group at all
answers `AAR_E_NOSYS`, and a program that embeds `aar_serve` grants access
with `AAR_SERVEF_NET` and may refuse single connects, binds, addressed sends
and name lookups with its `net_policy` hook (see the
[aar-run manual](../client/run/README.md) and
[aar-serve-api.md](aar-serve-api.md)). The [host runner](../host-runner/README.md)
serves the group with the PC's own sockets when it is started with `--net`.
When the app ends, or the user stops it, the client closes every socket it
holds.

### The POSIX layer

The libc flavor of `libaar` brings the headers `<sys/socket.h>`,
`<netinet/in.h>`, `<netinet/tcp.h>`, `<arpa/inet.h>`, `<netdb.h>`, `<poll.h>`
and `<sys/ioctl.h>`; `mk/aar.mk` and `cmake/aar.cmake` put them on the include
path, and a freestanding build has no sockets but the `aar_net_*` calls.
`socket`, `connect`, `bind`, `listen`, `accept`, `send`, `recv`, `sendto`,
`recvfrom`, `shutdown`, `getsockname`, `getpeername`, `setsockopt`,
`getsockopt`, `poll`, `select`, `getaddrinfo` and `freeaddrinfo` work over the
table, with `AF_INET` and `AF_INET6`, `SOCK_STREAM` and `SOCK_DGRAM`. A
socket is a descriptor from the same space as files, so `read`, `write` and
`close` work on it, and `fcntl` with `O_NONBLOCK` (also `SOCK_NONBLOCK` and
the `FIONBIO` ioctl) switches it to non-blocking. `poll` and `select` wait for
sockets; a file or console descriptor always counts as ready.

`getaddrinfo` parses numeric addresses in the app and sends a name to
`aar_net_resolve`, which the client resolves while the app waits. A service
must be a port number, because there is no service database, and there is no
reverse lookup: `getnameinfo` writes numeric text.

A failed call sets `errno` from the AAR code: `AAR_E_AGAIN` is `EAGAIN`,
`AAR_E_INPROGRESS` `EINPROGRESS`, `AAR_E_ALREADY` `EALREADY`,
`AAR_E_ISCONN` `EISCONN`, `AAR_E_NOTCONN` `ENOTCONN`, `AAR_E_CONNREFUSED`
`ECONNREFUSED`, `AAR_E_CONNRESET` `ECONNRESET`, `AAR_E_ADDRINUSE`
`EADDRINUSE`, `AAR_E_ADDRNOTAVAIL` `EADDRNOTAVAIL`, `AAR_E_UNREACH`
`EHOSTUNREACH`, `AAR_E_TIMEDOUT` `ETIMEDOUT`, `AAR_E_ACCES` `EACCES`,
`AAR_E_NOSPC` `EMSGSIZE` and `AAR_E_IO` `EIO`. A bad socket id is `EBADF`
(`ENOTSOCK` where the descriptor is a file). No memory is `ENOBUFS` from
`socket` and `ENOMEM` elsewhere, and `AAR_E_NOSYS` is `EAFNOSUPPORT` from
`socket` and `ENOSYS` elsewhere. `getaddrinfo` reports `AAR_E_NOHOST` as
`EAI_NONAME`.

### Waiting and the game loop

A call that would wait parks the app, so a plain `recv` on a blocking socket
holds the frame loop until data arrives. The runtime puts no time limit on
it, so a peer that never answers parks the app until the user stops it. A
stop ends every wait with `AAR_E_IO` (`EIO`); finish and exit when you see it.
Choose one of three ways to keep the loop alive:

- Make the socket non-blocking, with `AAR_SOCKF_NONBLOCK` in `aar_net_socket`,
  `AAR_SO_NONBLOCK` or `fcntl`. A call that would wait returns `AAR_E_AGAIN`
  (`EAGAIN`) at once, or `AAR_E_INPROGRESS` (`EINPROGRESS`) for a pending
  connect.
- Pass `AAR_NETF_DONTWAIT` (`MSG_DONTWAIT`) to one send or receive.
- Set a timeout, `AAR_SO_RCVTIMEO_MS` or `AAR_SO_SNDTIMEO_MS` (`SO_RCVTIMEO`,
  `SO_SNDTIMEO`). The call then ends with `AAR_E_AGAIN`, and a connect with
  `AAR_E_TIMEDOUT`.

A non-blocking connect can return `AAR_OK` immediately. If it returns
`AAR_E_INPROGRESS`, test the socket with `aar_net_poll` and a timeout of 0
once per frame. When poll reports `AAR_POLL_OUT`, read `AAR_SO_ERROR` with
`aar_net_get_option`: 0 means connected, anything else is the error. A
listening socket reports `AAR_POLL_IN` when a connection is pending, so
`aar_net_accept` then returns at once.

```c
aar_pollfd pfd = { sock, AAR_POLL_IN | AAR_POLL_OUT, 0 };
uint32_t ready;

/* once per frame, after aar_event_poll */
if (aar_net_poll(&pfd, 1, 0, &ready) == AAR_OK && ready) {
    if (pfd.revents & AAR_POLL_IN) {
        uint32_t got;
        int rc = aar_net_recv(sock, buf, sizeof buf, 0, NULL, &got);
        if (rc == AAR_OK && got == 0)
            connection_closed();        /* the peer closed the stream */
        else if (rc == AAR_OK)
            handle_bytes(buf, got);
        else if (rc != AAR_E_AGAIN)
            connection_failed(rc);
    }
    if (pfd.revents & (AAR_POLL_ERR | AAR_POLL_HUP))
        connection_failed(0);
}
```

A send or receive may move fewer bytes than asked, and one request may be
capped at the platform's staging size, so loop until you have what you need.
On a stream socket, a receive that returns success with zero bytes means the
peer has closed. On a datagram socket one receive takes one datagram and
throws away what does not fit `len`. Name lookups park however the socket is
set, so resolve the host before the loop starts, or accept the wait.

### IPv4 on Amiga stacks

The Amiga stacks that the reference client uses can be IPv4 only (Roadshow is).
Then `socket(AF_INET6, ...)` fails with `EAFNOSUPPORT`, and `aar_net_socket`
with `AAR_AF_INET6` returns `AAR_E_NOSYS`. An app that has to run on such a
stack asks for `AF_INET`, or tries each address `getaddrinfo` returns and
skips a family that fails. The host runner and a stack with IPv6 serve both.

### Random numbers and TLS

A TLS library brings its own secure generator and needs a secret seed for it.
Take the seed from `getentropy`, or from
[`aar_random_bytes`](aar-api.md#aar_random_bytes) in a freestanding app. With
Mbed TLS, define `MBEDTLS_ENTROPY_HARDWARE_ALT` and
`MBEDTLS_NO_PLATFORM_ENTROPY` and provide the poll function:

```c
#define _DEFAULT_SOURCE 1   /* before the first include */
#include <unistd.h>
#include <mbedtls/entropy.h>

int mbedtls_hardware_poll(void *data, unsigned char *out, size_t len, size_t *olen)
{
    size_t n = len < 256 ? len : 256;

    (void)data;
    *olen = 0;
    if (getentropy(out, n) != 0)
        return MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
    *olen = n;
    return 0;
}
```

The SDK compiles C as strict C11, where newlib's headers declare `getentropy`
and `arc4random` only with `_DEFAULT_SOURCE`. Without it the build stops with
an implicit declaration error.

The call is optional and new in minor 10. Where the runtime has no secure
source, `getentropy` fails with `ENOSYS`: refuse HTTPS and tell the user. Never
seed TLS from `aar_time_us`, the date or a constant. The handshake would
succeed and the page would load, with session keys that others can guess.

`rand`, `random` and the C++ engines are for games and simulations. Seed them
from `aar_time_us()` if you like, and do not use them for keys.

`arc4random` is secure where `getentropy` works. It has no error return, so
without a source it logs a line and ends the app with status 137. Call
`getentropy` once at startup before you rely on it.

## Generated code

The code generation group, `AAR_GROUP_CODEGEN` (minor 7), lets an app write
machine code and run it: the dynamic recompiler of an emulator, a JIT for a
scripting language, or code specialised for one input. The runtime serves it
without the client. The rules are in
[spec section 8.10](../spec/aar.md#810-code-generation-aar_group_codegen) and
the calls in the [reference](aar-api.md#code-generation-group).

Require the group in the note when the app cannot work without it, so a
platform that lacks it refuses the load with `AAR_E_NOGROUP`. When the app
has an interpreter to fall back on, list it as optional and test `groups` at
run time:

```c
AAR_NOTE(0, 0, AAR_GROUP_DISPLAY | AAR_GROUP_INPUT, AAR_GROUP_CODEGEN)
```

`aar_code_alloc` gives a region with two views of the same pages when you
ask for `AAR_CODE_DUAL`. Write instructions through `region.rw`, which is
never executable, and branch to them through `region.rx`, which is never
writable. Every platform with the group grants this mode. `AAR_CODE_RWX`
asks for one view that is both; a platform may refuse it with
`AAR_E_NOSYS`, so keep the dual path. A pointer into the code, such as a
branch target or a return address your generated code computes, is an `rx`
address: to patch an instruction, write at the same offset from `rw`.

After writing a block, call `aar_code_sync` on the `rx` range you wrote
before the first branch to it, and again after patching code that has run
(a chained branch, for example). Executing code that was written and not
synced has an undefined result. The call is cheap enough to make once per
translated block: it does no cache-wide flush for a short range. After
you flush the translation cache and fill it again, one `aar_code_sync_all`
covers the region.

This A32 example writes `mov r0, #42` and `bx lr` and calls the result:

```c
#include <aar/app.h>
#include <stdint.h>
#include <string.h>

typedef int (*gen_fn)(void);

static int call_generated(int *result)
{
    static const uint32_t code[] = {
        0xE3A0002Au,            /* mov r0, #42 */
        0xE12FFF1Eu,            /* bx  lr      */
    };
    aar_code_region region;
    int rc;

    if (!(aar_api_ptr->groups & AAR_GROUP_CODEGEN))
        return AAR_E_NOSYS;     /* interpret instead */
    rc = aar_code_alloc(sizeof code, AAR_CODE_DUAL, &region);
    if (rc != AAR_OK)
        return rc;
    memcpy(region.rw, code, sizeof code);
    rc = aar_code_sync(region.rx, sizeof code);
    if (rc == AAR_OK)
        *result = ((gen_fn)(uintptr_t)region.rx)();   /* 42 */
    aar_code_free(&region);
    return rc;
}
```

A region is at least one `heap_granule` (1 MiB). Code regions are private
memory: they count in `aar_heap_info.committed` and against its `limit`,
like the heap, and `aar_info.code_used` reports them on their own.
`aar_info.code_limit` is the most code memory the app may hold. A region
over either limit is `AAR_E_NOMEM`, and so is a region beyond the
platform's count, which is at least `AAR_MIN_CODE_REGIONS` (4). Allocate a
few large regions and manage the space inside them yourself. Keep each
`aar_code_region` descriptor outside the region it describes:
`aar_code_free` zeroes it after unmapping the region, so a descriptor inside
it is `AAR_E_INVAL` and nothing is freed. Exit, stop and fault free every
region.

A fault in generated code, such as an undefined instruction or a write
through `rx`, ends the app with a fault report like any other app fault, and
the `pc` in the report is an `rx` address.

**ZZ9000 note.** The A32 instructions that clean and invalidate the caches
by address are privileged, so `aar_code_sync` is a trap into the runtime,
cheap but not free. Batch it per block, never per instruction.

## Block storage

The block storage group, `AAR_GROUP_BLOCK` (minor 7), gives an app named
stores of fixed-size sectors that the platform keeps on its own storage,
such as the hard disk image of an emulated PC. The runtime serves them
without the client, so the sectors never travel to the Amiga. The rules are in
[spec section 8.11](../spec/aar.md#811-block-storage-aar_group_block) and the
calls in the [reference](aar-api.md#block-storage-group).

The user decides which stores exist, and which are read-only, by the
platform's own means. An app sees only those stores, by name, never a device,
a partition or a path. `aar_block_list` lists them: call it with a `max` of 0
and a NULL buffer to count them, then again with room for the records. Each
record gives `sector_count`, `sector_size` (at least 512), `max_sectors` (the
most sectors one call moves, at least 128) and the flags
`AAR_BLOCKF_READONLY` and `AAR_BLOCKF_IN_USE`.

`aar_block_open(name, mode, &info)` opens a store for reading
(`AAR_BLOCK_READ`) or for reading and writing
(`AAR_BLOCK_READ | AAR_BLOCK_WRITE`) and returns a block id of 0 or more.
Block ids are their own id space; they are not file descriptors. A write
open is exclusive: it is `AAR_E_BUSY` while any other app, or the platform,
has the store open, and a read open is `AAR_E_BUSY` while a writer has it.
A write open of a read-only store is `AAR_E_ACCES`; open it for reading
instead, or tell the user.

```c
aar_block_info info;
static uint8_t sector[512];
int id = aar_block_open("dos-c", AAR_BLOCK_READ | AAR_BLOCK_WRITE, &info);

if (id == AAR_E_ACCES)
    id = aar_block_open("dos-c", AAR_BLOCK_READ, &info);
if (id >= 0 && info.sector_size == sizeof sector &&
    aar_block_read(id, 0, 1, sector) == AAR_OK) {
    /* sector 0, the boot sector of the image */
}
```

`aar_block_read` and `aar_block_write` move 1 to `max_sectors` sectors and
park the app until the transfer is done. The buffer needs no alignment. A
write is on the medium only after `aar_block_flush` returns, so flush where
the emulated machine flushes its disk cache, or on a timer. `aar_block_close`
flushes, and the runtime flushes and closes every store when the app ends,
however it ends.

To keep a frame loop running during a transfer, use `aar_block_read_async`
or `aar_block_write_async`, which return a ticket at once, and poll
`aar_block_collect` once per frame. `AAR_E_BUSY` means the transfer still
runs; `AAR_OK` consumes the ticket and gives the transfer's result in
`status`. Leave the buffer alone until then. An app has one pending block
ticket, and it stays pending until `aar_block_collect` consumes it, even when
the transfer has already finished, so a second submission before that is
`AAR_E_BUSY`.

Without the group, keep the image in an AmigaDOS file and use
`aar_file_seek` and `aar_file_read` (or the
[asynchronous file calls](#stream-files-without-stalling-the-app)). That path
goes through the client, and it works on every platform.

**ZZ9000 note.** A store is a preallocated image file in a folder on the
FAT32 partition of the card's SD card.

## Building

### The SDK image

The SDK image `ghcr.io/blitterstudio/aar-sdk` has Arm GNU Toolchain 15.3.rel2
for both targets (`arm-none-eabi` and `aarch64-none-elf`), a PIC newlib sysroot
for each (stock newlib is not position-independent and cannot satisfy the
loader), a PIC C++ runtime in the same sysroots ([C++ apps](#c-apps)) and this
repository at `/opt/aar-sdk`. It sets `AAR_SDK`,
`AAR_SYSROOT_A32` and `AAR_SYSROOT_A64`. Build it yourself with:

```sh
docker build -f docker/Dockerfile -t aar-sdk .
```

from the root of this repository. Outside the image, install Arm GNU Toolchain
15.3.rel2, run `AAR_PROFILE=a32 ./build_pic_newlib.sh` and
`AAR_PROFILE=a64 ./build_pic_newlib.sh` for the profiles you need, and
`./build_pic_libstdcxx.sh` with the same `AAR_PROFILE` and `AAR_SYSROOT` if
apps use C++. Point `AAR_SYSROOT_A32` and `AAR_SYSROOT_A64` at their output, and
set `AAR_SDK` to the root of this repository. Freestanding apps (below) need no
sysroot.

### The note

One source file declares the note:

```c
#include <aar/app.h>
#include <aar/note.h>

/* stack bytes (0 = 1 MiB), min heap MiB, groups required, groups optional;
   no ';' */
AAR_NOTE(0, 0, AAR_GROUP_DISPLAY | AAR_GROUP_INPUT, AAR_GROUP_AUDIO)

int aar_main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    return 0;
}
```

`AAR_NOTE` declares the profile of the compiler, the API major, and
`AAR_API_MINOR` as the minor the app needs. `AAR_NOTE_EX` takes an explicit
minor, for an app that can run with an older supported minor. Require a group only
if the app cannot work without it: the runtime refuses the load with
`AAR_E_NOGROUP` when a required group is absent. List a group as optional if the
app can run without it but a launcher might want to prepare for it. At run
time, test the `groups` word that `aar_get_info` fills for an optional group. A
host build (a compiler that is not an Arm target, or `AAR_HOST` defined)
expands the macros to nothing.

The stack size is 0 for the default of 1 MiB, or a multiple of 16 from 64 KiB
up to the platform's maximum. Every platform takes at least 1 MiB; the ZZ9000
takes up to 64 MiB (see `docs/app-runtime.md` in zz9000-firmware), and a
platform refuses a larger stack at load with `AAR_E_INVAL`. `aar-check` and
`AARProbeFile` do not know the platform, so they check only what every
platform agrees on: the minimum, the multiple of 16, and on A32 that the image
and the stack fit the 4 GiB address space together.

### With make

```make
AAR_SDK ?= /opt/aar-sdk
APP := myapp
SRCS := main.c render.c
include $(AAR_SDK)/mk/aar.mk
```

`make` builds `build/a32/myapp.elf` and `build/a32/myapp.map`. Set
`AAR_PROFILE=a64` for the A64 image (`build/a64/myapp.elf`); `a32` is the
default. `make check` also runs `aar-check`, and `make clean` removes the build.
`CFLAGS`, `CXXFLAGS` and `LDLIBS` set before the include are added to the SDK's
flags. `AAR_FREESTANDING=1` selects the freestanding mode. A `.cpp`, `.cc` or
`.cxx` file in `SRCS` makes it a C++ app ([C++ apps](#c-apps)).

### With CMake

```cmake
cmake_minimum_required(VERSION 3.16)
project(myapp C ASM)
include("${AAR_SDK}/cmake/aar.cmake")
aar_add_executable(myapp SOURCES main.c render.c)
```

Configure with
`-DCMAKE_TOOLCHAIN_FILE=$AAR_SDK/cmake/aar-toolchain-a32.cmake` (or
`aar-toolchain-a64.cmake`). `aar_add_executable(<name> SOURCES ... [FREESTANDING]
[PROFILE a32|a64])` links the image and runs `aar-check` after the link. To
build both profiles, configure separate build directories with their
respective toolchain files. `PROFILE` checks that the target matches the
configured toolchain; it does not select a different compiler.
A project with C++ sources lists `CXX` in `project()`:
`project(myapp C CXX ASM)`.

### Checking an image

```text
tools/aar-check [--profile a32|a64] app.elf [more.elf ...]
tools/aar-check --expect-note app.elf STACK_BYTES MIN_HEAP_MIB GROUPS_REQUIRED GROUPS_OPTIONAL
tools/aar-check --no-libc app.map
```

The profile is inferred from the ELF class when `--profile` is omitted. The exit
code is 0 when every check passes, 1 when a check failed, and 2 for a usage
error. `aar-check` applies the rules the runtime applies at load:

- The image is a position-independent executable (`ET_DYN`).
- The ELF class, data, machine and flags match the profile (A32: `ELFCLASS32`,
  `EM_ARM`, EABI version 5, hard-float flag set; A64: `ELFCLASS64`,
  `EM_AARCH64`, flags 0).
- There is no `PT_INTERP` and no `DT_NEEDED`, there are at most four `PT_LOAD`,
  and none is both writable and executable.
- Relocations come from the dynamic segment and are `R_ARM_RELATIVE` (A32) or
  `R_AARCH64_RELATIVE` (A64) only, with no symbol, in a `REL` or `RELA` table
  or, from API minor 8, a `RELR` table. No relocation targets a word of a
  relocation table.
- The entry point is inside an executable segment.
- Exactly one AAR note is present and valid. The stack size is checked as
  far as every platform agrees (see [The note](#the-note)), not against a
  platform's maximum.
- An A64 image has no thread-local storage: no `PT_TLS` and no TLS section.
  This rule is the SDK's, not the standard's ([Threads](#threads)); an A32
  image may have `PT_TLS`.

`--no-libc` checks the link map of a freestanding build.

### Packed relocations

Every pointer in initialized data, every C++ vtable and every entry of a
dispatch table is a relocation, and GNU ld writes each one as an 8-byte `REL`
entry on A32 (24-byte `RELA` on A64). A large port carries megabytes of them:
the full FBNeo image has about a million, an 8 MB table that the platform reads
and walks at every load. A `RELR` table (spec 2.2) names the same words in
about one bit each. GNU ld for `arm-none-eabi` cannot write one, so the SDK
packs the table after the link:

```text
tools/aar-pack-relocs [--profile a32|a64] [-o OUT] app.elf
```

With make, set `AAR_PACK_RELOCS=1`; with CMake, configure with
`-DAAR_PACK_RELOCS=ON`. The tool rewrites the image in place (or to `OUT`),
checks the result with `aar-check`, and compares its relocations and addends
with those of the input. The SDK's linker scripts put the relocation table at
the end of the read-execute segment, so the file also gets shorter by whole
pages. Virtual addresses do not change, so symbols, link maps and crash
addresses stay valid.

A packed image requires API minor 8: the tool raises the note's
`api_minor_required` to 8 when it is lower. A runtime of minor 7 or older
refuses such an image as malformed; `aar-run` on an `aar.library` of minor 8
reports that the platform's API is too old instead. Keep the default
(`AAR_PACK_RELOCS=0`) for an app that must also run on older runtimes.

## Freestanding apps

An app can leave the C library out. Build it with `AAR_FREESTANDING=1` in the
make include, with `FREESTANDING` on `aar_add_executable`, or configure CMake
with `-DAAR_FREESTANDING=ON` to make every target freestanding. The image links
`crt0`, the app, `libaar` and `libgcc`. The PIC sysroot is not needed for make
or for `-DAAR_FREESTANDING=ON`. Without that option the CMake toolchain file
still looks for the sysroot, so a project that mixes a `FREESTANDING` target
with normal targets sets it for the normal ones. The macro `AAR_FREESTANDING` is
defined for the app's sources, so one file can build in both modes.

What differs:

- `crt0` still runs `.preinit_array` and `.init_array`, so a `constructor`
  function works, and passes the value `aar_main` returns to
  `aar_exit`. Nothing flushes stdio or runs `atexit` handlers.
- There is no C++ runtime. The make include and `aar_add_executable` refuse C++
  sources in this mode, because `libstdc++` sits on newlib. Use the libc flavor
  for C++.
- There are no threads and no thread-local storage: `libaar/posix` is not on
  the include path. On A32 an access to a thread-local variable fails to link
  for want of `__aeabi_read_tp`, and `aar-check` refuses an A64 image that has
  one.
- The link has no `-lc` and no `-lm`, and `--no-undefined` stays. A call to
  `malloc`, `printf`, `strlen` or `sinf` fails at link time. Integer division
  comes from `libgcc` where the CPU has no divide instruction.
- `libaar` leaves out its libc glue (`syscalls.c`): there is no `_sbrk`,
  `_write` or `_exit`. Write output with `aar_log` or `aar_console_write`.
- `aar_alloc` and `aar_free` are not declared. The app brings its own allocator
  over the heap. `aar_heap_range` reports the committed span, `aar_heap_grow`
  commits whole granules at its end and returns the old break, and
  `aar_heap_shrink` gives them back. Shared buffers work as before.
- `libaar` has weak `memcpy`, `memmove`, `memset` and `memcmp`
  (`libaar/src/freestanding.c`). GCC calls them for struct copies and zero
  initialisers even when the source never names them, and `libgcc` does not
  provide them. Define your own strong versions to replace them. No other
  `<string.h>` function exists in this mode.

After linking, the make include and the CMake function run `aar-check --no-libc`
on the link map. It fails when any archive other than `libaar` and `libgcc`
appears, for example when `LDLIBS=-lc` brings newlib back. `templates/freestanding.c`
is a worked app with a bump allocator over the heap, a hand-written hash and its
own number formatting. The make include keeps each mode's objects and archive in
their own directory under the build directory, so switching `AAR_FREESTANDING` in
one build directory never reuses the other mode's `crt0.o` or archive members.

## The libc layer

In the normal (libc) flavor, `libaar` has two layers. The wrappers, crt0 and
the linker script are layer 1. Layer 2 is the glue that lets a PIC newlib
program run:

- `_sbrk` is built on `aar_heap_grow` and `aar_heap_shrink`, so `malloc` works
  and a failed growth is a NULL return.
- fd 0, 1 and 2 are the console: `read`, `write`, `printf`, `puts`, `scanf`.
  `isatty` returns 0.
- fd 3 and above are files, over `aar_file_*`: `open`, `close`, `read`, `write`,
  `lseek` and `fstat`. `fopen`, `fread`, `fwrite`, `fseek` and `fclose` work.
  `open` passes `O_CREAT`, `O_TRUNC` and `O_EXCL` to the client as
  `AAR_FILE_CREATE`, `AAR_FILE_TRUNCATE` and `AAR_FILE_EXCL` in one
  `aar_file_open` call, with no separate existence check. How exclusive
  `O_EXCL` is depends on the client; see `aar_file_open` in the API reference.
  `stat` and `fstat` return -1 with `errno` set to `EOVERFLOW` when the size
  does not fit `off_t`, which is 32 bits on A32 (a file of 2 GiB or more);
  `lseek` does the same for a position. A64 has a 64-bit `off_t`. For a
  64-bit size on A32 use `aar_file_stat`.
  `stat` and `lstat`, which is the same call because there are no links, also
  give permission bits and the date: the owner's read, write and execute bits
  are set when `AAR_PROT_READ`, `AAR_PROT_WRITE` and `AAR_PROT_EXECUTE` are
  clear in `aar_stat.protect`, and group and other get the owner's read and
  execute bits. A file made with default AmigaDOS bits therefore shows 0755.
  The table has no call that stats an open file, so `open` keeps the path it
  opened, after the resolution below, and `fstat` takes the size from the
  descriptor and the mode, permission bits and date from `aar_file_stat` on
  that path. After the file is renamed, or the path is replaced, that path
  names another file or none: `fstat` then reports the other file's mode and
  date with the open file's size, or, when the stat fails, a regular file
  with the mode 0644 and the date 0. A descriptor that `aar_file_open` returned
  directly has no path and always gets that answer. `open` allocates what it
  keeps before it asks the client, so an `open` that fails with `ENOMEM` has
  not created or truncated the file.
- Paths and the working directory: the libc keeps a working directory for the
  process and resolves every path it is given against it before the
  `aar_file_*` call: `open` and `fopen`, `stat`, `lstat`, `unlink`, `remove`,
  `rename`, `mkdir`, `rmdir`, `truncate`, `chmod`, `utime`, `utimes`,
  `utimensat`, `opendir` and `chdir`. A path with a volume or assign prefix (a
  `:` in its first component) goes to the client unchanged, and the client
  decides whether it allows it (`aar-run ABS`). A path that starts with `/`
  starts at the client's root; before this resolution such a path reached the
  client, which refused it. Any other path starts at the working directory.
  `.` and `..` are folded as text. A `..` that climbs above the root stays at
  the front of the path, so the client refuses it with `EACCES`, and above a
  volume it stops at the volume (`DH0:Games` and `..` give `DH0:`). The root
  itself reaches the client as `.`. A resolved path longer than 255 bytes is
  `ENAMETOOLONG`, and an empty path is `ENOENT`. The working directory starts
  at the client's root. `chdir` resolves its path as the other calls do,
  checks with `aar_file_stat` that the result is a directory (`ENOTDIR`
  otherwise) and keeps exactly that string, so `chdir(p)` and `stat(p)` name
  the same directory. A volume path is therefore kept as given. When a
  relative path is resolved against a working directory on a volume, the
  working directory is first read as AmigaDOS reads it: a `/` that starts a
  component (one right after the `:`, or the second of two) is the parent,
  and any name, `.` and `..` too, is a name. After `chdir("DH0:a//b")` a
  relative `x` gives `DH0:b/x`. `getcwd` returns `/` at the root, `/a/b`
  under it and, after a `chdir` to a volume, the volume path as `chdir` kept
  it, such as `DH0:Games`, so a path built from it resolves to the same
  place. `getcwd` with a NULL buffer allocates one with `malloc`. The
  `aar_file_*` calls do not know the working directory: they still take
  paths from the client's root.
  `fchdir` is not provided.
- Directories: `opendir`, `readdir`, `rewinddir` and `closedir` work over
  `aar_file_list_*`. `<dirent.h>` gets its types from `libaar/posix`;
  `struct dirent` has `d_name`, `d_type` (`DT_DIR` or `DT_REG`) and `d_ino`,
  which is never 0 and is not a file identity. The listing has no `.` and `..`
  entries. `rewinddir` opens the list again, so it sees files added since.
  When the runtime answers the close of a list with `AAR_E_BUSY`, the list is
  still open: `closedir` then fails with `EBUSY` and keeps the stream, so a
  later `closedir` can close it, and `rewinddir` keeps the old list until the
  next `readdir`, which closes it before it opens the list again (or fails
  with `EBUSY` while the close is still refused).
  The other functions that newlib's `<dirent.h>` declares
  (`readdir_r`, `scandir`, `alphasort`, `seekdir`, `telldir`, `dirfd`,
  `fdopendir`) are not provided and fail to link.
- Changing files and directories uses the calls of API 0.6 and needs a client
  that serves them (`errno` is `ENOSYS` when it does not). `unlink` and `remove`
  delete a file or an empty directory; a directory that is not empty is
  `ENOTEMPTY`. `rename` replaces an existing target, as POSIX says, through
  `AAR_RENAME_REPLACE`. AmigaDOS has no atomic replace, so the client deletes
  the target and then renames, and a failure in between loses the target; a
  rename across volumes is `EINVAL`. `mkdir` ignores its mode, `rmdir` refuses
  a file with `ENOTDIR`, `ftruncate` and `truncate` shorten a file or extend it
  with zero bytes, and `utime`, `utimes` and `utimensat` set the modification
  time; the access time is ignored. `chmod` maps the owner's read, write and
  execute bits to the AmigaDOS bits, which deny when set: a mode without
  write also denies delete, and the archive, pure, script and hold bits stay
  as they were. Group, other, set-id and
  sticky bits have no meaning and are ignored. Newlib's `<utime.h>` has no
  prototype for `utime`; declare it yourself or use `utimes`. `link`, `fchmod`,
  `symlink`, `readlink` and `fsync` are not provided and fail to link.
- Dates of open files: AmigaDOS dates a file that was written when it is
  closed, so a date set while the file is open would be lost. The libc keeps
  such a date as the pending date of the resolved path, shared by every
  descriptor that `open` has open on it. `futimes` and `futimens` set it.
  `utime`, `utimes` and `utimensat` set the date at once and, while a
  descriptor has the path open for writing, also make it the pending date, so
  that a copy can open the target, write it, set the source's date and then
  close. While such a descriptor is open, a client that refuses the date
  because the file is in use does not make the call fail; a date the client
  refuses for another reason fails the call and leaves the pending date as
  it was. `fstat` reports the pending date. The `close` after which no
  descriptor has the path open for writing sets it with `aar_file_set_date`
  once the client has closed the file; an earlier close leaves it to the
  descriptors still open.
  `UTIME_NOW` and `UTIME_OMIT` work in `futimens` and `utimensat`, which take
  only `AT_FDCWD` as the directory unless the path is absolute.
  `close` returns 0 when the client closed the file, even when setting the
  pending date then fails: the data is on disk, and the file keeps the date
  of its close. Like `fstat`, the date goes to the path the file was opened
  with, which after a rename can name another file.
- Time: `gettimeofday` and `time` read the wall clock through
  `aar_time_unix_us`, in UTC (set `TZ` for `localtime`). `clock` and `times`
  count `aar_time_us` from the start of the program, all of it as user time.
  `clock_gettime` reads `CLOCK_REALTIME` from `aar_time_unix_us` and
  `CLOCK_MONOTONIC` from `aar_time_us`, both with a resolution of 1
  microsecond. `nanosleep`, `clock_nanosleep`, `usleep` and `sleep` sleep the
  calling thread ([Threads](#threads)).
- The environment: `getenv`, `setenv`, `unsetenv` and `putenv` use a table
  inside the app. `getenv` asks the client (`aar_env_get`, the `ENV:`
  variables) the first time it sees a name and keeps the answer, so the
  pointer it returns stays valid until that name is set or unset and later
  changes on the Amiga are not seen. `setenv`, `unsetenv` and `putenv` change
  only that table and never the Amiga's variables; `putenv` copies its string.
  Newlib's own readers of the environment, such as `tzset`, and `libstdc++`
  see the same table. `environ` stays empty. `libaar` defines these as
  `__wrap_getenv` and `__wrap__getenv_r`, and the make include and
  `aar_add_executable` link with `-Wl,--wrap=getenv -Wl,--wrap=_getenv_r`, so
  every reference lands on `libaar` and newlib's `getenv.o` and `getenv_r.o`
  are never taken from `libc`, whatever the order of the archives. A link
  that does not use those two includes must pass the same two options, or
  `getenv` comes from newlib and reads an empty `environ`. `sysconf` is
  wrapped the same way (`-Wl,--wrap=sysconf`, `__wrap_sysconf`): it answers
  the page size (4096), the clock tick and the number of processors (1).
- With `AAR_GROUP_NET`, the BSD socket functions: `socket` and the rest, over
  `aar_net_*`. A socket is a descriptor, so `read`, `write` and `close` work
  on it. See [Networking](#networking).
- `exit` flushes stdio, runs the `atexit` handlers, and ends in `aar_exit`.
  The handlers run in reverse order of registration. Their number is limited
  only by the heap: newlib keeps the first 32 in a static block and allocates
  a block for each further 32 with `malloc`. Stock newlib allocates those
  blocks only in a build where the target supplies `malloc`
  (`MALLOC_PROVIDED`), so `build_pic_newlib.sh` patches it to allocate them in
  the SDK's build too. The patch also keeps every block until the app ends,
  so a handler that calls `__cxa_finalize` cannot free a block that `exit`
  is still walking. The destructors of C++ objects with static storage
  duration share the same list (`__cxa_atexit`).
- `aar_alloc(bytes, align)` and `aar_free(p)` are `malloc` with an alignment.
  Shared memory is `aar_shared_alloc`, and the two allocators do not mix.
- `getentropy` is `aar_random_bytes`, and `arc4random` takes its key from it.
  See [Random numbers and TLS](#random-numbers-and-tls).
- POSIX threads, run cooperatively: see the next section.

### Threads

The libc flavor runs POSIX threads on the app's one CPU thread
(`libaar/src/threads.c`, linked into every libc-flavor app). `pthread.h` and
`semaphore.h` come from `libaar/posix`, and C++ builds `std::thread` and the
rest of the thread support library on them ([C++ apps](#c-apps)). The runtime
is not involved: threads work on every runtime, and the specification still
gives an app one thread.

Cooperative means:

- A thread runs until it blocks, sleeps, yields or ends. These calls switch
  threads: the waits on a mutex, condition variable, read-write lock or
  semaphore, `pthread_once` while another thread runs the function,
  `pthread_join`, `pthread_exit`, `sched_yield`, the sleeps (`nanosleep`,
  `clock_nanosleep`, `usleep`, `sleep`), and `aar_yield` and `aar_sleep_us`.
  Once the app has created a thread, `aar_yield` runs the other ready threads
  before it yields to the runtime, and `aar_sleep_us` sleeps only the calling
  thread. Nothing else switches. No timer preempts a thread and no two threads
  run at the same time, so threads give an app structure, not speed.
- A loop that waits for another thread without one of these calls never
  ends, because the other thread never runs. Wait on a condition variable or a
  semaphore, or call `sched_yield` in the loop.
- A runtime call that parks blocks every thread: file and console I/O,
  `aar_msg_wait`, a display flip, `aar_gl_swap`, a block transfer, a network
  call that waits. Keep these calls short, or give one thread the device.
- When no thread is ready, the scheduler sleeps in the runtime until the
  earliest timed wait or sleep is due. When every thread is blocked and none
  waits with a timeout, nothing can wake them: the app prints
  `aar threads: deadlock: every thread is blocked and none waits with a timeout`
  on the console and ends through `abort`, with status 1.
- A stop belongs to the app. Any thread may poll `aar_should_stop` or see
  `AAR_EV_STOP`, and the app ends its threads by returning from `aar_main` or
  calling `exit`. A stop ends every sleep early, as it ends `aar_sleep_us`:
  `nanosleep`, `usleep` and `clock_nanosleep` fail with `EINTR` while time is
  left, `sleep` returns the seconds left, and a sleep that starts while the
  stop is pending only lets the other threads run once. A loop that sleeps
  again for the time left, as `std::this_thread::sleep_for` does, keeps
  letting the other threads run until its time is up. Timed waits still run
  to their deadline. Poll `aar_should_stop` in the loop of every thread that runs long,
  so the app ends within the stop grace time.
- `exit` from any thread ends the app, and so does a return from `aar_main`.
  The other threads do not run again; the `atexit` handlers and the global
  destructors run on the thread that called `exit`. `pthread_exit` in the main
  thread lets the other threads run to their end, and the app then exits with
  status 0.

Stacks. A thread created without an attribute gets 1 MiB of stack from the
heap; `pthread_attr_setstacksize` sets another size, at least
`PTHREAD_STACK_MIN` (16 KiB). Runtime calls run on the calling thread's stack,
so leave room for them. A 64-byte canary sits at the low end of each thread
stack, and the scheduler checks the canary of every thread that gives up the
CPU. When the canary is damaged the app prints
`aar threads: thread N overflowed its stack of B bytes` and ends through
`abort`, with status 1. The check finds an overflow only at the thread's next
switch, and an overflow that skips past the canary goes unseen, so size the
stacks with room to spare. The main thread runs on the stack the note asks
for.

Per-thread state. `errno` and newlib's other per-thread state follow the
thread: newlib's `_impure_ptr` points to the running thread's
`struct _reent`. The floating-point status and control registers (FPSCR on
A32, FPCR and FPSR on A64) belong to the thread too: a new thread starts with
the values of the thread that created it. newlib's locks (`malloc`, stdio,
`atexit`, the time zone) are the scheduler's mutexes, so a thread that holds a
stream with `flockfile` across a sleep makes the other threads that use it
wait. The working directory belongs to the process, as in POSIX: a `chdir` in
one thread changes it for all of them, and no thread switch happens while a
path is resolved against it. `pthread_key_create`, `pthread_getspecific` and
`pthread_setspecific` work on both profiles, and a key's destructor runs when
a thread ends.

Thread-local variables (`thread_local`, `_Thread_local`, `__thread`) work on
A32. The SDK compiles A32 code with `-mtp=soft -ftls-model=local-exec`: a
thread-local access calls `__aeabi_read_tp` in `libaar`, and the link turns
the variable into a constant offset from the thread pointer, so the loader
sees no TLS relocation. `libaar` gives every thread its own copy of `.tdata`
and a zeroed `.tbss`, the main thread before the first constructor runs, and
frees it when the thread ends. The image has a `PT_TLS` segment, which a loader
does not act on. An object compiled without `-mtp=soft` reads the thread
pointer from TPIDRURO, which is not the app's; one compiled with another TLS
model leaves a dynamic relocation that `aar-check` refuses, or needs
`__tls_get_addr`, which `libaar` does not have. A64 apps have no thread-local
storage yet: the A64 thread pointer is the TPIDR_EL0 register, which the
standard does not give the app, and `aar-check` refuses an A64 image with a
`PT_TLS` segment or a TLS section. Use pthread keys there.

**ZZ9000 note.** On core 1, TPIDRURO points to the firmware's per-core data.
`-mtp=soft` keeps compiled code from reading it as a thread pointer.

Not provided: cancellation (`pthread_cancel` fails with `ENOSYS`), scheduling
policies and priorities, process-shared objects, named semaphores
(`sem_open`), the barriers and spin locks of `pthread.h` (C++ has
`std::barrier`), `pthread_kill` and per-thread signal masks.
`sysconf(_SC_NPROCESSORS_ONLN)` is 1. `time.h` declares the per-process timers
(`timer_create` and the rest) because it sees `_POSIX_TIMERS`; they are not
provided and fail to link. The freestanding flavor has no threads and no
thread-local storage.

## C++ apps

A C++ app uses the libc flavor. List `.cpp`, `.cc` or `.cxx` files in `SRCS`
(make) or `SOURCES` (CMake, with `CXX` in `project()`), next to C files or
instead of them. `templates/cxx_hello.cpp` is a worked app: a global object
with a constructor and a destructor, `std::vector` and `std::string`, `new` and
`delete`, a virtual call, RTTI, and `throw` and `catch`. `aar_main` has C
linkage in `aar/app.h`, so a definition after the include keeps it; the template
writes `extern "C"` to make that visible.

What the build does:

- C++ sources compile with `arm-none-eabi-g++` or `aarch64-none-elf-g++`, the
  profile flags and the code-generation flags of the C sources (`-fPIE -O2
  -ffp-contract=off -Wall -Wextra -Werror`), and `-std=gnu++17`. Flags in
  `CXXFLAGS` (make) or `CMAKE_CXX_FLAGS` (CMake) come after them, so
  `-std=gnu++20` or `-fno-rtti` there takes effect.
- The GNU dialect matters for ports. With a strict `-std=c++17` or
  `-std=c++20`, g++ defines `__STRICT_ANSI__` and newlib then hides its POSIX
  declarations: `fileno`, `setenv`, `futimens`, `utimensat`, `AT_FDCWD`,
  `UTIME_OMIT` and others. On Linux the same code builds, because g++ always
  defines `_GNU_SOURCE` there. A project that sets a strict standard needs
  `-D_DEFAULT_SOURCE` (or a `gnu++` standard) to see them; in CMake,
  `CMAKE_CXX_EXTENSIONS` is on by default and gives the `gnu++` form.
- The link adds `libstdc++` and `libgcc_eh` from the sysroot, and uses
  `libaar/<profile>/aar-cxx.ld` in place of `aar.ld`. `libaar/src/cxx.c` is
  linked in as an object. A C-only app keeps `aar.ld` and does not change.
- The runtime is not the toolchain's. The archives that come with Arm GNU
  Toolchain cannot be linked into an app: on A32 they are Thumb code with
  absolute relocations, and on A64 `ld -z text` stops with `read-only segment
  has dynamic relocations`. `build_pic_libstdcxx.sh` builds `libstdc++`,
  `libsupc++` and `libgcc_eh` with `-fPIC` from the GCC source of the toolchain
  release (GCC 15.3.1), in ARM state on A32, and installs them next to the PIC
  newlib, with the C++ headers of that build in
  `<sysroot>/<target>/include/c++/15.3.1`. C++ sources compile against those
  headers (`-nostdinc++` and `-isystem`), not the toolchain's. The library
  configuration is the toolchain's with the posix thread model on
  [libaar's threads](#threads): the script stops unless the generated
  `bits/c++config.h` differs from the toolchain's only in the macros of the
  thread support library and its clocks and sleeps, `bits/gthr-default.h` is
  the toolchain's `bits/gthr-posix.h`, and every other header is the
  toolchain's. Without the PIC runtime or its headers in the sysroot, a build
  with C++ sources stops with a message that names the script.

What works:

- Global and namespace-scope objects. Their constructors run from
  `.init_array` before `aar_main`, and their destructors run when `aar_main`
  returns or the app calls `exit`, because `libaar/src/cxx.c` supplies
  `__dso_handle` and newlib's `exit` runs the `__cxa_atexit` list. Function-level
  statics work.
- `operator new` and `operator delete`, including the sized and aligned forms,
  call newlib's `malloc` and `free`, so they use the private heap that
  `_sbrk` grows ([The libc layer](#the-libc-layer)). A failed allocation throws
  `std::bad_alloc`, or ends in `std::terminate` when exceptions are off.
- The containers and strings, algorithms, smart pointers, `std::function`,
  `std::optional`, `std::variant` and `<sstream>`. `<iostream>` works and
  writes `std::cout` to the console, and `<fstream>` works over the file calls.
  Both pull in the locale code and add 600 to 700 KiB to the image, so a small
  app prefers `aar_log` or `printf`.
- `std::chrono::system_clock::now()` uses the platform wall clock through
  `clock_gettime(CLOCK_REALTIME)`, and `std::chrono::steady_clock` is
  monotonic, on `aar_time_us` through `clock_gettime(CLOCK_MONOTONIC)`.
- Threads, on [libaar's cooperative threads](#threads): `std::thread`,
  `std::jthread` with `std::stop_token`, `std::mutex`, `std::recursive_mutex`,
  `std::timed_mutex`, `std::shared_mutex`, `std::condition_variable` and
  `std::condition_variable_any`, `std::call_once`,
  `std::this_thread::sleep_for` and `yield`, `std::async` with
  `std::launch::async` and the futures, `<semaphore>`, `<latch>` and
  `<barrier>`. An exception thrown and caught on one thread does not disturb
  another thread's. `thread_local` works on A32; on A64 use pthread keys.
  `std::thread::hardware_concurrency()` is 1. The cooperative rules apply: a
  thread runs until it blocks, sleeps or yields, so a spin on a
  `std::atomic` without `std::this_thread::yield` never ends. The function
  passed to `std::call_once` must not throw, because `pthread_once` is C code
  without unwind tables and the exception ends in `std::terminate`.
- Exceptions and RTTI, on by default. See the next paragraphs.

Exceptions. With `AAR_CXX_EXCEPTIONS=1` (the make default) or
`-DAAR_CXX_EXCEPTIONS=ON` (the CMake default) C++ sources compile with
`-fexceptions`. On A32 the unwind tables are `.ARM.exidx` and `.ARM.extab`,
which `aar-cxx.ld` places in the read-only segment between `__exidx_start` and
`__exidx_end`. On A64 they are `.eh_frame` and `.gcc_except_table`; the
`.preinit_array` entry in `libaar/src/cxx.c` registers `.eh_frame` with
`__register_frame` before any C++ constructor runs, at any priority, because bare-metal libgcc has no
`dl_iterate_phdr`. Both table forms hold PC-relative words, so the image still
has no relocation but `R_ARM_RELATIVE` or `R_AARCH64_RELATIVE`, and `aar-check`
passes: the rules of the specification are unchanged. An exception thrown in
C++ code and caught in C++ code works across any number of C++ frames, and
through the library's own frames. C code of the SDK build has no unwind tables
(`-fno-unwind-tables`), so an exception must not cross a C function such as a
`qsort` comparator. An exception nobody catches prints
`terminate called after throwing an instance of 'T'` on the console and ends the
app with status 1.

`AAR_CXX_EXCEPTIONS=0` (or `-DAAR_CXX_EXCEPTIONS=OFF`) compiles C++ with
`-fno-exceptions -fno-unwind-tables -fno-asynchronous-unwind-tables`. The link
is the same, and the image is only a few KiB smaller, because `libstdc++` itself
is built with exceptions: `new` and the library's checks still contain `throw`
sites, and a throw from them with no table to find ends in `std::terminate`.
RTTI stays on in both modes. `-fno-rtti` in `CXXFLAGS` turns it off.

What does not work:

- The freestanding flavor. See [Freestanding apps](#freestanding-apps).
- `std::random_device` returns a fixed sequence, because the SDK builds
  `libstdc++` without an entropy source. For a game, seed a generator from
  `aar_time_us()`. For keys, use `getentropy`
  ([Random numbers and TLS](#random-numbers-and-tls)).

## Running on AmigaOS

Use [`aar-run`](../client/run/README.md), the reference Shell command and
Workbench tool. It uses `aar.library` ([client API](aar-client-api.md)) and
`aar_serve` ([serve API](aar-serve-api.md)) on any supported platform.
The manual is the reference for arguments, ToolTypes, exit codes and platform
requirements.

**ZZ9000 note.** Use firmware and `aar.library` that support the app's API
version. The 0.6 draft does not accept images built for the 0.5 draft.
See the firmware's
[runtime contract](https://github.com/BlitterStudio/zz9000-firmware/blob/master/docs/app-runtime.md)
and the manual's [platform notes](../client/run/README.md#platform-notes).
Do not include firmware headers in an app.

Shell:

```text
Stack 32768
aar-run RAM:app.elf [ROOT=<dir>] [ABS] [MAXMEM=<MiB>] [HOSTMEM=<MiB>] [WEIGHT=<n>] [AUDIO=AHI] [NET] [args]
```

`argv[0]` is the ELF file name; further tokens are the app's arguments.
aar-run checks the image and requested limits against `AARInfo` before
taking a claim where possible. `ROOT` sets the directory of the app's relative
paths (the current directory when omitted), `ABS` lets the app open paths with
a volume or assign name, `MAXMEM` caps private memory, `HOSTMEM`
sets the shared-buffer limit (the platform default when omitted), and
`AUDIO=AHI` selects AHI instead of the platform audio path. `NET` allows the
app to use the network (off by default; see [Networking](#networking)). See the
[manual](../client/run/README.md) for Shell and Workbench use.

### The client library

`aar.library` ([aar-client-api.md](aar-client-api.md)) is the client library on
every platform, for programs that run apps without aar-run. A handle belongs to
the task that opened it; do not use or close it from another task. A task that
dies holding a handle loses it within about a second. `AARStart` passes `argv`
unchanged, so put the program name in `argv[0]` if the app expects the aar-run
convention. `notify_port` receives at most one outstanding event (message,
completion or fault). Before closing a handle, drain the notify port and read
messages until none is queued. A task has one signal bit shared by all its
handles, not one per handle.

Use [`templates/echo.c`](../templates/echo.c) for a message peer and
[`templates/ringflood.c`](../templates/ringflood.c) for queue load testing.
The [waveform viewer](../examples/README.md#waveform-viewer) is a native
Intuition window that runs an ARM worker through `aar_serve` and draws the
peaks the worker publishes in a shared buffer.
The [expander](../examples/README.md#expander) does the same and writes the
file the worker produced while it polls a progress word.
The [firmware SDK smoke guide](https://github.com/BlitterStudio/zz9000-firmware/blob/master/sdk/docs/zz9k-release-smoke.md)
describes its ZZ9000 test tools.

### Scheduling and shared resources

The standard does not prescribe a scheduler. Read
[spec section 5.6](../spec/aar.md#56-concurrent-apps) for the
weight convention and admission limits. Release scarce resources promptly.

**ZZ9000 note.** Its scheduler, audio stream count and GL ownership are
documented in the firmware's
[runtime contract](https://github.com/BlitterStudio/zz9000-firmware/blob/master/docs/app-runtime.md).
Apps must not depend on the scheduler quantum or API-body preemption policy.

## Running on a PC

The [host-runner manual](../host-runner/README.md) describes native PC builds,
its options and differences from a target. SDL2 supplies display, input,
audio and, when SDL can create a compatible desktop OpenGL context, GL.
The runner does not load an ARM ELF. Use it for app logic, input scripts
and filesystem tests, then check rendering, timing, memory limits and
watchdog behaviour on the target. For a third-party project, use
`aar_host_executable` from the runner's CMake file.

Build the examples with the [native runner CMake project](../host-runner/README.md#build).
From the repository root on Linux or macOS, run this display smoke test:

```sh
./build-host/pixels --headless --frames 2 --dump-front build-host/frame.bin
```

For an interactive run, use `./build-host/pixels --scale 2` and press a key
to exit. Use the runner's [input scripts](../host-runner/README.md#input-script)
to repeat input paths in your own app.

## Debugging

On a fault the client can read the fault class, the raw syndrome, the processor
state, `pc`, `sp`, `lr`, the fault address, the exit code and the load base. On a
watchdog stall (`AAR_END_STALL`) it reads `pc`, `sp` and `lr` as the watchdog
found them, with class `AAR_FAULT_NONE`. In both cases the platform also copies up
to 512 bytes of the app's stack, from `sp` upward, which the client reads with
`AARReadStack`. aar-run prints the registers; its
[manual](../client/run/README.md#exit-codes) defines the launcher exit codes.

Resolve `pc` and `lr` against the app ELF, not the firmware ELF. They are
virtual addresses in the app's window. Subtract the load base that the status
reports if `addr2line` expects the ELF's unrelocated address:

```text
arm-none-eabi-addr2line -e app.elf -f -C <pc minus load base>
aarch64-none-elf-addr2line -e app.elf -f -C <pc minus load base>
```

### Crash log and symbolizer

`aar-run app.elf CRASHLOG=RAM:crash.txt` writes the end reason, the registers, the
load base, the ELF path and the stack words to a text file when the app faults or
stalls. The format is in the [aar-run manual](../client/run/README.md#crashlog).
Build the app with `-g`. Copy the report and matching ELF to your development
machine, then pass the local ELF path:

```text
python3 tools/aar-symbolize --elf app.elf crash.txt
```

`aar-symbolize` subtracts the load base, names `pc` and `lr` with
`<cross>addr2line -e app.elf -f -C` when the cross toolchain is on the path (source
file and line need `-g`), and with the ELF symbol table otherwise. `--elf` names the
ELF when the report's path is not valid on the PC, `--cross` the toolchain prefix and
`--no-addr2line` forces the symbol table.

Its backtrace is a guess. The platform does not unwind the stack: the tool lists, in
stack order, every word of the snapshot that falls inside an executable segment of
the ELF after the load base is subtracted. Many of them are saved return addresses,
and some are stale ones left by earlier calls or code pointers stored as data. Read
it from the top, and trust it least where the code has no frame pointers.

### Profiler

Ask the platform to sample the program counter (PC):

```text
aar-run app.elf PROFILE=100 PROFILEFILE=RAM:samples.bin
```

Copy `samples.bin` and the matching ELF to your development machine, then run:

```sh
python3 tools/aar-profile --elf app.elf samples.bin
```

`PROFILE` is the rate in samples per second, which the platform may lower, or ignore
when it has no profiler (aar-run says so). The tool prints one line per function with
its samples and share, most sampled first, plus the rate, the load base and how many
samples the ring lost before aar-run took them. A sample is a point in time: a
function with a third of the samples held the pc about a third of the run. A client
of its own does the same with `AAR_TAG_PROFILE_HZ` and `AARReadProfile`
([client API](aar-client-api.md#aarreadprofile)).

### Live debugging with GDB

Start the A32 app with [`aar-run GDB=<port>`](../client/run/README.md#live-gdb)
and keep the exact ELF with debug information on the development machine.
For a remote development machine, set `GDBPEER` to that machine's IPv4
address. In GDB, connect to the Amiga's address:

```text
arm-none-eabi-gdb app.elf
(gdb) target remote AMIGA_ADDRESS:2159
(gdb) info registers
(gdb) x/8wx $sp
(gdb) continue
```

GDB gets the ELF's relocation offset from aar-run. The debug stop exposes
only this app's registers and readable memory. If the runtime supports
breakpoints and single-step, use `break aar_main`, `continue` and `stepi`.
See [Live GDB](../client/run/README.md#live-gdb) for ZZ9000 requirements.

## Performance

**A32.** Compile with the profile's flags, `-mcpu=cortex-a9 -marm -mfpu=neon
-mfloat-abi=hard`, and for thread-local variables `-mtp=soft
-ftls-model=local-exec`; the make include and the CMake toolchain file set
them. NEON
and the hard-float ABI are the app ABI. Use NEON for bulk pixel and sample
work. Do not ship a soft-float object: it will not link against `libaar`.

**A64.** The baseline is ARMv8-A with FP and ASIMD. Use `aar_info.cpu_features`
before you use an optional instruction. A32 and A64 do not give bit-identical
results for denormal inputs in NEON or ASIMD code: A32 NEON always flushes
denormals to zero, and A64 ASIMD does not unless `FPCR.FZ` is set. An app that
needs identical results across profiles must set the mode itself.

For both profiles, draw into private memory or the surface back buffer, then
present. Use the surface pitch as the byte stride. After a flip, refresh the
surface before writing the new back buffer.
[`aar_display_flip`](aar-api.md#aar_display_flip) normally waits for
acknowledgement. With `AAR_DISPCAP_ASYNC`, queue a flip with
`aar_display_flip_async` and check `aar_display_flip_idle` before reusing the
buffer. If you request `AAR_DISPLAY_LATEST` and receive `AAR_DISPCAP_LATEST`,
a flip replaces a pending frame rather than waiting. When you need the
outcome of a particular frame, check `AAR_DISPCAP_PRESENT_FEEDBACK` and use
[`aar_display_present` and `aar_display_present_poll`](aar-api.md#aar_display_present).

With [`AAR_DISPCAP_RENDER_AHEAD`](aar-api.md#aar_dispcap_render_ahead),
[Image viewer](../examples/README.md#image-viewer) draws the next frame
into the old `front` as soon as the async submission succeeds. It waits
for idle and refreshes before submitting that frame. Without the bit,
even two distinct pointers do not make the old front safe to write.

[Breakout](../examples/README.md#breakout) uses the asynchronous flip and
present feedback when the display grants them, and
[Fire](../examples/README.md#fire) uses an 8-bit palette with the
latest-frame mode.

On a CLUT8 surface a palette change normally takes effect when the client
handles it, which can be in the middle of the frame on screen. An emulator
that fades the palette, as a game does through a VGA DAC, wants each step to
appear with its frame. Open the display with `AAR_DISPLAY_PALETTE_SYNC`
(minor 7) and check `AAR_DISPCAP_PALETTE_SYNC` in the granted caps: with it,
the palette changes you make before a flip take effect with that flipped
frame, in call order, and never before it. A runtime of minor 6 refuses the
unknown flag, so pass it only when the table covers the minor 7 slots
(`AAR_API_COVERS(aar_api_ptr, block_collect)`).

Audio is interleaved S16LE stereo. Every platform with audio supports 22050 Hz
and may also grant 44100 and 48000 Hz. Read the granted `rate` and `frames`
from `aar_audio`. Write ahead of `*read_frame` and never more than `frames`
ahead. Store the samples first, then publish `*write_frame` with a release
store. Read `*read_frame` with an acquire load
before you work out the free space (`__atomic_store_n` and `__atomic_load_n`
on GCC and Clang). `volatile` alone does not order the samples against the
index. See `templates/tone.c`. The audio contract is in
[spec section 8.4](../spec/aar.md#84-audio-aar_group_audio); AHI route behaviour is in the
[aar-run manual](../client/run/README.md#console-and-audio-routes).

The [audio player](../examples/README.md#audio-player) decodes FLAC, MP3 and
Vorbis into this ring.

**ZZ9000:** All three rates are supported. See
[`aar_audio_open`](aar-api.md#aar_audio_open) for the ring sizes and card
rate-conversion limits.

SHA-256, decompress, and image or audio decode run inside the call.
Their codec availability is platform-defined.

## ZZ9000 note: bit-identical maths

A lockstep simulation or a replay needs the same floating-point results on
every run. `tests/fp_codegen_test.py` (part of `make check`, arm-none-eabi-gcc
15.3.1) checks the code generation claims, except two that come from the GCC
documentation: that `__FLT_EVAL_METHOD__` is 0 and that fast-math reassociates
reductions. The entry value and the denormal behaviour can be checked on the
card with `templates/fpenv.c`.

Entry state. A new app starts with a zeroed context: the floating-point status
and control register is 0 (round to nearest, flush-to-zero off, default NaN off,
no trapped exceptions, cumulative flags clear), and `d0` to `d31` are 0. The
standard guarantees this at entry. VFP and NEON are enabled for user mode.

Per-thread state. Every switch into or out of an app saves and restores the
vector registers and the FPSCR with the integer registers. An app that changes
its rounding mode keeps the change across preemption, and no other app sees it.
An API call does not reset the FPSCR, so runtime code that runs inside a call
sees yours; restore the entry value before a call if you changed it.

NEON and VFP differ. Advanced SIMD floating-point arithmetic on A32 always
flushes denormal inputs and results to zero and rounds to nearest, whatever the
FPSCR holds (Arm ARM DDI 0406C, "Flush-to-zero"; NEON Programmer's Guide
DEN0018A, "Flush-to-zero mode"). Scalar VFP code follows the FPSCR, which is 0
on entry, so it keeps denormals. The same expression on an S register and on a Q
register gives different bits for denormal data. `fpenv.c` shows the two results
on the card.

Fused multiply-add. The Cortex-A9 implements VFPv3, which has no fused
multiply-add (VFMA arrived with VFPv4; `AAR_CPU_A32_VFPV4` reports it). With
`-mfpu=neon`:

- GCC defines no `__ARM_FEATURE_FMA`, rejects `vfmaq_f32` ("target specific
  option mismatch") and turns `__builtin_fmaf` into a call to `fmaf` in libm.
  `-mfpu=neon-vfpv4` would emit `vfma`, which this CPU cannot run.
- `a * b + c` compiles to `vmla.f32` (S or D registers) and the intrinsic
  `vmlaq_f32` to `vmla.f32` on Q registers. VMLA is a multiply followed by an
  add, and the Arm ARM ("Floating-point exceptions") describes it as two
  operations, so the product is rounded before the add and the result equals a
  separate `vmul` and `vadd`. The generated code is identical for
  `-ffp-contract=off` and `fast`.

Flags. The SDK's flags already keep float code on VFP and IEEE-exact. Keep it
that way:

- Do not use `-ffast-math` or `-funsafe-math-optimizations`. With them, `-O3`
  moves float loops onto Q registers (flush-to-zero) and reassociates
  reductions such as a dot product. Without them the same loops stay scalar VFP,
  in source order.
- Add `-ffp-contract=off` (`CFLAGS := -ffp-contract=off` before the make
  include). It changes nothing on this target. It keeps a build for the PC from
  fusing `a * b + c`, which GCC does by default on hardware with FMA.
- `__FLT_EVAL_METHOD__` is 0, so no operation is evaluated at a wider type.
- GCC folds a call such as `sinf(0.5f)` with a constant argument at build time.
  Compile with `-fno-builtin` (or `-fno-builtin-sinf`) when the result must be
  what the libm in the image computes.
- libm is linked statically from the PIC newlib sysroot, so results match for
  the same sysroot. Pin the SDK image tag, because another newlib version can
  change the last bit of a function such as `sinf`. A freestanding app has no
  libm and brings its own functions.

The SDL host runner is a native build. Use it for logic. Its denormal handling,
fusing and libm differ from the card, so compare bits only on the card. On A64
the same rules apply with different mechanics: set `FPCR.FZ` yourself if you
want flush-to-zero to match A32 NEON, and check the compiler's contraction
default (`-ffp-contract=off`).

## Porting a POSIX command-line tool

1. Rename `main` to `aar_main`. Return the exit code. `exit` works in the libc
   flavor and ends in `aar_exit`.
2. Keep `printf` and `fprintf(stderr, ...)`. They reach the console. `fopen`,
   `fread`, `fwrite`, `fseek` and `fclose` work over the client's files, and
   `opendir` and `readdir` list a directory. For one read-only input that fits
   in the shared limit consider `aar_map_file` where the platform has it.
   `chdir` and `getcwd` work on a working directory inside the app, which
   starts at the client's root; a path that starts with `/` means that root.
   `fstat` gives the date and mode of the path the file was opened with, and a
   tool that copies dates can set them with `futimes` or `utime` before it
   closes the copy.
3. Treat stdin end of input as a zero-length read. Do not wait for Ctrl-\ on OS
   3.2. Document that the user redirects input, or stop on Ctrl-C through
   `aar_should_stop`.
4. In any loop that can run for more than a few seconds without other API calls,
   call `aar_yield`.
5. Put data files under the root. Do not hard-code a volume unless the launcher
   allows absolute paths.
6. Link as a PIE ELF with the note macro. Pass 0 for the groups of a tool that
   has no display, audio or GL. A tool that opens sockets requires
   `AAR_GROUP_NET` and is run with `aar-run NET` (see [Networking](#networking)).

A filter that hashes a file and writes 32 bytes is `templates/filter.c`.
`templates/memhog.c` is an allocator-limit probe: it touches 1 MiB blocks until
`malloc` returns NULL, reports each 16 MiB and low-memory events, then holds the
memory until stopped and frees every block.

## Porting an SDL-style game loop

The app's loop handles input, simulation, rendering and audio. See
[Breakout](../examples/README.md#breakout) for a working software-rendered
game and the [GLQuake case study](../examples/README.md#glquake-porting-case-study)
for an existing GL game port.
[Snake](../examples/README.md#snake-one-game-on-sdl2-and-on-aar) keeps one
game core that builds against SDL2 for testing on a PC and against AAR for
the Amiga.

1. Declare `AAR_GROUP_DISPLAY` and `AAR_GROUP_INPUT` in
   [the note](#the-note) if the game needs both. List audio or GL as optional
   only if you can run without it. Check the granted groups and handle open
   or bind failures even when a group is present.
2. Open a display at the game's render size. Read the granted caps, pitch and
   layout. The logical `format` does not specify the byte order of the
   mapped pixels. [`pixels.c`](../templates/pixels.c) shows RGB565 drawing.
3. Drain [events](#events) on each iteration. Map raw keys to game actions,
   choose relative or absolute mouse input by the granted caps, and use the
   joystick events for pads. Clear held controls on focus loss when
   `AAR_EV_ACTIVE` is available. Honour `AAR_EV_STOP` and `aar_should_stop`,
   including during loads and pauses.
4. Draw into `surface.back`, flip, then refresh the surface before drawing
   there again. If you use an asynchronous flip, keep the back buffer
   untouched while `aar_display_flip_idle` returns 0. Handle a negative
   return as an error. You can update game state or draw into private memory
   while you wait. See [Performance](#performance) for the presentation and
   audio rules.
5. Advance simulation using `aar_time_us`, independently of flip completion.
   Sleep until the next deadline with `aar_sleep_us` if there is no work,
   rather than polling the clock. Use the
   [audio rate and ring size granted by `aar_audio_open`](aar-api.md#aar_audio_open),
   not the rate you requested, to schedule the mixer.
6. Load assets under the launcher's file root. Preload frequently used assets
   before play with [few, large reads](#load-large-files-with-few-requests),
   and use [asynchronous file transfers](#stream-files-without-stalling-the-app)
   when loading during play. For multiplayer, resolve names before entering
   the loop and use [nonblocking network I/O](#waiting-and-the-game-loop) in it.

For GL, bind the display with [`aar_gl_bind`](aar-api.md#aar_gl_bind), draw
through the SDK's `gl*` wrappers and present with
[`aar_gl_swap`](aar-api.md#aar_gl_swap). Do not use the software flip path
for those frames. The optional raster calls, such as `glBitmap` and
`glDrawPixels`, can be no-ops when a slot is absent. Check `AAR_GL_COVERS`
and the pointer for each optional call you use. For colour overlays, textured
quads can replace raster calls. If the game needs stencil, query
`GL_STENCIL_BITS`; 0 means the context has no stencil buffer. See the
[GL reference](aar-api.md#the-gl-group) for the supported operations and
limits. Unbind before closing the display.

On the target, test controls and focus changes, loading during play, frame
pacing and sustained audio. A native run does not establish that the board
supports the same GL operations or reaches the same frame rate. If the game
supports silent or software-rendered play, test those paths as well.

## Building a windowed productivity app

See [Notes](../examples/README.md#notes) for a complete editor using this
workflow.

1. Open a surface with `AAR_DISPLAY_WINDOW`, and request
   `AAR_DISPLAY_RESIZABLE`, `AAR_DISPLAY_TEXT_INPUT` and
   `AAR_DISPLAY_CLOSE_REQUEST` if you use them. A public window isn't
   guaranteed. Read the granted caps and keep a fixed-size layout and an
   in-app Quit command for the screen fallback.
2. Use `AAR_EV_TEXT` for characters and raw key events for shortcuts and
   navigation. Avoid inserting the same keystroke through both paths. Handle
   `AAR_EV_RESIZE` by calling [`aar_display_resize`](aar-api.md#aar_display_resize)
   after any pending flip finishes. Relayout and redraw from the returned
   surface; don't keep the old pixel pointers. Redraw on a document or UI
   change instead of presenting the same frame in an idle loop.
3. Route native [menu](#native-menus) IDs and your own controls to the same
   commands. On `AAR_EV_CLOSE_REQUEST`, decide whether to save, discard or
   keep editing. A stop request is different: leave the loop and release
   resources instead of waiting for a user decision. Use a
   [message requester](#native-message-requester) for confirmation when
   available; keep an in-app fallback.
4. Treat an argument supplied by Workbench as a document path. Use
   [`aar_file_request`](aar-api.md#aar_file_request) for Open and Save As if
   the client supports it, with your own path entry or argument as a
   fallback. The requester grants no additional access. Accept paths under
   the launcher's root by default; document when a user needs `ABS`.
5. Check the I/O result and byte count before marking a document saved. For
   a large save, [collect the asynchronous write](#stream-files-without-stalling-the-app)
   while keeping the UI responsive. If you save through a temporary file,
   keep it on the destination volume and check
   [`aar_file_rename`](aar-api.md#aar_file_rename). Replacing an existing
   file is not atomic on AmigaDOS, so retain a recoverable copy when that
   matters.
6. Use [`aar_clip_read` and `aar_clip_write`](aar-api.md#aar_clip_read)
   with `AAR_CLIP_TEXT` for copy and paste. The buffer is UTF-8 bytes
   without a NUL; `AAR_E_NOSPC` on read gives the size you need. The
   client may replace characters its clipboard encoding can't represent.
   Use [`aar_get_locale_info`](aar-api.md#aar_get_locale_info) for display
   formatting and keep document serialization independent of the locale.

On the Amiga, test a Workbench document launch as well as a Shell launch.
Exercise typing, native menu shortcuts, resize, closing with unsaved edits,
file requester cancellation, a refused path and clipboard round trips.
On the host runner, test the app's own controls and file selection fallback;
the SDL runner does not supply the Amiga's native menus and requesters.

## Distributing an app

Ship the checked ELF for each profile you support and keep a symbol-bearing
copy of each build for debugging. Use the
[profile filename convention](../client/run/README.md#profile-files) if
you ship A32 and A64 together. Keep assets and default data under the app's
documented file root.

For Workbench, ship a project icon with aar-run as the default tool.
Set the [ToolTypes](../client/run/README.md#workbench-tooltypes) the app needs.
A document icon can name its app with `APP`; the launcher appends that
document path after the `ARGS` words. Document any opt-in such as `ABS`
for opening documents outside the root or `NET` for network features.

List the required profile and service groups and any platform-specific GL
or audio needs. Check the copy you intend to ship with
[`aar-check`](#checking-an-image), then launch it from its intended directory
on the target, through both Shell and Workbench where supported.

## Versioning

Compatibility starts at the first shipped baseline, even if the major is
still 0. A compatible minor appends calls without changing the offsets,
signatures or semantics of any slot available to an older accepted minor.
The first 30 slots (`exit` through `msg_wait`) can stay stable without a
note flag, but preserving those slots alone does not make an older minor
compatible. The current draft accepts API 0.6 through 0.10. Minor 7 appends
slots, groups, constants and `aar_info` fields. Minor 8 adds the `RELR`
relocation table ([Packed relocations](#packed-relocations)). Minor 9 adds
an optional display capability, and minor 10 the optional `aar_random_bytes`. A
0.6 app runs unchanged on a 0.10 runtime.

Gate every appended slot with `AAR_API_COVERS` and a non-NULL function pointer.
`libaar` already does this and returns `AAR_E_NOSYS` when a slot is missing. A
direct call that skips the test reads off the end of an older table. A group is
present when its bit is set in `aar_api.groups`, and then every call of that
group that the table covers is non-NULL, so an app that needs a group checks the
bit once. Do not gate on `aar_api.version` alone; use `size`, `groups` and
`aar_get_info`. Use `AAR_API_AT_LEAST` when a code path needs a specific
API release.

Once the ELF and note pass structural validation, the runtime returns
`AAR_E_VERSION` if the note's `api_major` differs from its own or the required
minor falls outside `AAR_API_MINOR_OLDEST` through `AAR_API_MINOR`, inclusive.
In this draft the floor is 6 and the ceiling 10. `AAR_NOTE()` declares
`AAR_API_MINOR_APP` (7), so an unpacked app built with the minor 10 header
loads on a runtime of minor 7. An image with a `RELR` table requires at
least minor 8. An app that uses the minor 7
calls only after testing that the table covers them can declare minor 6 with
`AAR_NOTE_EX` and run on runtimes of both minors. A release can keep the old floor if it
preserves the full ABI for every accepted minor, including structure layouts
and constant values. If a change breaks that ABI, the floor must rise unless
the runtime actually implements the old ABI. From 1.0, an ABI break requires
a new major.

The note layout has its own version, `AAR_NOTE_VERSION`, which is not the API
minor.

## Licensing

This repository is [MIT licensed](../LICENSE). Each platform implementation
keeps its own licence. For the ZZ9000 firmware and the boundary between the
runtime and an app, see the firmware's
[LICENSING.md](https://github.com/BlitterStudio/zz9000-firmware/blob/master/LICENSING.md).
