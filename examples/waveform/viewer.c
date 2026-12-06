/* SPDX-License-Identifier: MIT */
#include <devices/inputevent.h>
#include <dos/dos.h>
#include <exec/tasks.h>
#include <graphics/gfxbase.h>
#include <intuition/intuition.h>
#include <intuition/screens.h>
#include <proto/aar.h>
#include <proto/exec.h>
#include <proto/graphics.h>
#include <proto/intuition.h>

#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include <libraries/aar_serve.h>

#include "protocol.h"

struct Library *AARBase;
struct GfxBase *GfxBase;
struct IntuitionBase *IntuitionBase;

enum { SCANNING = -1, FINISHED = 0, CANCELLED = 5, FAILED = 20 };
enum { CLOSE_WINDOW = 1, BREAK_KEY = 2, ESCAPE_KEY = 4 };

struct viewer {
    struct Window *win;
    AARHandle *handle;
    aar_serve *serve;
    const char *path;
    UWORD background, foreground, axis;
    int code, dirty, claim_lost, worker_ending;
    char status[96];

    struct AARSharedMap map;
    int mapped, got_end, release_pending;
    LONG scan_result;
    ULONG token, columns, ready, rate, frames, channels;
    struct { int16_t min, max; } peaks[WV_MAX_COLUMNS];
};

static void statusf(struct viewer *v, const char *format, ...)
{
    va_list ap;

    va_start(ap, format);
    vsnprintf(v->status, sizeof(v->status), format, ap);
    va_end(ap);
    v->dirty = 1;
}

static struct Window *open_window(struct viewer *v)
{
    struct Screen *screen = LockPubScreen(NULL);
    struct Window *win;
    struct DrawInfo *info;
    LONG top, width, height;

    if (!screen)
        return NULL;
    top = screen->BarHeight + 1L;
    width = screen->Width < 560 ? screen->Width : 560;
    height = screen->Height - top;
    if (height > 240)
        height = 240;
    win = OpenWindowTags(NULL,
                         WA_PubScreen, (ULONG)screen,
                         WA_Title, (ULONG)"Waveform Viewer",
                         WA_Top, top, WA_Width, width, WA_Height, height,
                         WA_MinWidth, width < 240 ? width : 240L,
                         WA_MinHeight, height < 100 ? height : 100L,
                         WA_MaxWidth, ~0UL, WA_MaxHeight, ~0UL,
                         WA_CloseGadget, TRUE, WA_DragBar, TRUE,
                         WA_DepthGadget, TRUE, WA_SizeGadget, TRUE,
                         WA_SizeBRight, TRUE, WA_SimpleRefresh, TRUE,
                         WA_Activate, TRUE,
                         WA_IDCMP, IDCMP_CLOSEWINDOW | IDCMP_RAWKEY |
                                   IDCMP_NEWSIZE | IDCMP_REFRESHWINDOW,
                         TAG_DONE);
    v->foreground = v->axis = 1;
    info = GetScreenDrawInfo(screen);
    if (info) {
        v->background = info->dri_Pens[BACKGROUNDPEN];
        v->foreground = info->dri_Pens[TEXTPEN];
        v->axis = info->dri_Pens[SHINEPEN];
        FreeScreenDrawInfo(screen, info);
    }
    UnlockPubScreen(NULL, screen);
    return win;
}

static void draw_line(struct RastPort *rp, const char *text, LONG x, LONG y,
                      LONG width)
{
    struct TextExtent extent;
    ULONG count = TextFit(rp, (CONST_STRPTR)text, strlen(text), &extent, NULL,
                          1, width, rp->TxHeight);

    if (count) {
        Move(rp, x, y + rp->TxBaseline);
        Text(rp, (CONST_STRPTR)text, count);
    }
}

static LONG peak_y(int sample, LONG bottom, ULONG height)
{
    return bottom - (LONG)((ULONG)(sample + 32768L) * height / 65535UL);
}

