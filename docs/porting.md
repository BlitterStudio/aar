<!--
SPDX-FileCopyrightText: 2026 Dimitris Panokostas <midwan@gmail.com>
SPDX-License-Identifier: MIT
-->

# Porting AAR to a platform

Use this guide to implement AAR on a platform, such as an ARM-capable emulator
or an add-on with its own ARM cores. The [specification](../spec/aar.md)
defines the requirements.

A platform implements one or more profiles, **A32** and **A64**, and the two
are treated alike here. Where the text says "the profile", read it once for
each profile the platform runs.

**ZZ9000 note.** The reference platform runs A32 on Cortex-A9.

## What a platform provides

The standard (section 10.7) splits a port into three parts:

| Part | What it is | What you can reuse |
|---|---|---|
| **The ARM runtime** | The code on the ARM side: the loader, the table (`aar_api`) the app calls through, the limits, the lifecycle (start, stop, fault, watchdog), the services of the groups the platform declares | `loader/` for the image rules (below), `include/aar/app.h` for the table, `tools/aar-check` and the corpus to test it |
| **The host transport** | How the runtime and the Amiga side exchange data: shared memory, a control block and a queue pair per app, a doorbell in each direction, a mapping of tokens to 68k pointers | `include/aar/transport.h` and [transport.md](transport.md): the layouts and a reference producer and consumer |
| **`aar.library`** | The library an Amiga program calls to start and watch apps | `client/src/`: the core (`aar_core.c`, no OS calls), the image probe, and the AmigaOS shell (`aar_shell.c`). You write the platform layer under them |

### The ARM runtime

