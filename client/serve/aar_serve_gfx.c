/*
 * aar_serve: the display backend (a Picasso96 screen, two screen buffers or a
 * panned tall screen, or a surface of its own shown in a window or scaled to
 * the screen; the palette, input window, pointer, title, modes and native menus).
 *
 * This file is part of aar_serve.c, which includes it after the services of the
 * loop and before the public calls; it is not compiled alone. State lives in the
 * instance (struct aar_serve in aar_serve_priv.h).
 *
 * Copyright (C) 2024-2026, Dimitris Panokostas / BlitterStudio
 * SPDX-License-Identifier: MIT
 */

static unsigned char *bitmap_pixels(struct aar_serve *s, struct BitMap *bm,
                                    ULONG *pitch)
{
    unsigned char *mem;

    if (!bm)
        return NULL;
    mem = (unsigned char *)(uintptr_t)X_P96_BITMAP_ATTR(s, bm, P96BMA_MEMORY);
    *pitch = (ULONG)X_P96_BITMAP_ATTR(s, bm, P96BMA_BYTESPERROW);
    if (!*pitch)
        *pitch = bm->BytesPerRow;
    return mem ? mem : bm->Planes[0];
}

static int bitmap_token(struct aar_serve *s, struct BitMap *bm, ULONG *token,
                        ULONG *pitch)
{
    unsigned char *mem = bitmap_pixels(s, bm, pitch);
    ULONG rows = bm && bm->Rows ? bm->Rows : 1u;

    return mem && *pitch && *pitch <= UINT32_MAX / rows && claim_live(s) &&
           claim_note(s, X_AAR_SHARED_TOKEN(s->handle, mem, *pitch * rows, token)) ==
               AAR_OK;
}

/* Find the pages in the mapped bitmap, then ask the platform to name each
 * span. A token need not be an address or a byte offset. */
static int pan_tokens(struct aar_serve *s, struct BitMap *bm, ULONG rows,
                      ULONG pages, ULONG *token, ULONG *pitch)
{
    unsigned char *mem = bitmap_pixels(s, bm, pitch);
    ULONG total_rows = rows * pages;
    ULONG page_bytes, i;

    if (!mem || !*pitch || bm->Rows < total_rows ||
        *pitch > UINT32_MAX / total_rows || !claim_live(s))
        return 0;
    page_bytes = *pitch * rows;
    for (i = 0; i < pages; i++) {
        if (claim_note(s, X_AAR_SHARED_TOKEN(s->handle, mem + i * page_bytes,
                                            page_bytes, &token[i])) != AAR_OK || !token[i])
            return 0;
    }
    return 1;
}

/* Only SafeMessage has a reply port: DisplayMessage is not used. Every
 * successful ChangeScreenBuffer contributes one reply before teardown. */
static void flip_reap_safe_messages(struct aar_serve *s)
{
    while (s->gfx.safe_port && X_GET_MSG(s->gfx.safe_port))
        s->gfx.safe_pending = aar_serve_screen_safe_completed(s->gfx.safe_pending);
}

static void flip_wait_safe_messages(struct aar_serve *s)
{
    while (s->gfx.safe_pending != 0) {
        X_WAIT_PORT(s->gfx.safe_port);
        flip_reap_safe_messages(s);
    }
}

/* ---- Windows, the pointer, the title ------------------------------------------------------ */

/* The window that shows or takes the input of the display: the display window
 * of a window display, else the backdrop input window. */
static struct Window *display_window(const struct aar_serve *s)
{
    return s->gfx.win ? s->gfx.win : s->gfx.input_win;
}

/* The drawing area of a display with a surface of its own: the inner area of
 * its window, or the whole screen. */
static struct RastPort *inner_area(const struct aar_serve *s, uint32_t *ox,
                                   uint32_t *oy, uint32_t *iw, uint32_t *ih)
{
    struct Window *win = display_window(s);

    *ox = *oy = *iw = *ih = 0;
    if (win && win->RPort) {
        int32_t w = (int32_t)win->Width - win->BorderLeft - win->BorderRight;
        int32_t h = (int32_t)win->Height - win->BorderTop - win->BorderBottom;

        *ox = (uint32_t)win->BorderLeft;
        *oy = (uint32_t)win->BorderTop;
        *iw = w > 0 ? (uint32_t)w : 0u;
        *ih = h > 0 ? (uint32_t)h : 0u;
        return win->RPort;
    }
    if (s->gfx.screen) {
        *iw = (uint32_t)s->gfx.screen->Width;
        *ih = (uint32_t)s->gfx.screen->Height;
        return &s->gfx.screen->RastPort;
    }
    return NULL;
}

/* Where a scaled surface is drawn. The next flip clears the area first. */
static void update_fit(struct aar_serve *s)
{
    uint32_t ox, oy, iw, ih;

    s->gfx.fit_w = 0;
    s->gfx.shown_w = 0;
    if (!s->gfx.scaled || !inner_area(s, &ox, &oy, &iw, &ih) || !iw || !ih)
        return;
    aar_serve_fit_rect(s->gfx.surf_w, s->gfx.surf_h, iw, ih, &s->gfx.fit_x,
                       &s->gfx.fit_y, &s->gfx.fit_w, &s->gfx.fit_h);
}

static void clear_inner(struct aar_serve *s)
{
    uint32_t ox, oy, iw, ih;
    struct RastPort *rp = inner_area(s, &ox, &oy, &iw, &ih);

    if (rp && iw && ih)
        X_P96_RECT_FILL(s, rp, ox, oy, ox + iw - 1u, oy + ih - 1u, 0UL);
}

/* The scaled rows are made and written a strip at a time. */
#define AAR_SERVE_STRIP_ROWS 16u

static void write_scaled(struct aar_serve *s, const struct RenderInfo *ri,
                         struct RastPort *rp, uint32_t dx, uint32_t dy,
                         uint32_t dw, uint32_t dh)
{
    uint32_t bpp = s->gfx.surf_bpp, row = dw * bpp, y;
    struct RenderInfo out;

    if (row == 0 || row > 32767u)
        return;
    /* Not cybergraphics.library ScalePixelArray: it takes RECTFMT_RGB, RGBA, ARGB
     * (alpha first) and GREY8 only, none of them the B, G, R, A byte order of a
     * BGRA8888 surface, and the RGB565 and CLUT8 surfaces have no format at all. A
     * conversion of the whole frame first would cost as much as scaling it here. */
    if (s->gfx.strip_bytes < row * AAR_SERVE_STRIP_ROWS) {
        if (s->gfx.strip)
            X_FREE_MEM(s->gfx.strip, s->gfx.strip_bytes);
        s->gfx.strip_bytes = 0;
        s->gfx.strip = X_ALLOC_MEM(row * AAR_SERVE_STRIP_ROWS, MEMF_PUBLIC);
        if (!s->gfx.strip) {
            launcher_say(s, "no memory to scale the display");
            return;
        }
        s->gfx.strip_bytes = row * AAR_SERVE_STRIP_ROWS;
    }
    out.Memory = s->gfx.strip;
    out.BytesPerRow = (WORD)row;
    out.pad = 0;
    out.RGBFormat = (RGBFTYPE)s->gfx.surf_rgb;
    for (y = 0; y < dh; y += AAR_SERVE_STRIP_ROWS) {
        uint32_t n = dh - y < AAR_SERVE_STRIP_ROWS ? dh - y : AAR_SERVE_STRIP_ROWS;

        aar_serve_scale_nn((const uint8_t *)ri->Memory, (uint32_t)(UWORD)ri->BytesPerRow,
                           s->gfx.surf_w, s->gfx.surf_h, s->gfx.strip, row, dw, dh,
                           bpp, y, n);
        X_P96_WRITE_PIXEL_ARRAY(s, &out, 0, 0, rp, dx, dy + y, dw, n);
    }
}

/* A scaled display on a screen of its own: offer the platform the rectangle of
 * the screen's bitmap the surface fills, so it can draw the frames there
 * itself. The screen has the surface's pixel format. Accepted, the area
 * around it is cleared now: the platform draws only the rectangle. */
static void name_scale_target(struct aar_serve *s)
{
    ULONG pitch = 0;
    uint32_t ox, oy, iw, ih;
    unsigned char *mem;

    if (s->gfx.win || !s->gfx.screen || !s->gfx.surf_handle || !s->surfaces->scale_target ||
        !s->gfx.fit_w || !s->gfx.fit_h || !inner_area(s, &ox, &oy, &iw, &ih))
        return;
    mem = bitmap_pixels(s, s->gfx.screen->RastPort.BitMap, &pitch);
    if (!mem || !pitch)
        return;
    if (s->surfaces->scale_target(s->surfaces->ctx, s->gfx.surf_mem,
                                  mem + (oy + s->gfx.fit_y) * pitch +
                                      (ox + s->gfx.fit_x) * s->gfx.surf_bpp,
                                  pitch, s->gfx.fit_w * s->gfx.surf_bpp,
                                  s->gfx.fit_h) != AAR_OK)
        return;
    s->gfx.scale_named = 1;
    clear_inner(s);
    s->gfx.shown_w = s->gfx.scr_w;
    s->gfx.shown_h = s->gfx.scr_h;
}

/* Sleeps us microseconds on a request of its own: the loop's timer request may
 * be pending. 0 when the request cannot be made. */
static int sleep_us(struct aar_serve *s, ULONG us)
{
    struct timerequest *io = s->tm.sleep_io;

    if (!io) {
        if (s->tm.sleep_failed)
            return 0;
        if (!s->tm.sleep_port)
            s->tm.sleep_port = X_CREATE_PORT();
        if (s->tm.sleep_port)
            io = (struct timerequest *)X_CREATE_IOREQ(s->tm.sleep_port,
                                                      sizeof(struct timerequest));
        if (!io || X_OPEN_DEVICE((CONST_STRPTR)TIMERNAME, UNIT_MICROHZ,
                                 (struct IORequest *)io, 0)) {
            if (io)
                X_DELETE_IOREQ((struct IORequest *)io);
            s->tm.sleep_failed = 1;
            return 0;
        }
        s->tm.sleep_io = io;
    }
    io->tr_node.io_Command = TR_ADDREQUEST;
    io->tr_time.tv_secs = us / 1000000UL;
    io->tr_time.tv_micro = us % 1000000UL;
    X_SEND_IO((struct IORequest *)io);
    X_WAIT_IO((struct IORequest *)io);
    return 1;
}

/* No frame is longer than this (20 Hz); a longer answer is not believed. */
#define AAR_SERVE_BLANK_MAX_US 50000UL

