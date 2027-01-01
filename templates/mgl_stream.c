/* Stream the same RGB565 picture three ways through the AAR GL binding.
 * SPDX-License-Identifier: MIT
 */
#include "aar/app.h"
#include "aar/ext_zz9000.h"
#include "aar/note.h"

#include <stdio.h>
#include <string.h>

AAR_NOTE(0, 0, AAR_GROUP_DISPLAY | AAR_GROUP_GL, 0)

#define GL_QUADS                 0x0007
#define GL_COLOR_BUFFER_BIT      0x4000
#define GL_TEXTURE_2D            0x0de1
#define GL_PROJECTION            0x1701
#define GL_MODELVIEW             0x1700
#define GL_RGB                   0x1907
#define GL_RGBA                  0x1908
#define GL_UNSIGNED_BYTE         0x1401
#define GL_UNSIGNED_SHORT_5_6_5  0x8363
#define GL_TEXTURE_ENV           0x2300
#define GL_TEXTURE_ENV_MODE      0x2200
#define GL_REPLACE               0x1e01
#define GL_TEXTURE_MIN_FILTER    0x2801
#define GL_TEXTURE_MAG_FILTER    0x2800
#define GL_TEXTURE_WRAP_S        0x2802
#define GL_TEXTURE_WRAP_T        0x2803
#define GL_NEAREST               0x2600
#define GL_CLAMP_TO_EDGE         0x812f
#define GL_GENERATE_MIPMAP       0x8191
#define GL_UNPACK_SWAP_BYTES     0x0cf0
#define GL_UNPACK_ROW_LENGTH     0x0cf2
#define GL_UNPACK_SKIP_ROWS      0x0cf3
#define GL_UNPACK_SKIP_PIXELS    0x0cf4
#define GL_RENDERER              0x1f01

enum { W = 496, H = 384, TW = W / 2, TH = H / 2, SIDE = 256,
       SCREEN_W = 640, SCREEN_H = 480, DRAW_H = 360, WARMUP = 2, FRAMES = 16,
       STEADY = 60, LAST = WARMUP + STEADY + 1, PRESENTED = LAST + 1 };
enum input { NATIVE, SWAPPED, RGBA };
static const char *const names[] = { "565", "swap565", "rgba8" };
typedef struct { uint8_t r, g, b, a; } pixel;

static uint32_t textures[4];
static uint16_t source[W * H];
static union {
    uint16_t swapped[W * H];
    pixel rgba[W * H];
} packed;
static pixel readback[SCREEN_W * DRAW_H];
static uint16_t native_scaled[SCREEN_W * DRAW_H];

/* --trace: aar_time_us values, kept until the timed frames are over. */
static struct {
    uint64_t base, done[PRESENTED], submitted[PRESENTED], latch[PRESENTED];
    unsigned latches;
    const char *rejected;
} trace;

/* The call reports only the newest latch, so sample often and keep each
 * new value once. */
static void sample_latch(void)
{
    uint64_t shown = aar_display_last_present_us();
    uint64_t previous = trace.latches ? trace.latch[trace.latches - 1] : 0;
    if (!shown || shown == previous)
        return;
    if (shown < trace.base)
        trace.rejected = "latch before the first frame";
    else if (shown < previous)
        trace.rejected = "latch time decreased";
    else if (trace.latches == PRESENTED)
        trace.rejected = "too many latches";
    else
        trace.latch[trace.latches++] = shown;
}

static void trace_swap(unsigned frame, uint64_t done, uint64_t submitted)
{
    trace.done[frame] = done;
    trace.submitted[frame] = submitted;
    sample_latch();
}

/* The low bits of x and y alone repeat across tile boundaries. Mix in
 * the tile coordinates too, so opposite corners cannot look alike. */
