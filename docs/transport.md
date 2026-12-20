<!--
SPDX-FileCopyrightText: 2026 Dimitris Panokostas <midwan@gmail.com>
SPDX-License-Identifier: MIT
-->

# The AAR transport contract

This page is for people who implement the standard on a platform, or who write
a client library over an existing transport. App authors do not need it. An
app sees only the table described in the [API reference](aar-api.md).

The normative contract is [spec section 10](../spec/aar.md).
`include/aar/transport.h` pins the layouts as byte offsets and holds the
reference producer and consumer model. This page explains that header;
`tests/transport_model_test.c` checks its queue and barrier behaviour.

## What a platform supplies

A platform provides the ARM runtime (loader, table, limits), the host-side
transport, and `aar.library` on top of the transport. The library's own calls
are in [aar-client-api.md](aar-client-api.md). The transport is the same on
every platform. Per app there is one **control block** and one
**request/completion queue pair** in shared memory. Large payloads travel as
**shared-buffer tokens**, and each direction has a **doorbell**. A platform
supplies three things:

1. **Shared memory** that the ARM runtime and the client both reach. It is
   allocated per app at admission (the control block and the queues) and per
   buffer on use. Its coherency is the platform's job, or the platform
   provides real `aar_publish` and `aar_acquire`.
2. **A doorbell** in each direction. It is a hint that something changed; the
   queues stay authoritative, so a platform that can only poll is correct.
3. **A client mapping**: a way for the library to turn a token into a 68k
   pointer and to learn its cache mode.

## Byte order and encoding

The control block and queue entry fields are **big-endian**, so the 68k
reads native longs. The ARM side uses the byte-reversing accessors. A
64-bit value is two words, **high word first** (a `_HI` offset, then a `_LO`
offset). Nothing in the header is a C structure laid over shared memory.
Layouts are byte offsets, so they hold for any compiler and either profile.

Copy message bytes, stack snapshot bytes and debugger payload bytes without
swapping them. The audio ring is little-endian, including both its header and
its S16LE samples. The 68k client swaps the audio words it reads.

| Symbol | Meaning |
|---|---|
| `AAR_NATIVE_BIG_ENDIAN` | 1 when the compiler's byte order is big-endian, else 0. The accessors skip the swap when it is 1. |
| `aar_get_be16`, `aar_get_be32`, `aar_get_be64` | Aligned volatile reads, 2, 4 and 4+4 bytes. Use them for big-endian fields in the control block and queue entries. |
| `aar_put_be16`, `aar_put_be32`, `aar_put_be64` | The matching writes. |

## Handles and admission

A handle is a `uint32_t`: the process-record index in the low 16 bits and a
generation in the high 16 bits. Handle 0 is invalid. Generation 0 is never
issued, so every issued handle is non-zero. A platform that reuses an index
advances the generation with `aar_handle_next_gen`; 0xFFFF wraps to 1. A
request that names a handle whose generation is not the live one fails with
`AAR_E_STALE` and changes nothing.

Claim is a platform control call that must reply. It either refuses with
`AAR_E_NORESOURCE` and an `AAR_REASON_*` code, or returns the handle and the
tokens of the control block and the queue pair. The index selects a process
record that the platform allocates at admission. The count of live apps is
bounded by resources, not by a constant. The recommended order is process
record and translation tables first, then the control block and queues from
shared memory. The platform commits private memory for the image at load and
checks whether it can grant the requested shared limit. The limit caps later
allocations and does not reserve shared memory for them. The platform releases
every reservation if a claim or load fails.

| Symbol | Meaning |
|---|---|
| `AAR_HANDLE_INDEX_BITS` | 16, the width of the index field. |
| `AAR_HANDLE_INDEX_MASK` | `0x0000FFFF`. |
| `AAR_HANDLE_GEN_MAX` | `0xFFFF`, the largest generation. |
| `aar_handle_make` | Builds a handle from an index and a generation. |
| `aar_handle_index`, `aar_handle_generation` | Take a handle apart. |
| `aar_handle_next_gen` | The generation after a given one: 1 to 0xFFFF, then 1 again. Any input, including 0, yields a value in 1 to 0xFFFF. |
| `aar_handle_check` | Checks a request's handle against the generation that is live for its index (0 when the index is free). `AAR_OK` on a match, `AAR_E_INVAL` for handle 0 or generation 0, `AAR_E_STALE` otherwise. |

## The control block

The control block is `AAR_CB_BYTES` (4 KiB) per app, zero-filled at
admission. Offsets are bytes from the start of the block. **Every word has
exactly one writer.** Each queue index and the lease counter sits at the start
of its own 64-byte line (`AAR_CB_LINE_BYTES`), so two writers never share a
line. Unlisted space is reserved and zero.

| Symbol | Value |
|---|---|
| `AAR_CB_BYTES` | `0x1000` |
| `AAR_CB_LINE_BYTES` | 64 |
| `AAR_CB_MAGIC_VALUE` | `0x41415243`, the bytes `AARC` |
| `AAR_CB_LAYOUT_VERSION` | 1 |

### Header line, written by the platform at admission

| Symbol | Offset | Meaning |
|---|---|---|
| `AAR_CB_MAGIC` | `0x000` | `AAR_CB_MAGIC_VALUE`. Written last, so a reader that sees it sees the rest. |
| `AAR_CB_VERSION` | `0x004` | `AAR_CB_LAYOUT_VERSION`. |
| `AAR_CB_SIZE` | `0x008` | Bytes of this block. |
| `AAR_CB_HANDLE` | `0x00C` | The app's handle. |
| `AAR_CB_PROFILE` | `0x010` | `AAR_PROFILE_*`. |

### Lifecycle line, written by the platform