/* A display opened with AAR_DISPLAY_VSYNC draws a frame into its screen when
 * that board's output starts a vertical blank, if the platform can say when
 * that is: the beam is then below the window. WaitTOF follows the chipset, not
 * the board, so the flip then skips it (gfx.blank_waited). Called once per
 * present, before the drawing that the beam can see, unless a window
 * copy is timed against the beam (wait_window_start). */
static void wait_board_blank(struct aar_serve *s, struct RastPort *rp)
{
    const void *board;
    ULONG us = 0;

    if (!(s->core.display.flags & AAR_DISPLAY_VSYNC) || !s->surfaces->blank_in ||
        !rp->BitMap)
        return;
    board = (const void *)(uintptr_t)X_P96_BITMAP_ATTR(s, rp->BitMap, P96BMA_BOARDMEMBASE);
    if (s->surfaces->blank_in(s->surfaces->ctx, board, &us) != AAR_OK ||
        us >= AAR_SERVE_BLANK_MAX_US || (us && !sleep_us(s, us)))
        return;
    s->gfx.blank_waited = 1;
}

/* Margin of a window copy's start against the beam, both ways: the time the
 * task takes to wake and reach the card. */
#define AAR_SERVE_BEAM_GUARD_US 500u
/* aar-run times the visible transfer call; the card's copy itself is up to
 * this much shorter (about 0.5 ms on an A4000/060 with a ZZ9000). For the earliest
 * start, which a shorter copy moves later, the copy counts as that short. */
#define AAR_SERVE_COPY_CALL_US 1000u
/* Reads of the blank register while the output's timing is learnt, at most. */
#define AAR_SERVE_BEAM_POLLS 20000u

static uint32_t now_us(struct aar_serve *s)
{
    struct timeval tv;

    X_GET_SYS_TIME(s, &tv);
    return (uint32_t)tv.tv_secs * 1000000u + (uint32_t)tv.tv_micro;
}

/* The output's frame period and its picture time (first line to blank), from
 * the blank answers around one blank: the answer just after the blank ends is
 * the picture time, and the blank's length added to it the period. Waits busy
 * for about one blank (two frames at most), once per display and after a mode
 * change. Answers that never show a blank end leave the display at the blank
 * wait for good (beam_failed). */
static int learn_beam(struct aar_serve *s, const void *board)
{
    ULONG us = 0;
    uint32_t t = 0, start, blank_at = 0, polls;
    int seen_picture = 0;

    s->gfx.beam_failed = 1;
    if (s->surfaces->blank_in(s->surfaces->ctx, board, &us) != AAR_OK ||
        us >= AAR_SERVE_BLANK_MAX_US || (us > 3000u && !sleep_us(s, us - 2000u)))
        return 0;
    start = now_us(s);
    /* A blank counts from its first answer of 0 after a picture answer. */
    for (polls = 0; polls < AAR_SERVE_BEAM_POLLS; polls++) {
        if (s->surfaces->blank_in(s->surfaces->ctx, board, &us) != AAR_OK)
            return 0;
        t = now_us(s);
        if (t - start > 2u * AAR_SERVE_BLANK_MAX_US)
            return 0;
        if (us == 0) {
            if (seen_picture && !blank_at)
                blank_at = t;
        } else if (blank_at) {
            break;
        } else {
            seen_picture = 1;
        }
    }
    if (!blank_at || !us || us >= AAR_SERVE_BLANK_MAX_US || t - blank_at >= us)
        return 0;
    s->gfx.beam_picture_us = us;
    s->gfx.beam_frame_us = us + (t - blank_at);
    s->gfx.beam_failed = 0;
    return 1;
}

/* Only the built-in ZZ9000 adapter copies directly. The slow cache
 * preparation walks the destination span, including pitch gaps, before
 * the first store. On the A4000 it took up to 6.2 ms for 5.1 MB. */
static uint32_t direct_setup_us(struct aar_serve *s, struct BitMap *bm,
                                uint32_t row_bytes, uint32_t h)
{
    uint32_t pitch = (uint32_t)X_P96_BITMAP_ATTR(s, bm, P96BMA_BYTESPERROW);

    if (!pitch)
        pitch = bm->BytesPerRow;
    if (pitch < row_bytes || pitch > 32767u)
        pitch = row_bytes;
    return 500u + ((h - 1u) * pitch + row_bytes + 767u) / 768u;
}

static int window_beam_phase(struct aar_serve *s, const void *board,
                             uint32_t *phase, uint32_t *at)
{
    uint32_t frame = s->gfx.beam_frame_us, picture = s->gfx.beam_picture_us;
    uint32_t i, t = 0, start = 0;
    ULONG us = 0;

    /* A zero only says we are somewhere in blank. Wait for line zero.
     * Time the blank from the first sample: the task can be preempted
     * before that read, while the previous picture is still visible. */
    for (i = 0; i < AAR_SERVE_BEAM_POLLS; i++) {
        uint32_t before = now_us(s);

        if (s->surfaces->blank_in(s->surfaces->ctx, board, &us) != AAR_OK ||
            us >= AAR_SERVE_BLANK_MAX_US)
            return 0;
        t = now_us(s);
        if (!i)
            start = t;
        /* Preemption between reading the register and timestamping its
         * answer can put the sample in a different refresh. */
        if (t - before > AAR_SERVE_BEAM_GUARD_US)
            us = 0;
        if (us || t - start > frame - picture + AAR_SERVE_BEAM_GUARD_US)
            break;
    }
    if (!us)
        return 0;
    if (us > picture + AAR_SERVE_BEAM_GUARD_US) {
        /* The mode changed. Learn it at the next frame. */
        s->gfx.beam_frame_us = 0;
        return 0;
    }
    *phase = picture - (us < picture ? (uint32_t)us : picture);
    *at = t;
    return 1;
}

struct window_timing {
    uint32_t request, latest, shown;
    int half_rate, held;
};

/* Sleep before locking the window. shown is the next pass over its
 * first row. If the clock is unavailable the caller waits for blank. */
static int wait_window_start(struct aar_serve *s, struct RastPort *rp, uint32_t y,
                             uint32_t w, uint32_t h, struct window_timing *timing)
{
    struct Window *win = s->gfx.win;
    const void *board;
    uint32_t frame, picture, phase, lo = ~0u, hi = 0, i, wait, t, top_us;
    uint32_t first = 0, transfer = 0, height_us;
    int32_t top;

    if (!(s->core.display.flags & AAR_DISPLAY_VSYNC) || !s->surfaces->blank_in ||
        !rp->BitMap || !win || !s->gfx.pub || !s->gfx.scr_h || s->gfx.beam_failed ||
        (!s->gfx.copy_n && !s->gfx.copy_direct))
        return 0;
    if (s->gfx.copy_direct) {
        uint32_t row_bytes = w * s->gfx.surf_bpp;

        first = direct_setup_us(s, rp->BitMap, row_bytes, h);
        /* The pixels alone took at least 7.2 ms for 5 MB on the A4000.
         * Allow a faster writer. Pitch gaps cost no transfer time. */
        transfer = row_bytes * h / 768u;
    }
    board = (const void *)(uintptr_t)X_P96_BITMAP_ATTR(s, rp->BitMap, P96BMA_BOARDMEMBASE);
    if (!s->gfx.beam_frame_us && !learn_beam(s, board))
        return 0;
    frame = s->gfx.beam_frame_us;
    picture = s->gfx.beam_picture_us;
    /* The screen's rows fill the picture; the window's are shown from top. */
    top = (int32_t)s->gfx.pub->TopEdge + win->TopEdge + (int32_t)y;
    if (top < 0)
        top = 0;
    if ((uint32_t)top >= s->gfx.scr_h)
        return 0;
    if (h > s->gfx.scr_h - (uint32_t)top)
        h = s->gfx.scr_h - (uint32_t)top;
    for (i = 0; i < s->gfx.copy_n; i++) {
        if (s->gfx.copy_us[i] < lo)
            lo = s->gfx.copy_us[i];
        if (s->gfx.copy_us[i] > hi)
            hi = s->gfx.copy_us[i];
    }
    if (s->gfx.copy_n) {
        /* Direct timings also include the layer and bitmap locks. On
         * the A4000 the next copy can finish a millisecond earlier than
         * the first sample predicts, even after the call allowance. */
        uint32_t overhead = AAR_SERVE_COPY_CALL_US + (s->gfx.copy_direct ? 1000u : 0u);

        /* With both cores cleaning the caches, contention can slow the
         * pixel stores by several ms without delaying the first one.
         * For large, dense copies use the shortest call plus jitter, but
         * only after a full history and only if even the longest call
         * falls a call allowance short of a pitched walk plus transfer.
         * Keep hi intact for the last row. */
        if (s->gfx.copy_n == AAR_SERVE_COPY_SAMPLES && transfer >= overhead &&
            transfer >= first / 2u && lo >= transfer + AAR_SERVE_COPY_CALL_US &&
            hi - transfer + AAR_SERVE_COPY_CALL_US < first)
            first = lo - transfer + AAR_SERVE_BEAM_GUARD_US;
        lo = lo > overhead ? lo - overhead : 0u;
        /* Never budget more setup than the longest call permits. */
        if (first > hi)
            first = hi;
        if (hi >= transfer + AAR_SERVE_COPY_CALL_US && first > hi - transfer)
            first = hi - transfer;
    }
    /* A run of slow copies can end as soon as the renderer stops
     * competing for memory. Never rely on that delay to stay behind
     * the beam. A measured faster transfer still takes precedence. */
    if (s->gfx.copy_direct && lo > transfer)
        lo = transfer;
    top_us = (uint32_t)top * picture / s->gfx.scr_h;
    height_us = h * picture / s->gfx.scr_h;
    if (!window_beam_phase(s, board, &phase, &t))
        return 0;
    timing->request = t;
    timing->held = 0;
    if (s->gfx.copy_top != (uint32_t)top) {
        s->gfx.copy_shown = 0;
        s->gfx.copy_top = (uint32_t)top;
    }
    /* Request delivery on the Amiga can vary by several milliseconds.
     * Allow a quarter refresh either way, not a whole missed refresh. */
    timing->half_rate = s->gfx.copy_direct && s->gfx.copy_shown &&
        t - s->gfx.copy_request >= 2u * frame - frame / 4u &&
        t - s->gfx.copy_request <= 2u * frame + frame / 4u;
    /* A delayed wake can miss the whole interval, even on the first
     * correction. Recheck before taking the locks, but bound the wait
     * if the task keeps getting preempted or no start fits. */
    for (i = 0; i < 3u; ++i) {
        uint32_t before = t;

        wait = aar_serve_window_start_in(frame, phase, top_us, height_us, lo, hi,
                                         first, AAR_SERVE_BEAM_GUARD_US);
        /* An old slow sample expiring can admit a flip one refresh
         * early. After two consecutive half-rate intervals, skip that
         * slot and place the copy behind the next pass over the top.
         * Only defer an immediate start. If we already have to wait for
         * the beam to clear the window, let the producer catch up. */
        if (!wait && !i && timing->half_rate && s->gfx.copy_half_rate) {
            uint32_t row = (top_us + frame - 1u - phase) % frame + 1u;

            if (t + row - s->gfx.copy_shown < frame + frame / 2u) {
                /* A blocking producer can inherit our delay. After a full
                 * history of holds try the earlier slot. If requests still
                 * arrive at half rate, don't probe again for a second. */
                if (s->gfx.copy_holds >= AAR_SERVE_COPY_SAMPLES &&
                    (!s->gfx.copy_probe || t - s->gfx.copy_probe >= 1000000u)) {
                    s->gfx.copy_probe = t;
                    break;
                }
                timing->held = 1;
                wait = row + aar_serve_window_start_in(frame, top_us, top_us, height_us,
                                                       lo, hi, first, AAR_SERVE_BEAM_GUARD_US);
            }
        }
        if (!wait)
            break;
        if (!sleep_us(s, wait))
            return 0;
        if (!s->gfx.copy_direct) {
            phase = (phase + wait) % frame;
            t += wait;
            break;
        }
        if (!window_beam_phase(s, board, &phase, &t))
            return 0;
        if (t - before <= wait + AAR_SERVE_BEAM_GUARD_US)
            break;
    }
    timing->shown = t + (top_us + frame - 1u - phase) % frame + 1u;
    if (s->gfx.copy_direct) {
        /* Let the locks consume unused time in this slot. When the
         * model cannot fit a copy, retain the usual best-effort guard. */
        uint32_t lead = aar_serve_window_lead(height_us, hi, first);
        uint32_t room = timing->shown - t;

        timing->latest = room > lead + 2u * AAR_SERVE_BEAM_GUARD_US
                         ? timing->shown - lead - AAR_SERVE_BEAM_GUARD_US
                         : t + AAR_SERVE_BEAM_GUARD_US;
    }
    s->gfx.blank_waited = 1;
    return 1;
}

