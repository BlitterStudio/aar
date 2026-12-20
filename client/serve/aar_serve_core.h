/*
 * The OS-free core of aar_serve: the handlers of the app's file, console, display,
 * audio and event requests, and the policy decisions the serving loop makes. No
 * AmigaOS calls: the DOS, Intuition, P96 and AHI calls sit behind the operation
 * tables, so a host test can run the handlers against a fake request stream.
 * The types of a request and a completion and the console and display tables
 * are in libraries/aar_serve.h.
 *
 * Copyright (C) 2024-2026, Dimitris Panokostas / BlitterStudio
 * SPDX-License-Identifier: MIT
 */
#ifndef AAR_SERVE_CORE_H
#define AAR_SERVE_CORE_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <libraries/aar.h>
#include <libraries/aar_serve.h>

/* The stop grace when the platform reports none (AARInfo.stop_grace_ms is 0). */
#define AAR_SERVE_GRACE_MS 500u

static inline uint32_t aar_serve_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}

static inline void aar_serve_put_be32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)(value >> 24);
    p[1] = (uint8_t)(value >> 16);
    p[2] = (uint8_t)(value >> 8);
    p[3] = (uint8_t)value;
}

/* Launcher diagnostics share the asynchronous app-output writer. Keep space
 * for status/error text when a stalled destination has filled diagnostics. */
#define AAR_SERVE_LAUNCHER_OUTPUT_BYTES 8192u
#define AAR_SERVE_LAUNCHER_STATUS_RESERVE_BYTES 2048u

#define AAR_SERVE_OUTPUT_NONE 0
#define AAR_SERVE_OUTPUT_LAUNCHER 1
#define AAR_SERVE_OUTPUT_APP 2

static inline int aar_serve_launcher_output_accept(uint32_t used, uint32_t bytes,
                                                   int diagnostic)
{
    uint32_t limit = diagnostic ? AAR_SERVE_LAUNCHER_OUTPUT_BYTES -
                                  AAR_SERVE_LAUNCHER_STATUS_RESERVE_BYTES :
                                  AAR_SERVE_LAUNCHER_OUTPUT_BYTES;

    return used <= limit && bytes <= limit - used;
}

/* A launcher message already staged before a drain precedes app bytes that
 * have not yet been submitted to the shared asynchronous writer. */
static inline int aar_serve_output_next_source(uint32_t launcher_bytes,
                                               uint32_t app_bytes)
{
    if (launcher_bytes)
        return AAR_SERVE_OUTPUT_LAUNCHER;
    return app_bytes ? AAR_SERVE_OUTPUT_APP : AAR_SERVE_OUTPUT_NONE;
}

#if AAR_SERVE_LAUNCHER_STATUS_RESERVE_BYTES >= AAR_SERVE_LAUNCHER_OUTPUT_BYTES
#error "launcher status reserve must leave diagnostic space"
#endif

/* console_read_finish: never stdout. */
#define AAR_SERVE_FINISH_NONE 0
#define AAR_SERVE_FINISH_RETURN_ON_READ_HANDLE 1
#define AAR_SERVE_FINISH_WAIT_ON_USER_CONSOLE 2

struct aar_serve_exit_in {
    uint32_t state;
    uint32_t end_reason;
    uint32_t elapsed_ms;
    int lost;          /* the claim's handle went stale: not this launcher's */
    int entered;
    int stop_asked;
    int user_stop;
    int output_pending;
    int output_failed;
    uint32_t grace_ms; /* AARInfo.stop_grace_ms; 0: AAR_SERVE_GRACE_MS */
};

/* A failed drain must not keep the launcher alive. Pending output still
 * delays a clean exit so the app's text can be written. */
static inline int aar_serve_output_blocks_exit(int output_pending, int output_failed)
{
    return output_pending && !output_failed;
}

static inline int aar_serve_run_should_exit(const struct aar_serve_exit_in *in)
{
    int blocked;
    uint32_t grace;

    if (!in)
        return 0;
    grace = in->grace_ms ? in->grace_ms : AAR_SERVE_GRACE_MS;
    /* A stale handle belongs to nobody this launcher can serve. */
    if (in->lost)
        return 1;
    blocked = aar_serve_output_blocks_exit(in->output_pending, in->output_failed);
    /* Ctrl-C ends the process once both grace periods have elapsed, even
     * when console output is still queued. The faulted path must not skip
     * this: that was the hang. */
    if (in->user_stop && in->elapsed_ms >= grace * 2u)
        return 1;
    if ((in->state == AAR_STATE_FAULTED ||
         in->end_reason == AAR_END_RUNTIME_RESTART) &&
        !blocked)
        return 1;
    /* STOPPING at the stop request is not the end: the runtime sets the end
     * reason when it tears the app down, up to a tick after the grace
     * period (a forced stop). The run waits for it, and for two grace
     * periods at most (below). */
    if (in->entered &&
        (in->state == AAR_STATE_IDLE ||
         (in->state == AAR_STATE_STOPPING && in->stop_asked &&
          in->end_reason != AAR_END_NONE && in->elapsed_ms >= grace)) &&
        (!in->stop_asked || in->elapsed_ms >= grace) &&
        !blocked)
        return 1;
    if (in->stop_asked && in->elapsed_ms >= grace * 2u &&
        !blocked)
        return 1;
    return 0;
}

/* A CONSOLE_READ request is the demand for input. It starts a DOS read only
 * while the app is RUNNING and no stop was asked: a forced unwind can leave
 * the request outstanding after the app is gone. */
static inline int aar_serve_console_read_allowed(uint32_t state, int stop_asked)
{
    return state == AAR_STATE_RUNNING && !stop_asked;
}

static inline int aar_serve_finish_prompt(int pending, int interactive_read)
{
    if (!pending)
        return AAR_SERVE_FINISH_NONE;
    if (interactive_read)
        return AAR_SERVE_FINISH_RETURN_ON_READ_HANDLE;
    return AAR_SERVE_FINISH_WAIT_ON_USER_CONSOLE;
}

/* Completions that find the completion queue full wait in a backlog of
 * AAR_SERVE_REPLY_BACKLOG entries. A request is taken from the submission queue
 * only while AAR_SERVE_REPLY_RESERVE entries stay free for the completions of
 * requests already taken and still outstanding (console I/O, display flips
 * or vblank, a file transfer, a dialog and network waits), so a completion is
 * never dropped for want of room. The app's request then waits in the queue
 * until the backlog drains. */
#define AAR_SERVE_NET_WAITS 4u
#define AAR_SERVE_REPLY_BACKLOG (16u + AAR_SERVE_NET_WAITS)
#define AAR_SERVE_REPLY_RESERVE (8u + AAR_SERVE_NET_WAITS)

static inline int aar_serve_reply_may_take_request(uint32_t backlog_used)
{
    return backlog_used + AAR_SERVE_REPLY_RESERVE < AAR_SERVE_REPLY_BACKLOG;
}

/* Amiga raw key C is 0x33 (0x31 Z, 0x32 X, 0x33 C; 0x20 is A). The key still
 * goes to the app; this decides only whether aar_serve also requests its
 * documented stop. */
static inline int aar_serve_rawkey_requests_stop(uint16_t code, uint16_t qualifiers,
                                                 uint16_t control_qualifier)
{
    return (qualifiers & control_qualifier) != 0 && code == 0x33u;
}

/* A DOS write may advance the consumer only by the completed byte count. A
 * short completion is an output failure after that partial advance. */
static inline uint32_t aar_serve_console_write_advance(uint32_t requested,
                                                    int32_t written)
{
    if (written <= 0 || (uint32_t)written > requested)
        return 0;
    return (uint32_t)written;
}

static inline int aar_serve_console_write_failed(uint32_t requested,
                                                 int32_t written)
{
    return written <= 0 || (uint32_t)written != requested;
}

/* Each successful ChangeScreenBuffer has one SafeMessage before the old
 * buffer and its reply port may be released. */
static inline uint32_t aar_serve_screen_safe_started(uint32_t pending)
{
    return pending + 1u;
}

static inline uint32_t aar_serve_screen_safe_completed(uint32_t pending)
{
    return pending ? pending - 1u : 0u;
}

/* A raw DOS packet has two independent outcomes: delivery to the handler and
 * the handler's DOS result. Callers must never treat a transport failure as a
 * successful zero/one DOS result, and must preserve dp_Res2 as IoErr(). */
static inline int aar_serve_dos_boolean_result(int transport_ok, int32_t result)
{
    return transport_ok && result != 0;
}

static inline int32_t aar_serve_dos_error_code(int transport_ok, int32_t result2,
                                               int32_t transport_error)
{
    return transport_ok ? result2 : transport_error;
}

