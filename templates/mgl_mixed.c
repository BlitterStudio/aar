/* Mix a textured RGB565 stream and a flat-quad array overlay in one AAR GL
 * context, and check every pixel.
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
#define GL_DEPTH_TEST            0x0b71
#define GL_TEXTURE_2D            0x0de1
#define GL_PROJECTION            0x1701
#define GL_MODELVIEW             0x1700
#define GL_FLOAT                 0x1406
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
#define GL_FLAT                  0x1d00
#define GL_SMOOTH                0x1d01
#define GL_VERTEX_ARRAY          0x8074
#define GL_COLOR_ARRAY           0x8076
#define GL_RENDERER              0x1f01

enum { W = 496, H = 384, TW = W / 2, TH = H / 2, SIDE = 256,
       SCREEN_W = 640, SCREEN_H = 480, DRAW_H = 360,
       COLS = 37, MAX_QUADS = 1366,
       /* 3 input formats x 4 draw steps x 3 quad counts. */
       CHECKS = 36,
       /* Frames swapped without readback before each checked one. */
       BURST = 2 };
enum input { NATIVE, SWAPPED, RGBA };
enum kind { BOTH, IMAGE, OVERLAY };
static const char *const names[] = { "565", "swap565", "rgba8" };
static const char *const kind_names[] = { "both", "image", "overlay" };
static const enum kind kinds[] = { BOTH, IMAGE, BOTH, OVERLAY };
/* Six indices per quad: every count passes 2,048, the last also 8,192. */
static const int counts[] = { 342, 683, MAX_QUADS };

typedef struct { uint8_t r, g, b, a; } pixel;
typedef struct { float x, y, z; pixel rgba; } vertex;
_Static_assert(sizeof(vertex) == 16, "XYZ float and RGBA8 must be interleaved");

static uint32_t textures[4];
static uint16_t source[W * H];
static union {
    uint16_t swapped[W * H];
    pixel rgba[W * H];
} packed;
static vertex vertices[MAX_QUADS * 4];
static uint16_t expected[SCREEN_W * SCREEN_H];
static pixel readback[SCREEN_W * SCREEN_H];

/* The low bits of x and y alone repeat across tile boundaries. Mix in
 * the tile coordinates too, so opposite corners cannot look alike. */