1. Validate, place and relocate the app image (see
   [the image rules](#the-image-rules-and-loader)).
2. Build the table and enter the app with the register state of the
   [entry contract](#the-entry-contract). Every core slot is non-NULL.
   The groups the platform declares in `groups` have all required slots
   filled. The [app API reference](aar-api.md) lists the calls and their rules.
3. Enforce the private heap and shared-memory limits, handle stop requests,
   run the watchdog, report faults and release resources when the app ends.
   Sections 4 and 5 of the specification give the rules.
   The [conformance catalogue](../conformance/TESTS.md) covers them in
   C-MEM, C-SHARED and C-LIFE.
4. Post service requests to the submission queue and take client completions,
   messages and events from the completion queue.

### The network group (optional)

A platform that wants apps to have sockets sets `AAR_GROUP_NET`. The rules are
[spec section 8.9](../spec/aar.md#89-network-aar_group_net), the layouts are in
[transport.md](transport.md#network-operations) and the app-side calls are in
the [reference](aar-api.md#network-group). The runtime has to do this:

- Fill all fourteen slots, `net_socket` through `net_resolve`, and report
  `aar_info.max_sockets` of at least `AAR_MIN_SOCKETS` (16). Without the
  group the bit is clear, the slots are NULL or absent, and `max_sockets` is 0.
- Draw socket ids from the same id space as open files, from `AAR_FD_BASE`
  up, so that an id never names a file and a socket at once. A file call on
  a socket id and a network call on a file id return `AAR_E_BADF`. Choose the
  id of an accepted socket before posting `AAR_OP_NET_ACCEPT`
  (`AAR_A_NET_NEW_ID`). Once `net_close` has been submitted, free its id
  regardless of the client's result. If it returns `AAR_E_BUSY` before
  submitting, keep the id open. Free all ids at app end.
- Post requests using ops `0x60` to `0x6D`. The client tracks socket state and
  decides whether a call may wait, using `AAR_SO_NONBLOCK` and, for send and
  receive, `AAR_NETF_DONTWAIT`. Forward each call, including option changes.
  The runtime can wait out a poll of zero records without posting a request.
- Park the app on a network request until the client completes it, however
  long that takes. Apply no timeout of your own, because the 30 second file
  deadline does not apply, and do not count the wait as a stall. A stop ends
  the wait with `AAR_E_IO`, but the request stays published and keeps its
  buffers borrowed until the completion arrives (spec 9.6); the client
  completes waiting network requests with `AAR_E_IO` when the app is stopped.
- Move data through staging storage of your own size. A send or receive may
  return fewer bytes than asked. An address record comes before the data when
  the entry flag `AAR_NET_ENTRY_ADDR` is set. The staging buffer must hold a
  poll of `AAR_NET_POLL_MAX` records of 8 bytes each. For resolve it must hold
  the host name and have room for the requested number of 24-byte address
  records, up to `AAR_NET_RESOLVE_MAX`. The records replace the host name.

The client side comes with `aar_serve`. It serves the ops with
`bsdsocket.library`, keeps every native socket non-blocking, runs name lookups
in a worker process, closes the app's sockets when the app ends, and refuses
every network op with `AAR_E_ACCES` unless its configuration has
`AAR_SERVEF_NET` (`aar-run` sets that with its `NET` switch). A port of the
library needs no change for it; see [aar-serve-api.md](aar-serve-api.md). A
client that is not `aar_serve` serves the ops itself under the same rules, or
completes them with `AAR_E_NOSYS` (spec 9.6).

### The code generation group (optional)

A platform that lets apps run code they generate sets `AAR_GROUP_CODEGEN`
(minor 7). The rules are
[spec section 8.10](../spec/aar.md#810-code-generation-aar_group_codegen) and
the calls are in the [reference](aar-api.md#code-generation-group). The
runtime serves the group alone; the transport and the client have no part.

- Fill the four slots, `code_alloc` through `code_free`, and report
  `aar_info.code_limit`, at most the private limit. Without the group the bit
  is clear, the slots are NULL or absent, and `code_limit` and `code_used`
  are 0.
- Grant `AAR_CODE_DUAL`: map the same physical pages twice in the app's
  address space, once writable and never executable (`rw`) and once
  executable and never writable (`rx`), at different addresses. Grant
  `AAR_CODE_RWX` (one view, `rw == rx`) or refuse it with `AAR_E_NOSYS`.
  Round each region up to `heap_granule` and zero it.
- Charge the bytes to the app's private memory, so they count in
  `aar_heap_info.committed` and against its `limit`, and report them in
  `aar_info.code_used`. Support at least `AAR_MIN_CODE_REGIONS` (4) live
  regions. Over a limit, out of pool or out of regions is `AAR_E_NOMEM`.
- Make `aar_code_sync(rx, bytes)` cheap and exact: check that the range lies
  in the `rx` view of one live region, then clean the data cache to the point
  of unification by address over the range, invalidate the instruction cache
  and the branch predictor for it, and finish with DSB and ISB. Do no
  cache-wide clean or invalidate for a short range, because a JIT calls it
  once per translated block. When it returns, the range must be fetchable on
  whichever core runs the app next. On a platform that moves apps between
  cores the maintenance has to reach every core that may run the app; the
  by-address operations of ARMv7 with the multiprocessing extensions and of
  ARMv8 are broadcast within the inner shareable domain, which does that.
- On A32, `DCCMVAU`, `ICIMVAU` and `BPIMVA` are privileged, so the slot is a
  trap into the runtime. On A64 where the kernel sets `SCTLR_EL1.UCI`, `DC
  CVAU` and `IC IVAU` work at EL0 and the slot may be a plain user-mode
  function that does the maintenance inline; keep the call in the table
  either way.
- Keep code regions private: never a shared buffer, no host token. A fault in
  generated code is an app fault (spec 5.3). The image's text stays
  read-only, and the loader keeps refusing a segment that is both writable
  and executable (spec 2.2).
- Free every region, both views, at exit, stop and fault.

**ZZ9000 note.** The runtime maps both views in the app's translation
table, and `code_sync` traps into the firmware to do the A32 maintenance by
address.

### The block storage group (optional)

A platform that keeps disk images for apps on its own storage sets
`AAR_GROUP_BLOCK` (minor 7). The rules are
[spec section 8.11](../spec/aar.md#811-block-storage-aar_group_block) and the
calls are in the [reference](aar-api.md#block-storage-group). The runtime
serves the group alone, and the sectors never cross the transport.

- Fill the nine slots, `block_list` through `block_collect`.
- Decide what a store is (a file, a partition, an area of flash) and document
  how the user creates one, exposes it to apps and makes it read-only. List
  only the stores the user exposed; an app opens a store by name and never
  reaches a raw device, a partition or a path. Never expose the platform's
  own boot data as a writable store.
- Check names (1 to 63 bytes of `[A-Za-z0-9._-]`, not starting with `.`) and
  compare them without regard to ASCII case.
- Enforce one writer: a write open excludes every other open of the store,
  by any app and by the platform's own use of it, and a read open is refused
  while a writer holds it (`AAR_E_BUSY`). Report `AAR_BLOCKF_IN_USE` for a
  store open for writing. A write open of a read-only store is
  `AAR_E_ACCES`.
- Give block ids from an id space of their own, allow at least
  `AAR_MIN_BLOCK_OPEN` (4) open stores per app, and report `max_sectors` of
  at least `AAR_MIN_BLOCK_SECTORS` (128) and a `sector_size` that is a power
  of two, at least 512.
- Park the app during a synchronous read, write or flush. Accept a buffer of
  any alignment (bounce it when the controller needs alignment). An error of
  the medium is `AAR_E_IO`.
- `block_flush` returns once every completed write on the id is on the
  medium. `block_close` flushes first, and waits for a pending transfer on
  the id.
- Keep one pending ticket per app, counted until `block_collect` consumes
  it, even after the transfer has finished.
- Flush and close every store of an app when it exits, stops or faults, so a
  fault never leaves a store open for writing.

**ZZ9000 note.** A store is a preallocated image file in a folder on the
FAT32 partition of the card's SD card.

### Random bytes (optional)

`random_bytes` (minor 10) gives apps the seed that TLS needs. The rules are in
[spec section 7.6](../spec/aar.md#76-random-bytes).

- Start from a physical source: a hardware generator, ring oscillators in an
  FPGA, or converter noise. On Linux, use `getrandom`.
- Measure the raw samples of a source you build yourself, before any hashing
  and on several boards, warm and cold. NIST SP 800-90B describes the
  estimators. Hashed output passes statistical tests even when the source is a
  counter.
- Collect well over 256 bits of measured entropy, condition them with a hash
  such as SHA-256, and seed a generator such as HMAC-DRBG or ChaCha20 with the
  result. Replace the key after each request, so a later leak of the state does
  not reveal earlier output.
- Check the raw samples while the platform runs, at least for a stuck value and
  for one value that is too frequent. After a failure return `AAR_E_IO`.
- Keep the generator's state where no app can read it.
- Leave the slot NULL until all of this holds. An app can refuse HTTPS when the
  call is missing, but it cannot detect weak bytes.

**ZZ9000 note.** The Zynq-7000 has no hardware random number generator.
Firmware that implements API 0.10 seeds an HMAC-DRBG at boot from the noise of
the chip's temperature sensor, and leaves the slot NULL when the noise fails
its checks.

### Palette changes with the frame (client)

`AAR_DISPLAY_PALETTE_SYNC` (minor 7, spec 8.2) asks that palette changes
take effect with the next flipped frame. The client grants
`AAR_DISPCAP_PALETTE_SYNC` (bit 10) in the cap bits of its `DISPLAY_OPEN`
reply only if it can keep that promise. With the cap, it holds every
`AAR_OP_DISPLAY_PALETTE` request it receives until the next
`AAR_OP_DISPLAY_FLIP` and applies the colours just before it shows that
frame, in the order the requests arrived. The runtime's part is to post
every palette request the app made before a flip ahead of that flip's
request in the submission queue. A runtime that completes flips itself,
without the client (a card-owned latest-frame mode), applies the palette
with the frame or clears the cap.

### The host transport

A platform supplies three things (see [transport.md](transport.md), "What a
platform supplies"):

- Shared memory that both sides reach.
- A doorbell in each direction. It is a hint only, since the queues stay
  authoritative, so a platform that can only poll is correct.
- A client mapping from a token to a 68k pointer with its cache mode.

The layouts are byte offsets in `aar/transport.h`, not C structures, and every
word is big-endian. `aar_cb_init`, `aar_cb_check` and the `aar_queue_*`
functions are the reference code. Use them on the ARM side with the
byte-reversing accessors rather than writing the offsets again. The host test
`tests/transport_model_test.c` exercises the model, including its acquire and
release barriers (see [transport ordering](transport.md#ordering-and-barriers)).
A platform whose memory is not coherent between the two sides maps the control
structures non-cacheable on the ARM side or performs cache maintenance
internally; see [visibility](transport.md#visibility-of-the-control-structures).

App-defined progress words are separate from the transport queues. See
[spec 4.3](../spec/aar.md#polling-a-progress-word) for the guarantees the
shared mapping and cache operations must provide. Tests on an uncached or
coherent client map do not exercise 68k cache maintenance. Tests on a
coherent ARM path do not exercise ARM cache maintenance.

If the app and the Amiga side run in the same machine and share RAM (an
emulator, for example), the transport is simple: a token is an Amiga address,
`resolve` is the identity and the doorbell can be a signal. The layouts and the
queue rules stay the same.

### `aar.library`

The library above the transport is shared. `client/src/aar_core.c` holds the
handles, owner checks, queue pump, inbox, events and messages, status and
tags, and it makes no OS call. `client/src/aar_shell.c` is the AmigaOS part
(the Exec library, the lease server, the dispatcher). Under them is one
interface, `client/src/aar_plat.h`, which a platform fills in:

| Operation | Purpose |
|---|---|
| `claim`, `release` | claim an instance and return its handle and control block token, or refuse with a reason; the core reads the queue descriptors from that block. `release` frees the claim |
| `load_begin`, `load_chunk`, `load_end` | move the image to the ARM side with progress in the control block |
| `start`, `stop` | the control calls; the core reads status from the control block |
| `map`, `token` | tokens and 68k pointers |
| `kick`, `poll` | the doorbell toward the app, and the housekeeping that retires a finished doorbell request |
| `cache_publish`, `cache_acquire` | 68k data cache maintenance, or nothing |
| `ext`, `events_sample`, `claim_news` | platform extensions and the optional event counts |

`client/src/refplat.c` is an in-memory test platform with fault injection. It
shows how each operation is called, and the core's host tests run on it
(`client/tests/`). It is not an ARM runtime or a conformance target.
The library's calls are in [aar-client-api.md](aar-client-api.md). `aar-run`
(`client/run/`) and the serving loop `aar_serve` (`client/serve/`) are built on
the library and need no change for a new platform. They serve the app's files,
console, display, input and audio through it, and the network ops when the
user allows it.

A platform that needs its own stable memory or copy path for the built-in
Picasso96 display can supply the optional [`surface` hook](aar-serve-api.md#hooks).
Keep board access in the binding. For a panned bitmap, ask the platform to
name each page separately: do not add byte offsets to a token.

## The image rules and `loader/`

An app is a position-independent ELF of one profile. Apply the
[ELF and note rules in spec sections 2.2 and 2.3](../spec/aar.md).

The checker is independent of the C validator. The probe and the loader share
the validator:

| Implementation | Language | Use |
|---|---|---|
| `tools/aar-check` | Python | checks a finished ELF on the build machine; the independent second implementation |
| `client/src/aar_probe.c` | portable C | reads the note and checks the image without loading it; the AmigaOS library uses it so that a launcher can pick the right image |
| `loader/` | portable C99, MIT | the reference loader: the same checks, and then the placing of the image |

`loader/` is a module a runtime compiles in, as it is: portable C99, no OS
calls, no allocation, both profiles in one build, for 32-bit and 64-bit hosts.
Take its four files (`aar_image.[ch]`, `aar_load.[ch]`) and the headers of
`include/aar`. Nothing else is needed. The rules themselves are in
`loader/aar_image.c`, which the loader and the image probe of `aar.library`
share, so they cannot drift apart. `aar-check` stays the independent second
implementation. The loader reads the relocations from `PT_DYNAMIC` only and
never reads section headers, so an image without them loads, as the standard
allows. It does not know where memory is or how the platform maps it. The
runtime tells it. The interface is `loader/aar_load.h`:

```c
typedef int (*aar_load_read_fn)(void *user, uint64_t offset, void *dst, uint32_t count);

int aar_load_plan(aar_load_read_fn read, void *user, uint64_t length,
                  uint32_t profiles, struct aar_load_plan *plan, const char **why);

int aar_load_place(const struct aar_load_plan *plan, aar_load_read_fn read, void *user,
                   void *write_base, uint64_t app_base, uint64_t limit_bytes,
                   uint64_t *entry, const char **why);
```

**Reading.** Every byte of the image comes through the read callback, which
returns `AAR_OK` or a negative `AAR_E_*` (the loader then returns `AAR_E_IO`).
The module does not require the file to be resident in memory.
Every size and offset it reads from the file is untrusted. No arithmetic wraps,
no read goes outside `length` (below 2^62), and `aar_load_place` writes nowhere
outside the memory it was given. `aar_load_plan` reads headers and tables in
pieces of at most 512 bytes; `aar_load_place` copies segments in pieces of at
most 256 MiB.

**Planning.** `aar_load_plan` applies every rule of 2.2 and 2.3 and fills
`struct aar_load_plan`:

| Field | Meaning |
|---|---|
| `profile` | `AAR_PROFILE_A32` or `AAR_PROFILE_A64` |
| `length` | the image length the plan was made from |
| `span`, `align` | the bytes the app needs from its base, up to the end of the last segment including its BSS (not rounded to a page), and the alignment of the base (the largest power-of-two `p_align`, or 1). A platform that maps pages rounds `span` up and uses at least its page size as alignment. The standard bounds neither number: compare `span` with the memory you offer |
| `entry_offset` | the entry point as an offset from the base, inside an executable segment, even on A32 |
| `nsegments`, `seg[]` | up to 4 segments, each with `offset`, `filesz`, `memsz`, `vaddr` (relative to the base) and `flags` (`AAR_LOAD_R`, `AAR_LOAD_W`, `AAR_LOAD_X`). Every segment is readable, none is writable and executable, none overlaps another |
| `nrelocs`, `reloc[]` | up to 3 relocation tables in the order they apply, `REL`, `RELA` and `RELR` (`offset`, `size`, `count`, `entsize`, `rela`, `relr`; `count` is the number of relocations, which for a `RELR` table is more than its entries); every relocation is RELATIVE, so `aar_load_place` applies them and the platform need not. A platform with its own loader that applies the tables where they lie in memory can rely on the plan: no target is a word of any table |
| the note | `note_version`, `api_major`, `api_minor_required`, `stack_bytes` (0 is the default of 1 MiB), `min_heap_mib`, `groups_required`, `groups_optional` |

`profiles` is the set of `AAR_PROFILE_*` values the platform runs, or-ed
together. The result is:

| Result | Meaning |
|---|---|
| `AAR_OK` | the plan is filled |
| `AAR_E_PROFILE` | the image is acceptable but its profile is not in `profiles`, or the note names a profile that does not match the ELF class |
| `AAR_E_INVAL` | the ELF or note fails structural validation |
| `AAR_E_VERSION` | a structurally valid image declares an unsupported app API major or minor |
| `AAR_E_IO` | the callback failed |

ELF and note structure are checked before API compatibility. The platform
profile mask is checked after image validation. `why`, when not NULL,
receives static text that names the failed check.
Planning writes no image memory, so it can run before any memory is reserved
and refuse an image at that point.

The validator uses the API major and inclusive minor range of the headers
it was built with. A bad magic, an unknown note layout version, an invalid
stack size or a nonzero reserved word is still `AAR_E_INVAL`.
The validator judges the stack size only as far as every platform agrees:
0, or a multiple of 16 from 64 KiB, and on A32 no more than the 4 GiB
address space holds beside the image (`span` plus the stack at most 2^32).
It reports group bits without rejecting unknown ones. The platform decides
whether all required groups are available (`AAR_E_NOGROUP`), refuses a stack
above its own maximum with `AAR_E_INVAL` (the maximum is at least 1 MiB; the
ZZ9000 takes up to 64 MiB, see `docs/app-runtime.md` in zz9000-firmware),
and decides whether the stack and minimum heap fit (`AAR_E_NOMEM`).

**Placing.** The runtime reserves memory for `span` bytes, then calls
`aar_load_place` with the plan of the same image:

| Argument | Meaning |
|---|---|
| `write_base` | where this call writes: `limit_bytes` writable bytes, at least `span` of them |
| `app_base` | the address the app runs at. The relocations are made against it: every RELATIVE target becomes `app_base` plus its addend. It should be a multiple of `align`. On A32 the image must end below 4 GiB |
| `limit_bytes` | the size of the memory at `write_base`. Nothing is written at or beyond `write_base + limit_bytes` |

`write_base` and `app_base` differ when a runtime writes the image through one
mapping and runs it through another: a card that writes to its own memory
through a window and runs the app at another address, or an emulator that loads
into host memory and runs at a guest address. When they are the same, pass the
same value. The range `[write_base, write_base + span)` is written: the
bytes of the segments, zero for the BSS and for the gaps between segments, then
the relocations. On `AAR_OK`, `*entry` is `app_base` plus the entry offset.

| Result | Meaning |
|---|---|
| `AAR_OK` | placed |
| `AAR_E_NOMEM` | `span` does not fit in `limit_bytes` (or the host's address space); nothing was written |
| `AAR_E_INVAL` | the plan is not one `aar_load_plan` makes, or the image does not fit the address space at `app_base` |
| `AAR_E_IO` | the callback failed |

On failure, discard the destination. A failure during placement can leave
parts of the image there.

The runtime maps each segment with the permissions in the plan: readable,
writable only with `AAR_LOAD_W` and executable only with `AAR_LOAD_X`. It
synchronizes the instruction and data caches over the loaded code before
entering the app.

A minimal use, for a platform that keeps the file in memory:

```c
static int read_mem(void *user, uint64_t offset, void *dst, uint32_t count)
{
    const struct image *img = user;

    if (offset > img->length || count > img->length - offset)
        return AAR_E_IO;
    memcpy(dst, img->bytes + offset, count);
    return AAR_OK;
}

int load_app(const struct image *img, void *window, uint64_t app_base,
             uint64_t room, uint64_t *entry)
{
    struct aar_load_plan plan;
    const char *why;
    int rc = aar_load_plan(read_mem, (void *)img, img->length,
                           AAR_PROFILE_A64, &plan, &why);   /* or both bits */

    if (rc != AAR_OK)
        return rc;
    /* plan.span, plan.align: reserve the memory; plan.seg[i].flags: map it;
     * plan.groups_required: refuse the app that needs a group you lack. */
    return aar_load_place(&plan, read_mem, (void *)img, window, app_base, room,
                          entry, &why);
}
```

The callback must allow random access. If the image arrives in pieces, keep
it in a buffer or file that the callback can read until planning and placement
are done.

**Tests.** The corpus `conformance/negative/` holds an image for every rule in
both profiles, and `MANIFEST` says which refusals each may give. A port tests
its loader against it, as the host tests of `loader/` do, and the conformance
runner does the same through the platform's own `aar.library` (area C-ELF).

## The entry contract

The runtime enters `e_entry` with the state defined in
[spec section 3.2](../spec/aar.md). `libaar`'s crt0 runs constructors and
calls `aar_main`; the runtime does not run constructors itself. The
argument limits are reported by the client library in `AARInfo`, not by the
app's `aar_info`.

The conformance payload `conf_entry` (area C-ENTRY) samples the registers at
its entry stub. Use it to check integer and floating-point state before
running ordinary apps.

### A worked example: `libaar/tests/loader.c`

`libaar/tests/loader.c` is a small Linux program that loads an app image into
anonymous memory, builds a table over POSIX calls, and enters the image. It
is a test tool, not a platform: it has no client and its table is partial. In
its `ENTRY_CONTRACT=1` mode it enters the image as the contract says, and the
code shows what that takes on each profile (search for `enter_contract`):

- **A32** (`loader_enter_a32`, ARM state). It sets `sp` to the top of a fresh
  stack of the size the note asks for (1 MiB for 0), clears `r3` to `r12`,
  sets `lr` to 0, clears the 16 quad registers (`q0` to `q15`, which is `d0`
  to `d31`), writes 0 to `FPSCR`, and
  jumps with `ldr pc`, reading the entry address from the stack so that no
  register holds it. `r0` to `r2` hold the table, `argc` and `argv` from the
  call.
- **A64** (a stub copied to a page next to the image). It sets `sp`, clears
  `x3` to `x30` (so `x29` and `x30` are 0), clears `v0` to `v31`, writes 0 to
  `FPCR` and `FPSR`, and ends in a branch patched to the entry, again so that
  no register holds the entry address. `w1` is zero-extended.

On a bare-metal runtime the same state comes from restoring a prepared exception
frame at the drop to user mode (EL0, or user mode on A32), with the argument
registers and `sp` set and the rest zeroed.

To run it in the SDK image (the qemu and Linux cross-compiler packages are
installed on top, as the CI does):

```sh
arm-linux-gnueabihf-gcc -static -marm -O1 -I include \
  libaar/tests/loader.c loader/aar_load.c loader/aar_image.c -o /tmp/loader
make build-a32-conf_entry
ENTRY_CONTRACT=1 HEAP_INIT_MIB=2 qemu-arm /tmp/loader build/a32/conf_entry.elf
```

For A64, use `aarch64-linux-gnu-gcc` (without `-marm`), `build-a64-conf_entry`
and `qemu-aarch64`. The output is the payload's `AAR-CONF` lines. `make
check-runtime` runs this for every payload that has a `.qemu` marker, for both
profiles, together with the corpus (`conformance/tests/negative_run.sh`).

## The transport

A port implements the transport on both sides. [transport.md](transport.md)
describes the control block (its lines and their writers), the queue pair
(depth, ordering, backpressure, message credits), the entry layout and the
operation codes, the doorbell, and the optional event counts. These points
decide whether a port works:

- Every word has one writer, and the layouts are byte offsets in big-endian.
  Use the accessors of the header.
- The producer acquires after reading the head, then releases before writing
  the tail. The consumer acquires after reading the tail, then releases before
  writing the head. On the 68k side the barriers are no-ops.
- The doorbell is a hint. A missed or merged ring must not lose an entry.
- A claim must reply, and every resource reserved at admission is released on
  every failure path.
- A platform that publishes event counts only increases them.

`include/aar/transport.h` is complete in itself, and `tests/transport_model_test.c`
and the host tests of the library core show how the two sides use it.

The [optional A32 debug channel](transport.md#live-debugger-optional) also
uses the control block. A port without this channel leaves its version word
at zero. A port that implements the channel advertises breakpoint and
single-step support separately.

## Running the conformance suite

The suite is described in [conformance/README.md](../conformance/README.md);
the catalogue of every test and its spec reference is `conformance/TESTS.md`.

### During bring-up

The payloads are ordinary apps, so they run as soon as the platform can load
and enter one:

1. Build them (`make` in the SDK image builds `build/a32/conf_*.elf` and
   `build/a64/conf_*.elf`) or take them from the bundle below.
2. Run `conf_entry`, `conf_table`, `conf_mem`, `conf_time` and `conf_free` on
   the runtime first. Most of their tests need no client and no group: they
   judge the entry state, the table, the private heap, the clock and a
   freestanding link. The test loader of `libaar` passes them under qemu user
   mode, which is the baseline for what the payload expects from the app side.
3. Run the corpus images (`conformance/negative/`) through the loader. A
   refusal must be one of the codes the `MANIFEST` allows, and an accepted
   image must run.
4. When `aar.library` works, run the full suite with `aar-conf` on the
   platform.

### The bundle

Download the CI artifact `aar-conformance-bundle` or assemble it locally.
The [conformance manual](../conformance/README.md#the-bundle) defines its
contents, manifest checks and assembly commands.

### Running it

Copy the directory to the platform and, from an AmigaOS Shell:

```
Stack 32768
aar-conf DIR=<the directory> PROFILE=a64 TO=RAM:conf-a64.txt
```

`PROFILE` is `a32` or `a64`. Run the suite once for every profile the platform
declares. A platform that runs only A64 runs only `PROFILE=a64`, and the A32
payloads in the bundle are not used. `ONLY` runs one area or one test
(`ONLY=C-FILE`, `ONLY=C-TIME.1`) and gives the verdict `PARTIAL`, which is for
debugging, not for a report. The options are in
[conformance/README.md](../conformance/README.md).

C-LIFE.24, the reset procedure, is required for `CONFORMS`. Do it before the
run, then start `aar-conf` with `INTERACTIVE` and follow the prompts. The
[conformance manual](../conformance/README.md#what-passing-means) lists the
other operator tests and their evidence requirements. Native requesters and
menus have separate runs with `INTERACTIVE` and an exact `ONLY` test ID.

### What `CONFORMS` needs

The conformance requirements are in [spec section 11.1](../spec/aar.md);
the [conformance manual](../conformance/README.md#what-passing-means)
describes verdicts and the permitted skips, including optional audio routes.
`python3 conformance/tools/check_results.py report conf-a64.txt --require-conforms`
validates a report and fails if its verdict is not `CONFORMS`.

### Reporting

Keep the report file and the `MANIFEST.txt` of the bundle you used. A report
for a profile is the file the runner wrote with `TO=`. It contains the suite
version, the `AAR-CONF-INFO` lines, and the line of every test. If a test
fails because the text of the standard is unclear, say which id and what reading
the platform takes. `conformance/TESTS.md` ends with the questions that earlier
runs raised, and a new one belongs there.

## A short checklist

- [ ] The loader refuses every image of the corpus with an allowed code and loads the accepted ones.
- [ ] The app is entered with the state of the entry contract; `conf_entry` passes.
- [ ] The table has every core slot, and `aar_info` is complete.
- [ ] A platform with `AAR_GROUP_NET` fills all fourteen network slots, reports `max_sockets` of at least 16, draws socket ids from the file id space and parks network requests with no timeout of its own.
- [ ] A platform with `AAR_GROUP_CODEGEN` grants dual-mapped code regions, charges them to the private limit and syncs a short range without a cache-wide flush.
- [ ] A platform with `AAR_GROUP_BLOCK` exposes only the stores the user chose, never its boot data writable, enforces one writer, and flushes and closes every store when an app ends.
- [ ] A client that grants `AAR_DISPCAP_PALETTE_SYNC` holds palette requests until the next flip.
- [ ] The transport uses the layouts and barriers of `aar/transport.h`; the doorbell loses nothing when it is missed.
- [ ] `aar.library` runs over the platform layer (`aar_plat.h`).
- [ ] `aar-conf` ran for every declared profile, with the operator tests, and `check_results.py report --require-conforms` accepts the report.