/* Async DOS packet wait policy: only the reply ends the wait -- aar_serve keeps
 * the packet and its buffers alive until then, even after Ctrl-C or losing
 * the claim; those only mark the result abandoned. */
static inline int aar_serve_packet_abandoned(int ctrl_c, int claim_live)
{
    return ctrl_c || !claim_live;
}

static inline int aar_serve_packet_keep_waiting(int reply_arrived)
{
    return !reply_arrived;
}

/* Completion and abandonment are independent: handlers can allocate an
 * object before aar_serve observes Ctrl-C or a lost claim. */
static inline int aar_serve_packet_result_usable(int completed, int abandoned)
{
    return completed && !abandoned;
}

/* A packet is sent only while its operation is live. A lost claim or a
 * pending Ctrl-C means the result will be discarded, but the handler would
 * still act on the packet first (create, truncate, write), so such a packet
 * stays unsent. Releases (ACTION_END, ACTION_FREE_LOCK) always go out: they
 * give back what an earlier packet acquired. */
static inline int aar_serve_packet_may_send(int release, int ownership_ok,
                                            int ctrl_c_pending)
{
    return release || (ownership_ok && !ctrl_c_pending);
}

/* A resource slot must survive a release packet that was never delivered;
 * after delivery DOS owns no resource and its local handle may be freed even
 * when the handler reported an error. The callback sends ACTION_END or
 * ACTION_FREE_LOCK; fallback closes/unlocks after an undelivered packet. */
struct aar_serve_dos_release_ops {
    void *context;
    int (*send_release)(void *context, int32_t *result);
    void (*free_local)(void *context);
    void (*fallback_release)(void *context);
    void (*forget_slot)(void *context);
};

int aar_serve_dos_close_slot(const struct aar_serve_dos_release_ops *ops,
                             int *delivered_out);
void aar_serve_dos_end_or_close(const struct aar_serve_dos_release_ops *ops);
void aar_serve_dos_release_abandoned(const struct aar_serve_dos_release_ops *ops,
                                     int acquired);

/* Direct DOS packets receive the path relative to the lock selected by
 * GetDeviceProc(): strip only the device/assign prefix. */
static inline const char *aar_serve_dos_packet_path(const char *name)
{
    const char *p;

    if (!name)
        return NULL;
    for (p = name; *p; p++) {
        if (*p == ':')
            return p + 1;
    }
    return name;
}

static inline uint32_t aar_serve_bstr_encode(const char *name, uint8_t *out,
                                             uint32_t cap);

struct aar_serve_dos_path_candidate {
    uintptr_t handler;
    uint32_t directory;
};

struct aar_serve_dos_path_reply {
    int completed;
    int abandoned;
    int32_t result;
    int32_t error;
};

typedef int (*aar_serve_dos_path_resolve_fn)(
    void *context, int advance, struct aar_serve_dos_path_candidate *candidate);
typedef void (*aar_serve_dos_path_send_fn)(
    void *context, const struct aar_serve_dos_path_candidate *candidate,
    const uint8_t *name_bstr, uint32_t name_bstr_bytes,
    uint32_t name_bstr_bptr, struct aar_serve_dos_path_reply *reply);

/* Send an operation to GetDeviceProc candidates. name_bstr is public,
 * longword-aligned storage that remains valid until the sender replies. A
 * failed lookup only tries the next multi-assign directory for
 * ERROR_OBJECT_NOT_FOUND; a colonless name is sent unchanged to the
 * current-directory candidate. selected_out (optional) receives the
 * candidate of the last packet sent: the one that decided the outcome. A
 * caller that must act on that same object afterwards (probe, then open)
 * pins its resolver to this candidate instead of resolving the name again,
 * which would restart at the first directory of a multi-directory assign. */
static inline int aar_serve_dos_dispatch_path(
    const char *name, uint8_t *name_bstr, uint32_t name_bstr_capacity,
    int32_t object_not_found, aar_serve_dos_path_resolve_fn resolve,
    void *resolve_context, aar_serve_dos_path_send_fn send, void *send_context,
    int *attempted_out, int *usable_out,
    struct aar_serve_dos_path_candidate *selected_out)
{
    const char *path = aar_serve_dos_packet_path(name);
    struct aar_serve_dos_path_candidate candidate;
    struct aar_serve_dos_path_reply reply;
    uint32_t name_bstr_bytes;
    uint32_t name_bstr_bptr;
    int advance = 0;

    if (attempted_out)
        *attempted_out = 0;
    if (usable_out)
        *usable_out = 0;
    if (!path || !name_bstr || ((uintptr_t)name_bstr & 3u) != 0u ||
        !resolve || !send)
        return 0;
    name_bstr_bytes = aar_serve_bstr_encode(path, name_bstr, name_bstr_capacity);
    if (name_bstr_bytes == 0u)
        return 0;
    name_bstr_bptr = (uint32_t)((uintptr_t)name_bstr >> 2);
    while (resolve(resolve_context, advance, &candidate)) {
        if (usable_out)
            *usable_out = 0;
        if (selected_out)
            *selected_out = candidate;
        memset(&reply, 0, sizeof(reply));
        send(send_context, &candidate, name_bstr, name_bstr_bytes,
             name_bstr_bptr, &reply);
        if (!reply.completed || reply.abandoned)
            return 0;
        if (attempted_out)
            *attempted_out = 1;
        if (usable_out)
            *usable_out = 1;
        if (reply.result != 0)
            return 1;
        if (reply.error != object_not_found)
            return 0;
        advance = 1;
    }
    return 0;
}

/* DOS packet name arguments are BCPL strings (BSTR): a length byte, the
 * characters, padded to an even total. Returns the encoded byte count, or 0
 * when the name is longer than a BSTR can carry or does not fit the buffer. */
static inline uint32_t aar_serve_bstr_encode(const char *name, uint8_t *out,
                                             uint32_t cap)
{
    uint32_t len;
    uint32_t i;
    uint32_t total;

    if (!name || !out)
        return 0;
    len = 0;
    while (name[len]) {
        if (len >= 255u)
            return 0;
        len++;
    }
    total = 1u + len;
    if (total & 1u)
        total++;
    if (cap < total)
        return 0;
    out[0] = (uint8_t)len;
    for (i = 0; i < len; i++)
        out[1u + i] = (uint8_t)name[i];
    if (!(len & 1u))
        out[1u + len] = 0;
    return total;
}

/* ACTION_EXAMINE_OBJECT/NEXT return a BCPL name in the FIB, not the C string
 * dos.library's Examine/ExNext wrappers return. No trailing NUL is required. */
static inline uint32_t aar_serve_bstr_decode(const uint8_t *name, uint32_t bytes,
                                             char *out, uint32_t cap)
{
    uint32_t n = bytes ? name[0] : 0u;

    if (cap == 0u)
        return 0u;
    if (bytes && n > bytes - 1u)
        n = bytes - 1u;
    if (n >= cap)
        n = cap - 1u;
    memcpy(out, name + (bytes != 0u), n);
    out[n] = 0;
    return n;
}

/* A Ctrl-C seen while a DOS packet is pending must still reach the app as a
 * stop request; abandoning only the packet's result loses the stop. */
static inline int aar_serve_ctrl_c_must_request_stop(int ctrl_c)
{
    return ctrl_c;
}

/* A break counts as a user stop when it is still pending or when a DOS
 * packet wait already consumed it and recorded user_stop. */
static inline int aar_serve_user_break(int ctrl_c_pending, int user_stop)
{
    return ctrl_c_pending != 0 || user_stop != 0;
}

/* How aar_serve opens a file for one valid flags word (AAR_FILE_*). Zero is not
 * a plan: the flags are invalid and aar_serve answers EINVAL before it touches
 * AmigaDOS. */
enum aar_serve_open_plan {
    AAR_SERVE_OPEN_INVALID = 0,
    /* READ only: MODE_OLDFILE, the file must exist. */
    AAR_SERVE_OPEN_READ_EXISTING,
    /* WRITE without CREATE: the file must exist (Lock probe, because
     * MODE_READWRITE creates a missing file); open it MODE_READWRITE. */
    AAR_SERVE_OPEN_UPDATE_EXISTING,
    /* TRUNCATE without CREATE: as above, then SetFileSize(0), whose answer must
     * be 0: another handle's position can leave the file longer, which is
     * AAR_E_BUSY. Handlers that lack ACTION_SET_FILE_SIZE get MODE_NEWFILE
     * after the probe. */
    AAR_SERVE_OPEN_TRUNCATE_EXISTING,
    /* CREATE only: MODE_READWRITE on the existing file, else MODE_NEWFILE.
     * An existing file keeps its contents. */
    AAR_SERVE_OPEN_CREATE_KEEP,
    /* CREATE|TRUNCATE: MODE_NEWFILE (create or replace). */
    AAR_SERVE_OPEN_CREATE_REPLACE,
    /* CREATE|EXCL, with or without TRUNCATE: Lock probe, EEXIST if the file
     * exists, else MODE_NEWFILE. */
    AAR_SERVE_OPEN_CREATE_EXCLUSIVE
};