static uint16_t colour(unsigned x, unsigned y, unsigned frame)
{
    unsigned r = (x + 7 * frame + 9 * (y / TH)) & 31;
    unsigned g = (y + 3 * frame + 17 * (x / TW)) & 63;
    unsigned b = (3 * x + 5 * y + frame) & 31;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

static void generate(unsigned frame)
{
    for (unsigned y = 0; y < H; ++y)
        for (unsigned x = 0; x < W; ++x)
            source[y * W + x] = colour(x, y, frame);
}

static const void *pack(enum input mode)
{
    if (mode == NATIVE)
        return source;
    if (mode == SWAPPED) {
        for (unsigned i = 0; i < W * H; ++i)
            packed.swapped[i] = (uint16_t)((source[i] << 8) | (source[i] >> 8));
        return packed.swapped;
    }
    for (unsigned i = 0; i < W * H; ++i) {
        unsigned r = source[i] >> 11, g = (source[i] >> 5) & 63, b = source[i] & 31;
        packed.rgba[i] = (pixel){ (r << 3) | (r >> 2), (g << 2) | (g >> 4),
                                  (b << 3) | (b >> 2), 255 };
    }
    return packed.rgba;
}

static void update(enum input mode, int x, int y, int w, int h, const void *data)
{
    glTexSubImage2D(GL_TEXTURE_2D, 0, x, y, w, h, mode == RGBA ? GL_RGBA : GL_RGB,
                    mode == RGBA ? GL_UNSIGNED_BYTE : GL_UNSIGNED_SHORT_5_6_5, data);
}

static const uint8_t *at(enum input mode, const uint8_t *data, int x, int y)
{
    return data + (y * W + x) * (mode == RGBA ? 4 : 2);
}

static void upload(enum input mode, const uint8_t *data, int tracing)
{
    for (int i = 0; i < 4; ++i) {
        glBindTexture(GL_TEXTURE_2D, textures[i]);
        update(mode, 0, 0, TW, TH, at(mode, data, (i % 2) * TW, (i / 2) * TH));
        if (tracing)
            sample_latch();
    }
}

static void quad(int x, int y, int w, int h, int rows)
{
    const float s = (float)TW / SIDE;
    /* At 384 -> 360 some pixel centres fall exactly on a texel boundary.
     * Bias those ties upward by less than the nearest non-tie (1/15). */
    const float t = h == rows ? 0.0f : 1.0f / (32 * SIDE);
    const float end = t + (float)rows / SIDE;
    glBegin(GL_QUADS);
    glTexCoord2f(0, t);   glVertex2f(x, y);
    glTexCoord2f(s, t);   glVertex2f(x + w, y);
    glTexCoord2f(s, end); glVertex2f(x + w, y + h);
    glTexCoord2f(0, end); glVertex2f(x, y + h);
    glEnd();
}

static void draw(int w, int h)
{
    for (int i = 0; i < 4; ++i) {
        glBindTexture(GL_TEXTURE_2D, textures[i]);
        quad((i % 2) * (w / 2), (i / 2) * (h / 2), w / 2, h / 2, TH);
    }
}

static int gl_error(const char *where)
{
    unsigned error = glGetError();
    if (error)
        printf("stream %s GL error 0x%x\n", where, error);
    return error != 0;
}

enum { PATCH_X = 17, PATCH_Y = 33, PATCH_W = 19, PATCH_H = 13 };

static unsigned compare(const char *what, int bottom, int w, int h, int patched,
                        enum input mode)
{
    unsigned errors = 0, different = 0, adjacent = 0;
    glReadPixels(0, bottom, w, h, GL_RGBA, GL_UNSIGNED_BYTE, readback);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            int sx = x, sy = y;
            if (w == SCREEN_W) {
                sx = (2 * x + 1) * W / (2 * w);
                sy = (2 * y + 1) * H / (2 * h);
            }
            int changed = patched && sx >= PATCH_X && sx < PATCH_X + PATCH_W &&
                                     sy >= PATCH_Y && sy < PATCH_Y + PATCH_H;
            unsigned expected = colour(sx, sy, changed);
            pixel p = readback[y * w + x];
            unsigned got = ((p.r >> 3) << 11) | ((p.g >> 2) << 5) | (p.b >> 3);
            if (w == SCREEN_W) {
                /* Equal mismatch counts need not mean equal pictures. */
                if (mode == NATIVE)
                    native_scaled[y * w + x] = (uint16_t)got;
                else if (got != native_scaled[y * w + x])
                    ++different;
                if (got != expected && p.a == 255) {
                    int neighbour = 0;
                    for (int dy = -1; dy <= 1; ++dy)
                        for (int dx = -1; dx <= 1; ++dx)
                            if ((unsigned)(sx + dx) < W && (unsigned)(sy + dy) < H &&
                                colour(sx + dx, sy + dy, 0) == got)
                                neighbour = 1;
                    adjacent += neighbour;
                }
            }
            if (got != expected || p.a != 255) {
                if (!errors)
                    printf("stream %s first=%d,%d expected=%04x got=%04x alpha=%u\n",
                           what, x, y, expected, got, p.a);
                ++errors;
            }
        }
    }
    if (w == SCREEN_W)
        printf("stream %s scaled adjacent=%u vs_native=%u\n", names[mode], adjacent, different);
    return errors;
}

