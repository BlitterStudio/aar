/* Save an expansion produced by the AAR worker from an Amiga window. */
/* SPDX-License-Identifier: MIT */
#include <devices/inputevent.h>
#include <dos/dos.h>
#include <exec/tasks.h>
#include <graphics/gfxbase.h>
#include <intuition/intuition.h>
#include <intuition/screens.h>
#include <proto/aar.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <proto/graphics.h>
#include <proto/intuition.h>
#include <libraries/aar_serve.h>

#include "protocol.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

struct Library *AARBase;
struct GfxBase *GfxBase;
struct IntuitionBase *IntuitionBase;

_Static_assert(EXP_MSG_BYTES == AAR_MSG_BYTES, "expander message size");

enum { EXPANDING = -1, CLOSE_WINDOW = 1, BREAK_KEY = 2, ESCAPE_KEY = 4 };
enum { DISK_BATCH = 256 * 1024 };

struct expander {
    struct Window *win;
    AARHandle *handle;
    aar_serve *serve;
    const char *input, *output;
    BPTR file;
    int created, code, dirty, claim_lost;
    UWORD background, foreground, bar;
    uint64_t started_us, finished_us;
    char status[96];

    struct AARSharedMap map;
    int mapped, got_end, released;
    LONG result;
    uint32_t granule, token, total, ready, written;
};

static void statusf(struct expander *v, const char *format, ...)
{
    va_list ap;
    va_start(ap, format);
    vsnprintf(v->status, sizeof v->status, format, ap);
    va_end(ap);
    v->dirty = 1;
}

static uint64_t clock_us(void)
{
    ULONG seconds, micros;
    CurrentTime(&seconds, &micros);
    return (uint64_t)seconds * 1000000u + micros;
}

static uint64_t elapsed_us(const struct expander *v)
{
    uint64_t now = clock_us();
    return now >= v->started_us ? now - v->started_us : 0;
}

static struct Window *open_window(struct expander *v)
{
    struct Screen *screen = LockPubScreen(NULL);
    if (!screen)
        return NULL;
    LONG top = screen->BarHeight + 1L;
    LONG width = screen->Width < 560 ? screen->Width : 560;
    LONG height = screen->Height - top;
    if (height > 104)
        height = 104;
    struct Window *win = OpenWindowTags(NULL,
        WA_PubScreen, (ULONG)screen, WA_Title, (ULONG)"AAR Expander",
        WA_Top, top, WA_Width, width, WA_Height, height,
        WA_MinWidth, width < 240 ? width : 240L, WA_MinHeight, height < 96 ? height : 96L,
        WA_MaxWidth, ~0UL, WA_MaxHeight, ~0UL,
        WA_CloseGadget, TRUE, WA_DragBar, TRUE, WA_DepthGadget, TRUE,
        WA_SizeGadget, TRUE, WA_SizeBRight, TRUE, WA_SimpleRefresh, TRUE, WA_Activate, TRUE,
        WA_IDCMP, IDCMP_CLOSEWINDOW | IDCMP_RAWKEY | IDCMP_NEWSIZE | IDCMP_REFRESHWINDOW,
        TAG_DONE);
    v->foreground = v->bar = 1;
    struct DrawInfo *info = GetScreenDrawInfo(screen);
    if (info) {
        v->background = info->dri_Pens[BACKGROUNDPEN];
        v->foreground = info->dri_Pens[TEXTPEN];
        v->bar = info->dri_Pens[FILLPEN];
        FreeScreenDrawInfo(screen, info);
    }
    UnlockPubScreen(NULL, screen);
    return win;
}

static void draw_line(struct RastPort *rp, const char *text, LONG x, LONG y, LONG width)
{
    struct TextExtent extent;
    ULONG count = TextFit(rp, (CONST_STRPTR)text, strlen(text), &extent, NULL,
                          1, width, rp->TxHeight);
    if (count) {
        Move(rp, x, y + rp->TxBaseline);
        Text(rp, (CONST_STRPTR)text, count);
    }
}