static void note_copy(struct aar_serve *s, uint32_t us)
{
    s->gfx.copy_us[s->gfx.copy_next] = us;
    s->gfx.copy_next = (s->gfx.copy_next + 1u) % AAR_SERVE_COPY_SAMPLES;
    if (s->gfx.copy_n < AAR_SERVE_COPY_SAMPLES)
        s->gfx.copy_n++;
}

static void drop_window_blit(struct aar_serve *s)
{
    if (s->gfx.surf_stage) {
        X_P96_FREE_BITMAP(s, s->gfx.surf_stage);
        s->gfx.surf_stage = NULL;
    }
}

/* A stale slot is distinct from a refused copy: nothing was submitted
 * and the caller can reschedule after dropping both locks. */
#define AAR_COPY_STALE (-1)

static int copy_window_rows(struct aar_serve *s, struct BitMap *bm,
                            uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                            const struct window_timing *timing)
{
    struct RenderInfo dst = {0};
    LONG lock = X_P96_LOCK_BITMAP(s, bm, &dst);
    int copied = 0;

    if (!lock)
        return 0;
    if (dst.Memory && dst.RGBFormat == s->gfx.surf_ri.RGBFormat && dst.BytesPerRow > 0 &&
        (x + w) * s->gfx.surf_bpp <= (uint32_t)dst.BytesPerRow) {
        uint8_t *pixel = (uint8_t *)dst.Memory + y * (uint32_t)dst.BytesPerRow +
                         x * s->gfx.surf_bpp;

        if (timing && (int32_t)(now_us(s) - timing->latest) > 0)
            copied = AAR_COPY_STALE;
        else
            copied = s->surfaces->copy(s->surfaces->ctx, s->gfx.surf_ri.Memory,
                                       (ULONG)s->gfx.surf_ri.BytesPerRow, pixel,
                                       (ULONG)dst.BytesPerRow, w * s->gfx.surf_bpp, h) == AAR_OK;
    }
    X_P96_UNLOCK_BITMAP(s, bm, lock);
    return copied;
}

/* Probe before the beam wait, then check again under the same layer lock
 * that protects the write. Only a single visible clip covering every pixel
 * lets us bypass the blit without missing a SMART_REFRESH backing store. */
static int direct_window(struct aar_serve *s, struct RastPort *rp, uint32_t x, uint32_t y,
                         uint32_t w, uint32_t h, int draw, const struct window_timing *timing)
{
    struct Layer *layer = rp->Layer;
    struct Window *win = s->gfx.win;
    struct ClipRect *clip;
    int32_t left, top, right, bottom;
    int ok;

    X_LOCK_LAYER(layer);
    clip = layer->ClipRect;
    left = layer->bounds.MinX + (int32_t)x;
    top = layer->bounds.MinY + (int32_t)y;
    right = left + (int32_t)w - 1;
    bottom = top + (int32_t)h - 1;
    ok = clip && !clip->obscured && rp->BitMap == s->gfx.pub->RastPort.BitMap &&
         left >= 0 && top >= 0 && right < s->gfx.pub->Width && bottom < s->gfx.pub->Height &&
         right <= layer->bounds.MaxX - win->BorderRight &&
         bottom <= layer->bounds.MaxY - win->BorderBottom &&
         left >= clip->bounds.MinX && top >= clip->bounds.MinY &&
         right <= clip->bounds.MaxX && bottom <= clip->bounds.MaxY;
    if (ok && draw) {
        X_WAIT_BLIT();
        ok = copy_window_rows(s, rp->BitMap, (uint32_t)left, (uint32_t)top, w, h, timing);
    }
    X_UNLOCK_LAYER(layer);
    return ok;
}

static int start_window_copy(struct aar_serve *s, struct RastPort *rp, uint32_t y,
                             uint32_t w, uint32_t h, int direct, struct window_timing *timing)
{
    int beam;

    if (s->gfx.copy_direct != direct || s->gfx.copy_w != w || s->gfx.copy_h != h) {
        s->gfx.copy_n = s->gfx.copy_next = 0;
        s->gfx.copy_shown = 0;
        s->gfx.copy_direct = direct;
        s->gfx.copy_w = w;
        s->gfx.copy_h = h;
    }
    beam = wait_window_start(s, rp, y, w, h, timing);
    if (!beam) {
        wait_board_blank(s, rp);
        /* A missed phase sample need not mean the clock is gone. If
         * the blank wait got an answer, place a direct copy again:
         * starting near the end of blank can split the top rows. */
        if (direct && s->gfx.blank_waited && !s->gfx.beam_failed)
            beam = wait_window_start(s, rp, y, w, h, timing);
    }
    return beam;
}

static int present_window_blit(struct aar_serve *s, struct RastPort *rp,
                               uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    struct BitMap *bm = s->gfx.surf_stage;
    int timed = (s->core.display.flags & AAR_DISPLAY_VSYNC) != 0, beam = 0;
    struct window_timing timing = {0};
    uint32_t t0 = 0;
    int copied = 0;

    if (!bm)
        return 0;
    /* A caller's surface hook was only promised a staging bitmap. */
    if (s->surfaces == &zz_surface_ops && s->gfx.surf_alt && rp->Layer &&
        (!timed || direct_window(s, rp, x, y, w, h, 0, NULL))) {
        unsigned attempt;

        for (attempt = 0; attempt < 2; ++attempt) {
            if (timed) {
                beam = start_window_copy(s, rp, y, w, h, 1, &timing);
                t0 = now_us(s);
            }
            copied = direct_window(s, rp, x, y, w, h, 1, beam ? &timing : NULL);
            if (copied != AAR_COPY_STALE)
                break;
            copied = 0;
        }
    }
    if (!copied) {
        if (!copy_window_rows(s, bm, 0, 0, w, h, NULL)) {
            drop_window_blit(s);
            return 0;
        }
        if (timed) {
            beam = start_window_copy(s, rp, y, w, h, 0, &timing);
            t0 = now_us(s);
        }
        X_BLT_BITMAP_RASTPORT(bm, 0, 0, rp, x, y, w, h, 0xc0);
        X_WAIT_BLIT();
    }
    if (timed) {
        uint32_t t1 = now_us(s);

        note_copy(s, t1 - t0);
        s->gfx.copy_request = timing.request;
        s->gfx.copy_shown = beam && copied ? timing.shown : 0;
        s->gfx.copy_half_rate = timing.half_rate;
        if (!timing.half_rate || !s->gfx.copy_shown)
            s->gfx.copy_probe = 0;
        s->gfx.copy_holds = timing.held ? s->gfx.copy_holds + 1u : 0;
        /* The flip completes once the refresh that shows its frame begins,
         * so the next frame's copy cannot overwrite it before it is shown. */
        if (beam && (int32_t)(timing.shown - t1) > 0)
            sleep_us(s, timing.shown - t1);
    }
    return 1;
}

/* A flip of a display with a surface of its own: draw the surface into the
 * window or the screen, scaled to the drawing area when it is a scaled display. */
static void display_op_present(void *ctx)
{
    struct aar_serve *s = ctx;
    uint32_t ox, oy, iw, ih, x = 0, y = 0, w, h;
    struct RastPort *rp;

    s->gfx.blank_waited = 0;
    if (!s->gfx.surf_mem)
        return;
    rp = inner_area(s, &ox, &oy, &iw, &ih);
    if (!rp || !iw || !ih)
        return;
    if (s->gfx.scaled) {
        if (s->gfx.shown_w != iw || s->gfx.shown_h != ih || !s->gfx.fit_w) {
            update_fit(s);
            clear_inner(s);
            s->gfx.shown_w = iw;
            s->gfx.shown_h = ih;
        }
        x = s->gfx.fit_x;
        y = s->gfx.fit_y;
        w = s->gfx.fit_w;
        h = s->gfx.fit_h;
        if (!w || !h)
            return;
    } else {
        w = s->gfx.surf_w < iw ? s->gfx.surf_w : iw;
        h = s->gfx.surf_h < ih ? s->gfx.surf_h : ih;
    }
    s->gfx.surf_ri.Memory = s->core.display.showing ? s->gfx.surf_alt : s->gfx.surf_mem;
    if (s->gfx.scaled) {
        wait_board_blank(s, rp);
        write_scaled(s, &s->gfx.surf_ri, rp, ox + x, oy + y, w, h);
    } else if (!present_window_blit(s, rp, ox, oy, w, h)) {
        wait_board_blank(s, rp);
        X_P96_WRITE_PIXEL_ARRAY(s, &s->gfx.surf_ri, 0, 0, rp, ox, oy, w, h);
    }
}

