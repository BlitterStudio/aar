/*
 * aar_serve: the serving loop of an aar.library client (spec section 9.6).
 *
 * An app that runs on a platform behind aar.library asks its client for files,
 * the console, a display, audio and input. This header is the interface of the
 * code that answers those requests, so that every client, the reference
 * launcher aar-run (client/run) and a program with its own window and event
 * loop alike, serves the same way. The calls are plain C functions linked into
 * the program (client/serve/aar_serve.c or libaarserve.a), not library
 * vectors. docs/aar-serve-api.md describes each one.
 *
 * One aar_serve serves one AARHandle. The caller opens the handle, gives it its
 * options (AARSetTagList), loads and starts the app, creates the aar_serve,
 * steps it until the app has ended, and then destroys it and closes the
 * handle. aar_serve never opens or closes the handle and never loads or starts
 * an app. Every call must come from the task that opened the handle
 * (AAR_E_OWNER otherwise) and the hooks run in that task, inside
 * aar_serve_step; nothing here runs in an interrupt.
 *
 * The program supplies the library bases it already has: AARBase, and for a
 * display IntuitionBase and GfxBase (as any program that uses those protos
 * does). aar_serve opens timer.device, Picasso96API.library and ahi.device
 * itself and keeps those bases to itself. It opens bsdsocket.library on
 * demand for native sockets, and only with AAR_SERVEF_NET.
 *
 * The task calling aar_serve_create, aar_serve_step and aar_serve_run needs at
 * least AAR_SERVE_MIN_STACK bytes of stack: a palette update holds a 3 KiB
 * table, the packet engine and the console need the rest.
 *
 * Copyright (C) 2024-2026, Dimitris Panokostas / BlitterStudio
 * SPDX-License-Identifier: MIT
 */
#ifndef LIBRARIES_AAR_SERVE_H
#define LIBRARIES_AAR_SERVE_H

#include <stdint.h>

#include <exec/types.h>
#include <dos/dos.h>

#include <libraries/aar.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The least stack the calling task needs, in bytes. aar_serve does not check it;
 * a launcher that wants a message instead of a crash tests the stack itself. */
#define AAR_SERVE_MIN_STACK 16384UL

typedef struct aar_serve aar_serve;

/* ---- Requests and completions (the types of the hooks) ---------------------- */

/* A request as aar.library hands it out, with its payload buffer already mapped
 * into this process. buf is the mapped address of (buf_token, buf_off) and is
 * NULL when the request names no payload. A request's buffer is touched only
 * between the request and its completion, and only while the claim is live. */
struct aar_serve_req {
    uint16_t op;                    /* AAR_OP_* */
    uint16_t flags;
    uint32_t id;
    uint32_t arg[AAR_ENTRY_ARGS];   /* AAR_A_* */
    uint32_t buf_token;
    uint32_t buf_off;
    uint32_t buf_len;
    uint8_t *buf;
};

/* The completion a handler produces: AAR_OK or a negative AAR_E_* in result,
 * the entry flags and the result words (AAR_R_*). */
struct aar_serve_done {
    int32_t result;
    uint16_t flags;
    uint32_t out[AAR_ENTRY_OUTS];
};

/* ---- Replacing the display and the console ---------------------------------- */

/* The calls under the display handlers. The built-in table drives a Picasso96
 * screen with two screen buffers, a three or two page tall screen that is
 * panned, or a single buffer (AAR_SERVE_DISPLAY_*). A program that draws into
 * its own window supplies its own table and the pixel memory through
 * AARSharedToken. Required: open. The loop records the screen from the
 * completion open fills (pitch, front, back and spare tokens; it sets the id,
 * the layout and the AAR_DISPCAP_* bits itself), so flips, palettes and the
 * close work on a replacement table; an open that leaves no front token or no
 * pitch has opened nothing (AAR_E_IO, close is called). The mode follows the
 * table: change_buffer and a back token: two screen buffers; else pan and a
 * name the pages in order; the loop does not derive one from another. Otherwise
 * the display has one buffer. Everything but open is optional. The built-in table
 * also shows the surface in a window on the public screen and scaled to the
 * screen or window (AAR_DISPLAY_WINDOW, AAR_DISPLAY_SCALE); a replacement
 * table is granted none of the AAR_DISPCAP_WINDOW, _RESIZE, _POINTER_ABS,
 * _TEXT_INPUT, _CLOSE_REQUEST and _SCALED caps. AAR_DISPCAP_PALETTE_SYNC is
 * granted to either table for a CLUT8 surface that asked for it
 * (AAR_DISPLAY_PALETTE_SYNC) when the table has load_rgb32: the loop then
 * completes each palette request at once, holds its colours and calls
 * load_rgb32 just before the next flip calls change_buffer, pan or present. */