static inline enum aar_serve_open_plan aar_serve_open_plan_for_flags(uint32_t flags)
{
    const uint32_t known = AAR_FILE_READ | AAR_FILE_WRITE | AAR_FILE_CREATE |
                           AAR_FILE_TRUNCATE | AAR_FILE_EXCL;
    int create = (flags & AAR_FILE_CREATE) != 0;
    int truncate = (flags & AAR_FILE_TRUNCATE) != 0;
    int write = (flags & AAR_FILE_WRITE) != 0;

    if (flags & ~known)
        return AAR_SERVE_OPEN_INVALID;
    if (!(flags & (AAR_FILE_READ | AAR_FILE_WRITE)))
        return AAR_SERVE_OPEN_INVALID;
    if ((create || truncate) && !write)
        return AAR_SERVE_OPEN_INVALID;
    if ((flags & AAR_FILE_EXCL) && !create)
        return AAR_SERVE_OPEN_INVALID;
    if (flags & AAR_FILE_EXCL)
        return AAR_SERVE_OPEN_CREATE_EXCLUSIVE;
    if (create)
        return truncate ? AAR_SERVE_OPEN_CREATE_REPLACE : AAR_SERVE_OPEN_CREATE_KEEP;
    if (truncate)
        return AAR_SERVE_OPEN_TRUNCATE_EXISTING;
    return write ? AAR_SERVE_OPEN_UPDATE_EXISTING : AAR_SERVE_OPEN_READ_EXISTING;
}

/* Outcome of the existence probe, a Lock(name, ACCESS_READ). A refused lock
 * with ERROR_OBJECT_IN_USE still proves the object exists: the handler holds
 * it for someone else. Any other failure is the caller's error. */
enum aar_serve_probe_result {
    AAR_SERVE_PROBE_ERROR = 0,
    AAR_SERVE_PROBE_EXISTS,
    AAR_SERVE_PROBE_MISSING
};

static inline enum aar_serve_probe_result aar_serve_probe_result_for_lock(
    int locked, int32_t io_error, int32_t object_not_found,
    int32_t object_in_use)
{
    if (locked)
        return AAR_SERVE_PROBE_EXISTS;
    if (io_error == object_not_found)
        return AAR_SERVE_PROBE_MISSING;
    if (io_error == object_in_use)
        return AAR_SERVE_PROBE_EXISTS;
    return AAR_SERVE_PROBE_ERROR;
}

/* Which plans probe the target before the open packet. UPDATE, TRUNCATE and
 * EXCL decide on the answer. CREATE (keep or replace) acts on an existing
 * file whichever directory of a multi-directory assign holds it, so an
 * absolute path probes to find that directory; a relative path already has
 * one fixed parent lock. After an EXISTS answer every later packet of the
 * open (update, truncate, NEWFILE fallback) goes to the probe's candidate;
 * a MISSING answer leaves the name unresolved for the creating open. */
static inline int aar_serve_plan_probes_target(enum aar_serve_open_plan plan,
                                               int absolute)
{
    switch (plan) {
    case AAR_SERVE_OPEN_UPDATE_EXISTING:
    case AAR_SERVE_OPEN_TRUNCATE_EXISTING:
    case AAR_SERVE_OPEN_CREATE_EXCLUSIVE:
        return 1;
    case AAR_SERVE_OPEN_CREATE_KEEP:
    case AAR_SERVE_OPEN_CREATE_REPLACE:
        return absolute != 0;
    default:
        return 0;
    }
}

/* What a failed Lock of a relative name's final component means for one
 * plan. The lock also proves the leaf stays under the ROOT when it succeeds,
 * so a refusal ends the open unless it already answers the plan's question:
 * a missing leaf is what a create plan wants, and an exclusive create must
 * report a leaf that exists but is held by another program (the handler
 * refuses the lock with ERROR_OBJECT_IN_USE) as EEXIST, the same answer an
 * absolute name gets from its probe. Nothing is opened on the EXISTS answer,
 * so no open bypasses the ROOT check. */
enum aar_serve_leaf_action {
    AAR_SERVE_LEAF_REFUSE = 0,
    AAR_SERVE_LEAF_PROCEED,
    AAR_SERVE_LEAF_EXISTS
};

static inline enum aar_serve_leaf_action aar_serve_leaf_lock_failure(
    enum aar_serve_open_plan plan, int32_t io_error, int32_t object_not_found,
    int32_t object_in_use)
{
    int create = plan == AAR_SERVE_OPEN_CREATE_KEEP ||
                 plan == AAR_SERVE_OPEN_CREATE_REPLACE ||
                 plan == AAR_SERVE_OPEN_CREATE_EXCLUSIVE;

    switch (aar_serve_probe_result_for_lock(0, io_error, object_not_found,
                                            object_in_use)) {
    case AAR_SERVE_PROBE_MISSING:
        return create ? AAR_SERVE_LEAF_PROCEED : AAR_SERVE_LEAF_REFUSE;
    case AAR_SERVE_PROBE_EXISTS:
        return plan == AAR_SERVE_OPEN_CREATE_EXCLUSIVE ? AAR_SERVE_LEAF_EXISTS :
                                                     AAR_SERVE_LEAF_REFUSE;
    default:
        return AAR_SERVE_LEAF_REFUSE;
    }
}

/* Once a stop is requested nothing that changes the file system runs: a user
 * break (pending, or consumed by an earlier packet wait and recorded as
 * user_stop), aar_serve_stop or a stop from the input window (stop_asked), and
 * the platform ending the app (STOPPING or FAULTED) all count. */
static inline int aar_serve_stopping(int ctrl_c_pending, int user_stop,
                                     int stop_asked, uint32_t app_state)
{
    return aar_serve_user_break(ctrl_c_pending, user_stop) || stop_asked != 0 ||
           app_state == AAR_STATE_STOPPING || app_state == AAR_STATE_FAULTED;
}

/* A step that creates, truncates, replaces or writes a file runs only while
 * the request is live (the claim is still served) and no stop is under way. A
 * cancelled request stays cancelled for the steps that follow it. */
static inline int aar_serve_mutation_allowed(int request_current, int stopping)
{
    return request_current && !stopping;
}

/* Completes a request that a handler left deferred. */
struct aar_serve_sink {
    void *ctx;
    void (*complete)(void *ctx, const struct aar_serve_req *req,
                     const struct aar_serve_done *done);
};

#define AAR_SERVE_REQ_DONE     0 /* the completion is in *done */
#define AAR_SERVE_REQ_DEFERRED 1 /* the handler completes through the sink */

/* ---- DOS error numbers -------------------------------------------------- */

/* AmigaDOS IoErr() values the handlers branch on. aar_serve.c asserts each
 * against dos/dos.h. */
#define AAR_SERVE_IOERR_NO_FREE_STORE    103
#define AAR_SERVE_IOERR_OBJECT_IN_USE    202
#define AAR_SERVE_IOERR_OBJECT_EXISTS    203
#define AAR_SERVE_IOERR_DIR_NOT_FOUND    204
#define AAR_SERVE_IOERR_OBJECT_NOT_FOUND 205
#define AAR_SERVE_IOERR_ACTION_NOT_KNOWN 209
#define AAR_SERVE_IOERR_OBJECT_TOO_LARGE 207
#define AAR_SERVE_IOERR_OBJECT_WRONG_TYPE 212
#define AAR_SERVE_IOERR_DEVICE_NOT_MOUNTED 218
#define AAR_SERVE_IOERR_SEEK_ERROR       219
#define AAR_SERVE_IOERR_DISK_FULL        221
#define AAR_SERVE_IOERR_DELETE_PROTECTED 222
#define AAR_SERVE_IOERR_WRITE_PROTECTED  223
#define AAR_SERVE_IOERR_READ_PROTECTED   224
#define AAR_SERVE_IOERR_NO_MORE_ENTRIES  232
#define AAR_SERVE_IOERR_RENAME_ACROSS_DEVICES 215
#define AAR_SERVE_IOERR_DIR_NOT_EMPTY    216
#define AAR_SERVE_IOERR_BREAK            304