/* The inner size of the window, for AAR_EV_RESIZE; a scaled surface follows it. */
static void window_resized(struct aar_serve *s)
{
    uint32_t ox, oy, iw, ih;

    if (!inner_area(s, &ox, &oy, &iw, &ih))
        return;
    if (s->gfx.caps & AAR_DISPCAP_RESIZE)
        push_event(s, AAR_EV_RESIZE, 0, (int16_t)iw, (int16_t)ih, 0);
    if (s->gfx.scaled) {
        update_fit(s);
        display_op_present(s);
    }
}

/* Where the pointer is on the surface, for an absolute mouse event. */
static void surface_position(const struct aar_serve *s, int32_t mx, int32_t my,
                             int16_t *dx, int16_t *dy)
{
    struct Window *win = display_window(s);
    int32_t px = mx, py = my, sx, sy;

    if (win) {
        px -= win->BorderLeft;
        py -= win->BorderTop;
    }
    aar_serve_surface_pos(px, py, s->gfx.surf_w, s->gfx.surf_h,
                          s->gfx.scaled ? s->gfx.fit_x : 0u,
                          s->gfx.scaled ? s->gfx.fit_y : 0u,
                          s->gfx.scaled ? s->gfx.fit_w : 0u,
                          s->gfx.scaled ? s->gfx.fit_h : 0u, &sx, &sy);
    *dx = (int16_t)(sx > 32767 ? 32767 : (sx < -32768 ? -32768 : sx));
    *dy = (int16_t)(sy > 32767 ? 32767 : (sy < -32768 ? -32768 : sy));
}

/* A custom pointer is a BOOPSI pointer object over a two plane bitmap; it
 * is released after the window has another pointer. */
static void pointer_release(struct aar_serve *s)
{
    if (s->gfx.pointer_obj) {
        X_DISPOSE_POINTER(s->gfx.pointer_obj);
        s->gfx.pointer_obj = NULL;
    }
    if (s->gfx.pointer_bm) {
        X_FREE_BITMAP(s->gfx.pointer_bm);
        s->gfx.pointer_bm = NULL;
    }
}

static void pointer_reset(struct aar_serve *s)
{
    struct Window *win = display_window(s);

    if (win)
        X_SET_WINDOW_POINTER(win, TAG_DONE);
    pointer_release(s);
}

/* The three pointer colours of Preferences (colours 17 to 19), 0x00RRGGBB. */
static void pointer_palette(struct aar_serve *s, uint32_t palette[3])
{
    struct Preferences prefs;
    UWORD c[3];
    unsigned k;

    (void)s;
    memset(&prefs, 0, sizeof(prefs));
    X_GET_PREFS(&prefs, sizeof(prefs));
    c[0] = prefs.color17;
    c[1] = prefs.color18;
    c[2] = prefs.color19;
    for (k = 0; k < 3; k++)
        palette[k] = ((uint32_t)((c[k] >> 8) & 15u) * 17u << 16) |
                     ((uint32_t)((c[k] >> 4) & 15u) * 17u << 8) |
                     ((uint32_t)(c[k] & 15u) * 17u);
}

static int display_op_set_pointer(void *ctx, uint32_t mode, uint32_t width,
                                  uint32_t height, int32_t hot_x, int32_t hot_y,
                                  const uint8_t *argb)
{
    struct aar_serve *s = ctx;
    struct Window *win = display_window(s);
    struct BitMap *bm;
    APTR obj;
    uint32_t palette[3];

    if (!win)
        return AAR_E_NOSYS;
    if (mode == AAR_POINTER_DEFAULT) {
        pointer_reset(s);
        return AAR_OK;
    }
    if (mode == AAR_POINTER_BUSY) {
        X_SET_WINDOW_POINTER(win, WA_BusyPointer, TRUE, WA_PointerDelay, TRUE, TAG_DONE);
        pointer_release(s);
        return AAR_OK;
    }
    /* A sprite image needs Intuition 39. */
    if (X_INTUITION_VERSION() < 39UL)
        return AAR_E_NOSYS;
    if (mode == AAR_POINTER_HIDDEN) {
        width = 16;
        height = 1;
        hot_x = hot_y = 0;
    }
    bm = X_ALLOC_BITMAP((width + 15u) & ~15u, height, 2, BMF_CLEAR | BMF_DISPLAYABLE, NULL);
    if (!bm)
        return AAR_E_NOMEM;
    if (mode == AAR_POINTER_CUSTOM) {
        pointer_palette(s, palette);
        aar_serve_pointer_planes(argb, width, height, palette, (uint8_t *)bm->Planes[0],
                                 (uint8_t *)bm->Planes[1], bm->BytesPerRow);
    }
    obj = X_NEW_POINTER(bm, -hot_x, -hot_y);
    if (!obj) {
        X_FREE_BITMAP(bm);
        return AAR_E_NOMEM;
    }
    X_SET_WINDOW_POINTER(win, WA_Pointer, (ULONG)obj, TAG_DONE);
    pointer_release(s);
    s->gfx.pointer_obj = obj;
    s->gfx.pointer_bm = bm;
    return AAR_OK;
}

static int display_op_set_title(void *ctx, const char *title)
{
    struct aar_serve *s = ctx;

    snprintf(s->gfx.title_buf, sizeof(s->gfx.title_buf), "%s", title);
    if (s->gfx.win) {
        X_SET_WINDOW_TITLES(s->gfx.win, (CONST_STRPTR)s->gfx.title_buf,
                            (CONST_STRPTR)~0UL);
    } else if (s->gfx.input_win) {
        X_SET_WINDOW_TITLES(s->gfx.input_win, (CONST_STRPTR)~0UL,
                            (CONST_STRPTR)s->gfx.title_buf);
    } else if (s->gfx.screen) {
        s->gfx.screen->DefaultTitle = (UBYTE *)s->gfx.title_buf;
        s->gfx.screen->Title = (UBYTE *)s->gfx.title_buf;
    } else {
        return AAR_E_NOSYS;
    }
    return AAR_OK;
}

/* ---- Information and modes ------------------------------------------------------------------ */

/* The refresh rate of a display mode in millihertz, 0 when the monitor does not
 * say. */
static uint32_t mode_refresh_mhz(struct aar_serve *s, ULONG id)
{
    struct MonitorInfo mi;

    (void)s;
    if (!id || id == (ULONG)INVALID_ID)
        return 0;
    memset(&mi, 0, sizeof(mi));
    if (X_GET_DISPLAY_INFO(&mi, sizeof(mi), DTAG_MNTR, id) == 0)
        return 0;
    return aar_serve_refresh_mhz(mi.TotalRows, mi.TotalColorClocks, 3571429UL);
}

static void display_op_info(void *ctx, aar_display_info *out)
{
    struct aar_serve *s = ctx;
    struct Window *win = display_window(s);

    out->refresh_mhz = mode_refresh_mhz(s, s->gfx.mode_id);
    if (s->gfx.scr_w && s->gfx.scr_h) {
        out->screen_width = s->gfx.scr_w;
        out->screen_height = s->gfx.scr_h;
    }
    if (win ? (win->Flags & WFLG_WINDOWACTIVE) != 0
            : (s->gfx.screen && IntuitionBase->ActiveScreen == s->gfx.screen))
        out->flags |= AAR_DISPINFO_ACTIVE;
}

static uint32_t mode_formats(ULONG compatible)
{
    return ((compatible & RGBFF_R5G6B5) ? (1u << AAR_FMT_RGB565) : 0u) |
           ((compatible & RGBFF_B8G8R8A8) ? (1u << AAR_FMT_BGRA8888) : 0u) |
           ((compatible & RGBFF_CLUT) ? (1u << AAR_FMT_CLUT8) : 0u);
}

/* Every Picasso96 mode that can show one of the surface formats, and the one
 * of the Workbench screen's size marked as the preferred one. */
static uint32_t display_op_modes(void *ctx, aar_display_mode *out, uint32_t max)
{
    struct aar_serve *s = ctx;
    ULONG id = (ULONG)INVALID_ID;
    uint32_t total = 0;
    struct Screen *wb;

    if (!s->gfx.p96 || !GfxBase)
        return 0;
    while ((id = X_NEXT_DISPLAY_INFO(id)) != (ULONG)INVALID_ID) {
        struct DimensionInfo dim;
        struct DisplayInfo disp;
        uint32_t formats;

        if (!X_P96_MODE_ATTR(s, id, P96IDA_ISP96))
            continue;
        formats = mode_formats(X_P96_MODE_ATTR(s, id, P96IDA_COMPATIBLEFORMATS));
        if (!formats)
            continue;
        memset(&disp, 0, sizeof(disp));
        memset(&dim, 0, sizeof(dim));
        if (X_GET_DISPLAY_INFO(&disp, sizeof(disp), DTAG_DISP, id) == 0 ||
            disp.NotAvailable ||
            X_GET_DISPLAY_INFO(&dim, sizeof(dim), DTAG_DIMS, id) == 0)
            continue;
        if (total < max) {
            memset(&out[total], 0, sizeof(out[total]));
            out[total].width = (uint32_t)(dim.Nominal.MaxX - dim.Nominal.MinX + 1);
            out[total].height = (uint32_t)(dim.Nominal.MaxY - dim.Nominal.MinY + 1);
            out[total].refresh_mhz = mode_refresh_mhz(s, id);
            out[total].formats = formats;
        }
        total++;
    }
    wb = X_LOCK_PUB_SCREEN(NULL);
    if (wb) {
        aar_serve_modes_prefer(out, total < max ? total : max, (uint32_t)wb->Width,
                               (uint32_t)wb->Height);
        X_UNLOCK_PUB_SCREEN(NULL, wb);
    }
    return total;
}

/* ---- Opening and closing ----------------------------------------------------------------------- */

static ULONG format_rgb(uint32_t format)
{
    return format == AAR_FMT_BGRA8888 ? RGBFB_B8G8R8A8 :
           (format == AAR_FMT_CLUT8 ? RGBFB_CLUT : RGBFB_R5G6B5);
}

/* The pixels of a window or scaled display before they are the display's. */
struct staged_surface {
    void *mem;
    ULONG handle;   /* the platform's handle; 0: Amiga memory from X_ALLOC_MEM */
    ULONG bytes;
    struct RenderInfo ri;
};

/* Gives a stable allocation back: to the platform by its handle, else to Exec. */
static void free_stable(struct aar_serve *s, void *mem, ULONG handle, ULONG bytes)
{
    if (handle)
        s->surfaces->free(s->surfaces->ctx, handle);
    else if (mem)
        X_FREE_MEM(mem, bytes);
}

/* The display's own surface goes: nothing reads its token any more. The
 * allocation is the platform's, not the claim's, so it is given back even when
 * the claim has been revoked. */