struct aar_serve_display_ops {
    void *ctx;                      /* the first argument of every call */
    /* DISPLAY_OPEN: opens the screen, finds the tokens of its bitmaps and fills
     * *done with result AAR_OK and the pitch, front, back and spare tokens (a
     * negative result is the failure). Synchronous. */
    void (*open)(void *ctx, const struct aar_serve_req *req,
                 struct aar_serve_done *done);
    /* Show the back (1) or the front (0) buffer. 0: the change failed (the flip
     * completes with AAR_E_IO). A flip that succeeds is completed when the
     * program calls aar_serve_flip_shown (the built-in table does so when the
     * SafeMessage of the change comes back); a close completes it with
     * AAR_E_IO. */
    int (*change_buffer)(void *ctx, int to_back);
    /* Pan the screen to page (page * screen height rows down). Synchronous. */
    void (*pan)(void *ctx, uint32_t page);
    /* Wait for the top of frame (NULL: do not). Synchronous. */
    void (*wait_tof)(void *ctx);
    /* A palette: (count << 16) | first, then three 32 bit words per colour,
     * then 0 (the LoadRGB32 table, one run of colours). NULL: a palette
     * request completes with AAR_E_NOSYS. Synchronous. With
     * AAR_DISPCAP_PALETTE_SYNC a flip may call it several times, one run of
     * the held colours each, before it shows its frame. */
    void (*load_rgb32)(void *ctx, const uint32_t *table);
    /* Close the screen (DISPLAY_CLOSE, and at aar_serve_destroy). NULL: nothing
     * to close. Synchronous. */
    void (*close)(void *ctx);
    /* The calls below serve the ops of API minor 6. All are optional and
     * synchronous. */
    /* Show the submitted surface on each flip (a window or scaled screen).
     * NULL: nothing to show. */
    void (*present)(void *ctx);
    /* DISPLAY_INFO: fill refresh_mhz, screen_width, screen_height and flags
     * (AAR_DISPINFO_*) of *out; the loop has set the surface size. NULL: the
     * refresh rate is unknown and the screen is the surface. */
    void (*info)(void *ctx, aar_display_info *out);
    /* DISPLAY_MODES: write at most max records to out (the first ones) and
     * return the number of modes the table has in all. NULL: none. */
    uint32_t (*modes)(void *ctx, aar_display_mode *out, uint32_t max);
    /* DISPLAY_RESIZE: change the size to the width and height in req->arg
     * (AAR_A_DISPLAY_OPEN_W and _H, the format and flags of the open are
     * filled in) and fill *done as open does. A failure leaves the old surface
     * in place. NULL: AAR_E_NOSYS. */
    void (*resize)(void *ctx, const struct aar_serve_req *req,
                   struct aar_serve_done *done);
    /* DISPLAY_TITLE: title is ISO-8859-1, NUL-terminated and valid for the
     * call. AAR_OK or a negative AAR_E_*. NULL: AAR_E_NOSYS. */
    int (*set_title)(void *ctx, const char *title);
    /* DISPLAY_POINTER: mode is AAR_POINTER_DEFAULT, _HIDDEN, _BUSY or _CUSTOM;
     * for _CUSTOM argb holds width * height big-endian 0xAARRGGBB words (alpha
     * 0 is transparent), width and height are 1 to 64. AAR_OK or a negative
     * AAR_E_*. NULL: AAR_E_NOSYS. */
    int (*set_pointer)(void *ctx, uint32_t mode, uint32_t width, uint32_t height,
                       int32_t hot_x, int32_t hot_y, const uint8_t *argb);
    /* DISPLAY_VBLANK: watch (1) or stop watching (0) the vertical blank. 1:
     * watching; the program then calls aar_serve_vblank at each vertical
     * blank. 0: it cannot see one (the request completes with AAR_E_NOSYS).
     * NULL: AAR_E_NOSYS. */
    int (*vblank)(void *ctx, int watch);
};