/* An AmigaDOS error as the AAR_E_* code the app sees; 0 maps to AAR_OK. */
int32_t aar_serve_errno_from_io(int32_t io_error);

/* Seconds from the Amiga epoch (1978) to the Unix epoch (1970). */
#define AAR_SERVE_UNIX_DELTA 252460800UL

/* DateStamp fields as Unix seconds, 0 for an unset stamp. */
uint32_t aar_serve_amiga_unix(uint32_t days, uint32_t minutes, uint32_t ticks);

/* The same stamp in UTC. A DateStamp is the user's local clock, so the UTC
 * time is the local time minus the offset east of UTC. east_min is
 * -loc_GMTOffset (locale.library counts minutes west). */
int64_t aar_serve_utc_from_local(uint32_t local_unix, int32_t east_min);
/* The DateStamp of a UTC Unix time on a clock east_min east of UTC. 0 when the
 * time is before 1978 or beyond what a DateStamp holds. */
int aar_serve_amiga_from_utc(int64_t utc, int32_t east_min, uint32_t *days,
                             uint32_t *minutes, uint32_t *ticks);

/* ---- Files -------------------------------------------------------------- */

#define AAR_SERVE_FD_COUNT (AAR_MIN_FILES + AAR_MIN_SOCKETS)
/* The zero buffer of a truncate that extends a file. */
#define AAR_SERVE_IO_CHUNK 8192u

/*
 * File reads and writes go between AmigaDOS and the request buffer itself,
 * one packet at a time. A descriptor's first packet is AAR_SERVE_PACKET_FIRST
 * bytes (or what the request has left). Each full packet that follows is sized
 * to take about AAR_SERVE_PACKET_US at the rate the previous one ran, at most
 * AAR_SERVE_PACKET_GROWTH times its size and never below AAR_SERVE_PACKET_MIN.
 * Fast media get packets of AAR_SERVE_PACKET_MAX, while a stop on slow media
 * waits for about one packet time. Without dos->now_us every packet is the
 * first size. The maximum is 256 KiB because the A4000's CyberStorm SCSI
 * driver holds interrupts off for much of a large transfer (a 4 MiB Read lost
 * about 80% of the system clock, and with it the packet timing) and is no
 * faster on the wall clock above that.
 */
#define AAR_SERVE_PACKET_FIRST  0x10000u
#define AAR_SERVE_PACKET_MIN    AAR_SERVE_IO_CHUNK
#define AAR_SERVE_PACKET_MAX    0x40000u
#define AAR_SERVE_PACKET_US     250000u
#define AAR_SERVE_PACKET_GROWTH 4u
#define AAR_SERVE_PATH_BYTES (AAR_PATH_MAX + 1u)

enum aar_serve_mode {
    AAR_SERVE_MODE_OLD = 0,  /* MODE_OLDFILE */
    AAR_SERVE_MODE_READWRITE, /* MODE_READWRITE */
    AAR_SERVE_MODE_NEW        /* MODE_NEWFILE */
};

struct aar_serve_info {
    int is_dir;
    uint32_t size;
    uint32_t mtime;   /* the DateStamp as Unix seconds of the local clock (aar_serve_amiga_unix) */
    uint32_t protect; /* FIB_Protection, the AAR_PROT_* bits */
    char name[AAR_NAME_MAX + 1u];
};

/* What a packet that names an object does (target_named). */
enum aar_serve_named {
    AAR_SERVE_NAMED_DELETE = 1,
    AAR_SERVE_NAMED_CREATE_DIR,
    AAR_SERVE_NAMED_SET_DATE,
    AAR_SERVE_NAMED_SET_PROTECT,
    AAR_SERVE_NAMED_SET_COMMENT
};

struct aar_serve_named_args {
    uint32_t days, minutes, ticks; /* SET_DATE: the DateStamp */
    uint32_t protect;              /* SET_PROTECT */
    const uint8_t *comment;        /* SET_COMMENT: native bytes, no NUL */
    uint32_t comment_len;          /* at most AAR_FILE_COMMENT_MAX */
};

/* A volume as Info() reports it. */
struct aar_serve_volume {
    uint32_t blocks_total;
    uint32_t blocks_used;
    uint32_t block_bytes;
    int read_only;
};

/*
 * The DOS operations the file handlers use. Locks, file handles and list
 * objects are opaque non-zero values; 0 is "none". Every call that can fail
 * reports *transport_ok = 0 when the DOS packet was never delivered or its
 * result was abandoned, and otherwise the DOS result with the IoErr() value
 * in *io.
 */
struct aar_serve_dos_ops {
    void *ctx;
    /* The request is still wanted: the claim is served and no stop was
     * asked in a way that cancels it. */
    int (*live)(void *ctx);
    /* A Ctrl-C is pending, or one was consumed by an earlier packet wait. */
    int (*user_break)(void *ctx);
    /* Any stop is under way: a Ctrl-C pending or consumed, aar_serve_stop, a stop
     * from the input window, or the platform ending the app (see
     * aar_serve_stopping). */
    int (*stopping)(void *ctx);

    uintptr_t (*dup_lock)(void *ctx, uintptr_t lock);
    void (*unlock)(void *ctx, uintptr_t lock);
    uintptr_t (*parent_dir)(void *ctx, uintptr_t lock);
    int (*same_lock)(void *ctx, uintptr_t a, uintptr_t b);
    /* ACCESS_READ lock of name relative to dir. */
    uintptr_t (*lock_rel)(void *ctx, uintptr_t dir, const char *name,
                          int *transport_ok, int32_t *io);
    /* ACCESS_READ lock of an absolute (device:path) name, through every
     * GetDeviceProc candidate. */
    uintptr_t (*lock_abs)(void *ctx, const char *name, int *transport_ok,
                          int32_t *io);
    int (*lock_examine)(void *ctx, uintptr_t lock, struct aar_serve_info *info,
                        int *transport_ok, int32_t *io);

    /* One open acts on one target. dir is the parent lock of a relative
     * name, or 0 for an absolute name that GetDeviceProc resolves; the
     * probe pins the resolver to the candidate that holds the file, so
     * every later packet of the open reaches that file. */
    void (*target_begin)(void *ctx, uintptr_t dir, const char *name);
    /* Returns 1 with *exists set, or 0 with *transport_ok and *io. */
    int (*target_probe)(void *ctx, int *exists, int *transport_ok,
                        int32_t *io);
    uintptr_t (*target_open)(void *ctx, enum aar_serve_mode mode,
                             int *transport_ok, int32_t *io);
    void (*target_end)(void *ctx);

    /* File handles. Reads and writes return the byte count, or -1.
     * fh_set_size is ACTION_SET_FILE_SIZE from the beginning; it returns the
     * new size, or -1. */
    int32_t (*fh_set_size)(void *ctx, uintptr_t fh, uint32_t size,
                           int *transport_ok, int32_t *io);
    int32_t (*fh_read)(void *ctx, uintptr_t fh, uint8_t *dst, uint32_t bytes,
                       int *transport_ok, int32_t *io);
    int32_t (*fh_write)(void *ctx, uintptr_t fh, const uint8_t *src,
                        uint32_t bytes, int *transport_ok, int32_t *io);
    /* 0 = OFFSET_BEGINNING, 1 = OFFSET_CURRENT, 2 = OFFSET_END. Returns the
     * previous position, or -1. */
    int32_t (*fh_seek)(void *ctx, uintptr_t fh, int32_t offset, int whence,
                       int *transport_ok, int32_t *io);
    /* ACTION_END, falling back to Close() when it was never delivered. */
    void (*fh_end_or_close)(void *ctx, uintptr_t fh);
    /* ACTION_END for an open slot. *delivered says whether DOS got it; only
     * then is the handle gone. Returns the handler's boolean result. */
    int (*fh_close)(void *ctx, uintptr_t fh, int *delivered, int32_t *io);

    /* A list takes over lock when list_open succeeds. */
    int (*list_open)(void *ctx, uintptr_t lock, uintptr_t *list,
                     int *transport_ok, int32_t *io);
    int (*list_next)(void *ctx, uintptr_t list, struct aar_serve_info *info,
                     int *transport_ok, int32_t *io);
    void (*list_close)(void *ctx, uintptr_t list);