static void release_surface(struct aar_serve *s)
{
    drop_window_blit(s);
    /* A rectangle no open took must not outlive the surface. */
    if (s->gfx.scale_named) {
        (void)s->surfaces->scale_target(s->surfaces->ctx, s->gfx.surf_mem, NULL, 0, 0, 0);
        s->gfx.scale_named = 0;
    }
    free_stable(s, s->gfx.surf_alt, s->gfx.surf_alt_handle, s->gfx.surf_bytes);
    s->gfx.surf_alt = NULL;
    s->gfx.surf_alt_handle = 0;
    free_stable(s, s->gfx.surf_mem, s->gfx.surf_handle, s->gfx.surf_bytes);
    s->gfx.surf_mem = NULL;
    s->gfx.surf_handle = 0;
    s->gfx.surf_bytes = 0;
    memset(&s->gfx.surf_ri, 0, sizeof(s->gfx.surf_ri));
}

/* GadTools borrows menu labels until FreeMenus. It copies each shortcut byte
 * into the MenuItem, so the NewMenu array and command strings are only staging. */
struct aar_serve_menu {
    struct Menu *strip;
    char labels[];
};

static int drain_window(struct aar_serve *s, struct Window *win, struct Menu *strip);

static void menu_free(struct aar_serve *s, struct aar_serve_menu *menu)
{
    if (!menu)
        return;
    if (menu->strip)
        X_FREE_MENUS(s, menu->strip);
    X_FREE_VEC(menu);
}

static void menu_close_library(struct aar_serve *s)
{
    if (s->gfx.gadtools) {
        X_CLOSE_LIB(s->gfx.gadtools);
        s->gfx.gadtools = NULL;
    }
}

static void menu_capture_right(struct aar_serve *s, struct Window *win, int capture)
{
    /* Intuition documents RMBTRAP as writable, but the flag change must be
     * atomic with respect to its task. None of the menu calls may wait here. */
    X_FORBID();
    if (capture)
        win->Flags |= WFLG_RMBTRAP;
    else
        win->Flags &= ~WFLG_RMBTRAP;
    X_PERMIT();
    s->in.mouse_buttons &= (uint16_t)~AAR_MOUSE_RIGHT;
}

static void dispose_detached_menu(struct aar_serve *s)
{
    menu_capture_right(s, s->gfx.win, 1);
    menu_free(s, s->gfx.menu);
    s->gfx.menu = NULL;
}

static void close_menu(struct aar_serve *s)
{
    if (s->gfx.menu) {
        X_CLEAR_MENU_STRIP(s->gfx.win);
        dispose_detached_menu(s);
    }
    menu_close_library(s);
}

/* Intuition can hold a menu call until tracking ends. Check again when
 * it returns, before making a new strip effective or reporting success. */
static int menu_request_status(struct aar_serve *s)
{
    uint32_t state, end_reason;

    if (claim_live(s) && !s->stop_asked)
        service_break_stop(s, 0);
    if (claim_state(s, &state, &end_reason) != AAR_OK)
        return claim_live(s) ? AAR_E_IO : AAR_E_STALE;
    return !s->stop_asked && state == AAR_STATE_RUNNING && end_reason == AAR_END_NONE
        ? AAR_OK : AAR_E_IO;
}

static uint32_t menu_item_data(struct MenuItem *item)
{
    return (uint32_t)(uintptr_t)GTMENUITEM_USERDATA(item);
}

static int menu_checks(struct Menu *strip, int restore)
{
    for (; strip; strip = strip->NextMenu) {
        struct MenuItem *item;

        for (item = strip->FirstItem; item; item = item->NextItem) {
            UWORD checked = ((menu_item_data(item) >> 16) & AAR_MENU_CHECKED) ? CHECKED : 0;

            if ((item->Flags & CHECKED) != checked) {
                if (!restore)
                    return 1;
                item->Flags = (UWORD)((item->Flags & ~CHECKED) | checked);
            }
        }
    }
    return 0;
}

static void sync_menu_checks(struct aar_serve *s)
{
    struct Menu *strip = s->gfx.menu->strip;

    /* CHECKIT without MENUTOGGLE can still set CHECKED on a selection.
     * Nothing may mutate native menu items while they are attached. */
    if (menu_checks(strip, 0)) {
        X_CLEAR_MENU_STRIP(s->gfx.win);
        /* An interaction that finished during Clear may have queued a pick.
         * Read it before another interaction on the same strip can reuse it. */
        drain_window(s, s->gfx.win, strip);
        if (menu_request_status(s) != AAR_OK) {
            dispose_detached_menu(s);
            menu_close_library(s);
            return;
        }
        menu_checks(strip, 1);
        X_RESET_MENU_STRIP(s->gfx.win, strip);
        if (menu_request_status(s) != AAR_OK)
            close_menu(s);
    }
}

/* Decode and convert before touching the strip. labels has buf_len bytes when
 * the window can use the result; otherwise one scratch label is enough. */
static int menu_decode(const struct aar_serve_req *q, struct NewMenu *entries,
                       char keys[AAR_MENU_MAX_ENTRIES][2], char *labels)
{
    const uint8_t *p = q->buf;
    uint32_t left = q->buf_len;
    unsigned count = 0;
    int have_title = 0, have_item = 0;
    char scratch[AAR_MENU_LABEL_MAX + 1u];

    while (left) {
        struct NewMenu nm = {0};
        unsigned kind, flags, id, key, bytes, i;

        if (left < AAR_MENU_REC_BYTES || count == AAR_MENU_MAX_ENTRIES)
            return 0;
        kind = p[0];
        flags = p[1];
        /* The previous label can leave this record at an odd offset. */
        id = ((unsigned)p[2] << 8) | p[3];
        key = p[4];
        bytes = p[5];
        p += AAR_MENU_REC_BYTES;
        left -= AAR_MENU_REC_BYTES;
        if (bytes > left || bytes > AAR_MENU_LABEL_MAX ||
            (kind != AAR_MENU_ITEM && (id || flags || key)))
            return 0;
        switch (kind) {
        case AAR_MENU_TITLE:
            if (have_title && !have_item)
                return 0;
            have_title = 1;
            have_item = 0;
            nm.nm_Type = NM_TITLE;
            break;
        case AAR_MENU_ITEM:
            if (!have_title || !id ||
                (flags & ~(AAR_MENU_DISABLED | AAR_MENU_CHECKABLE | AAR_MENU_CHECKED)) ||
                ((flags & AAR_MENU_CHECKED) && !(flags & AAR_MENU_CHECKABLE)))
                return 0;
            if (key >= 'a' && key <= 'z')
                key -= 'a' - 'A';
            if (key && !(key >= 'A' && key <= 'Z') && !(key >= '0' && key <= '9'))
                return 0;
            for (i = 0; i < count; i++)
                if ((uint16_t)(uintptr_t)entries[i].nm_UserData == id ||
                    (key && (unsigned char)keys[i][0] == key))
                    return 0;
            have_item = 1;
            nm.nm_Type = NM_ITEM;
            nm.nm_Flags = (UWORD)(((flags & AAR_MENU_DISABLED) ? NM_ITEMDISABLED : 0) |
                                 ((flags & AAR_MENU_CHECKABLE) ? CHECKIT : 0) |
                                 ((flags & AAR_MENU_CHECKED) ? CHECKED : 0));
            nm.nm_UserData = (APTR)(uintptr_t)(id | ((uint32_t)flags << 16));
            if (key)
                nm.nm_CommKey = (STRPTR)keys[count];
            break;
        case AAR_MENU_SEPARATOR:
            if (!have_title || bytes)
                return 0;
            nm.nm_Type = NM_ITEM;
            nm.nm_Label = NM_BARLABEL;
            nm.nm_Flags = NM_ITEMDISABLED;
            break;
        default:
            return 0;
        }
        if (kind != AAR_MENU_SEPARATOR) {
            char *label = labels ? labels : scratch;
            int32_t n;

            if (!bytes || memchr(p, 0, bytes))
                return 0;
            n = aar_serve_utf8_to_latin1_checked(p, bytes, (uint8_t *)label);
            if (n < 0)
                return 0;
            label[n] = '\0';
            if (labels) {
                nm.nm_Label = (STRPTR)label;
                labels += n + 1u;
            }
        }
        keys[count][0] = (char)key;
        keys[count][1] = '\0';
        entries[count++] = nm;
        p += bytes;
        left -= bytes;
    }
    entries[count] = (struct NewMenu){ .nm_Type = NM_END };
    return !count || have_item;
}

static int display_menu_request(struct aar_serve *s, const struct aar_serve_req *q,
                                struct aar_serve_done *done)
{
    const struct aar_serve_display *d = &s->core.display;
    struct Window *win = s->gfx.win;
    struct aar_serve_menu *old = s->gfx.menu, *next = NULL;
    struct NewMenu entries[AAR_MENU_MAX_ENTRIES + 1u];
    char keys[AAR_MENU_MAX_ENTRIES][2];
    int supported;
    unsigned i;

    done->result = AAR_E_INVAL;
    if (!d->open || q->arg[AAR_A_DISPLAY_MENU_ID] != d->id ||
        q->flags || q->buf_len > AAR_MENU_MAX_BYTES ||
        (q->buf_len ? (!q->buf_token || !q->buf) : (q->buf_token || q->buf_off)))
        goto done;
    for (i = 0; i < AAR_ENTRY_ARGS; i++)
        if (i != AAR_A_DISPLAY_MENU_ID && q->arg[i])
            goto done;

