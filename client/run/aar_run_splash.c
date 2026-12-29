/* Startup window for aar-run. AARLoadFile blocks the handle owner, so a
 * separate DOS process owns the window and its timer, never the handle.
 * SPDX-License-Identifier: MIT
 */
#include <devices/timer.h>
#include <dos/dostags.h>
#include <intuition/classusr.h>
#include <intuition/imageclass.h>
#include <intuition/screens.h>

#define SPLASH_DELAY_US 500000UL
#define SPLASH_FRAME_US 50000UL
#define SPLASH_START_MS 10000UL

/* The owner publishes one word. Nonnegative values are the percentage
 * read, not a prediction of how long validation or startup will take. */
enum { SPLASH_LOADING = -1, SPLASH_VALIDATING = -2, SPLASH_STARTING = -3 };

static struct {
    struct Task *owner;
    struct Task *volatile worker;
    ULONG finished;
    BYTE bit;
    char name[256]; /* The selected profile can replace elf_path during probing. */
    ULONG name_len;
    enum aar_run_splash_mode mode;
    volatile int stop;
    volatile WORD progress;
    volatile ULONG start_ms;
} splash;

static ULONG splash_now(void)
{
    ULONG secs, micros;

    CurrentTime(&secs, &micros);
    return secs * 1000UL + micros / 1000UL;
}

struct splash_view {
    struct Window *win;
    UWORD background, text, fill;
    LONG x, y, width, height;
    LONG last_left;
};

static int splash_open(struct splash_view *view)
{
    struct Screen *screen = LockPubScreen(NULL);
    struct DrawInfo *di;
    struct Image *track;
    struct Window *win;
    struct RastPort *rp;
    LONG width, height, top, available;

    if (!screen)
        return 0;
    di = GetScreenDrawInfo(screen);
    if (!di) {
        UnlockPubScreen(NULL, screen);
        return 0;
    }
    width = di->dri_Font->tf_XSize * 40L;
    height = di->dri_Font->tf_YSize * 2L + 30;
    available = screen->Width - screen->WBorLeft - screen->WBorRight;
    top = screen->BarHeight + 1 + screen->WBorBottom;
    if (width > available)
        width = available;
    if (width < 100 || height + top > screen->Height)
        goto fail;

    view->width = width - 28;
    view->height = di->dri_Font->tf_YSize + 2;
    track = (struct Image *)NewObject(NULL, (CONST_STRPTR)FRAMEICLASS,
        IA_FrameType, FRAME_BUTTON, IA_Recessed, TRUE, IA_EdgesOnly, TRUE,
        IA_Width, view->width + 8, IA_Height, view->height + 4, TAG_DONE);
    if (!track)
        goto fail;
    win = OpenWindowTags(NULL,
        WA_PubScreen, (ULONG)screen, WA_Title, (ULONG)"aar-run",
        WA_Left, (available - width) / 2, WA_Top, (screen->Height - height - top) / 2,
        WA_InnerWidth, width, WA_InnerHeight, height,
        WA_DragBar, TRUE, WA_DepthGadget, TRUE, WA_Activate, FALSE,
        WA_SmartRefresh, TRUE, WA_NoCareRefresh, TRUE, TAG_DONE);
    if (!win) {
        DisposeObject((Object *)track);
        goto fail;
    }
    UnlockPubScreen(NULL, screen);
    view->win = win;
    view->background = di->dri_Pens[BACKGROUNDPEN];
    view->text = di->dri_Pens[TEXTPEN];
    view->fill = di->dri_Pens[FILLPEN];
    if (view->fill == view->background)
        view->fill = view->text;
    view->x = win->BorderLeft + 14;
    view->y = win->BorderTop + di->dri_Font->tf_YSize + 18;
    view->last_left = view->x;

    rp = win->RPort;
    SetFont(rp, di->dri_Font);
    SetDrMd(rp, JAM1);
    SetAPen(rp, view->background);
    RectFill(rp, win->BorderLeft, win->BorderTop,
             win->Width - win->BorderRight - 1, win->Height - win->BorderBottom - 1);
    DrawImageState(rp, track, view->x - 4, view->y - 2, IDS_NORMAL, di);
    DisposeObject((Object *)track);
    FreeScreenDrawInfo(screen, di);
    return 1;

fail:
    FreeScreenDrawInfo(screen, di);
    UnlockPubScreen(NULL, screen);
    return 0;
}