static void draw_view(const struct viewer *v)
{
    struct Window *win = v->win;
    struct RastPort *rp = win->RPort;
    LONG left = win->BorderLeft, right = win->Width - win->BorderRight - 1L;
    LONG top = win->BorderTop, bottom = win->Height - win->BorderBottom - 1L;
    LONG row = rp->TxHeight + 2L;
    LONG center;
    ULONG width;
    char line[96];

    if (right < left || bottom < top)
        return;
    SetDrMd(rp, JAM1);
    SetAPen(rp, v->background);
    RectFill(rp, left, top, right, bottom);
    left += 6;
    right -= 6;
    top += 4;
    if (right < left || top + 2 * row > bottom)
        return;
    width = right - left + 1UL;
    SetAPen(rp, v->foreground);
    draw_line(rp, v->path, left, top, width);
    top += row;
    if (v->code == SCANNING && v->columns && !v->got_end) {
        snprintf(line, sizeof(line), "Scanning: %lu/%lu columns (%lu%%) - Esc cancels",
                 v->ready, v->columns, 100UL * v->ready / v->columns);
        draw_line(rp, line, left, top, width);
    } else {
        draw_line(rp, v->status, left, top, width);
    }
    top += row;
    if (v->columns && top + row <= bottom) {
        snprintf(line, sizeof(line), "%lu Hz, %lu ch, %lu frames - %lu/%lu columns",
                 v->rate, v->channels, v->frames, v->ready, v->columns);
        draw_line(rp, line, left, top, width);
        top += row;
    }
    top += 4;
    bottom -= 4;
    if (top >= bottom)
        return;
    SetAPen(rp, v->axis);
    center = peak_y(0, bottom, bottom - top);
    Move(rp, left, center);
    Draw(rp, right, center);
    SetAPen(rp, v->foreground);
    for (ULONG i = 0; i < v->ready;) {
        ULONG x = i * width / v->columns;
        int min = v->peaks[i].min, max = v->peaks[i].max;
        ULONG end;

        /* Retain both extrema when several source columns share a pixel. */
        for (++i; i < v->ready && i * width / v->columns == x; ++i) {
            if (v->peaks[i].min < min)
                min = v->peaks[i].min;
            if (v->peaks[i].max > max)
                max = v->peaks[i].max;
        }
        end = i * width / v->columns;
        RectFill(rp, left + x, peak_y(max, bottom, bottom - top),
                 left + (end > x ? end - 1UL : x), peak_y(min, bottom, bottom - top));
    }
}

static unsigned window_actions(struct viewer *v)
{
    struct IntuiMessage *msg;
    unsigned actions = 0;

    while ((msg = (struct IntuiMessage *)GetMsg(v->win->UserPort)) != NULL) {
        switch (msg->Class) {
        case IDCMP_CLOSEWINDOW:
            actions |= CLOSE_WINDOW;
            break;
        case IDCMP_NEWSIZE:
            v->dirty = 1;
            break;
        case IDCMP_REFRESHWINDOW:
            BeginRefresh(v->win);
            draw_view(v);
            EndRefresh(v->win, TRUE);
            break;
        case IDCMP_RAWKEY:
            if (!(msg->Qualifier & IEQUALIFIER_REPEAT)) {
                if (msg->Code == 0x45) /* Escape down */
                    actions |= ESCAPE_KEY;
                else if (msg->Code == 0x33 && (msg->Qualifier & IEQUALIFIER_CONTROL))
                    actions |= BREAK_KEY;
            }
            break;
        }
        ReplyMsg((struct Message *)msg);
    }
    return actions;
}

static void lose_claim(struct viewer *v)
{
    v->mapped = 0;
    v->map.base = NULL;
    v->claim_lost = 1;
    v->code = FAILED;
    statusf(v, "Lost the AAR claim.");
}

static int unmap_waveform(struct viewer *v)
{
    LONG rc;

    if (!v->mapped)
        return 1;
    v->mapped = 0;
    rc = AARSharedUnmap(v->handle, &v->map);
    v->map.base = NULL;
    if (rc == AAR_E_STALE) {
        lose_claim(v);
    } else if (rc != AAR_OK) {
        v->code = FAILED;
        statusf(v, "Cannot unmap peaks (AAR %ld).", rc);
    }
    return rc == AAR_OK;
}

static void stop_worker(struct viewer *v)
{
    /* Stop may reclaim the allocation. Drop the view first, and the UI
     * result prevents any further message from opening it again. */
    unmap_waveform(v);
    if (!v->claim_lost)
        aar_serve_stop(v->serve);
}