static void draw_view(const struct expander *v)
{
    struct Window *win = v->win;
    struct RastPort *rp = win->RPort;
    LONG left = win->BorderLeft, right = win->Width - win->BorderRight - 1L;
    LONG top = win->BorderTop, bottom = win->Height - win->BorderBottom - 1L;
    LONG row = rp->TxHeight + 2L;
    char line[AAR_PATH_MAX + 10];

    if (right < left || bottom < top)
        return;
    SetDrMd(rp, JAM1);
    SetAPen(rp, v->background);
    RectFill(rp, left, top, right, bottom);
    left += 6;
    right -= 6;
    top += 4;
    LONG width = right - left + 1L;
    if (width <= 0 || top + 4 * row > bottom)
        return;

    SetAPen(rp, v->foreground);
    snprintf(line, sizeof line, "Input: %s", v->input);
    draw_line(rp, line, left, top, width);
    top += row;
    snprintf(line, sizeof line, "Output: %s", v->output);
    draw_line(rp, line, left, top, width);
    top += row;
    draw_line(rp, v->status, left, top, width);
    top += row;
    if (!v->token)
        return;

    uint64_t ms = (v->file ? elapsed_us(v) : v->finished_us) / 1000u;
    uint32_t rate = (uint32_t)((uint64_t)v->written * 1000u / (ms ? ms : 1u) / 1024u);
    snprintf(line, sizeof line, "%" PRIu32 "/%" PRIu32 " bytes  %" PRIu32 " KiB/s",
             v->written, v->total, rate);
    draw_line(rp, line, left, top, width);
    top += row;
    if (width < 3 || top + 7 > bottom)
        return;
    Move(rp, left, top);
    Draw(rp, right, top);
    Draw(rp, right, top + 7);
    Draw(rp, left, top + 7);
    Draw(rp, left, top);
    LONG fill = !v->total ? width - 2 : (LONG)((uint64_t)v->written * (width - 2) / v->total);
    if (fill) {
        SetAPen(rp, v->bar);
        RectFill(rp, left + 1, top + 1, left + fill, top + 6);
    }
}

static unsigned window_actions(struct expander *v)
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
                if (msg->Code == 0x45)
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

static void lose_claim(struct expander *v)
{
    v->mapped = 0;
    v->claim_lost = 1;
    v->code = EXP_FAILED;
    statusf(v, "Lost the AAR claim.");
}

static int unmap_output(struct expander *v)
{
    if (!v->mapped)
        return 1;
    v->mapped = 0;
    LONG rc = AARSharedUnmap(v->handle, &v->map);
    if (rc == AAR_E_STALE)
        lose_claim(v);
    else if (rc != AAR_OK) {
        v->code = EXP_FAILED;
        statusf(v, "Cannot unmap output (AAR %ld).", rc);
    }
    return rc == AAR_OK;
}

static void stop_worker(struct expander *v)
{
    unmap_output(v);
    if (!v->claim_lost)
        aar_serve_stop(v->serve);
}

static void serving_failed(APTR user, ULONG why)
{
    struct expander *v = user;
    if (v->code == EXPANDING) {
        v->code = EXP_FAILED;
        statusf(v, "AAR service failed (reason %lu).", why);
        stop_worker(v);
    }
}

static const aar_serve_hooks serve_hooks = {
    .size = sizeof(aar_serve_hooks), .stop_wanted = serving_failed,
};

static void operation_failed(struct expander *v, const char *op, LONG rc)
{
    if (rc == AAR_E_STALE) {
        lose_claim(v);
        return;
    }
    v->code = EXP_FAILED;
    statusf(v, "%s (AAR %ld).", op, rc);
    stop_worker(v);
}

static void protocol_failed(struct expander *v, const char *kind)
{
    v->code = EXP_FAILED;
    statusf(v, "Invalid %s from worker.", kind);
    stop_worker(v);
}