    supported = !AAR_SERVE_HOOK(s, display) && win && win == s->gfx.input_win &&
                (s->gfx.caps & AAR_DISPCAP_WINDOW) && s->gfx.pub &&
                IntuitionBase && X_INTUITION_VERSION() >= 36u;
    if (supported && q->buf_len) {
        next = X_ALLOC_VEC(sizeof(*next) + q->buf_len, MEMF_PUBLIC);
        if (next)
            next->strip = NULL;
    }
    if (!menu_decode(q, entries, keys, next ? next->labels : NULL))
        goto done;
    done->result = AAR_E_NOSYS;
    if (!supported)
        goto done;
    done->result = AAR_E_IO;
    if (s->stop_asked)
        goto done;
    if (q->buf_len) {
        APTR vi;
        int laid_out;

        done->result = AAR_E_NOMEM;
        if (!next)
            goto done;
        if (!s->gfx.gadtools)
            s->gfx.gadtools = X_OPEN_LIB((CONST_STRPTR)"gadtools.library", 36);
        if (!s->gfx.gadtools) {
            done->result = AAR_E_NOSYS;
            goto done;
        }
        next->strip = X_CREATE_MENUS(s, entries);
        if (!next->strip)
            goto done;
        vi = X_GET_VISUAL_INFO(s, win->WScreen);
        if (!vi)
            goto done;
        laid_out = X_LAYOUT_MENUS(s, next->strip, vi);
        X_FREE_VISUAL_INFO(s, vi);
        if (!laid_out) {
            done->result = AAR_E_IO;
            goto done;
        }
    }
    if (old || next) {
        /* Clear can wait for an active menu to finish and enqueue its last
         * pick. Retire all those window messages in order while their old
         * strip is still alive. Never use the new strip for those menu codes. */
        if (old)
            X_CLEAR_MENU_STRIP(win);
        drain_window(s, win, old ? old->strip : NULL);
        done->result = menu_request_status(s);
        if (done->result != AAR_OK) {
            if (old)
                dispose_detached_menu(s);
            goto done;
        }
        if (next && !X_SET_MENU_STRIP(win, next->strip)) {
            done->result = menu_request_status(s);
            /* Classic Intuition documents SetMenuStrip as always true. Keep
             * the previous snapshot if another implementation refuses it. */
            if (old && done->result == AAR_OK) {
                menu_checks(old->strip, 1);
                X_RESET_MENU_STRIP(win, old->strip);
                done->result = menu_request_status(s);
                if (done->result != AAR_OK)
                    close_menu(s);
            } else if (old) {
                dispose_detached_menu(s);
            }
            if (done->result == AAR_OK)
                done->result = AAR_E_IO;
            goto done;
        }
        menu_capture_right(s, win, !next);
        s->gfx.menu = next;
        next = NULL;
        menu_free(s, old);
        if (s->gfx.menu) {
            done->result = menu_request_status(s);
            if (done->result != AAR_OK) {
                close_menu(s);
                goto done;
            }
        }
    }
    done->result = AAR_OK;

done:
    menu_free(s, next);
    if (!s->gfx.menu)
        menu_close_library(s);
    return AAR_SERVE_REQ_DONE;
}

static void close_display(struct aar_serve *s)
{
    if (s->gfx.screen)
        requester_close_message_on_screen(s, s->gfx.screen);
    close_menu(s);
    if (s->gfx.have_two && s->gfx.buf_front && s->gfx.buf_back && s->gfx.screen && s->gfx.safe_port) {
        /* A prior app flip may still own either buffer. */
        flip_wait_safe_messages(s);
        s->gfx.flip_pending = 0;
        if (s->core.display.showing && X_CHANGE_SCREEN_BUFFER(s->gfx.screen, s->gfx.buf_front)) {
            s->gfx.safe_pending = aar_serve_screen_safe_started(s->gfx.safe_pending);
            s->core.display.showing = 0;
            /* The restoring change has its own SafeMessage. */
            flip_wait_safe_messages(s);
        }
    }
    pointer_reset(s);
    if (s->gfx.win && s->gfx.win != s->gfx.input_win)
        X_CLOSE_WINDOW(s->gfx.win);
    if (s->gfx.input_win) {
        X_CLOSE_WINDOW(s->gfx.input_win);
        s->gfx.input_win = NULL;
    }
    s->gfx.win = NULL;
    release_surface(s);
    if (s->gfx.strip) {
        X_FREE_MEM(s->gfx.strip, s->gfx.strip_bytes);
        s->gfx.strip = NULL;
        s->gfx.strip_bytes = 0;
    }
    if (s->gfx.pub) {
        X_UNLOCK_PUB_SCREEN(NULL, s->gfx.pub);
        s->gfx.pub = NULL;
    }
    s->gfx.scaled = 0;
    s->gfx.caps = 0;
    s->gfx.fit_w = 0;
    s->gfx.shown_w = 0;
    s->gfx.scr_w = s->gfx.scr_h = 0;
    s->gfx.mode_id = 0;
    s->gfx.beam_frame_us = s->gfx.beam_picture_us = 0;
    s->gfx.beam_failed = 0;
    s->gfx.copy_n = s->gfx.copy_next = s->gfx.copy_w = s->gfx.copy_h = 0;
    if (s->gfx.buf_back && s->gfx.screen)
        X_FREE_SCREEN_BUFFER(s->gfx.screen, s->gfx.buf_back);
    if (s->gfx.buf_front && s->gfx.screen)
        X_FREE_SCREEN_BUFFER(s->gfx.screen, s->gfx.buf_front);
    if (s->gfx.safe_port) {
        X_DELETE_PORT(s->gfx.safe_port);
        s->gfx.safe_port = NULL;
    }
    s->gfx.safe_pending = 0;
    s->gfx.buf_back = NULL;
    s->gfx.buf_front = NULL;
    if (s->gfx.screen) {
        X_P96_CLOSE_SCREEN(s, s->gfx.screen);
        s->gfx.screen = NULL;
    }
    /* AllocScreenBuffer owns both double-buffer bitmaps. */
    s->gfx.have_two = 0;
    s->gfx.have_pan = 0;
    s->gfx.pan_count = 0;
    s->core.display.showing = 0;
    if (s->gfx.pub_name[0]) {
        struct Screen *pub = X_LOCK_PUB_SCREEN((CONST_STRPTR)s->gfx.pub_name);
        if (pub) {
            X_SCREEN_TO_FRONT(pub);
            X_UNLOCK_PUB_SCREEN(NULL, pub);
        }
    }
}

static ULONG mode_for(struct aar_serve *s, uint32_t w, uint32_t h,
                      uint32_t format, ULONG forced)
{
    ULONG depth = aar_serve_display_depth(format);
    ULONG formats = format == AAR_FMT_BGRA8888 ? RGBFF_B8G8R8A8 :
                    (format == AAR_FMT_CLUT8 ? RGBFF_CLUT : RGBFF_R5G6B5);
    if (forced)
        return forced;
    return X_P96_BEST_MODE_ID(s,
        P96BIDTAG_NominalWidth, w,
        P96BIDTAG_NominalHeight, h,
        P96BIDTAG_Depth, depth,
        P96BIDTAG_FormatsAllowed, formats,
        TAG_DONE);
}

static struct Screen *open_p96_screen(struct aar_serve *s, ULONG mode,
                                      uint32_t w, uint32_t h, ULONG depth,
                                      ULONG rgb)
{
    struct Screen *scr = X_P96_OPEN_SCREEN(s,
        P96SA_DisplayID, mode,
        P96SA_Width, w,
        P96SA_Height, h,
        P96SA_Depth, depth,
        P96SA_RGBFormat, rgb,
        P96SA_Quiet, TRUE,
        P96SA_ShowTitle, FALSE,
        P96SA_AutoScroll, FALSE,
        P96SA_Title, (ULONG)s->title,
        TAG_DONE);

    if (scr && (ULONG)X_P96_BITMAP_ATTR(s, scr->RastPort.BitMap, P96BMA_RGBFORMAT) != rgb) {
        X_P96_CLOSE_SCREEN(s, scr);
        scr = NULL;
    }
    return scr;
}

/* Only the primary page can fall back to Exec memory. A second page must
 * qualify for the same on-board copy as the first. */
static int alloc_stable(struct aar_serve *s, ULONG bytes, int allow_public,
                        void **pixels, ULONG *id, ULONG *token)
{
    ULONG handle = 0;
    LONG rc;
    void *mem = NULL;

    if (!claim_check(s))
        return 0;
    rc = s->surfaces->alloc(s->surfaces->ctx, bytes, &handle, &mem);
    if (rc == AAR_OK) {
        if (!handle || !mem) {
            if (handle)
                s->surfaces->free(s->surfaces->ctx, handle);
            return 0;
        }
    } else if (rc == AAR_E_NOSYS && allow_public) {
        mem = X_ALLOC_MEM(bytes, MEMF_PUBLIC | MEMF_CLEAR);
        if (!mem)
            return 0;
    } else {
        return 0;
    }
    if (!claim_live(s) ||
        claim_note(s, X_AAR_SHARED_TOKEN(s->handle, mem, bytes, token)) != AAR_OK) {
        free_stable(s, mem, handle, bytes);
        return 0;
    }
    *pixels = mem;
    *id = handle;
    return 1;
}

static int make_surface(struct aar_serve *s, uint32_t w, uint32_t h,
                        uint32_t format, struct staged_surface *st,
                        ULONG *token, ULONG *pitch)
{
    ULONG row = w * (aar_serve_display_depth(format) / 8u);
    ULONG stride = (row + 15u) & ~15u;

    /* RenderInfo.BytesPerRow is a WORD. */
    if (w == 0 || h == 0 || w > AAR_SERVE_SCREEN_MAX || h > AAR_SERVE_SCREEN_MAX ||
        stride > 32767u)
        return 0;
    st->bytes = stride * h;
    if (!alloc_stable(s, st->bytes, 1, &st->mem, &st->handle, token))
        return 0;
    st->ri.Memory = st->mem;
    st->ri.BytesPerRow = (WORD)stride;
    st->ri.pad = 0;
    st->ri.RGBFormat = (RGBFTYPE)format_rgb(format);
    *pitch = stride;
    return 1;
}

/* The surface made by make_surface becomes the display's. */
static void adopt_surface(struct aar_serve *s, const struct staged_surface *st,
                          uint32_t w, uint32_t h, uint32_t format)
{
    s->gfx.surf_mem = st->mem;
    s->gfx.surf_handle = st->handle;
    s->gfx.surf_bytes = st->bytes;
    s->gfx.surf_ri = st->ri;
    s->gfx.surf_rgb = format_rgb(format);
    s->gfx.surf_w = w;
    s->gfx.surf_h = h;
    s->gfx.surf_bpp = aar_serve_display_depth(format) / 8u;
}

/* Keep the staging bitmap even if a second shared page is unavailable.
 * Only stable allocations can be named to the app, never the movable bitmap. */
static ULONG prepare_window_blit(struct aar_serve *s)
{
    struct BitMap *screen_bm;
    const void *board;
    void *alt;
    ULONG token, handle;

    if (!s->gfx.surf_handle || s->gfx.scaled || !s->surfaces->can_copy)
        return 0;
    screen_bm = s->gfx.pub->RastPort.BitMap;
    if (X_P96_BITMAP_ATTR(s, screen_bm, P96BMA_RGBFORMAT) != s->gfx.surf_rgb)
        return 0;
    board = (const void *)(uintptr_t)X_P96_BITMAP_ATTR(s, screen_bm, P96BMA_BOARDMEMBASE);
    if (s->surfaces->can_copy(s->surfaces->ctx, s->gfx.surf_mem, board) != AAR_OK)
        return 0;
    s->gfx.surf_stage = X_P96_ALLOC_BITMAP(s, s->gfx.surf_w, s->gfx.surf_h,
                                          s->gfx.surf_bpp * 8u, 0, screen_bm, s->gfx.surf_rgb);
    if (!s->gfx.surf_stage || s->cfg.display_strategy == AAR_SERVE_DISPLAY_SINGLE ||
        !alloc_stable(s, s->gfx.surf_bytes, 0, &alt, &handle, &token))
        return 0;
    if (s->surfaces->can_copy(s->surfaces->ctx, alt, board) != AAR_OK) {
        free_stable(s, alt, handle, s->gfx.surf_bytes);
        return 0;
    }
    s->gfx.surf_alt = alt;
    s->gfx.surf_alt_handle = handle;
    return token;
}