    /* The user's UTC offset in minutes east of UTC. Returns 1 when
     * locale.library gave it, else 0 (the offset is then 0). NULL: unknown. */
    int (*utc_offset)(void *ctx, int32_t *east_min);
    /* One packet that names the object of the open target (target_begin):
     * delete, create a directory, set the date or the protection. Returns
     * the handler's boolean result. */
    int (*target_named)(void *ctx, enum aar_serve_named kind,
                        const struct aar_serve_named_args *args,
                        int *transport_ok, int32_t *io);
    /* ACTION_RENAME_OBJECT. Each side is a parent lock and a name relative to
     * it, or a 0 lock and an absolute (device:path) name. Two sides on
     * different handlers fail with ERROR_RENAME_ACROSS_DEVICES. */
    int (*rename)(void *ctx, uintptr_t from_dir, const char *from_name,
                  uintptr_t to_dir, const char *to_name, int *transport_ok,
                  int32_t *io);
    /* Info() of the volume a lock is on. */
    int (*volume_info)(void *ctx, uintptr_t lock, struct aar_serve_volume *out,
                       int *transport_ok, int32_t *io);
    /* Compare the handlers that would receive the rename packet. Each side
     * is a parent lock and name, or a 0 lock and an absolute name. Returns 1
     * for matching handlers, 0 for different handlers, -1 if unresolved.
     * Matching handlers do not prove that existing objects share a volume. */
    int (*same_volume)(void *ctx, uintptr_t from_dir, const char *from_name,
                       uintptr_t to_dir, const char *to_name);
    /* Before deleting an existing rename target, prove the two object locks
     * are on one volume and neither name can search later assign directories.
     * Absolute names are passed in full; relative names are passed as NULL. */
    int32_t (*check_replace)(void *ctx, uintptr_t source, uintptr_t target,
                             const char *from_abs, const char *to_abs);
    /* Examine a lock and copy up to cap native comment bytes to dst.
     * *len receives the complete length. NULL means comments are unavailable. */
    int (*lock_comment)(void *ctx, uintptr_t lock, uint8_t *dst, uint32_t cap,
                        uint32_t *len, int *transport_ok, int32_t *io);
    /* A free-running microsecond clock that sizes file packets (32 bits,
     * wrapping). NULL: every packet is AAR_SERVE_PACKET_FIRST bytes. */
    uint32_t (*now_us)(void *ctx);
};

struct aar_serve_files {
    const struct aar_serve_dos_ops *dos;
    uintptr_t root;
    int abs_paths;
    uintptr_t fh[AAR_SERVE_FD_COUNT];
    uint8_t fh_write[AAR_SERVE_FD_COUNT]; /* the id was opened with AAR_FILE_WRITE */
    uint32_t packet[AAR_SERVE_FD_COUNT];  /* next packet size, 0 before the first */
    uintptr_t list[AAR_MIN_FILES];
    uint8_t io[AAR_SERVE_IO_CHUNK];
};

/* The bytes of the next packet of the descriptor in slot `index` (see
 * AAR_SERVE_PACKET_FIRST), at most `left`. */
uint32_t aar_serve_packet_size(const struct aar_serve_files *files, int index,
                               uint32_t left);
/* Learn from a packet of `asked` bytes that moved `got` in `elapsed_us`. Only
 * a full packet says anything about the rate. */
void aar_serve_packet_note(struct aar_serve_files *files, int index,
                           uint32_t asked, int32_t got, uint32_t elapsed_us);

void aar_serve_files_init(struct aar_serve_files *files, const struct aar_serve_dos_ops *dos,
                          uintptr_t root, int abs_paths);
/* Closes every open file and list. */
void aar_serve_files_close_all(struct aar_serve_files *files);
/* Serves one AAR_OP_FILE_* or AAR_OP_LIST_* request. */
void aar_serve_files_serve(struct aar_serve_files *files, const struct aar_serve_req *req,
                           struct aar_serve_done *done);

/* Resolves a relative requester path with the same ROOT walk and link checks
 * as FILE_STAT. On success the caller owns parent and target separately;
 * target is zero only if allow_missing permits an absent final component. */
int32_t aar_serve_requester_resolve_rel(const struct aar_serve_files *f,
                                        const char *path, int allow_missing,
                                        char leaf[AAR_SERVE_PATH_BYTES],
                                        uintptr_t *parent, uintptr_t *target);

/* ---- Locale, time, environment and clipboard ---------------------------- */

/* The longest name of an environment variable. */
#define AAR_SERVE_ENV_NAME_MAX 255u

/* ISO-8859-1 to UTF-8: whole characters only, at most cap bytes, no NUL. The
 * bytes written. */
uint32_t aar_serve_latin1_to_utf8(const uint8_t *src, uint32_t n, uint8_t *dst,
                                  uint32_t cap);
/* UTF-8 to ISO-8859-1. A character above U+00FF and a malformed sequence each
 * become '?'. Writes at most n bytes, and dst may be src. The bytes written. */
uint32_t aar_serve_utf8_to_latin1(const uint8_t *src, uint32_t n, uint8_t *dst);
/* Same conversion, but malformed UTF-8 returns AAR_E_INVAL. */
int32_t aar_serve_utf8_to_latin1_checked(const uint8_t *src, uint32_t n, uint8_t *dst);

/* aar_serve_host.policy: what the client refuses with AAR_E_ACCES. */
#define AAR_SERVE_HOST_NO_ENV  (1u << 0)
#define AAR_SERVE_HOST_NO_CLIP (1u << 1)

/* The longest clip the client moves, in the type it is requested in. */
#define AAR_SERVE_CLIP_MAX (8u << 20)
/* What the host takes from clipboard.device for one clip: the longest text with
 * the room of its wrapper (FORM and FTXT headers, a CSET chunk, a CHRS header
 * and the pad byte: 61 bytes). The text limit is checked on the extracted
 * text, the IFF limit on the form. */
#define AAR_SERVE_CLIP_RAW_MAX (AAR_SERVE_CLIP_MAX + 64u)

/* What locale.library says, as the bytes it holds (Latin-1). */
struct aar_serve_locale {
    int32_t gmt_west_min;   /* loc_GMTOffset: minutes WEST of GMT */
    char language[40];      /* loc_LanguageName, with its ".language" */
    uint32_t country;       /* loc_CountryCode, the characters in the bytes */
    char decimal_point[8];
    char group_separator[8];
};

/*
 * The system calls under the locale, time, environment and clipboard
 * handlers. Strings and clips travel as the system holds them; the handlers
 * convert.
 */
struct aar_serve_host_ops {
    void *ctx;
    /* The request is still wanted (as aar_serve_dos_ops.live). */
    int (*live)(void *ctx);
    /* The user's locale. 0: there is no locale.library, *out is zero. */
    int (*locale)(void *ctx, struct aar_serve_locale *out);
    /* DateStamp(): the local clock. */
    void (*datestamp)(void *ctx, uint32_t *days, uint32_t *minutes,
                      uint32_t *ticks);
    /* The value of ENV:name as the bytes stored: the full length in *full,
     * and the first min(room, *full) bytes in dst. AAR_OK, AAR_E_NOENT,
     * AAR_E_NOMEM or AAR_E_IO. */
    int32_t (*env_get)(void *ctx, const char *name, uint8_t *dst,
                       uint32_t room, uint32_t *full);
    void *(*mem_alloc)(void *ctx, uint32_t bytes);
    void (*mem_free)(void *ctx, void *mem);
    /* The whole data of clipboard unit as clipboard.device holds it (an IFF
     * stream), in memory from mem_alloc. AAR_OK; AAR_E_NOSYS when the
     * clipboard cannot be opened (no iffparse.library or clipboard.device);
     * AAR_E_NOENT for an empty clipboard; AAR_E_NOMEM, AAR_E_IO. */
    int32_t (*clip_read)(void *ctx, uint32_t unit, uint8_t **data,
                         uint32_t *bytes);
    /* Replace the data of clipboard unit with an IFF stream. AAR_OK,
     * AAR_E_NOSYS, AAR_E_NOMEM or AAR_E_IO. */
    int32_t (*clip_write)(void *ctx, uint32_t unit, const uint8_t *data,
                          uint32_t bytes);
};

struct aar_serve_host {
    struct aar_serve_host_ops ops;
    uint32_t policy;        /* AAR_SERVE_HOST_* */
    /* A read sequence's clip, in the requested type, from offset 0 until
     * offset 0 is asked again or the sequence ends. */
    uint8_t *rd;
    uint32_t rd_bytes;
    uint32_t rd_unit;
    uint32_t rd_type;
    /* A write sequence's chunks, until the LAST one. */
    uint8_t *wr;
    uint32_t wr_bytes;
    uint32_t wr_total;
    uint32_t wr_unit;
    uint32_t wr_type;
    int wr_active;
    /* TIME_UNIX's offset from locale.library, read again when the clock is in
     * another second: a change of the locale prefs is seen within a second,
     * and a burst of calls opens the locale once. LOCALE_INFO refreshes it. */
    struct {
        int valid;
        int known;
        int32_t gmt_west_min;
        uint32_t second;    /* the local clock in seconds when it was read */
    } tz;
};