static void serving_failed(APTR user, ULONG why)
{
    struct viewer *v = user;

    if (v->code == SCANNING) {
        v->code = FAILED;
        statusf(v, "AAR service failed (reason %lu).", why);
        stop_worker(v);
    }
}

static const aar_serve_hooks serve_hooks = {
    .size = sizeof(aar_serve_hooks),
    .stop_wanted = serving_failed,
};

static void operation_failed(struct viewer *v, const char *op, LONG rc)
{
    if (rc == AAR_E_STALE) {
        lose_claim(v);
        return;
    }
    v->code = FAILED;
    statusf(v, "%s (AAR %ld).", op, rc);
    stop_worker(v);
}

static void invalid_message(struct viewer *v, const char *kind)
{
    v->code = FAILED;
    statusf(v, "Invalid %s message from worker.", kind);
    stop_worker(v);
}

static int worker_running(struct viewer *v)
{
    AARStatusInfo st = { .size = offsetof(AARStatusInfo, exit_code) };
    LONG rc = AARStatus(v->handle, &st);

    if (rc != AAR_OK) {
        operation_failed(v, "Cannot check worker status", rc);
        return 0;
    }
    if (st.state != AAR_STATE_RUNNING || st.end_reason != AAR_END_NONE) {
        /* The serving loop may be finishing output after the app itself ended.
         * Queued MAP or READY messages cannot make shared memory live again. */
        v->worker_ending = 1;
        unmap_waveform(v);
        return 0;
    }
    return 1;
}

static int zero_tail(const uint8_t *msg, unsigned start)
{
    for (; start < WV_WORDS; ++start)
        if (wv_get(msg, start) != 0)
            return 0;
    return 1;
}

static void accept_message(struct viewer *v, const uint8_t *msg)
{
    ULONG token = wv_get(msg, 2);
    ULONG value = wv_get(msg, 3);
    LONG rc;

    if (wv_get(msg, 0) != WV_MAGIC || v->got_end) {
        invalid_message(v, "waveform");
        return;
    }
    switch (wv_get(msg, 1)) {
    case WV_MAP: {
        ULONG rate = wv_get(msg, 4), frames = wv_get(msg, 5), channels = wv_get(msg, 6);
        ULONG bytes;

        if (v->token || !token || !value || value > WV_MAX_COLUMNS || value > frames ||
            !rate || (channels != 1 && channels != 2) || !zero_tail(msg, 7)) {
            invalid_message(v, "MAP");
            return;
        }
        if (!worker_running(v))
            return;
        bytes = value * WV_PEAK_BYTES;
        v->map.size = sizeof(v->map);
        rc = AARSharedMap(v->handle, token, bytes, 0, &v->map);
        if (rc != AAR_OK) {
            operation_failed(v, "Cannot map peaks", rc);
            return;
        }
        v->mapped = 1;
        if (!v->map.base || v->map.bytes != bytes || v->map.haddr != token) {
            invalid_message(v, "MAP");
            return;
        }
        v->token = token;
        v->columns = value;
        v->rate = rate;
        v->frames = frames;
        v->channels = channels;
        v->dirty = 1;
        break;
    }
    case WV_READY: {
        const uint8_t *data;
        ULONG offset = v->ready * WV_PEAK_BYTES;

        if (!v->mapped || token != v->token || value <= v->ready || value > v->columns ||
            !zero_tail(msg, 4)) {
            invalid_message(v, "READY");
            return;
        }
        if (!worker_running(v))
            return;
        rc = AARSharedAcquire(v->handle, &v->map, offset, (value - v->ready) * WV_PEAK_BYTES);
        if (rc != AAR_OK) {
            operation_failed(v, "Cannot acquire peaks", rc);
            return;
        }
        data = (const uint8_t *)v->map.base + offset;
        for (ULONG i = v->ready; i < value; ++i, data += WV_PEAK_BYTES) {
            int min = wv_get_i16(data), max = wv_get_i16(data + 2);

            if (min > max) {
                invalid_message(v, "READY peak");
                return;
            }
            v->peaks[i].min = min;
            v->peaks[i].max = max;
        }
        v->ready = value;
        v->dirty = 1;
        break;
    }
    case WV_END:
        if (!v->mapped || token != v->token || !zero_tail(msg, 4) ||
            (value != AAR_OK && value <= INT32_MAX) ||
            (value == AAR_OK && v->ready != v->columns)) {
            invalid_message(v, "END");
            return;
        }
        v->got_end = 1;
        v->scan_result = (LONG)(int32_t)value;
        if (!unmap_waveform(v)) {
            stop_worker(v);
            return;
        }
        v->release_pending = 1;
        statusf(v, "Finishing scan...");
        break;
    default:
        invalid_message(v, "waveform");
        break;
    }
}