static void splash_label(const struct splash_view *view, int progress)
{
    struct RastPort *rp = view->win->RPort;
    struct TextExtent extent;
    CONST_STRPTR prefix = (CONST_STRPTR)(progress == SPLASH_STARTING ? "Starting " :
                                        progress == SPLASH_VALIDATING ? "Validating " : "Loading ");
    ULONG len = strlen((const char *)prefix);
    LONG y = view->win->BorderTop + 8;
    char suffix[] = "... 100%";
    ULONG end = 3, n = 0;
    LONG room;

    if (progress >= 0) {
        end = 4;
        if (progress == 100)
            suffix[end++] = '1';
        if (progress >= 10)
            suffix[end++] = '0' + progress / 10 % 10;
        suffix[end++] = '0' + progress % 10;
        suffix[end++] = '%';
    }
    room = view->width - TextLength(rp, prefix, len) - TextLength(rp, (CONST_STRPTR)suffix, end);

    SetAPen(rp, view->background);
    RectFill(rp, view->x, y, view->x + view->width - 1, y + rp->TxHeight - 1);
    SetAPen(rp, view->text);
    if (room > 0) {
        n = TextFit(rp, (CONST_STRPTR)splash.name, splash.name_len, &extent,
                    NULL, 1, room, rp->TxHeight);
        if (n)
            room -= extent.te_Width;
    }
    Move(rp, view->x + (room > 0 ? room / 2 : 0), y + rp->TxBaseline);
    Text(rp, prefix, len);
    if (n)
        Text(rp, (CONST_STRPTR)splash.name, n);
    if (room >= 0)
        Text(rp, (CONST_STRPTR)suffix, end);
}

static void splash_frame(struct splash_view *view, unsigned frame)
{
    struct RastPort *rp = view->win->RPort;
    LONG block = view->width / 4;
    LONG left = view->x + (view->width - block) * (LONG)(frame <= 24 ? frame : 48 - frame) / 24;
    LONG bottom = view->y + view->height - 1;

    /* Leave the recessed frame alone and erase only the trailing strip. */
    SetAPen(rp, view->background);
    if (left > view->last_left)
        RectFill(rp, view->last_left, view->y, left - 1, bottom);
    else if (left < view->last_left)
        RectFill(rp, left + block, view->y, view->last_left + block - 1, bottom);
    view->last_left = left;
    SetAPen(rp, view->fill);
    RectFill(rp, left, view->y, left + block - 1, bottom);
}

static void splash_draw(struct splash_view *view, int progress, int previous, unsigned frame)
{
    struct RastPort *rp = view->win->RPort;
    LONG bottom = view->y + view->height - 1;

    if (progress >= 0 && progress == previous)
        return;
    WaitTOF();
    if (progress != previous)
        splash_label(view, progress);
    if ((progress < 0) != (previous < 0)) {
        SetAPen(rp, view->background);
        RectFill(rp, view->x, view->y, view->x + view->width - 1, bottom);
        view->last_left = view->x;
    }
    if (progress < 0) {
        splash_frame(view, frame);
    } else {
        LONG width = view->width * progress / 100;
        if (width) {
            SetAPen(rp, view->fill);
            RectFill(rp, view->x, view->y, view->x + width - 1, bottom);
        }
    }
}

/* A stop wakes even the initial half-second wait. Never leave timer I/O
 * outstanding when returning the process's stack to DOS. */