void aar_serve_host_init(struct aar_serve_host *h, const struct aar_serve_host_ops *ops,
                         uint32_t policy);
/* Frees the clip the host still holds. */
void aar_serve_host_close(struct aar_serve_host *h);
/* Serves AAR_OP_TIME_UNIX, LOCALE_INFO, ENV_GET, CLIP_READ and CLIP_WRITE. */
void aar_serve_host_serve(struct aar_serve_host *h, const struct aar_serve_req *req,
                          struct aar_serve_done *done);

/* ---- Console ------------------------------------------------------------ */

#define AAR_SERVE_CONSOLE_READ_BYTES  256u
#define AAR_SERVE_CONSOLE_WRITE_BYTES 1024u

struct aar_serve_console {
    struct aar_serve_console_ops ops;
    const struct aar_serve_sink *sink;

    uint8_t launcher[AAR_SERVE_LAUNCHER_OUTPUT_BYTES];
    uint32_t launcher_head;
    uint32_t launcher_tail;
    uint32_t launcher_used;
    uint32_t launcher_dropped;

    int write_pending;
    int write_source;
    uint32_t write_bytes;
    int app_write_active; /* app_write holds an outstanding CONSOLE_WRITE */
    struct aar_serve_req app_write;
    uint32_t app_write_done;

    int read_active; /* read_req holds an outstanding CONSOLE_READ */
    int read_pending; /* its DOS read was started */
    struct aar_serve_req read_req;
    uint32_t read_max;
    int eof;
    int failed; /* output could not be written */
};

void aar_serve_console_init(struct aar_serve_console *c,
                            const struct aar_serve_console_ops *ops,
                            const struct aar_serve_sink *sink);
/* Queues launcher text. A diagnostic that does not fit is dropped and
 * counted; a plain status message is never dropped for want of the reserve. */
void aar_serve_console_launcher_put(struct aar_serve_console *c, const uint8_t *data,
                                    uint32_t bytes, int diagnostic);
void aar_serve_console_launcher_status(struct aar_serve_console *c, const char *msg);
/* One AAR_OP_LOG record from the app: queued as a diagnostic line, with a
 * newline added unless the record already ends in one. */
void aar_serve_console_launcher_log(struct aar_serve_console *c, const uint8_t *data,
                                    uint32_t bytes);
/* CONSOLE_WRITE and CONSOLE_READ. Both complete through the sink. */
void aar_serve_console_write_request(struct aar_serve_console *c,
                                     const struct aar_serve_req *req,
                                     struct aar_serve_done *done, int *deferred);
void aar_serve_console_read_request(struct aar_serve_console *c,
                                    const struct aar_serve_req *req,
                                    struct aar_serve_done *done, int *deferred);
/* Starts the next write or read that may start. Call it on every pass. */
void aar_serve_console_pump(struct aar_serve_console *c);
/* The DOS write started by write_start finished with this result. */
void aar_serve_console_write_done(struct aar_serve_console *c, int32_t written);
/* The DOS read finished: got bytes in data, or <= 0 for end of input. */
void aar_serve_console_read_done(struct aar_serve_console *c, int32_t got,
                                 const uint8_t *data);
/* Output the app or the launcher still has to write. */
int aar_serve_console_output_pending(const struct aar_serve_console *c);

/* ---- Display ------------------------------------------------------------ */

#define AAR_SERVE_SCREEN_MAX 4096u
#define AAR_SERVE_DISPLAY_ID 1u
/* DISPLAY_MODES: the most records one request reports. */
#define AAR_SERVE_MODES_MAX 256u

/* Palette colours held for a flip (AAR_DISPCAP_PALETTE_SYNC). set marks the
 * entries written, rgb holds their 0x00RRGGBB; a later write of an entry
 * replaces an earlier one, so loading the marked entries gives the palette
 * the requests made in call order. */
struct aar_serve_palette {
    uint32_t set[256u / 32u];
    uint32_t rgb[256];
};

struct aar_serve_display {
    struct aar_serve_display_ops ops;
    const struct aar_serve_sink *sink;

    int open;
    uint32_t id;
    uint32_t width;
    uint32_t height;
    uint32_t pitch;
    uint32_t format;
    uint32_t layout;
    uint32_t flags; /* AAR_DISPLAY_* the app asked for */
    uint32_t front; /* tokens of page 0, 1 and 2 (0 when absent) */
    uint32_t back;
    uint32_t spare;
    int have_two;   /* two P96 screen buffers, flipped by ChangeScreenBuffer */
    int have_pan;   /* one tall screen, flipped by panning */
    uint32_t pan_count;
    uint32_t showing;
    uint32_t features; /* AAR_DISPCAP_* bits the screen could provide when it opened */
    uint32_t caps;     /* AAR_DISPCAP_* granted at the open */
    uint32_t now_ms;   /* the loop's clock, set before requests are served (aar_serve_display_clock) */
    int vb_active;     /* a DISPLAY_VBLANK is parked */
    struct aar_serve_req vb_req;
    uint32_t vb_deadline_ms;
    aar_display_mode mode_list[AAR_SERVE_MODES_MAX];

    int flip_active; /* a ChangeScreenBuffer flip waits for its SafeMessage */
    struct aar_serve_req flip_req;
    int flip_queued; /* one more flip arrived meanwhile */
    struct aar_serve_req flip_next;

    /* With AAR_DISPCAP_PALETTE_SYNC, palette requests complete at once and
     * their colours wait here: pal[pal_held] for the next flip request,
     * the other for flip_next. A flip loads them just before it shows its
     * frame. */
    struct aar_serve_palette pal[2];
    uint32_t pal_held;
};

void aar_serve_display_init(struct aar_serve_display *d,
                            const struct aar_serve_display_ops *ops,
                            const struct aar_serve_sink *sink);

/* DISPLAY_OPEN arguments: AAR_OK, or AAR_E_INVAL for a size or format the
 * runtime must not have asked for. */
int32_t aar_serve_display_open_check(const struct aar_serve_req *req);
/* The surface depth in bits and the AAR_LAYOUT_* of one AAR_FMT_*. */
uint32_t aar_serve_display_depth(uint32_t format);
uint32_t aar_serve_display_layout(uint32_t format);
/* The AAR_DISPCAP_* bits aar_serve grants for the AAR_DISPLAY_* flags asked.
 * features are the AAR_DISPCAP_* bits the screen could provide (the built-in
 * backend reports what it managed to open: WINDOW, SCALED, and POINTER_ABS,
 * TEXT_INPUT and CLOSE_REQUEST when an input window exists; a replacement
 * table reports none; aar_serve_display_opened adds PALETTE_SYNC for a CLUT8
 * surface whose table has load_rgb32). The result is the base caps, plus each
 * feature that was asked for; RESIZE needs WINDOW as well as RESIZABLE. */
uint16_t aar_serve_display_caps(uint32_t open_flags, uint32_t features);
/* Records the screen DISPLAY_OPEN made and fills its completion. front,
 * back and spare are tokens (board offsets) of the bitmap memory: for
 * panning, front is page 0 and the other pages follow at pitch * height. */
void aar_serve_display_opened(struct aar_serve_display *d, const struct aar_serve_req *req,
                              uint32_t pitch, uint32_t front, uint32_t back,
                              uint32_t spare, int have_two, int have_pan,
                              uint32_t pan_count, uint32_t features,
                              struct aar_serve_done *done);
/* Forgets the screen (the P96 screen is closed elsewhere). */
void aar_serve_display_reset(struct aar_serve_display *d);
void aar_serve_display_flip_request(struct aar_serve_display *d,
                                    const struct aar_serve_req *req,
                                    struct aar_serve_done *done, int *deferred);
/* A SafeMessage of a ChangeScreenBuffer flip came back. */
void aar_serve_display_flip_safe(struct aar_serve_display *d);
void aar_serve_display_palette_request(struct aar_serve_display *d,
                                       const struct aar_serve_req *req,
                                       struct aar_serve_done *done);
void aar_serve_display_close_request(struct aar_serve_display *d,
                                     const struct aar_serve_req *req,
                                     struct aar_serve_done *done);
/* The loop's clock in milliseconds: set it before serving requests. */
void aar_serve_display_clock(struct aar_serve_display *d, uint32_t now_ms);
/* DISPLAY_INFO, DISPLAY_MODES, DISPLAY_RESIZE, DISPLAY_TITLE, DISPLAY_POINTER
 * and DISPLAY_VBLANK (the last two may be deferred). */