static int worker_running(struct expander *v)
{
    AARStatusInfo st = { .size = offsetof(AARStatusInfo, exit_code) };
    LONG rc = AARStatus(v->handle, &st);
    if (rc != AAR_OK) {
        operation_failed(v, "Cannot check worker status", rc);
        return 0;
    }
    return st.state == AAR_STATE_RUNNING && st.end_reason == AAR_END_NONE;
}

static int output_available(struct expander *v)
{
    BPTR lock = Lock((CONST_STRPTR)v->output, ACCESS_READ);
    if (lock) {
        UnLock(lock);
        v->code = EXP_INPUT;
        statusf(v, "Output already exists.");
        return 0;
    }
    LONG rc = IoErr();
    if (rc != ERROR_OBJECT_NOT_FOUND) {
        v->code = EXP_FAILED;
        statusf(v, "Cannot check output path (DOS %ld).", rc);
        return 0;
    }
    return 1;
}

static int open_output(struct expander *v)
{
    if (!output_available(v))
        return 0;
    v->file = Open((CONST_STRPTR)v->output, MODE_NEWFILE);
    if (!v->file) {
        v->code = EXP_FAILED;
        statusf(v, "Cannot create output (DOS %ld).", IoErr());
        return 0;
    }
    v->created = 1;
    return 1;
}

static void discard_output(struct expander *v)
{
    if (v->file) {
        (void)Close(v->file);
        v->file = 0;
    }
    if (v->created && !DeleteFile((CONST_STRPTR)v->output)) {
        v->code = EXP_FAILED;
        statusf(v, "Cannot remove partial output (DOS %ld).", IoErr());
    }
    v->created = 0;
}

static void accept_message(struct expander *v, const uint8_t *msg, int live)
{
    uint32_t kind = exp_get(msg, 1), token = exp_get(msg, 2), value = exp_get(msg, 3);
    if (!exp_valid(msg) || v->got_end) {
        protocol_failed(v, "expander message");
        return;
    }
    if (kind == EXP_MAP) {
        if (v->token || !token || value > EXP_MAX_BYTES) {
            protocol_failed(v, "MAP message");
            return;
        }
        if (!live)
            return;
        ULONG bytes = v->granule + value;
        v->map.size = sizeof v->map;
        LONG rc = AARSharedMap(v->handle, token, bytes, 0, &v->map);
        if (rc != AAR_OK) {
            operation_failed(v, "Cannot map output", rc);
            return;
        }
        v->mapped = 1;
        if (!v->map.base || ((uintptr_t)v->map.base & 3u) || v->map.bytes != bytes ||
            v->map.haddr != token || v->map.granule != v->granule) {
            protocol_failed(v, "MAP range");
            return;
        }
        if (!open_output(v)) {
            stop_worker(v);
            return;
        }
        v->token = token;
        v->total = value;
        statusf(v, "Saving output... - Esc cancels");
    } else if (kind == EXP_END) {
        if (!live && token && !v->token)
            return; /* No mapping was made for a worker that already ended. */
        if (token != v->token || (value && value <= INT32_MAX) || (!token && !value)) {
            protocol_failed(v, "END message");
            return;
        }
        v->got_end = 1;
        v->result = (int32_t)value;
    } else {
        protocol_failed(v, "expander message kind");
    }
}

static void service_messages(struct expander *v, int live)
{
    AARMessage msg;
    while (v->code == EXPANDING) {
        LONG rc = AARGetMessage(v->handle, &msg);
        if (rc == AAR_E_BUSY)
            break;
        if (rc != AAR_OK) {
            operation_failed(v, "Cannot receive worker message", rc);
            return;
        }
        accept_message(v, msg.bytes, live);
    }
}