/* The calls under the console handlers. Writes and reads are asynchronous: a
 * start returns at once, and the program tells aar_serve how it ended with
 * aar_serve_write_done and aar_serve_read_done. Required: write_start,
 * read_start, live. The destroy of the loop does not wait for a replacement
 * console's writes. */
struct aar_serve_console_ops {
    void *ctx;
    /* Open the Workbench console, if there is one to open. 0: it cannot open.
     * Optional (NULL: it opens). Synchronous. */
    int (*open)(void *ctx);
    /* Start one write of bytes (copy them before returning). 0: it could not
     * start. Returns 1: one aar_serve_write_done follows, outside this call;
     * only one write is started at a time. */
    int (*write_start)(void *ctx, const uint8_t *data, uint32_t bytes);
    /* Start one read of at most max bytes. 0: it could not start (end of input).
     * Returns 1: one aar_serve_read_done follows, outside this call; only one
     * read is started at a time, and only for an outstanding CONSOLE_READ. */
    int (*read_start)(void *ctx, uint32_t max);
    /* The app is RUNNING and no stop was asked: a read may start. Optional
     * (NULL: allowed). Synchronous. */
    int (*read_allowed)(void *ctx);
    /* The claim is still served; a request's buffer is not touched after it is
     * not. Synchronous. */
    int (*live)(void *ctx);
    /* Output cannot be written: stop the app and say so once. Optional (NULL:
     * silent). Synchronous; the loop has already asked the app to stop. */
    void (*output_error)(void *ctx);
};

/* ---- Configuration ------------------------------------------------------------ */

/* aar_serve_config.flags */
#define AAR_SERVEF_ABS_PATHS       (1UL << 0)  /* paths with a volume or assign colon are allowed;
                                                  ROOT does not confine them */
#define AAR_SERVEF_KEEP_MESSAGES   (1UL << 1)  /* do not drain app messages: the program calls
                                                  AARGetMessage itself */
#define AAR_SERVEF_NO_INPUT_WINDOW (1UL << 2)  /* no backdrop input window: the program feeds
                                                  aar_serve_post_event */
#define AAR_SERVEF_USE_SIGNAL      (1UL << 3)  /* arm the handle and add the library signal to
                                                  aar_serve_sigmask */
#define AAR_SERVEF_NO_ENV          (1UL << 4)  /* refuse the app's reads of ENV: variables
                                                  (AAR_E_ACCES) */
#define AAR_SERVEF_NO_CLIPBOARD    (1UL << 5)  /* refuse the app's clipboard reads and writes
                                                  (AAR_E_ACCES) */
#define AAR_SERVEF_NET             (1UL << 6)  /* serve the app's sockets through bsdsocket.library
                                                  (AAR_GROUP_NET). Without it every network op
                                                  completes with AAR_E_ACCES */

/* aar_serve_config.display_strategy: the first strategy to try; the later ones
 * are the fallbacks. */
#define AAR_SERVE_DISPLAY_BUFFERS 0UL  /* screen buffers, then a 3 page tall screen, a 2 page one, one buffer */
#define AAR_SERVE_DISPLAY_PAN3    1UL  /* start at the 3 page tall screen */
#define AAR_SERVE_DISPLAY_PAN2    2UL  /* start at the 2 page tall screen */
#define AAR_SERVE_DISPLAY_SINGLE  3UL  /* one buffer, the platform copies */