static int verify(enum input mode)
{
    generate(0);
    upload(mode, pack(mode), 0);
    /* Reuse the client's storage before issuing any draw or fence. */
    generate(1);
    const void *next = pack(mode);
    glClear(GL_COLOR_BUFFER_BIT);
    draw(SCREEN_W, DRAW_H);
    unsigned scaled = compare("scaled", 0, SCREEN_W, DRAW_H, 0, mode);

    /* Leave the old draw queued while patching the same texture. Both
     * versions fit in one framebuffer, with no intervening readback. */
    glClear(GL_COLOR_BUFFER_BIT);
    glBindTexture(GL_TEXTURE_2D, textures[0]);
    quad(0, H, TW, SCREEN_H - H, SCREEN_H - H);
    update(mode, PATCH_X, PATCH_Y, PATCH_W, PATCH_H, at(mode, next, PATCH_X, PATCH_Y));
    draw(W, H);
    unsigned old = compare("old", H, TW, SCREEN_H - H, 0, mode);
    unsigned patched = compare("patched", 0, W, H, 1, mode);

    /* Restore from native words. With the default four-byte alignment the
     * declared 495-pixel row still occupies 496 words, including padding. */
    generate(0);
    glBindTexture(GL_TEXTURE_2D, textures[0]);
    glPixelStorei(GL_UNPACK_SWAP_BYTES, 0);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, W - 1);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, PATCH_X);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, PATCH_Y);
    update(NATIVE, PATCH_X, PATCH_Y, PATCH_W, PATCH_H, source);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, W);
    glPixelStorei(GL_UNPACK_SWAP_BYTES, mode == SWAPPED);
    quad(0, 0, TW, TH, TH);
    unsigned restored = compare("restored", 0, TW, TH, 0, mode);
    printf("stream %s mismatches scaled=%u old=%u patched=%u restored=%u\n",
           names[mode], scaled, old, patched, restored);
    return gl_error("verify") || scaled || old || patched || restored;
}

static int measure(enum input mode, int swap)
{
    uint64_t packing = 0, uploading = 0, drawing = 0, finishing = 0, swapping = 0;
    for (unsigned i = 0; i < WARMUP + FRAMES; ++i) {
        if (aar_should_stop())
            return 1;
        generate(i);
        uint64_t start = aar_time_us();
        const void *data = pack(mode);
        uint64_t ready = aar_time_us();
        upload(mode, data, 0);
        uint64_t uploaded = aar_time_us();
        if (swap)
            glClear(GL_COLOR_BUFFER_BIT);
        draw(SCREEN_W, DRAW_H);
        uint64_t drawn = aar_time_us();
        glFinish();
        uint64_t done = aar_time_us();
        if (swap)
            aar_gl_swap();
        uint64_t shown = swap ? aar_time_us() : done;
        if (gl_error(names[mode]))
            return 1;
        if (i >= WARMUP) {
            packing += ready - start;
            uploading += uploaded - ready;
            drawing += drawn - uploaded;
            finishing += done - drawn;
            swapping += shown - done;
        }
    }
    printf("stream %s %s frames=%d mean_us pack=%lu upload=%lu draw=%lu finish=%lu swap=%lu\n",
           names[mode], swap ? "present" : "offscreen", FRAMES,
           (unsigned long)(packing / FRAMES), (unsigned long)(uploading / FRAMES),
           (unsigned long)(drawing / FRAMES), (unsigned long)(finishing / FRAMES),
           (unsigned long)(swapping / FRAMES));
    return 0;
}

/* Only track the endpoints. On a direct mailbox the tracked swap can
 * wait for a writable buffer where an ordinary swap defers acquisition. */
static int acknowledge(uint64_t id, uint64_t before_swap, uint64_t returned, uint64_t *completed)
{
    aar_present_result result;
    int rc;
    while ((rc = aar_display_present_poll(&result)) == 0) {
        if (aar_should_stop() || aar_time_us() - returned >= 2000000) {
            fputs("stream present wait interrupted or timed out\n", stderr);
            return 1;
        }
        aar_sleep_us(500);
    }
    if (rc != 1 || result.frame_id != id || result.outcome != AAR_PRESENT_ACKNOWLEDGED ||
        result.reason != AAR_PRESENT_REASON_NONE || result.completed_us < before_swap ||
        result.completed_us > aar_time_us()) {
        fprintf(stderr, "stream missing or invalid acknowledgement (poll=%d outcome=%u reason=%u)\n",
                rc, rc == 1 ? (unsigned)result.outcome : 0, rc == 1 ? (unsigned)result.reason : 0);
        return 1;
    }
    *completed = result.completed_us;
    return 0;
}