static uint16_t colour(unsigned x, unsigned y, unsigned frame)
{
    unsigned r = (x + 7 * frame + 9 * (y / TH)) & 31;
    unsigned g = (y + 3 * frame + 17 * (x / TW)) & 63;
    unsigned b = (3 * x + 5 * y + frame) & 31;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

static const void *pack(enum input mode, unsigned frame)
{
    for (unsigned y = 0; y < H; ++y)
        for (unsigned x = 0; x < W; ++x)
            source[y * W + x] = colour(x, y, frame);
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

static void upload(enum input mode, unsigned frame)
{
    const uint8_t *data = pack(mode, frame);
    glPixelStorei(GL_UNPACK_SWAP_BYTES, mode == SWAPPED);
    for (int i = 0; i < 4; ++i) {
        int offset = (i / 2) * TH * W + (i % 2) * TW;
        glBindTexture(GL_TEXTURE_2D, textures[i]);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, TW, TH, mode == RGBA ? GL_RGBA : GL_RGB,
                        mode == RGBA ? GL_UNSIGNED_BYTE : GL_UNSIGNED_SHORT_5_6_5,
                        data + offset * (mode == RGBA ? 4 : 2));
    }
    /* Client storage is ours again as soon as the upload returns. */
    memset(source, 0x5a, sizeof(source));
    memset(&packed, 0xa5, sizeof(packed));
}

static void draw_image(void)
{
    const int w = SCREEN_W / 2, h = DRAW_H / 2;
    const float s = (float)TW / SIDE;
    /* At 384 -> 360 some pixel centres fall exactly on a texel boundary.
     * Bias those ties upward by less than the nearest non-tie (1/15). */
    const float t = 1.0f / (32 * SIDE);
    const float end = t + (float)TH / SIDE;
    for (int i = 0; i < 4; ++i) {
        int x = (i % 2) * w, y = (i / 2) * h;
        glBindTexture(GL_TEXTURE_2D, textures[i]);
        glBegin(GL_QUADS);
        glTexCoord2f(0, t);   glVertex2f(x, y);
        glTexCoord2f(s, t);   glVertex2f(x + w, y);
        glTexCoord2f(s, end); glVertex2f(x + w, y + h);
        glTexCoord2f(0, end); glVertex2f(x, y + h);
        glEnd();
    }
}

/* Disjoint integer rectangles, bottom-up, with gaps that leave the image or
 * the clear colour visible. They move from frame to frame. When check is set,
 * paint the reference too. */
static void overlay(int quads, unsigned frame, int check)
{
    int rows = (quads + COLS - 1) / COLS;
    int shift = (int)(frame % 5);
    for (int i = 0; i < quads; ++i) {
        int col = i % COLS, row = i / COLS;
        int cw = (col + 1) * SCREEN_W / COLS - col * SCREEN_W / COLS;
        int ch = (row + 1) * SCREEN_H / rows - row * SCREEN_H / rows;
        int x0 = col * SCREEN_W / COLS + shift, x1 = x0 + cw / 2;
        int y0 = row * SCREEN_H / rows + shift, y1 = y0 + ch / 2;
        /* Exact RGB565 colour with nonzero blue. */
        unsigned index = (unsigned)i * 73u + frame * 71u;
        unsigned r = index & 31, g = (index >> 5) & 63, b = 1 + index % 31;
        pixel c = { (r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2), 255 };
        vertex *v = vertices + 4 * i;
        v[0] = (vertex){ x0, y0, 0, c };
        v[1] = (vertex){ x1, y0, 0, c };
        v[2] = (vertex){ x1, y1, 0, c };
        v[3] = (vertex){ x0, y1, 0, c };
        /* GL_FLAT takes the last corner; the others must not show. */
        v[0].rgba.r ^= 255;
        v[1].rgba.g ^= 255;
        v[2].rgba.b ^= 255;
        if (check)
            for (int y = y0; y < y1; ++y)
                for (int x = x0; x < x1; ++x)
                    expected[y * SCREEN_W + x] = (uint16_t)((r << 11) | (g << 5) | b);
    }
}

static void render(enum input mode, enum kind kind, int quads, unsigned frame, int check)
{
    static const float clear[3][3] = { { 1, 0, 1 }, { 0, 1, 1 }, { 1, 1, 0 } };
    static const uint16_t clear565[3] = { 0xf81f, 0x07ff, 0xffe0 };
    const float *bg = clear[frame % 3];

    upload(mode, frame);
    glClearColor(bg[0], bg[1], bg[2], 1);
    glClear(GL_COLOR_BUFFER_BIT);
    if (check)
        for (unsigned i = 0; i < SCREEN_W * SCREEN_H; ++i)
            expected[i] = clear565[frame % 3];

    if (kind != OVERLAY) {
        draw_image();
        if (check)
            for (int y = 0; y < DRAW_H; ++y)
                for (int x = 0; x < SCREEN_W; ++x)
                    expected[y * SCREEN_W + x] =
                        colour((2 * x + 1) * W / (2 * SCREEN_W),
                               (2 * y + 1) * H / (2 * DRAW_H), frame);
    }
    if (kind != IMAGE) {
        overlay(quads, frame, check);
        glDisable(GL_TEXTURE_2D);
        glShadeModel(GL_FLAT);
        glEnableClientState(GL_VERTEX_ARRAY);
        glEnableClientState(GL_COLOR_ARRAY);
        glVertexPointer(3, GL_FLOAT, sizeof(vertex), &vertices[0].x);
        glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(vertex), &vertices[0].rgba);
        glDrawArrays(GL_QUADS, 0, 4 * quads);
        /* The arrays must have been consumed by the draw call. */
        memset(vertices, 0xa5, sizeof(vertices));
        glDisableClientState(GL_COLOR_ARRAY);
        glDisableClientState(GL_VERTEX_ARRAY);
        glShadeModel(GL_SMOOTH);
        glEnable(GL_TEXTURE_2D);
    }
}

static unsigned compare(unsigned check, enum input mode, enum kind kind, int quads)
{
    unsigned errors = 0, first = 0, first_got = 0, first_alpha = 0;
    /* Not the reference: a readback that writes nothing must fail. */
    memset(readback, 0, sizeof(readback));
    glReadPixels(0, 0, SCREEN_W, SCREEN_H, GL_RGBA, GL_UNSIGNED_BYTE, readback);
    for (unsigned i = 0; i < SCREEN_W * SCREEN_H; ++i) {
        pixel p = readback[i];
        unsigned got = ((p.r >> 3) << 11) | ((p.g >> 2) << 5) | (p.b >> 3);
        if (got != expected[i] || p.a != 255) {
            if (!errors) {
                first = i;
                first_got = got;
                first_alpha = p.a;
            }
            ++errors;
        }
    }
    if (errors)
        printf("mixed mismatch check=%u mode=%s kind=%s quads=%d count=%u first=%u,%u "
               "expected=%04x got=%04x alpha=%u\n",
               check, names[mode], kind_names[kind], quads, errors, first % SCREEN_W,
               first / SCREEN_W, expected[first], first_got, first_alpha);
    return errors;
}