static int write_batch(struct expander *v)
{
    LONG rc = AARSharedAcquire(v->handle, &v->map, 0, sizeof(uint32_t));
    if (rc != AAR_OK) {
        operation_failed(v, "Cannot acquire progress", rc);
        return 0;
    }
    uint32_t ready = aar_get_be32(v->map.base);
    __atomic_signal_fence(__ATOMIC_ACQUIRE);
    if (ready < v->ready || ready > v->total || (v->got_end && ready != v->total)) {
        protocol_failed(v, "progress count");
        return 0;
    }
    v->ready = ready;
    if (ready > v->written) {
        ULONG offset = v->granule + v->written;
        ULONG count = ready - v->written;
        /* Bound disk work per wake so the window can still take Quit. */
        if (count > DISK_BATCH)
            count = DISK_BATCH;
        rc = AARSharedAcquire(v->handle, &v->map, offset, count);
        if (rc != AAR_OK) {
            operation_failed(v, "Cannot acquire output", rc);
            return 0;
        }
        const uint8_t *data = (const uint8_t *)v->map.base + offset;
        while (count) {
            LONG n = Write(v->file, (APTR)data, (LONG)count);
            if (n <= 0) {
                v->code = EXP_FAILED;
                statusf(v, "Cannot write output (DOS %ld).", IoErr());
                stop_worker(v);
                return 0;
            }
            v->written += (uint32_t)n;
            data += n;
            count -= (ULONG)n;
        }
        v->dirty = 1;
    }
    if (v->file && v->written == v->total) {
        BPTR file = v->file;
        v->file = 0;
        if (!Close(file)) {
            v->code = EXP_FAILED;
            statusf(v, "Cannot close output (DOS %ld).", IoErr());
            stop_worker(v);
            return 0;
        }
        v->finished_us = elapsed_us(v);
    }
    return 1;
}

static void advance_output(struct expander *v)
{
    if (v->mapped && v->result == AAR_OK && !write_batch(v))
        return;
    if (!v->token || !v->got_end || v->released || (v->result == AAR_OK && v->file))
        return;
    if (!unmap_output(v)) {
        stop_worker(v);
        return;
    }
    AARMessage msg;
    exp_message(msg.bytes, EXP_RELEASE, v->token, 0);
    LONG rc = AARSendMessage(v->handle, &msg);
    if (rc == AAR_E_BUSY)
        return;
    if (rc != AAR_OK) {
        operation_failed(v, "Cannot release worker buffer", rc);
        return;
    }
    v->released = 1;
    if (v->result == AAR_OK) {
        uint64_t ms = v->finished_us / 1000u;
        statusf(v, "Expanded %" PRIu32 " bytes in %" PRIu32 ".%03" PRIu32 " s",
                v->written, (uint32_t)(ms / 1000u), (uint32_t)(ms % 1000u));
    }
}

static void show_worker_result(struct expander *v, LONG step)
{
    if (!unmap_output(v) || v->code != EXPANDING)
        return;
    v->code = EXP_FAILED;
    if (step == AAR_SERVE_LOST) {
        lose_claim(v);
        return;
    }
    struct aar_serve_result res = { .size = sizeof res };
    LONG rc = aar_serve_result(v->serve, &res);
    if (rc == AAR_E_STALE)
        lose_claim(v);
    else if (rc != AAR_OK)
        statusf(v, "Cannot read worker result (AAR %ld).", rc);
    else if ((res.flags & AAR_SERVE_R_FAULTED) || res.end_reason == AAR_END_USER_FAULT)
        statusf(v, "Worker faulted (class %lu).", res.status.fault_class);
    else if (res.end_reason != AAR_END_EXIT)
        statusf(v, "Worker stopped unexpectedly (reason %lu).", res.end_reason);
    else if (v->got_end && v->result != AAR_OK) {
        if (!v->token && v->result == AAR_E_INVAL)
            statusf(v, "Invalid gzip or zlib input (AAR %ld).", v->result);
        else if (!v->token && v->result == AAR_E_NOENT)
            statusf(v, "Input not found (AAR %ld).", v->result);
        else if (!v->token && v->result == AAR_E_NOSYS)
            statusf(v, "Required worker service unavailable (AAR %ld).", v->result);
        else
            statusf(v, "Worker could not expand or share output (AAR %ld).", v->result);
    } else if (res.exit_code != 0)
        statusf(v, "Worker failed (exit %ld).", res.exit_code);
    else if (!v->released)
        statusf(v, "Worker exited before completing the handoff.");
    else
        v->code = 0;
}