void aar_serve_display_info_request(struct aar_serve_display *d,
                                    const struct aar_serve_req *req,
                                    struct aar_serve_done *done);
void aar_serve_display_modes_request(struct aar_serve_display *d,
                                     const struct aar_serve_req *req,
                                     struct aar_serve_done *done);
void aar_serve_display_resize_request(struct aar_serve_display *d,
                                      const struct aar_serve_req *req,
                                      struct aar_serve_done *done);
void aar_serve_display_title_request(struct aar_serve_display *d,
                                     const struct aar_serve_req *req,
                                     struct aar_serve_done *done);
void aar_serve_display_pointer_request(struct aar_serve_display *d,
                                       const struct aar_serve_req *req,
                                       struct aar_serve_done *done);
void aar_serve_display_vblank_request(struct aar_serve_display *d,
                                      const struct aar_serve_req *req,
                                      struct aar_serve_done *done, int *deferred);
/* A vertical blank came: completes a parked DISPLAY_VBLANK with AAR_OK. */
void aar_serve_display_vblank_seen(struct aar_serve_display *d);
/* Completes a parked DISPLAY_VBLANK whose timeout has passed with
 * AAR_E_TIMEDOUT. */
void aar_serve_display_vblank_check(struct aar_serve_display *d, uint32_t now_ms);
/* Microseconds until a parked DISPLAY_VBLANK times out (at least 1), or
 * 0xFFFFFFFF when none is parked. */
uint32_t aar_serve_display_vblank_wait_us(const struct aar_serve_display *d,
                                          uint32_t now_ms);

/* ---- Display geometry, pointer and text (pure) -------------------------- */

/* Time needed before the beam reaches the first row to meet both row deadlines. */
uint32_t aar_serve_window_lead(uint32_t height, uint32_t copy_max, uint32_t first_max);

/* When to start copying a frame into a window, so that the board's output
 * shows each frame whole. All times in microseconds and below 65536: frame is
 * the output's frame period; phase how far it is into the current frame,
 * counted from its first picture line; top and height where the window's rows
 * are shown, counted the same way; copy_min and copy_max the shortest and the
 * longest recent times to finish, first_max the longest delay before the
 * first row is written, and guard the margin on each side. The
 * copy runs top down and writes each row after the beam's pass over it and
 * before the next pass, so the output shows the frame whole one refresh
 * later: it starts once the beam has passed the window's first row, late
 * enough that it does not overtake the beam before the last row, and early
 * enough that the beam does not come back to a row before the copy has
 * written it. Returns the microseconds until the earliest such start, 0 when
 * the phase is one. When no start is early enough, the copy starts right
 * behind the beam, which is the least torn. */
uint32_t aar_serve_window_start_in(uint32_t frame, uint32_t phase, uint32_t top,
                                   uint32_t height, uint32_t copy_min,
                                   uint32_t copy_max, uint32_t first_max, uint32_t guard);
/* The largest rectangle of the aspect of sw x sh that fits in dw x dh, centred
 * in it. All sizes 1 to 65535; no 64-bit arithmetic. */
void aar_serve_fit_rect(uint32_t sw, uint32_t sh, uint32_t dw, uint32_t dh,
                        uint32_t *x, uint32_t *y, uint32_t *w, uint32_t *h);
/* A pointer position in the window's inner area (mx, my from its top-left
 * pixel) as a position on the surface. The surface is shown 1:1 at the top-left
 * when fit_w is 0, else it is shown in the rectangle fit_x, fit_y, fit_w, fit_h
 * and the position is scaled back. The result can lie outside the surface. */
void aar_serve_surface_pos(int32_t mx, int32_t my, uint32_t sw, uint32_t sh,
                           uint32_t fit_x, uint32_t fit_y, uint32_t fit_w,
                           uint32_t fit_h, int32_t *sx, int32_t *sy);
/* Nearest-neighbour scaling of an sw x sh surface of bpp (1, 2 or 4) bytes per
 * pixel to dw x dh, sizes up to 16384. Destination pixel x takes source pixel
 * (2x + 1) * sw / (2 * dw), the pixel centres. Writes the rows y0 to
 * y0 + rows - 1 of the result to dst, starting at its first row. */
void aar_serve_scale_nn(const uint8_t *src, uint32_t src_pitch, uint32_t sw,
                        uint32_t sh, uint8_t *dst, uint32_t dst_pitch,
                        uint32_t dw, uint32_t dh, uint32_t bpp, uint32_t y0,
                        uint32_t rows);
/* NewMouse wheel keys: 0x7A up, 0x7B down, 0x7C left, 0x7D right. 1 and the
 * steps of one press (dy positive down, dx positive right) when raw (the up
 * bit removed) is one, else 0. */
int aar_serve_wheel_key(uint16_t raw, int16_t *dx, int16_t *dy);
/* The characters of one key press: mapped is what keymap.library MapRawKey
 * produced (ISO-8859-1, with CSI sequences for the cursor and function keys).
 * Printable characters become code points in out (at most max); control
 * characters (below 0x20, 0x7F and 0x80 to 0x9F) and CSI sequences produce
 * none, and a key held with a qualifier in command_mask produces none.
 * Returns the count. */
uint32_t aar_serve_text_chars(const uint8_t *mapped, int32_t n, uint16_t qualifiers,
                              uint16_t command_mask, uint16_t *out, uint32_t max);
/* The pointer colour (0 transparent, 1 to 3 the nearest of palette[0..2], each
 * 0x00RRGGBB) of one 0xAARRGGBB pixel; alpha below 0x80 is transparent. */
uint32_t aar_serve_pointer_pixel(uint32_t argb, const uint32_t palette[3]);
/* Quantises w x h big-endian 0xAARRGGBB words to a two plane sprite image: pixel
 * value bit 0 in plane0, bit 1 in plane1, rows of bytes_per_row bytes (zeroed
 * first, at least (w + 7) / 8). */
void aar_serve_pointer_planes(const uint8_t *argb_be, uint32_t w, uint32_t h,
                              const uint32_t palette[3], uint8_t *plane0,
                              uint8_t *plane1, uint32_t bytes_per_row);
/* The refresh rate in millihertz of a mode with total_rows lines of
 * total_clocks colour clocks (0 when either is 0 or the rate is outside 20 to
 * 300 Hz); clock_hz is the colour clock rate, 3571429 for the 280 ns clock that
 * MonitorInfo.TotalColorClocks counts. */
uint32_t aar_serve_refresh_mhz(uint32_t total_rows, uint32_t total_clocks,
                               uint32_t clock_hz);
/* One DISPLAY_MODES record: six big-endian words in aar_display_mode order. */
void aar_serve_mode_encode(const aar_display_mode *m, uint8_t *rec);
/* Sets AAR_MODEF_PREFERRED on the first mode of the size wb_w x wb_h and clears
 * it on the others. */
void aar_serve_modes_prefer(aar_display_mode *modes, uint32_t n, uint32_t wb_w,
                            uint32_t wb_h);

/* CD32 pads read with lowlevel.library ReadJoyPort (the values of
 * libraries/lowlevel.h). */
#define AAR_SERVE_JP_TYPE_MASK   0xF0000000UL
#define AAR_SERVE_JP_TYPE_GAMECTLR 0x10000000UL
#define AAR_SERVE_JP_TYPE_JOYSTK   0x30000000UL
#define AAR_SERVE_JPF_BLUE    (1UL << 23)
#define AAR_SERVE_JPF_RED     (1UL << 22)
#define AAR_SERVE_JPF_YELLOW  (1UL << 21)
#define AAR_SERVE_JPF_GREEN   (1UL << 20)
#define AAR_SERVE_JPF_FORWARD (1UL << 19)
#define AAR_SERVE_JPF_REVERSE (1UL << 18)
#define AAR_SERVE_JPF_PLAY    (1UL << 17)
#define AAR_SERVE_JPF_UP      (1UL << 3)
#define AAR_SERVE_JPF_DOWN    (1UL << 2)
#define AAR_SERVE_JPF_LEFT    (1UL << 1)
#define AAR_SERVE_JPF_RIGHT   (1UL << 0)
/* 1 when ReadJoyPort's value is a pad or a joystick, whose buttons and
 * directions are meaningful. */
int aar_serve_cd32_valid(uint32_t jp);
/* The AAR_JOY_* bits of a ReadJoyPort value. */
uint16_t aar_serve_cd32_buttons(uint32_t jp);
/* The axes (-1, 0, 1) of a ReadJoyPort value. */
void aar_serve_cd32_axes(uint32_t jp, int16_t *dx, int16_t *dy);

/* ---- Audio (the AHI route) ---------------------------------------------- */