static int report_trace(int latest)
{
    unsigned dropped = latest ? aar_display_latest_dropped() : 0;
    if (!trace.rejected && trace.latches && trace.latch[trace.latches - 1] > aar_time_us())
        trace.rejected = "latch in the future";
    if (trace.rejected) {
        fprintf(stderr, "stream trace rejected: %s\n", trace.rejected);
        return 1;
    }
    printf("stream trace base_us=%llu frames=%d latches=%u\n",
           (unsigned long long)trace.base, PRESENTED, trace.latches);
    for (unsigned i = 0; i < PRESENTED; ++i)
        printf("swap %u %lu %lu\n", i, (unsigned long)(trace.done[i] - trace.base),
               (unsigned long)(trace.submitted[i] - trace.base));
    fputs("latch", stdout);
    for (unsigned i = 0; i < trace.latches; ++i)
        printf(" %lu", (unsigned long)(trace.latch[i] - trace.base));
    printf("\nstream trace dropped=%u missing=%d\n", dropped,
           PRESENTED - (int)dropped - (int)trace.latches);
    return 0;
}

static int present(const aar_surface *surface, enum input mode, int finish, int tracing)
{
    uint64_t generating = 0, packing = 0, uploading = 0, drawing = 0, finishing = 0, swapping = 0;
    uint64_t first_submit = 0, first_ack = 0, batch_start = 0, steady_start = 0, steady_end = 0;
    unsigned dropped = 0;
    int latest = (surface->caps & AAR_DISPCAP_LATEST) != 0;
    if (!(surface->caps & AAR_DISPCAP_PRESENT_FEEDBACK)) {
        fputs("stream requires present feedback\n", stderr);
        return 1;
    }
    glPixelStorei(GL_UNPACK_SWAP_BYTES, mode == SWAPPED);
    for (unsigned i = 0; i <= LAST; ++i) {
        if (aar_should_stop())
            return 1;
        uint64_t start = aar_time_us();
        if (i == 1)
            batch_start = start;
        if (i == WARMUP + 1)
            steady_start = start;
        if (i == 0)
            trace.base = start;
        generate(i);
        uint64_t generated = aar_time_us();
        const void *data = pack(mode);
        uint64_t ready = aar_time_us();
        upload(mode, data, tracing);
        uint64_t uploaded = aar_time_us();
        glClear(GL_COLOR_BUFFER_BIT);
        draw(SCREEN_W, DRAW_H);
        uint64_t drawn = aar_time_us();
        if (tracing)
            sample_latch();
        if (finish)
            glFinish();
        uint64_t done = finish ? aar_time_us() : drawn;
        if (i != 0 && i != LAST) {
            aar_gl_swap();
            steady_end = aar_time_us();
            if (tracing)
                trace_swap(i, done, steady_end);
            if (i > WARMUP) {
                generating += generated - start;
                packing += ready - generated;
                uploading += uploaded - ready;
                drawing += drawn - uploaded;
                finishing += done - drawn;
                swapping += steady_end - done;
            }
            continue;
        }
        uint64_t id, completed;
        int rc = aar_display_present(surface->id, AAR_PRESENT_GL, &id);
        uint64_t submitted = aar_time_us();
        if (rc != AAR_OK || !id) {
            fprintf(stderr, "stream tracked swap rejected (%d)\n", rc);
            return 1;
        }
        if (tracing)
            trace_swap(i, done, submitted);
        if (acknowledge(id, done, submitted, &completed) || gl_error("present"))
            return 1;
        if (tracing)
            sample_latch();
        if (i == 0) {
            first_submit = submitted - start;
            first_ack = completed - start;
            if (latest)
                dropped = aar_display_latest_dropped();
            continue;
        }
        if (latest)
            dropped = aar_display_latest_dropped() - dropped;
        printf("stream %s %s first_us submit=%lu ack=%lu\n", names[mode],
               finish ? "finish" : "pipeline", (unsigned long)first_submit, (unsigned long)first_ack);
        printf("stream steady frames=%d mean_us generate=%lu pack=%lu upload=%lu draw=%lu "
               "finish=%lu swap=%lu total=%lu\n", STEADY,
               (unsigned long)(generating / STEADY), (unsigned long)(packing / STEADY),
               (unsigned long)(uploading / STEADY), (unsigned long)(drawing / STEADY),
               (unsigned long)(finishing / STEADY), (unsigned long)(swapping / STEADY),
               (unsigned long)((steady_end - steady_start) / STEADY));
        printf("stream batch frames=%d elapsed_us=%lu drain_us=%lu replaced=%u\n", LAST,
               (unsigned long)(completed - batch_start),
               (unsigned long)(completed > submitted ? completed - submitted : 0), dropped);
    }
    return tracing ? report_trace(latest) : 0;
}