/* The IDCMP classes of the input window. The pointer position is a delta unless
 * the display asked for absolute positions. */
static ULONG input_idcmp(uint32_t flags, int newsize)
{
    return IDCMP_RAWKEY | IDCMP_MOUSEMOVE | IDCMP_MOUSEBUTTONS | IDCMP_CLOSEWINDOW |
           IDCMP_ACTIVEWINDOW | IDCMP_INACTIVEWINDOW |
           (X_INTUITION_VERSION() >= 51UL ? AAR_IDCMP_EXTENDEDMOUSE : 0UL) |
           ((flags & AAR_DISPLAY_POINTER_ABS) ? 0UL : IDCMP_DELTAMOVE) |
           (newsize ? IDCMP_NEWSIZE : 0UL);
}

/* The caps the open could give besides the window's: the pointer position
 * needs an input window, text input also the keymap. Sets gfx.caps. */
static uint32_t finish_features(struct aar_serve *s, uint32_t flags, uint32_t features)
{
    if (s->gfx.input_win) {
        features |= AAR_DISPCAP_POINTER_ABS;
        if ((flags & AAR_DISPLAY_TEXT_INPUT) && !s->in.keymap)
            s->in.keymap = X_OPEN_LIB((CONST_STRPTR)"keymap.library", 37);
        if (s->in.keymap)
            features |= AAR_DISPCAP_TEXT_INPUT;
    }
    s->gfx.caps = aar_serve_display_caps(flags, features);
    return features;
}

/* AAR_DISPLAY_WINDOW: the surface in a window on the default public screen. It
 * needs a Picasso96 screen that shows at least 16 bits per pixel; CLUT8 surfaces
 * keep a screen of their own (their palette would change the public screen's). */
static int open_window_display(struct aar_serve *s, uint32_t w, uint32_t h,
                               uint32_t format, uint32_t flags, ULONG *pitch,
                               ULONG *front, ULONG *back, uint32_t *features_out)
{
    int input = !(s->cfg.flags & AAR_SERVEF_NO_INPUT_WINDOW);
    int size = input && (flags & AAR_DISPLAY_RESIZABLE);
    struct Screen *pub;
    struct staged_surface pin;
    struct Window *win;
    uint32_t features;

    if (format == AAR_FMT_CLUT8 || !s->gfx.p96 || !IntuitionBase || !GfxBase)
        return 0;
    pub = X_LOCK_PUB_SCREEN(NULL);
    if (!pub)
        return 0;
    if (!X_P96_BITMAP_ATTR(s, pub->RastPort.BitMap, P96BMA_ISP96) ||
        X_P96_BITMAP_ATTR(s, pub->RastPort.BitMap, P96BMA_BYTESPERPIXEL) < 2) {
        X_UNLOCK_PUB_SCREEN(NULL, pub);
        return 0;
    }
    if (!make_surface(s, w, h, format, &pin, front, pitch)) {
        X_UNLOCK_PUB_SCREEN(NULL, pub);
        return 0;
    }
    snprintf(s->gfx.title_buf, sizeof(s->gfx.title_buf), "%s", s->title);
    win = X_OPEN_WINDOW(NULL,
        WA_PubScreen, (ULONG)pub,
        WA_Title, (ULONG)s->gfx.title_buf,
        WA_InnerWidth, w,
        WA_InnerHeight, h,
        WA_DragBar, TRUE,
        WA_DepthGadget, TRUE,
        WA_CloseGadget, input ? TRUE : FALSE,
        WA_SizeGadget, size ? TRUE : FALSE,
        WA_SizeBRight, size ? TRUE : FALSE,
        WA_SizeBBottom, size ? TRUE : FALSE,
        WA_MinWidth, 64,
        WA_MinHeight, 64,
        WA_Activate, TRUE,
        WA_SmartRefresh, TRUE,
        WA_NoCareRefresh, TRUE,
        WA_RMBTrap, TRUE,
        WA_NewLookMenus, TRUE,
        WA_ReportMouse, TRUE,
        WA_IDCMP, input ? input_idcmp(flags, size) | IDCMP_MENUPICK : 0UL,
        TAG_DONE);
    if (!win) {
        free_stable(s, pin.mem, pin.handle, pin.bytes);
        X_UNLOCK_PUB_SCREEN(NULL, pub);
        return 0;
    }
    s->gfx.pub = pub;
    s->gfx.win = win;
    if (input)
        s->gfx.input_win = win;
    adopt_surface(s, &pin, w, h, format);
    s->gfx.scaled = (flags & AAR_DISPLAY_SCALE) != 0;
    *back = prepare_window_blit(s);
    s->gfx.scr_w = (uint32_t)pub->Width;
    s->gfx.scr_h = (uint32_t)pub->Height;
    s->gfx.mode_id = X_GET_VP_MODE_ID(&pub->ViewPort);
    update_fit(s);
    clear_inner(s);
    /* Unscaled window redraws never read the old page after submission.
     * The core checks the actual pair on each open and resize. */
    features = AAR_DISPCAP_WINDOW | AAR_DISPCAP_RENDER_AHEAD |
               (input ? AAR_DISPCAP_CLOSE_REQUEST : 0u) |
               (size ? AAR_DISPCAP_RESIZE : 0u) | (s->gfx.scaled ? AAR_DISPCAP_SCALED : 0u);
    *features_out = finish_features(s, flags, features);
    return 1;
}

/* Opens the P96 screen for a DISPLAY_OPEN and finds the tokens of its bitmap
 * memory (pages of one tall screen when it pans), or opens a window display. A
 * scaled display on a screen has a surface of its own and a screen the size of
 * the Workbench screen. */