static void close_worker(struct expander *v)
{
    unmap_output(v);
    if (v->serve) {
        aar_serve_destroy(v->serve);
        v->serve = NULL;
    }
    if (v->handle) {
        (void)AARClose(v->handle);
        v->handle = NULL;
    }
}

static void run_window(struct expander *v)
{
    draw_view(v);
    v->dirty = 0;
    while (v->win || v->serve) {
        ULONG window_mask = v->win ? 1UL << v->win->UserPort->mp_SigBit : 0;
        ULONG serve_mask = v->serve ? aar_serve_sigmask(v->serve) : 0;
        ULONG signals = Wait(window_mask | serve_mask | SIGBREAKF_CTRL_C);
        unsigned actions = (signals & window_mask) ? window_actions(v) : 0;
        int active = v->code == EXPANDING && !v->released;
        int ctrl_c = (signals & SIGBREAKF_CTRL_C) || (actions & BREAK_KEY);
        int close = (actions & CLOSE_WINDOW) || ctrl_c || (active && (actions & ESCAPE_KEY));
        if (active && close) {
            v->code = EXP_CANCELLED;
            statusf(v, "Expansion cancelled.");
            stop_worker(v);
        }
        if (close && v->win) {
            CloseWindow(v->win);
            v->win = NULL;
        }
        if (v->serve) {
            LONG step = v->claim_lost ? AAR_SERVE_LOST : aar_serve_step(v->serve, signals);
            if (v->code == EXPANDING && step != AAR_SERVE_LOST) {
                int live = step == AAR_SERVE_CONTINUE && worker_running(v);
                if (!live)
                    unmap_output(v);
                service_messages(v, live);
                if (live && v->code == EXPANDING)
                    advance_output(v);
            }
            if (step != AAR_SERVE_CONTINUE || v->claim_lost) {
                show_worker_result(v, step);
                close_worker(v);
                if (v->code != 0)
                    discard_output(v);
            }
        }
        if (v->win && v->dirty) {
            draw_view(v);
            v->dirty = 0;
        }
    }
}

static int relative_path(const char *path)
{
    size_t len = strlen(path);
    return len && len <= AAR_PATH_MAX && path[0] != '/' && path[len - 1] != '/' &&
           !strchr(path, ':');
}

static int default_output(const char *input, char *out)
{
    size_t len = strlen(input), suffix = 0;
    if (len >= 2 && (input[len - 1] == 'z' || input[len - 1] == 'Z')) {
        if (input[len - 2] == '.')
            suffix = 2;
        else if (len >= 3 && input[len - 3] == '.' &&
                 (input[len - 2] == 'g' || input[len - 2] == 'G'))
            suffix = 3;
    }
    if (!suffix || len == suffix || input[len - suffix - 1] == '/')
        return 0;
    memcpy(out, input, len - suffix);
    out[len - suffix] = '\0';
    return 1;
}