static void service_messages(struct viewer *v)
{
    AARMessage msg;
    LONG rc;

    while (v->code == SCANNING && !v->worker_ending) {
        rc = AARGetMessage(v->handle, &msg);
        if (rc == AAR_E_BUSY)
            break;
        if (rc != AAR_OK) {
            operation_failed(v, "Cannot receive worker message", rc);
            return;
        }
        accept_message(v, msg.bytes);
    }
    if (v->code == SCANNING && v->release_pending) {
        wv_message(msg.bytes, WV_RELEASE, v->token);
        rc = AARSendMessage(v->handle, &msg);
        if (rc == AAR_OK)
            v->release_pending = 0;
        else if (rc != AAR_E_BUSY)
            operation_failed(v, "Cannot release worker buffer", rc);
        /* A full queue is retried on the next service wake, not spun on. */
    }
}

static void show_worker_result(struct viewer *v, LONG step)
{
    struct aar_serve_result res = { .size = sizeof(res) };
    LONG rc;

    if (step == AAR_SERVE_LOST || v->claim_lost) {
        lose_claim(v);
        return;
    }
    if (!unmap_waveform(v) || v->code != SCANNING)
        return;
    v->code = FAILED;
    rc = aar_serve_result(v->serve, &res);
    if (rc == AAR_E_STALE) {
        lose_claim(v);
    } else if (rc != AAR_OK) {
        statusf(v, "Cannot read worker result (AAR %ld).", rc);
    } else if ((res.flags & AAR_SERVE_R_FAULTED) || res.end_reason == AAR_END_USER_FAULT) {
        statusf(v, "Worker faulted (class %lu).", res.status.fault_class);
    } else if (res.end_reason != AAR_END_EXIT) {
        statusf(v, "Worker stopped unexpectedly (reason %lu).", res.end_reason);
    } else if (!v->token) {
        if (res.exit_code == 10)
            statusf(v, "Invalid or unsupported WAV file.");
        else
            statusf(v, "Could not open or prepare WAV (worker exit %ld).", res.exit_code);
    } else if (!v->got_end || v->release_pending) {
        statusf(v, "Worker exited before completing the waveform handoff.");
    } else if (v->scan_result != AAR_OK) {
        statusf(v, "Could not scan WAV data (AAR %ld).", v->scan_result);
    } else if (res.exit_code != 0) {
        statusf(v, "Worker failed after the scan (exit %ld).", res.exit_code);
    } else {
        v->code = FINISHED;
        statusf(v, "Scan complete.");
    }
}

static void close_worker(struct viewer *v)
{
    unmap_waveform(v);
    if (v->serve) {
        aar_serve_destroy(v->serve);
        v->serve = NULL;
    }
    if (v->handle) {
        (void)AARClose(v->handle);
        v->handle = NULL;
    }
}