static int open_screen(struct aar_serve *s, uint32_t w, uint32_t h,
                       uint32_t format, uint32_t flags, ULONG forced_mode,
                       ULONG *pitch_out, ULONG *front_out, ULONG *back_out,
                       ULONG *spare_out, uint32_t *features_out)
{
    ULONG mode, depth, rgb, pitch = 0, front = 0, back = 0, spare = 0;
    uint32_t screen_w = w, screen_h = h, features = 0;
    int scale_screen = (flags & AAR_DISPLAY_SCALE) != 0;
    if (w == 0 || h == 0 || w > AAR_SERVE_SCREEN_MAX || h > AAR_SERVE_SCREEN_MAX)
        return 0;
    if (format != AAR_FMT_RGB565 && format != AAR_FMT_BGRA8888 &&
        format != AAR_FMT_CLUT8)
        return 0;
    if (!s->gfx.p96 || !IntuitionBase || !GfxBase)
        return 0;
    *features_out = 0;
    if ((flags & AAR_DISPLAY_WINDOW) &&
        open_window_display(s, w, h, format, flags, &pitch, &front, &back, features_out)) {
        *pitch_out = pitch;
        *front_out = front;
        *back_out = back;
        *spare_out = 0;
        s->gfx.flip_pending = 0;
        s->gfx.safe_pending = 0;
        return 1;
    }
    if (!s->gfx.pub_name[0])
        X_GET_DEFAULT_PUB_SCREEN((STRPTR)s->gfx.pub_name);
    depth = aar_serve_display_depth(format);
    rgb = format_rgb(format);
    if (scale_screen) {
        struct Screen *wb = X_LOCK_PUB_SCREEN(NULL);
        uint32_t wb_w = 0, wb_h = 0;
        struct staged_surface pin;
        int made = 0;

        if (wb) {
            wb_w = (uint32_t)wb->Width;
            wb_h = (uint32_t)wb->Height;
            if (wb_w && wb_h && wb_w <= AAR_SERVE_SCREEN_MAX && wb_h <= AAR_SERVE_SCREEN_MAX)
                made = make_surface(s, w, h, format, &pin, &front, &pitch);
            X_UNLOCK_PUB_SCREEN(NULL, wb);
        }
        if (made) {
            adopt_surface(s, &pin, w, h, format);
            screen_w = wb_w;
            screen_h = wb_h;
        } else {
            scale_screen = 0;
        }
    }
    mode = mode_for(s, screen_w, screen_h, format, forced_mode);
    if (mode == (ULONG)INVALID_ID) {
        close_display(s);
        return 0;
    }
    if (!claim_check(s)) {
        close_display(s);
        return 0;
    }
    s->gfx.screen = open_p96_screen(s, mode, screen_w, screen_h, depth, rgb);
    if (!s->gfx.screen) {
        close_display(s);
        return 0;
    }
    s->gfx.mode_id = mode;
    s->gfx.scr_w = screen_w;
    s->gfx.scr_h = screen_h;
    if (scale_screen) {
        /* The surface is its own allocation and every flip draws it scaled. */
        s->gfx.scaled = 1;
        features |= AAR_DISPCAP_SCALED;
    } else if (!bitmap_token(s, s->gfx.screen->RastPort.BitMap, &front, &pitch)) {
        launcher_say(s, "display unavailable (front bitmap address)");
        close_display(s);
        return 0;
    }
    if (!scale_screen && s->cfg.display_strategy == AAR_SERVE_DISPLAY_BUFFERS) {
        s->gfx.buf_front = X_ALLOC_SCREEN_BUFFER(s->gfx.screen, NULL, SB_SCREEN_BITMAP);
        if (!s->gfx.buf_front) {
            launcher_say(s, "double buffering unavailable (front screen buffer)");
        } else {
            s->gfx.buf_back = X_ALLOC_SCREEN_BUFFER(s->gfx.screen, NULL, 0);
            if (!s->gfx.buf_back) {
                launcher_say(s, "double buffering unavailable (back screen buffer)");
            } else {
                ULONG back_pitch = 0;

                if (!bitmap_token(s, s->gfx.buf_back->sb_BitMap, &back, &back_pitch)) {
                    launcher_say(s, "double buffering unavailable (back bitmap address)");
                } else if (back_pitch != pitch) {
                    launcher_say(s, "double buffering unavailable (back bitmap pitch)");
                } else {
                    s->gfx.safe_port = X_CREATE_PORT();
                    if (!s->gfx.safe_port) {
                        launcher_say(s, "double buffering unavailable (safe message port)");
                    } else if (!s->gfx.buf_front->sb_DBufInfo || !s->gfx.buf_back->sb_DBufInfo) {
                        launcher_say(s, "double buffering unavailable (screen buffer info)");
                    } else {
                        s->gfx.buf_front->sb_DBufInfo->dbi_SafeMessage.mn_ReplyPort =
                            s->gfx.safe_port;
                        s->gfx.buf_back->sb_DBufInfo->dbi_SafeMessage.mn_ReplyPort =
                            s->gfx.safe_port;
                        s->gfx.have_two = 1;
                    }
                }
            }
        }
    }
    if (!scale_screen && !s->gfx.have_two) {
        struct Screen *tall = NULL;
        ULONG page[3], tall_pitch = 0;
        struct DimensionInfo dim;
        uint32_t pan_base = 0, pan_width = w;

        /* At the last page offset the whole visible viewport must still
         * fit in the bitmap. P96 otherwise clamps the requested pan. */
        if (s->cfg.display_strategy <= AAR_SERVE_DISPLAY_PAN2 &&
            X_GET_DISPLAY_INFO(&dim, sizeof(dim), DTAG_DIMS, mode)) {
            int visible_h = dim.Nominal.MaxY - dim.Nominal.MinY + 1;
            int visible_w = dim.Nominal.MaxX - dim.Nominal.MinX + 1;

            if (visible_w > 0 && (uint32_t)visible_w <= AAR_SERVE_SCREEN_MAX &&
                visible_h > 0 && (uint32_t)visible_h <= AAR_SERVE_SCREEN_MAX) {
                pan_base = (uint32_t)visible_h > h ? (uint32_t)visible_h : h;
                if ((uint32_t)visible_w > w)
                    pan_width = (uint32_t)visible_w;
            }
        }

        if (s->gfx.safe_port) {
            X_DELETE_PORT(s->gfx.safe_port);
            s->gfx.safe_port = NULL;
        }
        if (s->gfx.buf_back && s->gfx.screen)
            X_FREE_SCREEN_BUFFER(s->gfx.screen, s->gfx.buf_back);
        if (s->gfx.buf_front && s->gfx.screen)
            X_FREE_SCREEN_BUFFER(s->gfx.screen, s->gfx.buf_front);
        s->gfx.buf_back = NULL;
        s->gfx.buf_front = NULL;
        back = 0;
        if (s->cfg.display_strategy <= AAR_SERVE_DISPLAY_PAN3 &&
            pan_base && h <= (AAR_SERVE_SCREEN_MAX - pan_base) / 2u)
            tall = open_p96_screen(s, mode, pan_width, pan_base + h * 2u, depth, rgb);
        if (tall && tall->Height >= (WORD)(pan_base + h * 2u) &&
            pan_tokens(s, tall->RastPort.BitMap, h, 3u, page, &tall_pitch)) {
            X_P96_CLOSE_SCREEN(s, s->gfx.screen);
            s->gfx.screen = tall;
            front = page[0];
            back = page[1];
            spare = page[2];
            pitch = tall_pitch;
            s->gfx.have_pan = 1;
            s->gfx.pan_count = 3;
            launcher_say(s, "triple buffering by panning");
        } else {
            if (tall)
                X_P96_CLOSE_SCREEN(s, tall);
            tall = NULL;
            if (pan_base && h <= AAR_SERVE_SCREEN_MAX - pan_base)
                tall = open_p96_screen(s, mode, pan_width, pan_base + h, depth, rgb);
            if (tall && tall->Height >= (WORD)(pan_base + h) &&
                pan_tokens(s, tall->RastPort.BitMap, h, 2u, page, &tall_pitch)) {
                X_P96_CLOSE_SCREEN(s, s->gfx.screen);
                s->gfx.screen = tall;
                front = page[0];
                back = page[1];
                pitch = tall_pitch;
                s->gfx.have_pan = 1;
                s->gfx.pan_count = 2;
                launcher_say(s, "double buffering by panning");
            } else {
                if (tall)
                    X_P96_CLOSE_SCREEN(s, tall);
                launcher_say(s, "single buffer; the platform copies each frame");
            }
        }
    }
    if (!(s->cfg.flags & AAR_SERVEF_NO_INPUT_WINDOW)) {
        s->gfx.input_win = X_OPEN_WINDOW(NULL,
            WA_CustomScreen, (ULONG)s->gfx.screen,
            WA_Left, 0, WA_Top, 0,
            WA_Width, s->gfx.screen->Width,
            WA_Height, s->gfx.screen->Height,
            WA_Borderless, TRUE,
            WA_Backdrop, TRUE,
            WA_RMBTrap, TRUE,
            WA_ReportMouse, TRUE,
            WA_Activate, TRUE,
            WA_NoCareRefresh, TRUE,
            WA_IDCMP, input_idcmp(flags, 0),
            TAG_DONE);
        if (!s->gfx.input_win) {
            close_display(s);
            return 0;
        }
    }
    if (s->gfx.scaled) {
        update_fit(s);
        name_scale_target(s);
    }
    *features_out = finish_features(s, flags, features);
    *pitch_out = pitch;
    *front_out = front;
    *back_out = back;
    *spare_out = spare;
    s->gfx.flip_pending = 0;
    s->gfx.safe_pending = 0;
    return 1;
}

/* A SafeMessage of a ChangeScreenBuffer flip came back: the old buffer may be
 * drawn into again, so the app's flip completes. */
static void service_display(struct aar_serve *s)
{
    while (s->gfx.safe_port && s->gfx.safe_pending && X_GET_MSG(s->gfx.safe_port)) {
        s->gfx.safe_pending = aar_serve_screen_safe_completed(s->gfx.safe_pending);
        aar_serve_display_flip_safe(&s->core.display);
    }
}

/* DISPLAY_OPEN: opens the screen, finds the bitmaps' tokens and reports them
 * in the completion. The card binds its scanout to them when it sees it. */
static void open_display(struct aar_serve *s, const struct aar_serve_req *req,
                         struct aar_serve_done *done)
{
    ULONG pitch = 0, front = 0, back = 0, spare = 0;
    uint32_t features = 0;
    struct Screen *scan;
    ULONG scan_token = 0, scan_pitch = 0;

    if (!open_screen(s, req->arg[AAR_A_DISPLAY_OPEN_W],
                     req->arg[AAR_A_DISPLAY_OPEN_H],
                     req->arg[AAR_A_DISPLAY_OPEN_FORMAT],
                     req->arg[AAR_A_DISPLAY_OPEN_FLAGS], s->cfg.screen_mode,
                     &pitch, &front, &back, &spare, &features)) {
        launcher_say(s, "cannot open the requested screen");
        s->display_failed = 1;
        want_stop(s, AAR_SERVE_WHY_DISPLAY);
        memset(done, 0, sizeof(*done));
        done->result = AAR_E_IO;
        return;
    }
    aar_serve_display_opened(&s->core.display, req, pitch, front, back, spare,
                             s->gfx.have_two, s->gfx.have_pan, (uint32_t)s->gfx.pan_count,
                             features, done);
    /* Report the owning screen's scanout for timing only in the open reply,
     * not as one of the app's buffers. */
    scan = s->surfaces->report_scanout && s->gfx.surf_handle
               ? (s->gfx.win ? s->gfx.pub : (s->gfx.scaled ? s->gfx.screen : NULL))
               : NULL;
    if (scan && bitmap_token(s, scan->RastPort.BitMap, &scan_token, &scan_pitch) &&
        scan_token && scan_pitch) {
        done->out[AAR_R_DISPLAY_OPEN_SPARE] = scan_token;
        done->flags |= AAR_DISP_REPLY_SCANOUT;
    }
}

static void display_op_open(void *ctx, const struct aar_serve_req *req,
                            struct aar_serve_done *done)
{
    struct aar_serve *s = ctx;

    open_display(s, req, done);
}

/* DISPLAY_RESIZE of a window display: a new surface of the new size. The
 * old one stays until the new one exists, so a failure leaves the display as it
 * was. The core records the new size from the completion. */
static void display_op_resize(void *ctx, const struct aar_serve_req *req,
                              struct aar_serve_done *done)
{
    struct aar_serve *s = ctx;
    uint32_t w = req->arg[AAR_A_DISPLAY_OPEN_W];
    uint32_t h = req->arg[AAR_A_DISPLAY_OPEN_H];
    uint32_t format = req->arg[AAR_A_DISPLAY_OPEN_FORMAT];
    ULONG pitch = 0, token = 0;
    struct staged_surface pin;

    memset(done, 0, sizeof(*done));
    if (!s->gfx.win || !s->gfx.surf_mem) {
        done->result = AAR_E_NOSYS;
        return;
    }
    if (!make_surface(s, w, h, format, &pin, &token, &pitch)) {
        done->result = AAR_E_NOMEM;
        return;
    }
    release_surface(s);
    adopt_surface(s, &pin, w, h, format);
    done->out[AAR_R_DISPLAY_OPEN_BACK] = prepare_window_blit(s);
    update_fit(s);
    done->result = AAR_OK;
    done->out[AAR_R_DISPLAY_OPEN_PITCH] = pitch;
    done->out[AAR_R_DISPLAY_OPEN_FRONT] = token;
}

static int display_op_change_buffer(void *ctx, int to_back)
{
    struct aar_serve *s = ctx;

    if (!s->gfx.screen || !s->gfx.buf_front || !s->gfx.buf_back ||
        !X_CHANGE_SCREEN_BUFFER(s->gfx.screen, to_back ? s->gfx.buf_back : s->gfx.buf_front))
        return 0;
    s->gfx.safe_pending = aar_serve_screen_safe_started(s->gfx.safe_pending);
    return 1;
}

static void display_op_pan(void *ctx, uint32_t page)
{
    struct aar_serve *s = ctx;

    s->gfx.screen->ViewPort.RasInfo->RyOffset = (WORD)(page * s->core.display.height);
    X_SCROLL_VPORT(&s->gfx.screen->ViewPort);
}

static void display_op_wait_tof(void *ctx)
{
    struct aar_serve *s = ctx;

    /* The present just before it waited for the board's own blank. */
    if (s->gfx.blank_waited) {
        s->gfx.blank_waited = 0;
        return;
    }
    X_WAIT_TOF();
}

static void display_op_load_rgb32(void *ctx, const uint32_t *table)
{
    struct aar_serve *s = ctx;

    X_LOAD_RGB32(&s->gfx.screen->ViewPort, (ULONG *)table);
}

static void display_op_close(void *ctx)
{
    struct aar_serve *s = ctx;

    close_display(s);
}

/* The display table of the built-in backend; the instance copies it and sets ctx. */
static const struct aar_serve_display_ops aar_serve_gfx_backend = {
    NULL, display_op_open, display_op_change_buffer, display_op_pan,
    display_op_wait_tof, display_op_load_rgb32, display_op_close,
    display_op_present, display_op_info, display_op_modes, display_op_resize,
    display_op_set_title, display_op_set_pointer,
    NULL /* no vertical blank of an RTG display: DISPLAY_VBLANK answers AAR_E_NOSYS */
};