| Symbol | Offset | Meaning |
|---|---|---|
| `AAR_CB_STATE` | `0x040` | `AAR_STATE_*`. |
| `AAR_CB_END_REASON` | `0x044` | `AAR_END_*`. |
| `AAR_CB_EXIT_CODE` | `0x048` | The exit code, an `int32`. |
| `AAR_CB_FLAGS` | `0x04C` | `AAR_CBF_*`. |
| `AAR_CB_PROGRESS_HI`, `AAR_CB_PROGRESS_LO` | `0x050`, `0x054` | Load progress in bytes. It advances at every step, and the lease extends while it does. |
| `AAR_CB_LEASE_PERIOD_MS` | `0x058` | The lease period the platform applies. |
| `AAR_CB_MSG_CONSUMED` | `0x05C` | A free-running count of the client-to-app messages the app has taken from its inbox. The client reads it to know how many message credits it has (see [Message credits](#message-credits)). |

The lifecycle flags in `AAR_CB_FLAGS`:

| Symbol | Meaning |
|---|---|
| `AAR_CBF_DISPLAY` | A display is open. |
| `AAR_CBF_AUDIO` | An audio stream is open. |
| `AAR_CBF_GL` | A GL context is bound. |
| `AAR_CBF_CONSOLE` | The console has been used. A client opens its console window on this. |

### Requests from the client, written by the client

| Symbol | Offset | Meaning |
|---|---|---|
| `AAR_CB_STOP_REQUEST` | `0x080` | Non-zero asks the app to stop. |
| `AAR_CB_CLIENT_PRESENT` | `0x084` | Non-zero while a client owns the app. |

### Lease and client accounting, written by the client

The lease counter is advanced from a timer or interrupt context that does not
depend on the owner task. The platform only reads it. The two counters are the
client's own tally of what it could not post.

| Symbol | Offset | Meaning |
|---|---|---|
| `AAR_CB_LEASE_COUNTER` | `0x0C0` | The renewal counter. Own 64-byte line. |
| `AAR_CB_EVENTS_DROPPED` | `0x0C4` | Events the client found the completion queue too full to take. |
| `AAR_CB_CQ_FULL` | `0x0C8` | Times the client found the completion queue full. |

### Fault record, written by the platform

Valid once the state is FAULTED or the end reason is `AAR_END_USER_FAULT` or `AAR_END_STALL`.
Addresses are app virtual addresses; on A32 the high word is 0. The syndrome is
the FSR on A32 and the low 32 bits of `ESR_EL1` on A64. The processor state is
the CPSR on A32 and the low 32 bits of PSTATE on A64. A client that wants a
symbolised trace subtracts the load base.
For `AAR_END_STALL` the same words hold where the watchdog found the app: the
program counter, stack pointer and link register, with class `AAR_FAULT_NONE`
and the syndrome, the processor state and the faulting address 0.

| Symbol | Offset | Meaning |
|---|---|---|
| `AAR_CB_FAULT_CLASS` | `0x100` | `AAR_FAULT_*`. |
| `AAR_CB_FAULT_SYNDROME` | `0x104` | The raw syndrome. |
| `AAR_CB_FAULT_PSTATE` | `0x108` | The processor state. |
| `AAR_CB_FAULT_PC_HI`, `AAR_CB_FAULT_PC_LO` | `0x110`, `0x114` | Program counter. |
| `AAR_CB_FAULT_SP_HI`, `AAR_CB_FAULT_SP_LO` | `0x118`, `0x11C` | Stack pointer. |
| `AAR_CB_FAULT_LR_HI`, `AAR_CB_FAULT_LR_LO` | `0x120`, `0x124` | Link register. |
| `AAR_CB_FAULT_ADDR_HI`, `AAR_CB_FAULT_ADDR_LO` | `0x128`, `0x12C` | The faulting address. |
| `AAR_CB_LOAD_BASE_HI`, `AAR_CB_LOAD_BASE_LO` | `0x130`, `0x134` | Where the image was loaded. |

### Limits, written by the client before the load

The platform reads them when the load begins. 0 selects the default. The shared
limit is the limit on shared (host-visible) memory, including the runtime's own
service buffers.

| Symbol | Offset | Meaning |
|---|---|---|
| `AAR_CB_PRIVATE_MIB` | `0x140` | Cap on private memory, MiB. |
| `AAR_CB_SHARED_MIB` | `0x144` | Limit on shared memory, MiB. |
| `AAR_CB_WEIGHT` | `0x148` | CPU share weight, default 1. |
| `AAR_CB_PROFILE_HZ` | `0x14C` | Samples per second of the app's program counter that the client asks for, 0 for none. |

### Accounting, written by the platform

| Symbol | Offset | Meaning |
|---|---|---|
| `AAR_CB_SHARED_USED_HI`, `AAR_CB_SHARED_USED_LO` | `0x180`, `0x184` | Shared bytes in use. |
| `AAR_CB_PRIVATE_COMMITTED_HI`, `AAR_CB_PRIVATE_COMMITTED_LO` | `0x188`, `0x18C` | Private bytes committed. |
| `AAR_CB_SQ_FULL` | `0x190` | Times a post found the submission queue full. |
| `AAR_CB_LOG_DROPPED` | `0x194` | Log records dropped because the submission queue was full. |

### Queue descriptors and indices

Queue 0 is the submission queue (SQ, app side to client), queue 1 the
completion queue (CQ, client to app side). Per queue there are three lines:

- a **descriptor** line, written by the platform at admission: where the ring
  is and how deep;
- a **tail** line, written by the producer;
- a **head** line, written by the consumer.

The ring is `entry_bytes * depth` bytes at `offset` inside the shared buffer
named by `token`. The default pair layout puts both rings in the same buffer as
the control block, so both tokens are the control block's.

| Symbol | Value or offset | Meaning |
|---|---|---|
| `AAR_QUEUE_SQ`, `AAR_QUEUE_CQ` | 0, 1 | Queue numbers. |
| `AAR_CB_Q_STRIDE` | `0xC0` | Distance between the two queues' lines. |
| `AAR_CB_Q_DESC(q)`, `AAR_CB_Q_TAIL(q)`, `AAR_CB_Q_HEAD(q)` | `0x1C0`, `0x200`, `0x240` plus `q * 0xC0` | The descriptor, tail and head of queue `q`. |
| `AAR_CB_SQ_DESC` | `0x1C0` | SQ descriptor. |
| `AAR_CB_SQ_TAIL` | `0x200` | SQ tail. The app side writes it. |
| `AAR_CB_SQ_HEAD` | `0x240` | SQ head. The client writes it. |
| `AAR_CB_CQ_DESC` | `0x280` | CQ descriptor. |
| `AAR_CB_CQ_TAIL` | `0x2C0` | CQ tail. The client writes it. |
| `AAR_CB_CQ_HEAD` | `0x300` | CQ head. The app side writes it. |

The descriptor words, added to `AAR_CB_Q_DESC(q)`:

| Symbol | Offset | Meaning |
|---|---|---|
| `AAR_QD_TOKEN` | `0x00` | The shared-buffer token (`haddr`) of the ring's buffer. |
| `AAR_QD_OFFSET` | `0x04` | Byte offset of the first entry in that buffer. |
| `AAR_QD_DEPTH` | `0x08` | Entries, a power of two. |
| `AAR_QD_ENTRY_BYTES` | `0x0C` | `AAR_ENTRY_BYTES`. |

### Stack snapshot, written by the platform

A fault (`AAR_END_USER_FAULT`) or a stall (`AAR_END_STALL`) takes a snapshot of
the app's stack, if the platform can read it. The words are on a line of their
own and are written with the fault record, before the state and the end reason
change. The bytes are copied as they lie in app memory, so a 32-bit app word is
little-endian and nothing is swapped, as for message bytes. Bytes that the app
cannot read are not copied. The size is written last, so a reader reads it
first and then the bytes it names.

| Symbol | Value or offset | Meaning |
|---|---|---|
| `AAR_CB_STACK_SP_HI`, `AAR_CB_STACK_SP_LO` | `0x340`, `0x344` | The app address of the first byte, the app's stack pointer. On A32 the high word is 0. |
| `AAR_CB_STACK_BYTES` | `0x348` | Bytes in the snapshot, 0 when there is none. |
| `AAR_CB_STACK_DATA` | `0x400` | The bytes. |
| `AAR_CB_STACK_MAX` | 512 | The most bytes a snapshot holds. |

### Profiler, written by the platform

A platform with a profiler reads `AAR_CB_PROFILE_HZ` when the load begins and
samples the app's program counter at that rate, or at a lower one. It
allocates a shared buffer for the samples and names it in the profile line
below, once, before the app runs. A platform without a profiler leaves the line
0. The granted rate is written last: a reader that finds it other than 0 may use
the token and the size.

The buffer is a ring of big-endian 64-bit app addresses, high word first, that
starts at byte 0 of the buffer. `AAR_CB_PROFILE_BYTES` is a power of two of at
least `AAR_PROFILE_RING_MIN_BYTES`, so the ring holds `bytes / 8` samples.
Sample number `n`, counted from 0 at the start of the run, is at byte
`(n & (bytes / 8 - 1)) * 8`. The head is one 32-bit word on a line of its own,
the number of samples written modulo 2^32. The platform stores the sample, then
a release barrier, then the head with a single aligned store, so a reader never
sees half of it. The reader keeps its own 32-bit count of the samples it has
taken, never writes the ring, and works in modular arithmetic: `behind = head -
taken`. A `behind` above 2^31 is a corrupt counter.

Before it stores sample `n` the platform may already be writing slot
`n & (bytes / 8 - 1)`, which holds sample `n - bytes / 8`, while the head is
still `n`. A reader therefore trusts only the `bytes / 8 - 1` newest samples:
those with index at least `head - (bytes / 8 - 1)`, where it reads the head
again after it copies. Older samples that it had not taken, or took while the
head moved past them, are lost, and it counts them itself.

| Symbol | Value or offset | Meaning |
|---|---|---|
| `AAR_CB_PROFILE_GRANTED_HZ` | `0x380` | The rate the platform samples at, 0 for no profile. |
| `AAR_CB_PROFILE_TOKEN` | `0x384` | The shared-buffer token of the ring. |
| `AAR_CB_PROFILE_BYTES` | `0x388` | The size of the ring in bytes. |
| `AAR_CB_PROFILE_DROPPED` | `0x38C` | Ticks at which the platform could not record a sample. |
| `AAR_CB_PROFILE_HEAD` | `0x3C0` | Samples written so far, modulo 2^32. Own 64-byte line. |
| `AAR_PROFILE_SAMPLE_BYTES` | 8 | Bytes of one sample. |
| `AAR_PROFILE_RING_MIN_BYTES` | 64 | The smallest ring. |

### Live debugger (optional)

[`aar/debug.h`](../include/aar/debug.h) uses offsets 0x600 to 0x87F in the
control block. The runtime writes its version, stop signal, reply sequence,
result, size, capabilities and up to 512 bytes of data. The client writes one
command and its arguments, then publishes a nonzero sequence on its own
cache line. The runtime writes the answer before publishing that sequence
on the reply line. A reader acquires before reading the other side's payload.

Version 1 defines the A32 register snapshot in little-endian target order:
`r0` through `r15`, CPSR, `d0` through `d31`, then FPSCR (328 bytes).
The command and result words are big-endian. A zero version means the
runtime does not support live debugging.

The client acquires after reading the supported `AAR_CB_DBG_VERSION`.
`AAR_CB_DBG_CAPS` is a big-endian word at `0x614` and starts at zero.
The runtime sets it before publishing the reply to the first successful
`AAR_DBG_HALT` and keeps it stable until detach or app end. Bit 0
(`AAR_DBG_CAP_BREAK`) enables ordinary ARM breakpoints (GDB `Z0`/`z0` with
kind 4); the runtime can implement them in hardware. Bit 1
(`AAR_DBG_CAP_STEP`) enables single-instruction stepping. A version 1 runtime
with a zero mask supports inspection and continue.

The client uses the owner-checked [`AARDebug`](aar-client-api.md#aardebug)
call. A zero stop signal means no debug stop. A nonzero signal means the
runtime has a stable user context and has stopped scheduling that app.
Register reads, memory reads and breakpoint operations require that stop.
A memory range outside the app's readable mappings is rejected. The ordinary
app stop, lease and release rules still apply. A reply to a continue or step
confirms acceptance; the runtime publishes the next stop separately.

### Control block helpers

| Symbol | Meaning |
|---|---|
| `aar_cb_init` | Platform, at admission: zeroes the block, then writes the header and both queue descriptors. The magic goes last. `AAR_E_INVAL` for an invalid depth. The client must not see the block before this returns, and the caller orders the magic with its own release barrier before it issues the block's token. |
| `aar_cb_check` | `AAR_OK` for a block with the right magic, a layout version this header understands and a size of at least `AAR_CB_BYTES`; `AAR_E_IO` otherwise. |
| `aar_cb_queue_bind` | Builds the `aar_queue` view of queue `AAR_QUEUE_SQ` or `AAR_QUEUE_CQ` from the control block and the mapped ring. The depth and entry size come from the descriptor: `AAR_E_IO` if they are not valid. |

## The queue pair

The submission queue carries entries from the app side to the client. The
completion queue carries entries from the client to the app. Each holds `depth`
entries of `AAR_ENTRY_BYTES` (64) bytes, with free-running `uint32_t` indices
that wrap. Used entries are `tail - head`, and the slot of index `n` is
`n & (depth - 1)`. The producer writes the tail and the consumer writes the
head.

| Symbol | Value | Meaning |
|---|---|---|
| `AAR_ENTRY_BYTES` | 64 | Entry size. |
| `AAR_ENTRY_WORDS` | 16 | Entry size in 32-bit words. |
| `AAR_QUEUE_DEPTH_DEFAULT` | 64 | The reference depth. |
| `AAR_QUEUE_DEPTH_MIN` | 64 | The least power of two that keeps `msg_capacity` at least 32. |
| `AAR_QUEUE_DEPTH_MAX` | 4096 | The largest depth. |
| `AAR_MSG_RESERVE` | 1 | Entries a message post keeps free for the call in flight. |
| `AAR_MSG_CAPACITY` | 63 | Messages per direction at the default depth. |
| `AAR_MSG_CAPACITY_FOR(depth)` | `depth - 1` | The same for another depth. |

The default layout of a pair is one 4 KiB aligned shared buffer holding the
control block, then the SQ ring, then the CQ ring. For another depth the CQ
ring starts at `AAR_PAIR_SQ_OFFSET + depth * AAR_ENTRY_BYTES`.

| Symbol | Value | Meaning |
|---|---|---|
| `AAR_PAIR_CONTROL_OFFSET` | `0x0000` | The control block. |
| `AAR_PAIR_SQ_OFFSET` | `0x1000` | The SQ ring. |
| `AAR_PAIR_CQ_OFFSET` | `0x2000` | The CQ ring at depth 64. |
| `AAR_PAIR_BYTES` | `0x3000` | The size of a default pair. |
| `AAR_PAIR_ALIGN` | `0x1000` | The alignment of the buffer. |
| `aar_pair_bytes` | | Bytes of a pair for a given depth: the control block plus two rings. |
| `aar_pair_cq_offset` | | Offset of the CQ ring for a given depth. |

### Entry layout

All fields are big-endian. Every entry is 64 bytes.

| Offset | Size | Symbol | Field |
|---|---|---|---|
| 0 | 2 | `AAR_ENTRY_OP` | `op`, an `AAR_OP_*` value. |
| 2 | 2 | `AAR_ENTRY_FLAGS` | `flags`; see the op, 0 when none is defined. |
| 4 | 4 | `AAR_ENTRY_ID` | `id`, chosen by the producer and echoed in the completion. |
| 8 | 4 | `AAR_ENTRY_RESULT` | `result`, an `int32` `AAR_OK` or `AAR_E_*`, in completions. |
| 12 | 4 | `AAR_ENTRY_RESERVED` | Reserved, 0. |
| 16 | 48 | `AAR_ENTRY_BODY`, `AAR_ENTRY_BODY_BYTES` | The body, which depends on the kind of entry. |

**Request body.** `arg[6]` at offset 16 (`AAR_ENTRY_ARG(i)`, `AAR_ENTRY_ARGS`
words), then `buf` at 40 (`AAR_ENTRY_BUF`, a shared-buffer token, 0 for none),
`buf_off` at 44 (`AAR_ENTRY_BUF_OFF`) and `buf_len` at 48
(`AAR_ENTRY_BUF_LEN`). Bytes 52 to 63 are reserved and zero.

**Completion body.** `out[6]` at offset 16 (`AAR_ENTRY_OUT(i)`,
`AAR_ENTRY_OUTS` words). Bytes 40 to 63 are reserved and zero.

**Message entry**, in either direction: `AAR_MSG_BYTES` opaque bytes at offset
16 (`AAR_ENTRY_MSG`), not byte swapped. Bytes 48 to 63 are reserved and zero.

**Event entry**, completion queue only, with no matching request: the
`aar_event` fields, each big-endian, in this order:

| Symbol | Offset | Field |
|---|---|---|
| `AAR_ENTRY_EV_TYPE` | 16 | `type`, `uint16`. |
| `AAR_ENTRY_EV_CODE` | 18 | `code`, `uint16`. |
| `AAR_ENTRY_EV_DX` | 20 | `dx`, `int16`. |
| `AAR_ENTRY_EV_DY` | 22 | `dy`, `int16`. |
| `AAR_ENTRY_EV_BUTTONS` | 24 | `buttons`, `uint16`. |
| `AAR_ENTRY_EV_RESERVED` | 26 | `reserved`, `uint16`. |
| `AAR_ENTRY_EV_TIME_MS` | 28 | `time_ms`, `uint32`. |

Native-order forms and the encoders:

| Symbol | Meaning |
|---|---|
| `aar_request` | A decoded request: `op`, `flags`, `id`, `arg[6]`, `buf`, `buf_off`, `buf_len`. Nothing in it points into shared memory. |
| `aar_completion` | A decoded completion: `op`, `flags`, `id`, `result`, `out[6]`. |
| `aar_entry_clear` | Zeroes all 16 words of a slot, so reserved bytes and unused body bytes never carry stale data. Every put below starts with it. |
| `aar_entry_put_header` | Writes `op`, `flags`, `id` and `result`. |
| `aar_entry_put_request`, `aar_entry_get_request` | Encode and decode a request. |
| `aar_entry_put_completion`, `aar_entry_get_completion` | Encode and decode a completion. |
| `aar_entry_put_msg`, `aar_entry_get_msg` | Copy a message without swapping. |
| `aar_entry_put_event`, `aar_entry_get_event` | Encode and decode an event entry. |

## Ordering and barriers

The reference model implements these rules. The barriers are caller-supplied
hooks. A hook orders memory for the caller's platform, and a NULL hook means no
barrier, which is correct on a strongly ordered CPU such as the 68k and in a
single-threaded test.

**Producer** (writes entries, owns the tail):

1. Reserve a slot: read the consumer's head, run the acquire barrier, check
   that enough entries are free.
2. Write the entry.
3. Run the release barrier, then write the new tail.

**Consumer** (reads entries, owns the head):

1. Read the producer's tail, run the acquire barrier.
2. Read the entry.
3. Run the release barrier, then write the new head.

The release barrier before the head write follows spec section 10.4.
ARMv7 and ARMv8 may reorder a load with a later store to a different address.
Without the barrier the producer could see the freed slot and overwrite an
entry the consumer is still reading. The producer's acquire barrier after
reading the head protects the reuse of the slot. On the 68k the hooks are
NULL or a no-op.

An index is only ever written by its owner, so an owner may read its own index
without a barrier. Every index is a free-running `uint32_t`; a count above
`depth` means the block is corrupt and is `AAR_E_IO`.

| Symbol | Meaning |
|---|---|
| `aar_barrier_fn` | The hook type: `void (*)(void)`. |
| `aar_barrier_run` | Runs a hook; a NULL hook does nothing. |
| `aar_queue` | A view of one ring: pointers to the ring, the head word and the tail word, and the depth. It points into shared memory and is not itself shared. |
| `aar_queue_depth_valid` | True for a power of two from `AAR_QUEUE_DEPTH_MIN` to `AAR_QUEUE_DEPTH_MAX`. |
| `aar_queue_init` | Fills an `aar_queue`. `AAR_E_INVAL` for an invalid depth or a NULL pointer. |
| `aar_queue_used` | Entries queued now. `AAR_E_IO` when the indices say more than `depth`. |
| `aar_queue_prepare` | Producer step 1: finds the slot for the next entry. `reserve` entries are kept free (0 for requests, completions, events and logs, `AAR_MSG_RESERVE` for messages). `AAR_E_BUSY` when fewer than `reserve + 1` are free, `AAR_E_IO` on corrupt indices. Nothing is visible to the consumer until the commit. |
| `aar_queue_commit` | Producer step 3: the release barrier, then the new tail. |
| `aar_queue_post_request`, `aar_queue_post_completion`, `aar_queue_post_event` | Prepare, encode and commit in one call, with no reserve. |
| `aar_queue_post_msg` | The same for a message, with `AAR_MSG_RESERVE`: `AAR_E_BUSY` once `msg_capacity` (`depth - 1`) entries are queued. |
| `aar_queue_peek` | Consumer step 1: returns 1 with the oldest slot, 0 when empty, `AAR_E_IO` on corrupt indices. The slot stays valid until the pop. |
| `aar_queue_pop` | Consumer step 3: the release barrier, then the new head. Call it only after a peek that returned 1. |

### Message credits

Messages and completions share the completion queue, and the consumer releases
a FIFO in order. If the client could post messages without limit, the runtime's
inbox would fill. The runtime would then have to leave a message in the queue,
and a completion behind it could not be reached until the app drained its
inbox. An app that waits for that completion cannot drain it. **Message
credits** prevent this.

The platform writes `AAR_CB_MSG_CONSUMED`, the number of messages the app has
taken from its inbox, not the number moved out of the queue. The client keeps
its own free-running count of the messages it has posted. Both are `uint32_t`
and wrap. The client posts an `AAR_OP_MSG` only while

```
posted - consumed < msg_capacity        (modulo 2^32)
```

and otherwise returns `AAR_E_BUSY` without touching the queue. Messages in the
queue plus the inbox therefore never exceed `msg_capacity` (`AAR_MSG_CAPACITY`
at the default depth), so an inbox of that size always has room, the runtime
never stops draining at a message, and a completion is always reachable. The
one entry `AAR_MSG_RESERVE` keeps free is a second guard for the completion of
the call in flight. The app-to-client direction needs no credit word: the
runtime reads the client's own head index.

| Symbol | Meaning |
|---|---|
| `aar_msg_outstanding` | `posted - consumed`, or `AAR_E_IO` when it exceeds the capacity (the word is corrupt or ahead of `posted`). |
| `aar_msg_credits_left` | The capacity minus the outstanding messages, 0 when none, or `AAR_E_IO`. |
| `aar_msg_credit_ok` | 1 when the client may post one more message. |
| `aar_cb_msg_consumed` | Reads `AAR_CB_MSG_CONSUMED` from a control block. |
| `aar_cb_post_msg` | The client's message post: checks the credit, posts on the completion queue with `aar_queue_post_msg`, and advances the caller's `posted` count on success. `AAR_E_BUSY` without credit or room, `AAR_E_IO` on a corrupt word. |

## Operations

An entry's `op` says what it is. A **request** is a submission-queue entry
that expects a completion: the client replies with a completion-queue entry
with the same `op` and `id`, a `result`, and `out[]`. `AAR_OP_MSG`,
`AAR_OP_EVENT` and `AAR_OP_LOG` are not requests: they take no completion.

The app is single-threaded, so at most one request **parks** it, meaning the
app waits for that request's completion before it continues. A request does
not have to park. Some API calls submit a request and return without waiting
for the completion, for example a console write or a display palette update.
Such a request is still a request: its completion arrives later and the
runtime must consume it. An asynchronous flip or an asynchronous file
transfer can be in flight beside the parking request. The runtime must not
assume one outstanding request.

The code generation and block storage groups of minor 7 (spec 8.10 and 8.11)
have no operations: the runtime serves them without the client.

A published request borrows the ranges it names until the matching
completion, or until terminal release after the client has stopped accessing
them. Keep those ranges allocated and reserve them for the request. Keep
input unchanged unless the op defines a concurrent protocol, such as the
audio ring. A timeout, stop or early return from the app call does not
release the ranges. See [spec section 9.6](../spec/aar.md) for the rules on
borrowed storage and longer-lived resources.
A runtime may coalesce palette updates that are queued and not yet submitted,
provided each changed palette index ends with the value from the latest
update, and indices that no update named are left as they were. Neither the
return of `aar_display_set_palette` nor a display flip promises the new
colors are visible; the transport only promises the completion.

For a file request with `AAR_FILEF_ASYNC`, submit the native operation and
continue serving input, display and other work while it is pending. Reply
when native I/O ends; `op`, `id`, result and count are the same as for a
synchronous transfer. If deferred service is unavailable, reply
`AAR_E_NOSYS` without carrying out the operation. The ticket exists only
at the app API; it never goes on the wire.

| Symbol | Value | Direction | Meaning |
|---|---|---|---|
| `AAR_OP_NONE` | `0x00` | | Not an operation. |
| `AAR_OP_MSG` | `0x01` | either | 32 opaque bytes at `AAR_ENTRY_MSG`. Handled by the client's get and send message calls, not by its service loop. A post keeps `AAR_MSG_RESERVE` entry free. On the CQ the client also posts only while it has a message credit, else `AAR_E_BUSY`. |
| `AAR_OP_EVENT` | `0x02` | CQ only | Unsolicited: one event at the `AAR_ENTRY_EV_*` offsets, id 0. A full CQ drops the new event, and the client counts the drop in `AAR_CB_EVENTS_DROPPED`. The queue is shared with completions and messages, so a runtime keeps at least 64 events and never promises more. The client coalesces mouse motion before it posts: it sums `dx` and `dy` and combines the buttons, or for an absolute event keeps the latest position. |
| `AAR_OP_LOG` | `0x03` | SQ only | One-way and lossy. `buf`, `buf_off` and `buf_len` name one record in a shared log buffer, at most `AAR_LOG_MAX` bytes and never wrapping. The app side may overwrite it after the client has consumed the entry. A full SQ drops the record and counts it in `AAR_CB_LOG_DROPPED`. |
| `AAR_OP_FILE_OPEN` | `0x10` | request | Path in `buf`; args `AAR_A_FILE_OPEN_FD`, `AAR_A_FILE_OPEN_FLAGS`. The flags word is the `AAR_FILE_*` combination of `aar_file_open` (read, write, create, truncate, exclusive). The client applies create, truncate and exclusive create as part of this one request. |
| `AAR_OP_FILE_CLOSE` | `0x11` | request | Arg `AAR_A_FILE_FD`. |
| `AAR_OP_FILE_READ` | `0x12` | request | Args `AAR_A_FILE_FD`, `AAR_A_FILE_LEN`. The bytes go to `buf`; out `AAR_R_FILE_COUNT`. Entry flag `AAR_FILEF_ASYNC` (1) requests deferred service. |
| `AAR_OP_FILE_WRITE` | `0x13` | request | Args `AAR_A_FILE_FD`, `AAR_A_FILE_LEN`. The bytes come from `buf`; out `AAR_R_FILE_COUNT`. Entry flag `AAR_FILEF_ASYNC` (1) requests deferred service. |
| `AAR_OP_FILE_SEEK` | `0x14` | request | Args `AAR_A_FILE_FD`, `AAR_A_FILE_OFF_HI`, `AAR_A_FILE_OFF_LO`, `AAR_A_FILE_WHENCE`; out `AAR_R_FILE_POS_HI`, `AAR_R_FILE_POS_LO`. |
| `AAR_OP_FILE_STAT` | `0x15` | request | Path in `buf`; out `AAR_R_STAT_SIZE_HI`, `AAR_R_STAT_SIZE_LO`, `AAR_R_STAT_MTIME_HI`, `AAR_R_STAT_MTIME_LO`, `AAR_R_STAT_MODE`, `AAR_R_STAT_PROTECT`. |
| `AAR_OP_LIST_OPEN` | `0x16` | request | Path in `buf`; arg `AAR_A_LIST_ID`. |
| `AAR_OP_LIST_NEXT` | `0x17` | request | Arg `AAR_A_LIST_ID`. The name goes to `buf`; out `AAR_R_LIST_MODE`. `AAR_E_NOENT` at the end. |
| `AAR_OP_LIST_CLOSE` | `0x18` | request | Arg `AAR_A_LIST_ID`. |
| `AAR_OP_FILE_DELETE` | `0x19` | request | Path in `buf`. |
| `AAR_OP_FILE_RENAME` | `0x1A` | request | `buf` holds `from`, a NUL, `to` and a NUL; arg `AAR_A_FILE_RENAME_FLAGS`. |
| `AAR_OP_DIR_CREATE` | `0x1B` | request | Path in `buf`. |
| `AAR_OP_FILE_SET_DATE` | `0x1C` | request | Path in `buf`; args `AAR_A_FILE_DATE_HI`, `AAR_A_FILE_DATE_LO`, an int64 of Unix seconds. |
| `AAR_OP_FILE_SET_PROTECT` | `0x1D` | request | Path in `buf`; arg `AAR_A_FILE_PROTECT`. |
| `AAR_OP_FILE_TRUNCATE` | `0x1E` | request | Args `AAR_A_FILE_TRUNC_FD`, `AAR_A_FILE_TRUNC_SIZE_HI`, `AAR_A_FILE_TRUNC_SIZE_LO`. |
| `AAR_OP_VOLUME_INFO` | `0x1F` | request | Path in `buf`; out `AAR_R_VOLUME_BLOCKS_TOTAL`, `AAR_R_VOLUME_BLOCKS_USED`, `AAR_R_VOLUME_BLOCK_BYTES`, `AAR_R_VOLUME_FLAGS`. |
| `AAR_OP_CONSOLE_WRITE` | `0x20` | request | The bytes are in a console buffer named by `buf`, `buf_off`, `buf_len`; out `AAR_R_CONSOLE_COUNT` consumed. |
| `AAR_OP_CONSOLE_READ` | `0x21` | request | `buf_len` is the room; the client fills it; out `AAR_R_CONSOLE_COUNT`, 0 at the end of input. |
| `AAR_OP_FILE_GET_COMMENT` | `0x22` | request | NUL-terminated path in `buf`; arg `AAR_A_FILE_COMMENT_CAP` limits the output to at most 79 bytes and at most `buf_len`. The reply copies the native comment bytes to `buf` without a terminator; out `AAR_R_FILE_COMMENT_LEN` is the full length on `AAR_OK` or `AAR_E_NOSPC`. |
| `AAR_OP_FILE_SET_COMMENT` | `0x23` | request | `buf` holds the path, a NUL, then zero to 79 native comment bytes. Zero comment bytes clear it. |
| `AAR_OP_FILE_REQUEST` | `0x24` | request | Args `AAR_A_FILE_REQUEST_FLAGS`, `AAR_A_FILE_REQUEST_IN_BYTES`, `AAR_A_FILE_REQUEST_CAP`. On result `1`, the selected path replaces the input and `AAR_R_FILE_REQUEST_LEN` gives its length excluding the NUL. Framing below. |
| `AAR_OP_REQUESTER` | `0x25` | request | No arguments. `buf` holds title, a NUL, text, a NUL, button labels and a NUL. On `AAR_OK`, `out[AAR_R_REQUESTER_CHOICE]` is the 1-based button choice. |
| `AAR_OP_DISPLAY_OPEN` | `0x30` | request | Args `AAR_A_DISPLAY_OPEN_W`, `_H`, `_FORMAT`, `_FLAGS`; out `AAR_R_DISPLAY_OPEN_ID`, `_PITCH`, `_LAYOUT`, `_FRONT`, `_BACK`, `_SPARE`. The reply's `flags` carry the `AAR_DISPCAP_*` caps and may carry `AAR_DISP_REPLY_SCANOUT`. From minor 7 the client may set `AAR_DISPCAP_PALETTE_SYNC` (bit 10) there when the open asked for `AAR_DISPLAY_PALETTE_SYNC` and it holds palette requests until the next flip. |
| `AAR_OP_DISPLAY_FLIP` | `0x31` | request | Args `AAR_A_DISPLAY_ID`, `AAR_A_DISPLAY_FLIP_FLAGS`. Replied when shown; out `AAR_R_DISPLAY_FLIP_FRONT`, `_BACK`, `_PITCH`, `_LAYOUT`, `_DROPPED`. A platform that owns the display buffers (a card-owned latest-frame mode) may complete a flip itself and never send it to the client. |
| `AAR_OP_DISPLAY_PALETTE` | `0x32` | request | Args `AAR_A_DISPLAY_ID`, `AAR_A_DISPLAY_PALETTE_FIRST`, `AAR_A_DISPLAY_PALETTE_COUNT`. The colors are big-endian `0x00RRGGBB` words in `buf`, which stay unchanged until the completion. The API call that submits it does not park the app, so more requests can be in flight. When the display has `AAR_DISPCAP_PALETTE_SYNC`, the runtime posts every palette request the app made before a flip ahead of that flip's `AAR_OP_DISPLAY_FLIP` in the submission queue, and the client holds the requests and applies them, in queue order, just before it shows that flip's frame (spec 8.2). |
| `AAR_OP_DISPLAY_CLOSE` | `0x33` | request | Arg `AAR_A_DISPLAY_ID`. |
| `AAR_OP_DISPLAY_INFO` | `0x34` | request | Arg `AAR_A_DISPLAY_ID`; out `AAR_R_DISPLAY_INFO_WIDTH`, `_HEIGHT`, `_REFRESH_MHZ`, `_SCREEN_W`, `_SCREEN_H`, `_FLAGS`. |
| `AAR_OP_DISPLAY_MODES` | `0x35` | request | `buf` is the room for records of `AAR_DISPLAY_MODE_REC_BYTES` bytes, six big-endian words in `aar_display_mode` order; out `AAR_R_DISPLAY_MODES_COUNT` written, `AAR_R_DISPLAY_MODES_TOTAL` the client has in all. |
| `AAR_OP_DISPLAY_RESIZE` | `0x36` | request | Args `AAR_A_DISPLAY_ID`, `AAR_A_DISPLAY_RESIZE_W`, `AAR_A_DISPLAY_RESIZE_H`. Replied as `AAR_OP_DISPLAY_OPEN` is, with the same out words and the caps in the reply's `flags`. |
| `AAR_OP_DISPLAY_TITLE` | `0x37` | request | Arg `AAR_A_DISPLAY_ID`; the title is in `buf`, NUL-terminated, at most 255 bytes, UTF-8. |
| `AAR_OP_DISPLAY_POINTER` | `0x38` | request | Args `AAR_A_DISPLAY_ID`, `AAR_A_DISPLAY_POINTER_MODE`, `_W`, `_H`, `_HOT_X`, `_HOT_Y` (int32). For `AAR_POINTER_CUSTOM` the pixels are big-endian `0xAARRGGBB` words in `buf`. |
| `AAR_OP_DISPLAY_VBLANK` | `0x39` | request | Args `AAR_A_DISPLAY_ID`, `AAR_A_DISPLAY_VBLANK_TIMEOUT_US`. Completes at the next vertical blank, or with `AAR_E_TIMEDOUT`. |
| `AAR_OP_DISPLAY_MENU` | `0x3A` | request | Arg `AAR_A_DISPLAY_MENU_ID`. Input-only menu records in `buf`; zero-length buffer with no token clears the strip. |
| `AAR_OP_AUDIO_OPEN` | `0x40` | request | Args `AAR_A_AUDIO_OPEN_RATE`, `_CHANNELS`, `_ROUTE`. The runtime allocates the audio ring first and names it in `buf` and `buf_len`; out `AAR_R_AUDIO_OPEN_RATE`, `_CHANNELS`, `_RING` (the request's `buf`, echoed), `_RING_BYTES`, `_FRAMES`. |
| `AAR_OP_AUDIO_CLOSE` | `0x41` | request | No arguments. |
| `AAR_OP_TIME_UNIX` | `0x50` | request | Out `AAR_R_TIME_UNIX_US_HI`, `AAR_R_TIME_UNIX_US_LO` (Unix microseconds, an int64) and `AAR_R_TIME_UNIX_FLAGS` (`AAR_LOCALEF_OFFSET_KNOWN` when the value is exact UTC). |
| `AAR_OP_LOCALE_INFO` | `0x51` | request | `buf` is the room for a record of `AAR_LOCALE_REC_BYTES` bytes, laid out by the `AAR_LOCALE_REC_*` offsets. |
| `AAR_OP_ENV_GET` | `0x52` | request | Name in `buf`, NUL-terminated; `buf_len` is the room for the value, which goes to `buf`; out `AAR_R_ENV_LEN`, the full length of the value. |
| `AAR_OP_CLIP_READ` | `0x58` | request | Args `AAR_A_CLIP_UNIT`, `AAR_A_CLIP_TYPE`, `AAR_A_CLIP_OFFSET`. `buf` is the room; out `AAR_R_CLIP_READ_SIZE`, the full size of the clip, and `AAR_R_CLIP_READ_COUNT`, the bytes written. |
| `AAR_OP_CLIP_WRITE` | `0x59` | request | Args `AAR_A_CLIP_UNIT`, `AAR_A_CLIP_TYPE`, `AAR_A_CLIP_OFFSET`, `AAR_A_CLIP_TOTAL`. The bytes are in `buf`; the entry flags carry `AAR_CLIPF_LAST` on the final chunk; out `AAR_R_CLIP_WRITE_COUNT`. |
| `AAR_OP_NET_SOCKET` | `0x60` | request | Args `AAR_A_NET_ID` (chosen by the runtime from its file id space), `AAR_A_NET_FAMILY`, `AAR_A_NET_TYPE`, `AAR_A_NET_SOCK_FLAGS` (`AAR_SOCKF_*`). |
| `AAR_OP_NET_CLOSE` | `0x61` | request | Arg `AAR_A_NET_ID`. The runtime frees the id whatever the result is. |
| `AAR_OP_NET_CONNECT` | `0x62` | request | Arg `AAR_A_NET_ID`; an address record in `buf`. |
| `AAR_OP_NET_BIND` | `0x63` | request | Arg `AAR_A_NET_ID`; an address record in `buf`. |
| `AAR_OP_NET_LISTEN` | `0x64` | request | Args `AAR_A_NET_ID`, `AAR_A_NET_BACKLOG`. |
| `AAR_OP_NET_ACCEPT` | `0x65` | request | Args `AAR_A_NET_ID`, `AAR_A_NET_NEW_ID` (the runtime's id for the accepted socket). The client writes the peer's address record to `buf`. |
| `AAR_OP_NET_SEND` | `0x66` | request | Args `AAR_A_NET_ID`, `AAR_A_NET_LEN`, `AAR_A_NET_FLAGS` (`AAR_NETF_*`). The bytes are in `buf`, after an address record when the entry flags carry `AAR_NET_ENTRY_ADDR`; out `AAR_R_NET_COUNT`. |
| `AAR_OP_NET_RECV` | `0x67` | request | Args `AAR_A_NET_ID`, `AAR_A_NET_LEN`, `AAR_A_NET_FLAGS` (`AAR_NETF_*`). The client writes the bytes to `buf`, after the sender's address record when the entry flags carry `AAR_NET_ENTRY_ADDR`; out `AAR_R_NET_COUNT`. |
| `AAR_OP_NET_SHUTDOWN` | `0x68` | request | Args `AAR_A_NET_ID`, `AAR_A_NET_HOW` (`AAR_SHUT_*`). |
| `AAR_OP_NET_NAME` | `0x69` | request | Args `AAR_A_NET_ID`, `AAR_A_NET_WHICH` (`AAR_NAME_*`). The client writes an address record to `buf`. |
| `AAR_OP_NET_SET_OPTION` | `0x6A` | request | Args `AAR_A_NET_ID`, `AAR_A_NET_OPTION`, `AAR_A_NET_VALUE`. |
| `AAR_OP_NET_GET_OPTION` | `0x6B` | request | Args `AAR_A_NET_ID`, `AAR_A_NET_OPTION`; out `AAR_R_NET_VALUE`. |
| `AAR_OP_NET_POLL` | `0x6C` | request | Args `AAR_A_NET_POLL_COUNT`, `AAR_A_NET_POLL_TIMEOUT_US`. Poll records in `buf`; the client writes `revents` back into them; out `AAR_R_NET_COUNT`, the records with a nonzero `revents`. |
| `AAR_OP_NET_RESOLVE` | `0x6D` | request | Args `AAR_A_NET_RESOLVE_FAMILY`, `AAR_A_NET_RESOLVE_MAX`. The host name is in `buf`, NUL-terminated; the client writes address records to `buf` from offset 0; out `AAR_R_NET_COUNT`. |

The chunking of a clip and the layout of the locale and volume replies are
specified in section 9.6 of the specification.

For `AAR_OP_FILE_REQUEST`, the input is two strings in order: the UTF-8 title,
a NUL, the native initial path, and a NUL. Each string is 0–255 bytes before
the NUL, and the input byte count includes both NULs, with no trailing bytes.
The output capacity is the lesser of the app's capacity and 256, including
the NUL; `buf_len` is the greater of the input byte count and the output
capacity. The client checks this framing before using either string.
On selection (`result == 1`), the client writes a nonempty native path and
its NUL; the runtime checks the length against the capacity and verifies
that the first NUL is at the reported length before copying any bytes to
the app. On cancellation (`result == 0`) or a negative result, the client
does not overwrite the buffer. Unsupported clients reply `AAR_E_NOSYS`.
The app parks without a timeout; a stop ends the wait with `AAR_E_IO` but
does not release storage still borrowed by the client.

For `AAR_OP_REQUESTER`, entry flags and argument words are zero. `buf_len`
counts exactly the three NUL-terminated strings, with no trailing bytes.
A default title is encoded as an empty string. The limits and label syntax
are in [section 7.5 of the specification](../spec/aar.md#75-native-message-requester).
The client checks the framing and contents before displaying anything and
replies `AAR_E_INVAL` to malformed input. The buffer is input only.
A client without the service replies `AAR_E_NOSYS` to a valid request.
The runtime checks the completion before storing the choice: an unexpected
positive status or a choice outside the supplied labels on `AAR_OK` gives
`AAR_E_IO`. The app parks without a timeout; a stop ends the wait with
`AAR_E_IO` and closes the dialog.

`AAR_OP_DISPLAY_MENU` is routed only where both display and input are
available. Entry flags and all argument words except the surface ID are
zero. A nonempty input is a sequence of records with no leading count or
padding:

| Byte offset | Field |
|---|---|
| 0 | `kind` (u8) |
| 1 | `flags` (u8) |
| 2 | `id` (big-endian u16) |
| 4 | `shortcut` (u8) |
| 5 | `label_bytes` (u8) |
| 6 | Exactly `label_bytes` UTF-8 bytes; no NUL or padding. |

A request with zero `buf`, `buf_off` and `buf_len` clears the strip.

The client validates the strip against [the spec](../spec/aar.md#native-menus)
before attaching it. Each record header is `AAR_MENU_REC_BYTES` (6). The
limit of `AAR_MENU_MAX_BYTES` (1024) includes those headers.
The reply has no output words or buffer writes. The app may remain parked
while a native menu interaction is still in progress; there is no fixed
interaction deadline. A selection is a separate `AAR_OP_EVENT` on the
ordinary unsolicited event path: type `AAR_EV_MENU`, `code` the command
ID, `time_ms` the client timestamp and the remaining event fields zero.

File and list ids are chosen by the runtime and are small integers from
`AAR_FD_BASE`. Paths and names are NUL-terminated bytes in the payload buffer.
File payloads, paths, console bytes and palettes travel as shared buffers named
by `buf`, `buf_off` and `buf_len`, never inline.

### Network operations

The ops `0x60` to `0x6D` serve the optional group `AAR_GROUP_NET`; the rules
an app sees are in [section 8.9 of the specification](../spec/aar.md#89-network-aar_group_net).
Socket ids are chosen by the runtime from the same small-integer space as
file ids (`AAR_FD_BASE` up), so an id never names a file and a socket at
once. A client that does not serve the group replies `AAR_E_NOSYS`; a client
may refuse any of these ops with `AAR_E_ACCES`.

An address travels as one record of `AAR_NET_ADDR_REC_BYTES` (24) bytes in
`buf`, big-endian like the rest of the transport. A poll record is
`AAR_NET_POLL_REC_BYTES` (8) bytes. The offsets are in the symbol table below
and in the two tables here:

| Address record | Offset | Contents |
|---|---|---|
| `AAR_NET_ADDR_REC_FAMILY` | 0 | `u16`, `AAR_AF_INET` or `AAR_AF_INET6` |
| `AAR_NET_ADDR_REC_PORT` | 2 | `u16`, the port |
| `AAR_NET_ADDR_REC_SCOPE` | 4 | `u32`, the scope id of a link-local IPv6 address, else 0 |
| `AAR_NET_ADDR_REC_ADDR` | 8 | 16 bytes in network order; an IPv4 address is 4 bytes followed by 12 zero bytes |

| Poll record | Offset | Contents |
|---|---|---|
| `AAR_NET_POLL_REC_ID` | 0 | `int32` socket id; a negative id is skipped |
| `AAR_NET_POLL_REC_EVENTS` | 4 | `u16`, `AAR_POLL_IN` and `AAR_POLL_OUT` |
| `AAR_NET_POLL_REC_REVENTS` | 6 | `u16`, written by the client |

`AAR_OP_NET_SEND` and `AAR_OP_NET_RECV` carry an address only when the entry
flags have `AAR_NET_ENTRY_ADDR`. Then `buf` starts with the address record
and the data follows at offset 24. A send takes the record from the runtime;
a receive has the client write the sender's record (the peer's, for a stream
socket) before the data. `AAR_A_NET_LEN` counts only the data, not the
record, and so does `AAR_R_NET_COUNT`. A send may take fewer bytes than
`AAR_A_NET_LEN`. A receive of 0 bytes on a stream socket is the peer's
close. The runtime may cap one request at the size of its staging buffer;
the app sees a short count. `AAR_OP_NET_POLL` carries up to `AAR_NET_POLL_MAX`
records, with no buffer for a count of zero. The runtime can wait out a
zero-record poll without posting a request. `AAR_OP_NET_RESOLVE` overwrites
the host name with up to the number of records in `arg[AAR_A_NET_RESOLVE_MAX]`,
each with port 0. That argument ranges from 1 to `AAR_NET_RESOLVE_MAX`.

**Waiting.** The 30-second file deadline does not apply to a network request.
The runtime sets no timeout of its own. The client keeps every native socket
non-blocking. For a call that would wait, the client replies at once if the
socket has `AAR_SO_NONBLOCK` set or, for a send or receive, if the request has
`AAR_NETF_DONTWAIT` in `AAR_A_NET_FLAGS`. The reply is `AAR_E_AGAIN`, or
`AAR_E_INPROGRESS` for a pending connect.
A connect can return `AAR_OK` immediately. When a call waits, the client
replies when the socket is ready, when its timeout option expires
(`AAR_SO_RCVTIMEO_MS` for receive and accept, `AAR_SO_SNDTIMEO_MS` for send
and connect), or with `AAR_E_IO` when the app is stopped. While requests
wait the client keeps serving the display, input, audio and every other
request. A poll replies when a record is ready or its timeout passes,
whatever the sockets' `AAR_SO_NONBLOCK`
options say, and a resolve when the lookup ends. A stop ends the app's wait,
and the client completes every waiting network request with `AAR_E_IO`
without delay, because the request still borrows its buffers until the
completion arrives (9.6 of the specification). When the app ends or the
claim is released, the client closes every native socket of the app.

### Argument and result indices

`A_` names index `arg[]` of a request, `R_` names index `out[]` of a
completion. A 64-bit value is `_HI` then `_LO`.

| Symbol | Index | Used by |
|---|---|---|
| `AAR_A_FILE_OPEN_FD` | 0 | `AAR_OP_FILE_OPEN` |
| `AAR_A_FILE_OPEN_FLAGS` | 1 | `AAR_OP_FILE_OPEN` |
| `AAR_A_FILE_FD` | 0 | close, read, write, seek |
| `AAR_A_FILE_LEN` | 1 | read, write |
| `AAR_A_FILE_OFF_HI`, `AAR_A_FILE_OFF_LO` | 1, 2 | seek |
| `AAR_A_FILE_WHENCE` | 3 | seek |
| `AAR_R_FILE_COUNT` | 0 | read, write |
| `AAR_R_FILE_POS_HI`, `AAR_R_FILE_POS_LO` | 1, 2 | seek |
| `AAR_R_STAT_SIZE_HI`, `AAR_R_STAT_SIZE_LO` | 0, 1 | stat |
| `AAR_R_STAT_MTIME_HI`, `AAR_R_STAT_MTIME_LO` | 2, 3 | stat |
| `AAR_R_STAT_MODE` | 4 | stat |
| `AAR_R_STAT_PROTECT` | 5 | stat |
| `AAR_A_FILE_RENAME_FLAGS` | 0 | rename |
| `AAR_A_FILE_DATE_HI`, `AAR_A_FILE_DATE_LO` | 0, 1 | set date |
| `AAR_A_FILE_PROTECT` | 0 | set protect |
| `AAR_A_FILE_TRUNC_FD` | 0 | truncate |
| `AAR_A_FILE_TRUNC_SIZE_HI`, `AAR_A_FILE_TRUNC_SIZE_LO` | 1, 2 | truncate |
| `AAR_R_VOLUME_BLOCKS_TOTAL`, `AAR_R_VOLUME_BLOCKS_USED` | 0, 1 | volume info |
| `AAR_R_VOLUME_BLOCK_BYTES`, `AAR_R_VOLUME_FLAGS` | 2, 3 | volume info; the flags are `AAR_VOLF_*` |
| `AAR_A_LIST_ID` | 0 | list open, next, close |
| `AAR_R_LIST_MODE` | 0 | list next |
| `AAR_R_CONSOLE_COUNT` | 0 | console write, read |
| `AAR_R_REQUESTER_CHOICE` | 0 | `AAR_OP_REQUESTER` |
| `AAR_A_DISPLAY_OPEN_W`, `AAR_A_DISPLAY_OPEN_H` | 0, 1 | display open |
| `AAR_A_DISPLAY_OPEN_FORMAT`, `AAR_A_DISPLAY_OPEN_FLAGS` | 2, 3 | display open |
| `AAR_R_DISPLAY_OPEN_ID` | 0 | display open |
| `AAR_R_DISPLAY_OPEN_PITCH`, `AAR_R_DISPLAY_OPEN_LAYOUT` | 1, 2 | display open |
| `AAR_R_DISPLAY_OPEN_FRONT`, `AAR_R_DISPLAY_OPEN_BACK` | 3, 4 | display open. Tokens of the client's surface memory. |
| `AAR_R_DISPLAY_OPEN_SPARE` | 5 | A third app buffer unless `AAR_DISP_REPLY_SCANOUT` is set. |
| `AAR_DISPCAP_RENDER_AHEAD` | `1u << 11` | Open or resize reply, minor 9. The client reads only the submitted page of a two-page window. The runtime can release the other page to the app immediately on async submission (spec 8.2). |
| `AAR_DISP_REPLY_SCANOUT` | `1u << 15` | `DISPLAY_OPEN` reply flag for a window or scaled display only. `_SPARE` names the owning screen's scanout for vblank tracking, with no app mapping. The source stays in effect across surface resizes. |
| `AAR_A_DISPLAY_ID` | 0 | flip, palette, close, info, resize, title, pointer, vblank |
| `AAR_A_DISPLAY_FLIP_FLAGS` | 1 | flip; `AAR_FLIPF_*` |
| `AAR_A_DISPLAY_PALETTE_FIRST`, `AAR_A_DISPLAY_PALETTE_COUNT` | 1, 2 | palette |
| `AAR_R_DISPLAY_FLIP_FRONT`, `AAR_R_DISPLAY_FLIP_BACK` | 0, 1 | flip |
| `AAR_R_DISPLAY_FLIP_PITCH`, `AAR_R_DISPLAY_FLIP_LAYOUT` | 2, 3 | flip |
| `AAR_R_DISPLAY_FLIP_DROPPED` | 4 | flip. Cumulative frames replaced in latest mode. |
| `AAR_R_DISPLAY_INFO_WIDTH`, `AAR_R_DISPLAY_INFO_HEIGHT` | 0, 1 | display info |
| `AAR_R_DISPLAY_INFO_REFRESH_MHZ` | 2 | display info |
| `AAR_R_DISPLAY_INFO_SCREEN_W`, `AAR_R_DISPLAY_INFO_SCREEN_H` | 3, 4 | display info |
| `AAR_R_DISPLAY_INFO_FLAGS` | 5 | display info; `AAR_DISPINFO_*` |
| `AAR_R_DISPLAY_MODES_COUNT`, `AAR_R_DISPLAY_MODES_TOTAL` | 0, 1 | display modes |
| `AAR_A_DISPLAY_RESIZE_W`, `AAR_A_DISPLAY_RESIZE_H` | 1, 2 | display resize |
| `AAR_A_DISPLAY_POINTER_MODE` | 1 | display pointer; `AAR_POINTER_*` |
| `AAR_A_DISPLAY_POINTER_W`, `AAR_A_DISPLAY_POINTER_H` | 2, 3 | display pointer |
| `AAR_A_DISPLAY_POINTER_HOT_X`, `AAR_A_DISPLAY_POINTER_HOT_Y` | 4, 5 | display pointer; int32 |
| `AAR_A_DISPLAY_VBLANK_TIMEOUT_US` | 1 | display vblank |
| `AAR_A_DISPLAY_MENU_ID` | 0 | `AAR_OP_DISPLAY_MENU`; active surface ID |
| `AAR_A_AUDIO_OPEN_RATE`, `AAR_A_AUDIO_OPEN_CHANNELS` | 0, 1 | audio open |
| `AAR_A_AUDIO_OPEN_ROUTE` | 2 | audio open; `AAR_AUDIO_ROUTE_*` |
| `AAR_R_AUDIO_OPEN_RATE`, `AAR_R_AUDIO_OPEN_CHANNELS` | 0, 1 | audio open, the granted values |
| `AAR_R_AUDIO_OPEN_RING` | 2 | audio open. Token of the audio ring buffer: the `buf` of the request, echoed. |
| `AAR_R_AUDIO_OPEN_RING_BYTES` | 3 | audio open |
| `AAR_R_AUDIO_OPEN_FRAMES` | 4 | audio open. Ring capacity, a power of two. |
| `AAR_R_TIME_UNIX_US_HI`, `AAR_R_TIME_UNIX_US_LO` | 0, 1 | time unix |
| `AAR_R_TIME_UNIX_FLAGS` | 2 | time unix; `AAR_LOCALEF_OFFSET_KNOWN` |
| `AAR_R_ENV_LEN` | 0 | env get |
| `AAR_A_CLIP_UNIT`, `AAR_A_CLIP_TYPE` | 0, 1 | clip read, write |
| `AAR_A_CLIP_OFFSET` | 2 | clip read, write |
| `AAR_A_CLIP_TOTAL` | 3 | clip write |
| `AAR_R_CLIP_READ_SIZE`, `AAR_R_CLIP_READ_COUNT` | 0, 1 | clip read |
| `AAR_R_CLIP_WRITE_COUNT` | 0 | clip write |
| `AAR_A_NET_ID` | 0 | every net op that names a socket |
| `AAR_A_NET_FAMILY`, `AAR_A_NET_TYPE`, `AAR_A_NET_SOCK_FLAGS` | 1, 2, 3 | socket; `AAR_AF_*`, `AAR_SOCK_*`, `AAR_SOCKF_*` |
| `AAR_A_NET_BACKLOG` | 1 | listen |
| `AAR_A_NET_NEW_ID` | 1 | accept; the runtime's id for the accepted socket |
| `AAR_A_NET_LEN` | 1 | send, recv; data bytes, excluding an address record |
| `AAR_A_NET_FLAGS` | 2 | send, recv; `AAR_NETF_*` |
| `AAR_A_NET_HOW` | 1 | shutdown; `AAR_SHUT_*` |
| `AAR_A_NET_WHICH` | 1 | name; `AAR_NAME_*` |
| `AAR_A_NET_OPTION` | 1 | set option, get option |
| `AAR_A_NET_VALUE` | 2 | set option |
| `AAR_A_NET_POLL_COUNT` | 0 | poll; records in `buf`, 0 to `AAR_NET_POLL_MAX`; no buffer for 0 |
| `AAR_A_NET_POLL_TIMEOUT_US` | 1 | poll; 0 tests, `AAR_NET_WAIT_FOREVER` waits without a limit |
| `AAR_A_NET_RESOLVE_FAMILY` | 0 | resolve; `AAR_AF_*`, 0 for any |
| `AAR_A_NET_RESOLVE_MAX` | 1 | resolve; room for records, 1 to `AAR_NET_RESOLVE_MAX` |
| `AAR_R_NET_COUNT` | 0 | send, recv: data bytes; poll: records with a nonzero `revents`; resolve: records |
| `AAR_R_NET_VALUE` | 0 | get option; `AAR_SO_ERROR` is an int32 `AAR_E_*` code |

| Symbol | Value | Meaning |
|---|---|---|
| `AAR_FLIPF_ASYNC` | `1 << 0` | Flip flag: the app does not wait for the completion. |
| `AAR_AUDIO_ROUTE_PLATFORM` | 0 | The platform's own mixer or fabric. |
| `AAR_AUDIO_ROUTE_AHI` | 1 | AHI through the client, which reads PCM with its audio read call. |
| `AAR_CLIPF_LAST` | `1 << 0` | Entry flag of `AAR_OP_CLIP_WRITE`: the final chunk. |
| `AAR_NET_ENTRY_ADDR` | `1 << 0` | Entry flag of `AAR_OP_NET_SEND` and `AAR_OP_NET_RECV`: `buf` starts with an address record. |
| `AAR_NET_ADDR_REC_BYTES` | 24 | Size of an address record. Its fields are at `AAR_NET_ADDR_REC_FAMILY` 0, `AAR_NET_ADDR_REC_PORT` 2, `AAR_NET_ADDR_REC_SCOPE` 4 and `AAR_NET_ADDR_REC_ADDR` 8. |
| `AAR_NET_POLL_REC_BYTES` | 8 | Size of a poll record. Its fields are at `AAR_NET_POLL_REC_ID` 0, `AAR_NET_POLL_REC_EVENTS` 4 and `AAR_NET_POLL_REC_REVENTS` 6. |
| `AAR_DISPLAY_MODE_REC_BYTES` | 24 | Size of one `AAR_OP_DISPLAY_MODES` record. |
| `AAR_MENU_REC_BYTES` | 6 | Size of the `AAR_OP_DISPLAY_MENU` record header, excluding its label. |
| `AAR_LOCALE_REC_BYTES` | 64 | Size of the `AAR_OP_LOCALE_INFO` record. |
| `AAR_LOCALE_REC_UTC_OFFSET_MIN` | `0x00` | int32, minutes east of UTC. |
| `AAR_LOCALE_REC_FLAGS` | `0x04` | `AAR_LOCALEF_*`. |
| `AAR_LOCALE_REC_LANGUAGE` | `0x08` | 32 bytes. |
| `AAR_LOCALE_REC_COUNTRY` | `0x28` | 8 bytes. |
| `AAR_LOCALE_REC_DECIMAL_POINT` | `0x30` | 4 bytes. |
| `AAR_LOCALE_REC_GROUP_SEPARATOR` | `0x34` | 4 bytes; the bytes from `0x38` to `0x3F` are zero. |

### The audio ring buffer

This is the shared buffer that the runtime allocates at audio open and names in
the request's `buf`. The completion echoes it in `AAR_R_AUDIO_OPEN_RING`.
The ring header and completion report the granted rate. The app must use the
grant, which may differ from its request (see
[audio in the specification](../spec/aar.md#84-audio-aar_group_audio)).
The ring is **little-endian**. Each index has its own line
and one writer. The three pointers of `aar_audio` point into one mapping of the
ring. If `ring` is the address of its first byte, `write_frame` is `ring`,
`read_frame` is `ring + 0x40` and `samples` is `ring + 0x80`.

| Symbol | Offset | Meaning |
|---|---|---|
| `AAR_AUDIO_RING_WRITE_FRAME` | `0x00` | Free-running frame count. The app advances it. |
| `AAR_AUDIO_RING_RATE` | `0x04` | Granted rate. Written by the runtime at open. |
| `AAR_AUDIO_RING_CHANNELS` | `0x08` | Granted channels. Runtime, at open. |
| `AAR_AUDIO_RING_FORMAT` | `0x0C` | `AAR_AUDIO_FORMAT_S16LE`. Runtime, at open. |
| `AAR_AUDIO_RING_READ_FRAME` | `0x40` | Free-running frame count. The consumer advances it. |
| `AAR_AUDIO_RING_UNDERRUNS` | `0x44` | Cumulative underruns. The consumer counts them. |
| `AAR_AUDIO_RING_HDR_BYTES` | `0x80` | The samples start here: interleaved S16LE, `frames` frames. |
| `AAR_AUDIO_FORMAT_S16LE` | 1 | The only sample format. |

## Visibility of the control structures

The control block and the queues sit in ordinary shared memory with the same
mapping as an app's shared buffer. A platform that is not coherent between the
ARM side and the host must map these structures non-cacheable on the ARM side,
or use real `aar_publish` and `aar_acquire` internally. The ordering above is
about the CPU; it does not clean or invalidate caches. Prove the platform's
mapping with a probe and a negative control (the same test with the shared
attribute removed must fail) before the runtime relies on it.

**ZZ9000 note.** The control block, queues and shared buffers come from the
host-visible heap with the normal write-back shareable mapping. Tokens are
board-relative Zorro III offsets. The Zorro master reaches that memory
coherently through the Zynq ACP, which snoops the ARM caches. The ARM side
orders stores before publishing an index or message with barriers and needs
no cache maintenance. The ACP does not reach the 68k data cache. The client
maps these ranges cache-inhibited, and unmapping does not restore the prior
cache mode. Draw into private memory or a surface back buffer rather than
using a shared buffer as framebuffer scratch space.

The control-structure probe and its negative control are recorded in
[spec section 10.5](../spec/aar.md).

## Doorbell

A doorbell is a **coalescing hint**. The client rings it after it posts a
completion entry or frees submission space. The runtime rings it after it posts
a submission entry. A missed or merged ring must not lose an entry, because the
receiver always re-reads the queue indices; the indices are authoritative. A
platform that can only poll is correct, and a platform that can raise an
interrupt or a signal is faster. The ring carries no data, and it is not part
of the control block.

**ZZ9000 note.** The client-to-ARM ring is a mailbox write that names the
handle. The ARM-to-client direction uses the library's vertical-blank poll,
narrowed by event counts. No Amiga interrupt is defined by the transport.

## Event counts (optional)

A platform MAY publish **event counts**: monotonically increasing 32-bit
counts that a client reads as a hint, to avoid reading the control block of
every armed handle at every poll. There is one global count and one count per
group of 32 process records (record index = the handle's low 16 bits). Each time
the runtime makes something new visible to a client for a record (it publishes a
submission entry, or writes a non-zero end reason), it first orders that store
before the increments with a barrier. It then increments the count of the
record's group and then the global count. Each increment is by one with an
atomic read-modify-write, because the runtime may post from more than one core.
A record that has no group (its group would lie beyond the block) increments
the global count only. A client treats such a record as changed whenever the
global count changed. Counts wrap around; a client compares them for difference
only. The counts only go up, so a client needs nothing to clear and races with
nothing.

A client that reads the global count and finds it equal to the one it saw last
knows that nothing was posted in between and skips the queues of its handles.
When the count differs, the client reads the group counts and looks at the
handles of the groups that changed. A client that ignores the counts is still
correct, because they carry no data and the indices stay authoritative.

**ZZ9000 note.** The block is 64 bytes from the host-visible heap, written with the
normal write-back shareable mapping and zero-filled at start: big-endian word 0
is the global count and words 1 to 15 the counts of groups 0 to 14 (records 0 to
479). The QUERY reply carries its board offset at offset 48 (0 when absent).
A reply shorter than 52 bytes has no such word, and the client then does not
use counts.

## Lease and stale handles

The client keeps the app alive with a lease. The platform stops an app whose
owner has not advanced `AAR_CB_LEASE_COUNTER` within the lease period
(`AAR_END_LEASE`). The library must renew it from an interrupt or timer
context, so that a requester that blocks the owner task does not stop the app.
Every request names the handle, and a stale generation fails with
`AAR_E_STALE`. After a lease loss, a platform that shares memory with the client
must not reuse that memory for another app while the old client could still
write to it.

**ZZ9000 note.** The platform keeps the app's control block, queues and shared
buffers allocated until the old client's next stale request or an explicit release.

## Reusing the library core

The internal platform interface is `client/src/aar_plat.h`; it is not part
of the standard. The [porting guide](porting.md#aarlibrary) describes the
operations a port supplies.

The core reads and writes the control block and queues itself with the
`transport.h` accessors, and the AmigaOS shell renews the leases from a
vertical-blank interrupt. Handle ownership and the one signal bit per owner
task belong to the library, not to the platform layer.