static void run_window(struct viewer *v)
{
    draw_view(v);
    v->dirty = 0;
    while (v->win || v->serve) {
        ULONG window_mask = v->win ? 1UL << v->win->UserPort->mp_SigBit : 0;
        ULONG serve_mask = v->serve ? aar_serve_sigmask(v->serve) : 0;
        ULONG signals = Wait(window_mask | serve_mask | SIGBREAKF_CTRL_C);
        unsigned actions = (signals & window_mask) ? window_actions(v) : 0;
        int ctrl_c = (signals & SIGBREAKF_CTRL_C) || (actions & BREAK_KEY);
        int close = (actions & CLOSE_WINDOW) || (ctrl_c && v->code != SCANNING);

        if (v->code == SCANNING && (close || ctrl_c || (actions & ESCAPE_KEY))) {
            v->code = CANCELLED;
            statusf(v, "Scan cancelled.");
            stop_worker(v);
        }
        if (close && v->win) {
            CloseWindow(v->win);
            v->win = NULL;
        }
        if (v->serve) {
            LONG rc = v->claim_lost ? AAR_SERVE_LOST : aar_serve_step(v->serve, signals);

            if (rc == AAR_SERVE_CONTINUE && v->code == SCANNING && !v->worker_ending)
                service_messages(v);
            if (rc != AAR_SERVE_CONTINUE || v->claim_lost) {
                show_worker_result(v, rc);
                close_worker(v);
            }
        }
        if (v->win && v->dirty) {
            draw_view(v);
            v->dirty = 0;
        }
    }
}

static int stack_ok(void)
{
    struct Task *task = FindTask(NULL);

    return (ULONG)task->tc_SPUpper - (ULONG)task->tc_SPLower >= AAR_SERVE_MIN_STACK;
}

int main(int argc, char **argv)
{
    static struct viewer v;
    aar_serve_config cfg;
    ULONG reason = 0;
    LONG rc;

    if (argc != 3 || !argv[2][0] || strchr(argv[2], ':')) {
        puts("Usage: waveform-viewer waveform-worker.elf input.wav\n"
             "Use a WAV path relative to the current directory.");
        return 10;
    }
    if (!stack_ok()) {
        puts("waveform-viewer: run Stack 32768 first.");
        return 10;
    }
    v.code = FAILED;
    v.path = argv[2];
    AARBase = OpenLibrary((CONST_STRPTR)AAR_LIB_NAME, AAR_LIB_VERSION);
    GfxBase = (struct GfxBase *)OpenLibrary((CONST_STRPTR)"graphics.library", 39);
    IntuitionBase = (struct IntuitionBase *)OpenLibrary((CONST_STRPTR)"intuition.library", 39);
    if (!AARBase || !GfxBase || !IntuitionBase) {
        puts("waveform-viewer: requires aar.library, graphics and Intuition.");
        goto done;
    }
    rc = AAROpen(&v.handle, NULL, &reason);
    if (rc != AAR_OK) {
        printf("waveform-viewer: cannot claim AAR (%ld, reason %lu).\n", rc, reason);
        goto done;
    }
    rc = AARLoadFile(v.handle, argv[1]);
    if (rc != AAR_OK) {
        printf("waveform-viewer: cannot load %s (AAR %ld).\n", argv[1], rc);
        goto done;
    }
    v.win = open_window(&v);
    if (!v.win) {
        puts("waveform-viewer: cannot open a public-screen window.");
        goto done;
    }
    rc = AARStart(v.handle, (const char *const *)&argv[1], 2);
    if (rc != AAR_OK) {
        printf("waveform-viewer: cannot start %s (AAR %ld).\n", argv[1], rc);
        goto done;
    }
    aar_serve_config_default(&cfg);
    cfg.flags = AAR_SERVEF_KEEP_MESSAGES | AAR_SERVEF_USE_SIGNAL | AAR_SERVEF_NO_INPUT_WINDOW;
    cfg.groups = AAR_GROUP_SERVICES;
    cfg.poll_us = 20000;
    cfg.break_mask = 0;
    cfg.hooks = &serve_hooks;
    cfg.user = &v;
    rc = aar_serve_create(v.handle, &cfg, &v.serve);
    if (rc != AAR_OK) {
        printf("waveform-viewer: cannot serve the worker (AAR %ld).\n", rc);
        (void)AARStop(v.handle);
        goto done;
    }
    v.code = SCANNING;
    statusf(&v, "Opening WAV... - Esc cancels");
    run_window(&v);

done:
    if (v.win)
        CloseWindow(v.win);
    close_worker(&v);
    if (IntuitionBase)
        CloseLibrary((struct Library *)IntuitionBase);
    if (GfxBase)
        CloseLibrary((struct Library *)GfxBase);
    if (AARBase)
        CloseLibrary(AARBase);
    return v.code;
}