static void setup(void)
{
    glViewport(0, 0, SCREEN_W, SCREEN_H);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0, SCREEN_W, 0, SCREEN_H, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glEnable(GL_TEXTURE_2D);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    glGenTextures(4, textures);
    for (int i = 0; i < 4; ++i) {
        glBindTexture(GL_TEXTURE_2D, textures[i]);
        glTexParameteri(GL_TEXTURE_2D, GL_GENERATE_MIPMAP, 0);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, SIDE, SIDE, 0, GL_RGB, GL_UNSIGNED_BYTE, NULL);
    }
    glPixelStorei(GL_UNPACK_ROW_LENGTH, W);
}

int aar_main(int argc, char **argv)
{
    int tracing = argc > 1 && !strcmp(argv[argc - 1], "--trace");
    argc -= tracing;
    int direct = argc > 1 && !strcmp(argv[argc - 1], "--direct");
    argc -= direct;
    int check = argc == 2 && !strcmp(argv[1], "--check");
    int finish = argc == 3 && !strcmp(argv[1], "--finish");
    int profile = finish || (argc == 3 && !strcmp(argv[1], "--pipeline"));
    enum input input = NATIVE;
    if (profile)
        while (input <= RGBA && strcmp(names[input], argv[2]))
            ++input;
    if (input > RGBA || (!profile && (tracing || (!check && (argc != 1 || direct))))) {
        fputs("usage: mgl-stream [--check | (--pipeline|--finish) (565|swap565|rgba8)] "
              "[--direct] [--trace (not with --check)]\n", stderr);
        return 10;
    }
    aar_surface surface;
    if (aar_display_open(SCREEN_W, SCREEN_H, AAR_FMT_RGB565, AAR_DISPLAY_LATEST, &surface) != AAR_OK)
        return 2;
    const aar_gl *gl = direct ? aar_zz9000_gl_bind_flags(surface.id, AAR_ZZ9000_GL_BIND_DIRECT_PRESENT)
                              : aar_gl_bind(surface.id);
    if (!gl) {
        aar_display_close(surface.id);
        return 2;
    }
    const aar_ext_zz9000 *ext = aar_ext(AAR_PLATFORM_ZZ9000, AAR_EXT_ZZ9000_MAIN);
    const uint8_t *renderer = glGetString(GL_RENDERER);
    printf("stream firmware=%s module=%s GL=%u renderer=%s\n",
           AAR_EXT_ZZ9000_COVERS(ext, build_id) && ext->build_id ? ext->build_id : "unknown",
           AAR_EXT_ZZ9000_COVERS(ext, gl_build_id) && ext->gl_build_id ? ext->gl_build_id : "unknown",
           (unsigned)gl->version, renderer ? (const char *)renderer : "unknown");
    printf("stream bind=%s 640x480 RGB565 layout=%u latest=%u\n",
           direct ? "direct-request" : "aar_gl_bind",
           (unsigned)surface.layout, !!(surface.caps & AAR_DISPCAP_LATEST));
    setup();
    int failed = gl_error("setup");
    if (!failed && profile) {
        failed = present(&surface, input, finish, tracing);
    } else if (!failed) {
        for (enum input mode = NATIVE; mode <= RGBA && !aar_should_stop(); ++mode) {
            glPixelStorei(GL_UNPACK_SWAP_BYTES, mode == SWAPPED);
            failed |= verify(mode);
            if (!check && (measure(mode, 0) || measure(mode, 1))) {
                failed = 1;
                break;
            }
        }
    }
    glDeleteTextures(4, textures);
    failed |= gl_error("cleanup") || aar_should_stop();
    aar_gl_unbind();
    aar_display_close(surface.id);
    return failed;
}