static int gl_error(const char *where, unsigned check)
{
    unsigned error = glGetError();
    if (error)
        printf("mixed %s check=%u GL error 0x%x\n", where, check, error);
    return error != 0;
}

/* The last swap is tracked, so a stuck presentation fails instead of hanging. */
static int present_last(uint32_t surface_id)
{
    uint64_t id;
    aar_present_result result;
    int rc = aar_display_present(surface_id, AAR_PRESENT_GL, &id);
    if (rc != AAR_OK || !id) {
        fprintf(stderr, "mixed tracked swap rejected (%d)\n", rc);
        return 1;
    }
    uint64_t start = aar_time_us();
    while ((rc = aar_display_present_poll(&result)) == 0) {
        if (aar_should_stop() || aar_time_us() - start >= 2000000) {
            fputs("mixed present wait interrupted or timed out\n", stderr);
            return 1;
        }
        aar_sleep_us(500);
    }
    if (rc != 1 || result.frame_id != id || result.outcome != AAR_PRESENT_ACKNOWLEDGED) {
        fprintf(stderr, "mixed missing or invalid acknowledgement (poll=%d outcome=%u reason=%u)\n",
                rc, rc == 1 ? (unsigned)result.outcome : 0, rc == 1 ? (unsigned)result.reason : 0);
        return 1;
    }
    return 0;
}

static void setup(void)
{
    glViewport(0, 0, SCREEN_W, SCREEN_H);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0, SCREEN_W, 0, SCREEN_H, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glDisable(GL_DEPTH_TEST);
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
    int direct = argc == 2 && !strcmp(argv[1], "--direct");
    if (argc != 1 && !direct) {
        fputs("usage: mgl-mixed [--direct]\n", stderr);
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
    printf("mixed firmware=%s module=%s GL=%u renderer=%s\n",
           AAR_EXT_ZZ9000_COVERS(ext, build_id) && ext->build_id ? ext->build_id : "unknown",
           AAR_EXT_ZZ9000_COVERS(ext, gl_build_id) && ext->gl_build_id ? ext->gl_build_id : "unknown",
           (unsigned)gl->version, renderer ? (const char *)renderer : "unknown");
    int feedback = (surface.caps & AAR_DISPCAP_PRESENT_FEEDBACK) != 0;
    printf("mixed bind=%s 640x480 RGB565 layout=%u latest=%u feedback=%d\n",
           direct ? "direct-request" : "aar_gl_bind",
           (unsigned)surface.layout, !!(surface.caps & AAR_DISPCAP_LATEST), feedback);
    setup();
    int failed = gl_error("setup", 0);
    unsigned checked = 0, bad = 0, mismatches = 0, frame = 0;
    for (unsigned i = 0; i < CHECKS && !failed && !aar_should_stop(); ++i) {
        enum input mode = (enum input)(i % 3);
        enum kind kind = kinds[i % 4];
        int quads = counts[i / 12];
        /* Queue differing mixed frames, so the checked one lands in a reused
         * buffer behind pending swaps. */
        for (unsigned j = 0; j < BURST && !failed; ++j, ++frame) {
            render((enum input)(frame % 3), BOTH, counts[frame % 3], frame, 0);
            failed = gl_error("burst", i);
            aar_gl_swap();
        }
        if (failed)
            break;
        render(mode, kind, quads, frame, 1);
        ++frame;
        unsigned errors = compare(i, mode, kind, quads);
        mismatches += errors;
        bad += errors != 0;
        failed = gl_error("verify", i);
        ++checked;
        if (i + 1 < CHECKS || !feedback)
            aar_gl_swap();
        else
            failed |= present_last(surface.id);
        failed |= gl_error("swap", i);
    }
    glDeleteTextures(4, textures);
    failed |= gl_error("cleanup", checked) || aar_should_stop();
    aar_gl_unbind();
    aar_display_close(surface.id);
    failed |= bad != 0 || checked != CHECKS;
    printf("mixed result=%s checked=%u/%d bad_frames=%u mismatches=%u rendered=%u\n",
           failed ? "FAIL" : "PASS", checked, CHECKS, bad, mismatches, frame);
    return failed;
}