/* Why the loop wants the app stopped (the second argument of stop_wanted). */
#define AAR_SERVE_WHY_BREAK   1UL  /* Ctrl-C, or the raw key Ctrl-C in the display window */
#define AAR_SERVE_WHY_WINDOW  2UL  /* the input window was closed */
#define AAR_SERVE_WHY_CONSOLE 3UL  /* the console cannot be opened or written */
#define AAR_SERVE_WHY_DISPLAY 4UL  /* the display cannot be opened */
#define AAR_SERVE_WHY_AUDIO   5UL  /* AHI cannot be opened */
#define AAR_SERVE_WHY_QUEUE   6UL  /* the request queue is corrupt */

/* The default AHI, joystick and heartbeat settings of aar_serve_config_default. */
#define AAR_SERVE_DEFAULT_POLL_US    1000UL
#define AAR_SERVE_DEFAULT_JOY_PORTS  2UL  /* port 1 only */
#define AAR_SERVE_BREAK_ALL (SIGBREAKF_CTRL_C | SIGBREAKF_CTRL_D | SIGBREAKF_CTRL_E | SIGBREAKF_CTRL_F)

struct aar_serve_hooks {
    ULONG size;                     /* sizeof; set by the caller */
    /* A launcher diagnostic or error line (no newline). Default: queued to the
     * console writer. */
    void (*status)(APTR user, const char *text);
    /* One app log record (AAR_OP_LOG), valid for the call. Default: queued as a
     * diagnostic line. */
    void (*log)(APTR user, const void *data, ULONG len);
    /* One app message. Only with AAR_SERVEF_KEEP_MESSAGES unset. Default: drop
     * and count. */
    void (*message)(APTR user, const AARMessage *msg);
    /* The loop wants the app stopped; why is AAR_SERVE_WHY_*. Default:
     * aar_serve_stop. Lets a program close its own window first. */
    void (*stop_wanted)(APTR user, ULONG why);
    /* Replacements for the P96 screen and for the console. NULL: the built-in
     * ones. A table must supply what its comment in aar_serve_display_ops or
     * aar_serve_console_ops calls required; aar_serve_create answers
     * AAR_E_INVAL for a table without it. The other hooks above are synchronous
     * notifications: nothing is completed for them. The audio route is not
     * replaceable (the loop feeds AHI). */
    const struct aar_serve_display_ops *display;
    const struct aar_serve_console_ops *console;
    /* The app asks to connect, bind, send to an address or resolve a name, and
     * AAR_SERVEF_NET is set. op is AAR_OP_NET_CONNECT, _BIND, _SEND or _RESOLVE.
     * For the first three addr is the address (host is NULL); for _RESOLVE host
     * is the name (addr is NULL). Both are valid for the call. Return AAR_OK to
     * allow it; any other value refuses it with AAR_E_ACCES. Synchronous, in
     * the task that runs the loop. Optional (NULL: allowed). */
    LONG (*net_policy)(APTR user, ULONG op, const aar_sockaddr *addr, const char *host);
    /* Optional platform services for the built-in Picasso96 display. NULL
     * leaves the default binding in place. The caller keeps the table alive. */
    const struct aar_serve_surface_ops *surface;
    /* The app turns to the user for the first time: its first DISPLAY_OPEN,
     * CONSOLE_READ, CONSOLE_WRITE of at least one byte, message requester or
     * file requester request. Called once per aar_serve, before the loop acts
     * on that request and whatever the request is then answered with, so a
     * launcher can take its startup window down before a dialog or a read
     * waits. Log records, empty writes, launcher diagnostics and every other
     * request do not call it. Synchronous, inside aar_serve_step. Optional. */
    void (*first_interaction)(APTR user);
};
typedef struct aar_serve_hooks aar_serve_hooks;