struct aar_serve_audio_ops {
    void *ctx;
    /* Opens AHI at rate and channels and binds the ring (token, bytes,
     * frames) the runtime named. 0 = it cannot. */
    int (*open)(void *ctx, uint32_t rate, uint32_t channels, uint32_t token,
                uint32_t bytes, uint32_t frames);
    void (*close)(void *ctx);
};

struct aar_serve_audio {
    struct aar_serve_audio_ops ops;
    int open;
    uint32_t rate;
    uint32_t channels;
    uint32_t frames;
    int open_failed;
};

void aar_serve_audio_init(struct aar_serve_audio *a, const struct aar_serve_audio_ops *ops);
void aar_serve_audio_open_request(struct aar_serve_audio *a, const struct aar_serve_req *req,
                                  struct aar_serve_done *done);
void aar_serve_audio_close_request(struct aar_serve_audio *a,
                                   const struct aar_serve_req *req,
                                   struct aar_serve_done *done);
/* The library refused the ring of an AUDIO_OPEN that this core completed with
 * AAR_OK: the audio is closed again (nothing is attached to the ring). */
void aar_serve_audio_refused(struct aar_serve_audio *a);
/* The frames one AHI buffer takes from the ring: what is available, at most
 * 3/50 s (60 ms) of audio and the buffer size. */
uint32_t aar_serve_audio_chunk_frames(uint32_t available_frames, uint32_t rate,
                                      uint32_t channels, uint32_t buffer_bytes);

/* ---- Events ------------------------------------------------------------- */

struct aar_serve_events_ops {
    void *ctx;
    /* AARPostEvent: AAR_OK when the event is posted or merged into
     * a pending mouse event, AAR_E_BUSY when the completion queue is full
     * and the event was dropped (the library counts the drop), another
     * AAR_E_* when the claim is gone. */
    int (*post)(void *ctx, const aar_event *ev);
};

/* The library coalesces mouse motion and keeps event order. What aar_serve adds is
 * the one event that must never be lost: a stop that found the queue full is
 * posted again on every pass until it is delivered. */
struct aar_serve_events {
    struct aar_serve_events_ops ops;
    int stop_pending;
    aar_event stop;
};

void aar_serve_events_init(struct aar_serve_events *e, const struct aar_serve_events_ops *ops);
/* Returns the result of the post (AAR_OK when posted or kept for retry). */
int aar_serve_events_push(struct aar_serve_events *e, uint16_t type, uint16_t code,
                          int16_t dx, int16_t dy, uint16_t buttons,
                          uint32_t time_ms);
/* Posts what could not go earlier. Call it on every pass. */
void aar_serve_events_flush(struct aar_serve_events *e);
int aar_serve_events_pending(const struct aar_serve_events *e);

/* ---- Dispatch ----------------------------------------------------------- */

struct aar_serve_core {
    struct aar_serve_files files;
    struct aar_serve_host host;
    struct aar_serve_console console;
    struct aar_serve_display display;
    struct aar_serve_audio audio;
    struct aar_serve_sink sink;
};

void aar_serve_core_init(struct aar_serve_core *s, const struct aar_serve_sink *sink);
/* Completes every request a handler still holds (a console write or read, a
 * flip) with AAR_E_IO through the sink, once. */
void aar_serve_core_abort(struct aar_serve_core *s);
/* Serves one request. AAR_SERVE_REQ_DEFERRED: the completion comes later
 * through the sink. An op aar_serve does not serve completes with AAR_E_NOSYS. */
int aar_serve_core_request(struct aar_serve_core *s, const struct aar_serve_req *req,
                           struct aar_serve_done *done);


/* ---- Network: what aar_serve_net.c needs that is not the OS ---------------- */

/* The BSD errno numbers bsdsocket.library reports (Roadshow, AmiTCP, Miami). */
#define AAR_SERVE_BSD_EPERM 1
#define AAR_SERVE_BSD_EINTR 4
#define AAR_SERVE_BSD_EIO 5
#define AAR_SERVE_BSD_EBADF 9
#define AAR_SERVE_BSD_ENOMEM 12
#define AAR_SERVE_BSD_EACCES 13
#define AAR_SERVE_BSD_EFAULT 14
#define AAR_SERVE_BSD_EINVAL 22
#define AAR_SERVE_BSD_EMFILE 24
#define AAR_SERVE_BSD_EPIPE 32
#define AAR_SERVE_BSD_EWOULDBLOCK 35
#define AAR_SERVE_BSD_EINPROGRESS 36
#define AAR_SERVE_BSD_EALREADY 37
#define AAR_SERVE_BSD_ENOTSOCK 38
#define AAR_SERVE_BSD_EDESTADDRREQ 39
#define AAR_SERVE_BSD_EMSGSIZE 40
#define AAR_SERVE_BSD_EPROTOTYPE 41
#define AAR_SERVE_BSD_ENOPROTOOPT 42
#define AAR_SERVE_BSD_EPROTONOSUPPORT 43
#define AAR_SERVE_BSD_ESOCKTNOSUPPORT 44
#define AAR_SERVE_BSD_EOPNOTSUPP 45
#define AAR_SERVE_BSD_EPFNOSUPPORT 46
#define AAR_SERVE_BSD_EAFNOSUPPORT 47
#define AAR_SERVE_BSD_EADDRINUSE 48
#define AAR_SERVE_BSD_EADDRNOTAVAIL 49
#define AAR_SERVE_BSD_ENETDOWN 50
#define AAR_SERVE_BSD_ENETUNREACH 51
#define AAR_SERVE_BSD_ENETRESET 52
#define AAR_SERVE_BSD_ECONNABORTED 53
#define AAR_SERVE_BSD_ECONNRESET 54
#define AAR_SERVE_BSD_ENOBUFS 55
#define AAR_SERVE_BSD_EISCONN 56
#define AAR_SERVE_BSD_ENOTCONN 57
#define AAR_SERVE_BSD_ESHUTDOWN 58
#define AAR_SERVE_BSD_ETIMEDOUT 60
#define AAR_SERVE_BSD_ECONNREFUSED 61
#define AAR_SERVE_BSD_EHOSTDOWN 64
#define AAR_SERVE_BSD_EHOSTUNREACH 65

/* The AAR_E_* code of a BSD errno number (a positive number). An unknown one
 * is AAR_E_IO. */
int32_t aar_serve_net_errno(int32_t bsd_errno);

/* The text of a host name as an address, without asking anyone. 1: an IPv4
 * dotted quad or an IPv6 address (with an optional %<decimal> scope), parsed
 * into *out (port 0). 0: not numeric, a name. -1: it looks numeric (digits
 * and dots, or it has a colon) but is not a valid address, so it must not be
 * looked up either. */
int aar_serve_net_numeric(const char *text, aar_sockaddr *out);

/* An address record (AAR_NET_ADDR_REC_BYTES, big-endian) and the struct. */
void aar_serve_net_addr_get(const uint8_t *rec, aar_sockaddr *out);
void aar_serve_net_addr_put(uint8_t *rec, const aar_sockaddr *a);

/* An IPv4 address, as the native layer takes it. */
struct aar_serve_net_addr {
    uint16_t port;                 /* host byte order */
    uint8_t ip[4];
};

/* One readiness test over several sockets, zero timeout. */
#define AAR_SERVE_NET_WANT_READ  1u
#define AAR_SERVE_NET_WANT_WRITE 2u
struct aar_serve_net_sel {
    unsigned n;
    int32_t sock[AAR_NET_POLL_MAX];    /* native sockets */
    uint8_t want[AAR_NET_POLL_MAX];    /* AAR_SERVE_NET_WANT_* asked for */
    uint8_t got[AAR_NET_POLL_MAX];     /* AAR_SERVE_NET_WANT_*: readable, writable */
};

/* The options the native layer sets and reads as integers. */
enum aar_serve_net_opt {
    AAR_SERVE_NET_OPT_REUSEADDR = 1,
    AAR_SERVE_NET_OPT_KEEPALIVE,
    AAR_SERVE_NET_OPT_BROADCAST,
    AAR_SERVE_NET_OPT_RCVBUF,
    AAR_SERVE_NET_OPT_SNDBUF,
    AAR_SERVE_NET_OPT_NODELAY
};

/* What the name-resolving worker is given and what it leaves. */
struct aar_serve_net_resolve {
    char host[AAR_NET_HOST_MAX + 1u];
    int32_t result;                    /* AAR_OK or an AAR_E_* */
    uint32_t count;
    uint8_t ip[AAR_NET_RESOLVE_MAX][4];
};

#endif /* AAR_SERVE_CORE_H */