static void splash_wait(struct timerequest *timer, ULONG micros)
{
    struct IORequest *io = &timer->tr_node;
    ULONG mask = 1UL << io->io_Message.mn_ReplyPort->mp_SigBit;

    timer->tr_time.tv_secs = 0;
    timer->tr_time.tv_micro = micros;
    io->io_Command = TR_ADDREQUEST;
    SendIO(io);
    while (!CheckIO(io)) {
        if (Wait(mask | SIGBREAKF_CTRL_C) & SIGBREAKF_CTRL_C) {
            splash.stop = 1;
            AbortIO(io);
            break;
        }
    }
    WaitIO(io);
}

static void splash_entry(void)
{
    struct MsgPort *port = CreateMsgPort();
    struct timerequest timer = {0};
    struct splash_view view = {0};
    int previous = -4;
    unsigned frame = 0;

    splash.worker = FindTask(NULL);
    if (port) {
        timer.tr_node.io_Message.mn_ReplyPort = port;
        timer.tr_node.io_Message.mn_Length = sizeof(timer);
        if (!OpenDevice((CONST_STRPTR)TIMERNAME, UNIT_MICROHZ, &timer.tr_node, 0)) {
            if (!splash.stop && splash.mode == AAR_RUN_SPLASH_AUTO)
                splash_wait(&timer, SPLASH_DELAY_US);
            while (!splash.stop) {
                int progress = splash.progress;

                if (progress == SPLASH_STARTING && splash_now() - splash.start_ms >= SPLASH_START_MS)
                    break;
                if (!view.win && !splash_open(&view))
                    break;
                /* After one full frame the file is in memory. The platform
                 * can still be checking and mapping it for several seconds. */
                if (progress == 100 && (previous == 100 || previous == SPLASH_VALIDATING))
                    progress = SPLASH_VALIDATING;
                splash_draw(&view, progress, previous, frame);
                previous = progress;
                frame = (frame + 1) % 48;
                if (!splash.stop)
                    splash_wait(&timer, SPLASH_FRAME_US);
            }
            if (view.win)
                CloseWindow(view.win);
            CloseDevice(&timer.tr_node);
        }
        DeleteMsgPort(port);
    }
    /* As in the file requester, return to DOS before the launcher can
     * unload the code. A timeout may have beaten the owner's stop. */
    Forbid();
    splash.worker = NULL;
    Signal(splash.owner, splash.finished);
}

static void splash_begin(enum aar_run_splash_mode mode, const char *name)
{
    const struct TagItem tags[] = {
        { NP_Entry, (ULONG)splash_entry }, { NP_Name, (ULONG)"aar-run startup" },
        { NP_Input, 0 }, { NP_Output, 0 }, { NP_WindowPtr, (ULONG)-1 },
        { NP_CurrentDir, 0 }, { NP_HomeDir, 0 }, { NP_CopyVars, FALSE },
        { NP_StackSize, 16384 }, { TAG_DONE, 0 }
    };
    BYTE bit;

    if (mode == AAR_RUN_SPLASH_OFF)
        return;
    bit = AllocSignal(-1);
    if (bit < 0)
        return;
    splash.owner = FindTask(NULL);
    splash.finished = 1UL << bit;
    splash.mode = mode;
    splash.progress = SPLASH_LOADING;
    splash.bit = bit;
    splash.name_len = strlen(name);
    memcpy(splash.name, name, splash.name_len + 1);
    if (!CreateNewProc(tags)) {
        FreeSignal(bit);
        splash.finished = 0;
    }
}

static void splash_progress(APTR user, ULONG bytes_read, ULONG total_bytes)
{
    (void)user;
    splash.progress = aar_run_load_percent(bytes_read, total_bytes);
}

static void splash_starting(void)
{
    if (splash.finished) {
        splash.start_ms = splash_now();
        splash.progress = SPLASH_STARTING;
    }
}

/* The first interaction must not overtake an in-flight OpenWindow. */
static void splash_dismiss(APTR user)
{
    (void)user;
    if (!splash.finished)
        return;
    Forbid();
    splash.stop = 1;
    if (splash.worker)
        Signal(splash.worker, SIGBREAKF_CTRL_C);
    Permit();
    Wait(splash.finished);
    FreeSignal(splash.bit);
    splash.finished = 0;
}