struct aar_serve_surface_ops {
    void *ctx;                      /* first argument of every call */
    /* Required pair: allocate zeroed, stable memory, nameable by AARSharedToken,
     * and return a nonzero handle and the pointer. AAR_E_NOSYS requests the
     * Exec allocation fallback. free runs after the app is done, even if its
     * claim was revoked. */
    LONG (*alloc)(void *ctx, ULONG bytes, ULONG *handle, void **mem);
    void (*free)(void *ctx, ULONG handle);
    /* Optional pair for unscaled, same-format windows. AAR_OK from can_copy
     * qualifies the source and the screen bitmap's P96BMA_BOARDMEMBASE. copy
     * runs with the staging bitmap locked; return AAR_OK only after the rows
     * are copied. Any decline uses p96WritePixelArray. */
    LONG (*can_copy)(void *ctx, const void *src, const void *screen_board_mem_base);
    LONG (*copy)(void *ctx, const void *src, ULONG src_pitch, void *dst,
                 ULONG dst_pitch, ULONG row_bytes, ULONG rows);
    ULONG report_scanout;           /* name the owning screen's bitmap if possible */
    /* Optional. When the output of the board whose memory starts at
     * screen_board_mem_base (the screen bitmap's P96BMA_BOARDMEMBASE) next
     * starts a vertical blank: AAR_OK with *us 0 in the blank, else the
     * microseconds until it starts, less than one frame. Any other result
     * leaves the display paced by WaitTOF. With it, a window or scaled display
     * opened with AAR_DISPLAY_VSYNC sleeps until that blank before it draws
     * each frame into the screen, and the flip does not wait for WaitTOF. A
     * staged window copy is timed against the beam instead once the loop has
     * learnt the output's timing from these answers (docs/aar-serve-api.md). */
    LONG (*blank_in)(void *ctx, const void *screen_board_mem_base, ULONG *us);
    /* Optional. A scaled display on a screen of its own: the platform may
     * draw each frame of the surface at src (from alloc) itself, scaled into
     * the rows x row_bytes rectangle at dst of the screen's bitmap, whose
     * rows are dst_pitch bytes apart. The loop names it before it answers
     * DISPLAY_OPEN and again with rows 0 before it frees the surface or
     * closes the screen. A platform that draws the frames completes the
     * flips itself, so the loop sees none; any flip that does reach the
     * loop is drawn by it as before. The result is only informative. */
    LONG (*scale_target)(void *ctx, const void *src, void *dst, ULONG dst_pitch,
                         ULONG row_bytes, ULONG rows);
};

typedef struct aar_serve_config {
    ULONG size;                     /* sizeof; set by aar_serve_config_default; grows at the end only */
    ULONG flags;                    /* AAR_SERVEF_* */
    BPTR root;                      /* a lock the app's relative paths resolve under; aar_serve
                                       duplicates it. 0: a duplicate of the current directory */
    ULONG screen_mode;              /* the P96 DisplayID to force; 0: choose by size and format */
    CONST_STRPTR screen_title;      /* title of the P96 screen and of requesters; NULL: "aar-serve" */
    BPTR console_in;                /* 0: Input(), whatever console_out is */
    BPTR console_out;               /* 0: Output(), whatever console_in is. A stream the caller gives
                                       is the caller's to close */
    CONST_STRPTR console_spec;      /* opened at the first console use when console_out is 0 and the
                                       program has no Shell stream (a Workbench start, for example
                                       "CON:0/0/640/160/aar-run/CLOSE/WAIT"): that window is one
                                       bidirectional console, so it is also the input when console_in
                                       is 0. NULL: none, and console I/O then fails as AAR_E_IO */
    ULONG audio_route;              /* AAR_AUDIO_ROUTE_PLATFORM or AAR_AUDIO_ROUTE_AHI: what this loop
                                       serves; it must equal the AAR_TAG_AUDIO_ROUTE the handle was
                                       given */
    ULONG groups;                   /* AAR_GROUP_* to serve; the other groups' ops complete with
                                       AAR_E_NOSYS. 0: every group */
    ULONG joy_ports;                /* bit 0 port 0, bit 1 port 1; default AAR_SERVE_DEFAULT_JOY_PORTS.
                                       These ports are read from JOYxDAT and the CIA, which reports
                                       the directions and one fire button (AAR_JOY_BUTTON1) */
    ULONG poll_us;                  /* the heartbeat of the timer in microseconds; 0: none. Without
                                       one the loop still wakes for what waits on time (a stop
                                       that was asked, a stop event that found the queue full: 10 ms;
                                       the joysticks of the input window: 20 ms; completions that
                                       wait for room in the completion queue: 1 ms; a network
                                       request that waits: 2 ms; a claim revoked
                                       without a signal: 250 ms). Default AAR_SERVE_DEFAULT_POLL_US */
    ULONG break_mask;               /* the task signals the loop consumes: CTRL_C stops the app,
                                       CTRL_D, CTRL_E and CTRL_F become AAR_EV_BREAK. A signal that
                                       is left out is the program's: the loop neither waits on it,
                                       looks at it, nor clears it, in its DOS packet waits and in
                                       the keys of its window as well. Default AAR_SERVE_BREAK_ALL;
                                       0: the program owns its signals */
    ULONG display_strategy;         /* AAR_SERVE_DISPLAY_*, the first strategy to try */
    const aar_serve_hooks *hooks;   /* may be NULL */
    APTR user;                      /* passed to every hook */
    APTR platform;                  /* reserved, 0 */
    ULONG cd32_ports;               /* bit 0 port 0, bit 1 port 1: read these ports with
                                       lowlevel.library ReadJoyPort, which reports a CD32 pad's seven
                                       buttons (AAR_JOY_*). A port here is polled whether or not
                                       joy_ports names it. ReadJoyPort senses the controller by
                                       driving the port pins, so it is opt-in. aar_serve_create
                                       answers AAR_E_NOSYS when lowlevel.library 40 does not open.
                                       Default 0 */
} aar_serve_config;