int main(int argc, char **argv)
{
    static struct expander v;
    char out[AAR_PATH_MAX + 1];
    if ((argc != 3 && argc != 4) || !relative_path(argv[1]) || !relative_path(argv[2]) ||
        (argc == 4 ? !relative_path(argv[3]) : !default_output(argv[2], out))) {
        fputs("Usage: expander expander-worker.elf INPUT [OUTPUT] (relative paths; omit OUTPUT only for .gz or .z)\n",
              stderr);
        return EXP_INPUT;
    }
    v.input = argv[2];
    v.output = argc == 4 ? argv[3] : out;
    v.code = EXP_FAILED;
    if (!output_available(&v))
        goto done;

    struct Task *task = FindTask(NULL);
    if ((uintptr_t)task->tc_SPUpper - (uintptr_t)task->tc_SPLower < AAR_SERVE_MIN_STACK) {
        statusf(&v, "Run Stack 32768 first.");
        goto done;
    }
    AARBase = OpenLibrary((CONST_STRPTR)AAR_LIB_NAME, AAR_LIB_VERSION);
    GfxBase = (struct GfxBase *)OpenLibrary((CONST_STRPTR)"graphics.library", 39);
    IntuitionBase = (struct IntuitionBase *)OpenLibrary((CONST_STRPTR)"intuition.library", 39);
    if (!AARBase || !GfxBase || !IntuitionBase) {
        statusf(&v, "Requires aar.library, graphics and Intuition.");
        goto done;
    }
    AARInfo info = { .size = sizeof info };
    LONG rc = AARQuery(&info);
    if (rc != AAR_OK) {
        statusf(&v, "Cannot query AAR (AAR %ld).", rc);
        goto done;
    }
    v.granule = info.shared_granule;
    if (v.granule < 64 || (v.granule & (v.granule - 1u)) || v.granule > UINT32_MAX - EXP_MAX_BYTES) {
        statusf(&v, "Invalid AAR shared granule.");
        goto done;
    }
    ULONG reason = 0;
    rc = AAROpen(&v.handle, NULL, &reason);
    if (rc != AAR_OK) {
        statusf(&v, "Cannot claim AAR (%ld, reason %lu).", rc, reason);
        goto done;
    }
    ULONG mib = (EXP_MAX_BYTES + (uint64_t)v.granule + EXP_MIB - 1) / EXP_MIB;
    if (info.shared_max_mib && mib > info.shared_max_mib)
        mib = info.shared_max_mib;
    const struct TagItem tags[] = { { AAR_TAG_SHARED_MIB, mib }, { TAG_DONE, 0 } };
    rc = AARSetTagList(v.handle, tags);
    if (rc != AAR_OK) {
        statusf(&v, "Cannot configure shared memory (AAR %ld).", rc);
        goto done;
    }
    rc = AARLoadFile(v.handle, argv[1]);
    if (rc != AAR_OK) {
        if (rc == AAR_E_IO && (SetSignal(0, SIGBREAKF_CTRL_C) & SIGBREAKF_CTRL_C)) {
            v.code = EXP_CANCELLED;
            statusf(&v, "Expansion cancelled.");
        } else {
            statusf(&v, "Cannot load worker (AAR %ld).", rc);
        }
        goto done;
    }
    v.win = open_window(&v);
    if (!v.win) {
        statusf(&v, "Cannot open a public-screen window.");
        goto done;
    }
    const char *args[] = { argv[1], argv[2] };
    rc = AARStart(v.handle, args, 2);
    if (rc != AAR_OK) {
        statusf(&v, "Cannot start worker (AAR %ld).", rc);
        goto done;
    }
    aar_serve_config cfg;
    aar_serve_config_default(&cfg);
    cfg.flags = AAR_SERVEF_KEEP_MESSAGES | AAR_SERVEF_USE_SIGNAL | AAR_SERVEF_NO_INPUT_WINDOW;
    cfg.groups = AAR_GROUP_SERVICES;
    cfg.poll_us = 20000;
    cfg.break_mask = 0;
    cfg.hooks = &serve_hooks;
    cfg.user = &v;
    rc = aar_serve_create(v.handle, &cfg, &v.serve);
    if (rc != AAR_OK) {
        statusf(&v, "Cannot serve worker (AAR %ld).", rc);
        (void)AARStop(v.handle);
        goto done;
    }
    v.started_us = clock_us();
    v.code = EXPANDING;
    statusf(&v, "Reading and decompressing... - Esc cancels");
    run_window(&v);

done:
    if (v.win)
        CloseWindow(v.win);
    close_worker(&v);
    if (v.code != 0)
        fprintf(stderr, "expander: %s\n", v.status);
    if (IntuitionBase)
        CloseLibrary((struct Library *)IntuitionBase);
    if (GfxBase)
        CloseLibrary((struct Library *)GfxBase);
    if (AARBase)
        CloseLibrary(AARBase);
    return v.code;
}