/* ---- The result ---------------------------------------------------------------- */

/* aar_serve_result.flags */
#define AAR_SERVE_R_FAULTED        (1UL << 0)  /* the app faulted */
#define AAR_SERVE_R_USER_STOP      (1UL << 1)  /* the user stopped it with Ctrl-C */
#define AAR_SERVE_R_STOP_ASKED     (1UL << 2)  /* a stop was requested, by whoever */
#define AAR_SERVE_R_CLAIM_LOST     (1UL << 3)  /* the claim was revoked, quarantined or reset */
#define AAR_SERVE_R_DISPLAY_FAILED (1UL << 4)
#define AAR_SERVE_R_CONSOLE_FAILED (1UL << 5)
#define AAR_SERVE_R_AUDIO_FAILED   (1UL << 6)
#define AAR_SERVE_R_QUEUE_CORRUPT  (1UL << 7)

struct aar_serve_result {
    ULONG size;                     /* sizeof; set by the caller */
    ULONG flags;                    /* AAR_SERVE_R_*; valid at any time */
    ULONG state;                    /* AAR_STATE_* of the final read */
    ULONG end_reason;               /* AAR_END_* of the final read */
    LONG  exit_code;                /* the app's exit code of the final read */
    ULONG dropped_logs;             /* log records the launcher's console queue had no room for */
    ULONG runtime_dropped_logs;     /* log records the runtime dropped because its queue was full
                                       (AARStatusInfo.log_dropped); the value of the last status
                                       read when the claim was lost */
    ULONG dropped_messages;         /* app messages drained and dropped */
    ULONG ahi_underruns;            /* sum of the AHI rings' underrun counts, cached before close/end;
                                       0 for the platform route. AHI needs poll_us 1..20000; the loop
                                       buffers about 120 ms before it starts AHI and then sends whole
                                       requests of up to 60 ms, two in flight (about 120 ms of latency
                                       added) */
    ULONG ahi_gaps;                 /* times AHI ran dry although the app was still writing: the
                                       reserve could not keep it fed (audible gaps that are not ring
                                       underruns); the stream is buffered again after each */
    ULONG ahi_requests;             /* AHI requests sent, over all streams */
    ULONG ahi_min_frames;           /* the shortest of them in frames (0: none); all but the last
                                       request of a sound are whole requests */
    ULONG ahi_avg_frames;           /* their average length in frames */
    AARStatusInfo status;           /* the final AARStatus read */
};

/* ---- Calls --------------------------------------------------------------------- */

/* What aar_serve_step and aar_serve_run return. */
#define AAR_SERVE_CONTINUE 0L  /* keep stepping */
#define AAR_SERVE_ENDED    1L  /* the app ended and the output that must be written is written */
#define AAR_SERVE_LOST     2L  /* the claim is gone (revoked, quarantined, reset): nothing more to serve */

/* Fill *cfg with the defaults and its size. Change the fields you need. */
void aar_serve_config_default(aar_serve_config *cfg);

/* Create the serving state for handle h. AAR_OK, or: AAR_E_INVAL (a bad
 * configuration), AAR_E_NOMEM, AAR_E_NOSYS (no timer.device), AAR_E_OWNER,
 * AAR_E_STALE. On an error *out is NULL and nothing is left behind. */
LONG aar_serve_create(AARHandle *h, const aar_serve_config *cfg, aar_serve **out);

/* Wait and step until the app has ended. AAR_SERVE_ENDED or AAR_SERVE_LOST. */
LONG aar_serve_run(aar_serve *s);

/* Every signal the loop waits on now. It changes while the app runs (the console,
 * the input window and the audio port appear when they are first used): ask
 * again before each Wait. */
ULONG aar_serve_sigmask(const aar_serve *s);

/* One pass of the loop; signals is what Wait returned. AAR_SERVE_CONTINUE until
 * the app has ended. */
LONG aar_serve_step(aar_serve *s, ULONG signals);

/* Post an input event for the app (a program that has its own window). */
LONG aar_serve_post_event(aar_serve *s, const aar_event *ev);

/* Completion calls of the replacement tables (all in the task that runs the
 * loop, never from inside the table call that started the work):
 *   display: aar_serve_flip_shown. A flip that change_buffer started completes
 *            with it, once per successful change_buffer. A queued second flip
 *            starts then. aar_serve_vblank: a vertical blank came while the
 *            table's vblank call is watching; it completes a pending
 *            DISPLAY_VBLANK. Ignored when none is pending.
 *   console: aar_serve_write_done after write_start returned 1, and
 *            aar_serve_read_done after read_start returned 1, exactly once each. */
void aar_serve_flip_shown(aar_serve *s);
void aar_serve_vblank(aar_serve *s);

/* The write that write_start started ended: written bytes were taken (all of
 * them, or fewer: a short write, or a negative value, fails the output and stops
 * the app). Ignored when no write is started. */
void aar_serve_write_done(aar_serve *s, LONG written);

/* The read that read_start started ended: got bytes in data (copied before the
 * call returns; at most the max that read_start was given), or 0 or less at the
 * end of input (sticky: later reads complete with 0 bytes). Ignored when no read
 * is started. */
void aar_serve_read_done(aar_serve *s, LONG got, const void *data);

/* Ask the app to stop. Idempotent. */
void aar_serve_stop(aar_serve *s);

/* Queue a launcher diagnostic line (no newline) before the app's console text. */
void aar_serve_status(aar_serve *s, const char *text);

/* Find a file the way the app's own paths are found, through every directory of
 * a multi-directory assign, and give its full name. dir is the directory a
 * relative name is searched from (0: name is a volume or assign path). AAR_OK;
 * AAR_E_NOENT: not found; AAR_E_IO: found but the name did not fit or could not
 * be built. A Ctrl-C during the search counts as a user stop. */
LONG aar_serve_locate(aar_serve *s, BPTR dir, const char *name, char *full, ULONG size);

/* The outcome. flags are valid at any time. When the claim is still ours the
 * call reads the final status into status and returns AAR_OK; otherwise the
 * library's error (AAR_E_STALE after AAR_SERVE_LOST). */
LONG aar_serve_result(aar_serve *s, struct aar_serve_result *out);

/* Finish everything that is pending (aborts and waits for AHI packets, restores
 * the public screen, finishes the console writes and the launcher text),
 * releases every file and lock, closes timer.device and the libraries aar_serve
 * opened, and frees the state. The handle stays open: close it afterwards. */
void aar_serve_destroy(aar_serve *s);

#ifdef __cplusplus
}
#endif

#endif /* LIBRARIES_AAR_SERVE_H */
