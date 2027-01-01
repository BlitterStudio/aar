/* Dynamic, interleaved vertex arrays through the AAR GL binding.
 * SPDX-License-Identifier: MIT
 */
#include "aar/app.h"
#include "aar/ext_zz9000.h"
#include "aar/note.h"

#include <stdio.h>
#include <string.h>

AAR_NOTE(0, 0, AAR_GROUP_DISPLAY | AAR_GROUP_GL, 0)

#define GL_QUADS            0x0007
#define GL_DEPTH_TEST       0x0b71
#define GL_SCISSOR_TEST     0x0c11
#define GL_TEXTURE_2D       0x0de1
#define GL_UNSIGNED_BYTE    0x1401
#define GL_FLOAT            0x1406
#define GL_MODELVIEW        0x1700
#define GL_PROJECTION       0x1701
#define GL_RGBA             0x1908
#define GL_FLAT             0x1d00
#define GL_SMOOTH           0x1d01
#define GL_RENDERER         0x1f01
#define GL_COLOR_BUFFER_BIT 0x4000
#define GL_VERTEX_ARRAY     0x8074
#define GL_COLOR_ARRAY      0x8076

enum { W = 496, H = 384, SCREEN_W = 640, SCREEN_H = 480,
       MAX_QUADS = 2452, WARMUP = 2, FRAMES = 16 };

typedef struct { uint8_t r, g, b, a; } colour;
typedef struct { float x, y, z; colour rgba; } vertex;
_Static_assert(sizeof(vertex) == 16, "XYZ float and RGBA8 must be interleaved");

/* With side zero, divide the whole rectangle into disjoint integer tiles.
 * Otherwise keep the tile centres and draw overlapping squares in row order. */
struct workload { int quads, rows, side, shade; };
static const struct workload cases[] = {
    { 0, 0, 0, GL_FLAT }, { 1, 1, 0, GL_FLAT }, { 64, 8, 0, GL_FLAT },
    { 512, 20, 0, GL_FLAT }, { 1769, 37, 0, GL_FLAT }, { MAX_QUADS, 44, 0, GL_FLAT },
    { 1769, 37, 4, GL_FLAT }, { 1769, 37, 16, GL_FLAT }, { 1769, 37, 32, GL_FLAT },
    /* Six indices per quad. Straddle the 2048 and 8192 index boundaries
     * with the same expected image for both shade models. */
    { 1365, 33, 0, GL_FLAT }, { 1366, 33, 0, GL_FLAT },
    { 341, 16, 0, GL_SMOOTH }, { 342, 16, 0, GL_SMOOTH },
    { 1365, 33, 0, GL_SMOOTH }, { 1366, 33, 0, GL_SMOOTH }
};
static vertex vertices[MAX_QUADS * 4];
static colour readback[SCREEN_W * SCREEN_H];
static uint16_t expected[H][W];

static uint16_t rgb565(colour c)
{
    return (uint16_t)(((c.r >> 3) << 11) | ((c.g >> 2) << 5) | (c.b >> 3));
}

static int square_start(int lo, int hi, int side, int limit)
{
    int start = (lo + hi - side) / 2;
    return start < 0 ? 0 : start > limit - side ? limit - side : start;
}

/* Use exact RGB565 colours so rounding by the target cannot hide an
 * ordering or coverage error. Keep blue nonzero to distinguish the clear. */
static colour quad_colour(unsigned index)
{
    unsigned r = index & 31, g = (index >> 5) & 63, b = 1 + index % 31;
    return (colour){ (r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2), 255 };
}

static void generate(struct workload w, int frame, int check)
{
    if (check)
        memset(expected, 0, sizeof(expected));
    for (int row = 0; row < w.rows; ++row) {
        int first = row * w.quads / w.rows;
        int columns = (row + 1) * w.quads / w.rows - first;
        int y0 = row * H / w.rows;
        int y1 = (row + 1) * H / w.rows;
        if (w.side) {
            y0 = square_start(y0, y1, w.side, H);
            y1 = y0 + w.side;
        }
        for (int col = 0; col < columns; ++col) {
            int x0 = col * W / columns;
            int x1 = (col + 1) * W / columns;
            if (w.side) {
                x0 = square_start(x0, x1, w.side, W);
                x1 = x0 + w.side;
            }
            int i = first + col;
            if (frame % 2 == 0) {
                int left = W - x1;
                x1 = W - x0;
                x0 = left;
            }
            colour c = quad_colour(i * 73u + frame * 71u);
            vertex *v = vertices + 4 * i;
            v[0] = (vertex){ x0, y0, 0, c };
            v[1] = (vertex){ x1, y0, 0, c };
            v[2] = (vertex){ x1, y1, 0, c };
            v[3] = (vertex){ x0, y1, 0, c };
            if (check) {
                /* The first triangle does not contain corner 3. It must
                 * still use that corner's colour when the quad is split. */
                if (w.shade == GL_FLAT) {
                    v[0].rgba.r ^= 255;
                    v[1].rgba.g ^= 255;
                    v[2].rgba.b ^= 255;
                }
                uint16_t pixel = rgb565(c);
                for (int y = y0; y < y1; ++y)
                    for (int x = x0; x < x1; ++x)
                        expected[y][x] = pixel;
            }
        }
    }
}

static int compare(int width, int height)
{
    int errors = 0;
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            unsigned want = x < W && y < H ? expected[y][x] : 0xf81f;
            colour c = readback[y * width + x];
            unsigned got = rgb565(c);
            if (got != want || c.a != 255) {
                if (!errors)
                    printf("vertices first=%d,%d expected=%04x got=%04x alpha=%u\n",
                           x, y, want, got, (unsigned)c.a);
                ++errors;
            }
        }
    }
    return errors;
}

enum mode { READ_EACH, NO_READBACK, CHECK_ONLY };

static int run(struct workload w, enum mode mode)
{
    uint64_t clear = 0, draw = 0, finish = 0, read = 0;
    int errors = 0;
    int last = mode == CHECK_ONLY ? 1 : WARMUP + FRAMES;
    const char *shade = w.shade == GL_FLAT ? "flat" : "smooth";
    glShadeModel(w.shade);
    for (int frame = 0; frame <= last; ++frame) {
        if (aar_should_stop())
            return 1;
        /* Check both orientations before timing. Only 496x384 reads enter
         * the means; don't paint the reference image during measured frames. */
        int check = frame < 2;
        int width = frame == 0 ? SCREEN_W : W;
        int height = frame == 0 ? SCREEN_H : H;
        generate(w, frame, check);
        uint64_t t0 = aar_time_us();
        glClear(GL_COLOR_BUFFER_BIT);
        uint64_t t1 = aar_time_us();
        glDrawArrays(GL_QUADS, 0, 4 * w.quads);
        uint64_t t2 = aar_time_us();
        glFinish();
        uint64_t t3 = aar_time_us();
        uint64_t t4 = t3;
        if (mode == READ_EACH || check || frame == last) {
            glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, readback);
            if (mode == READ_EACH)
                t4 = aar_time_us();
        }
        unsigned error = glGetError();
        if (error) {
            printf("vertices quads=%d side=%d frame=%d GL error 0x%x\n",
                   w.quads, w.side, frame, error);
            return 1;
        }
        if (mode == NO_READBACK && frame == last) {
            generate(w, frame, 1);
            check = 1;
        }
        if (check)
            errors += compare(width, height);
        if (frame > WARMUP) {
            clear += t1 - t0;
            draw += t2 - t1;
            finish += t3 - t2;
            read += t4 - t3;
        }
    }
    printf("vertices %s quads=%d side=%d pixels=%d mismatches=%d\n", shade, w.quads, w.side,
           w.side ? w.quads * w.side * w.side : w.quads ? W * H : 0, errors);
    if (mode != CHECK_ONLY)
        printf("vertices %s quads=%d side=%d frames=%d mean_us clear=%lu draw=%lu finish=%lu total=%lu read=%lu\n",
               shade, w.quads, w.side, FRAMES, (unsigned long)(clear / FRAMES),
               (unsigned long)(draw / FRAMES), (unsigned long)(finish / FRAMES),
               (unsigned long)((clear + draw + finish) / FRAMES), (unsigned long)(read / FRAMES));
    return errors != 0;
}

int aar_main(int argc, char **argv)
{
    enum mode mode = READ_EACH;
    if (argc == 2 && !strcmp(argv[1], "--check"))
        mode = CHECK_ONLY;
    else if (argc == 2 && !strcmp(argv[1], "--no-readback"))
        mode = NO_READBACK;
    else if (argc != 1) {
        fputs("usage: mgl-vertices [--check | --no-readback]\n", stderr);
        return 10;
    }
    aar_surface surface;
    if (aar_display_open(SCREEN_W, SCREEN_H, AAR_FMT_RGB565, AAR_DISPLAY_LATEST, &surface) != AAR_OK)
        return 2;
    const aar_gl *gl = aar_gl_bind(surface.id);
    if (!gl) {
        aar_display_close(surface.id);
        return 2;
    }
    const aar_ext_zz9000 *ext = aar_ext(AAR_PLATFORM_ZZ9000, AAR_EXT_ZZ9000_MAIN);
    const uint8_t *renderer = glGetString(GL_RENDERER);
    printf("vertices firmware=%s module=%s GL=%u renderer=%s 640x480 RGB565 layout=%u latest=%u\n",
           AAR_EXT_ZZ9000_COVERS(ext, build_id) && ext->build_id ? ext->build_id : "unknown",
           AAR_EXT_ZZ9000_COVERS(ext, gl_build_id) && ext->gl_build_id ? ext->gl_build_id : "unknown",
           (unsigned)gl->version, renderer ? (const char *)renderer : "unknown",
           (unsigned)surface.layout, !!(surface.caps & AAR_DISPCAP_LATEST));
    printf("vertices readback=%s\n", mode == READ_EACH ? "per-frame" : "verification-only");
    glViewport(0, 0, SCREEN_W, SCREEN_H);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0, SCREEN_W, 0, SCREEN_H, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_TEXTURE_2D);
    glClearColor(1, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glClearColor(0, 0, 0, 1);
    glScissor(0, 0, W, H);
    glEnable(GL_SCISSOR_TEST);
    glVertexPointer(3, GL_FLOAT, sizeof(vertex), &vertices[0].x);
    glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(vertex), &vertices[0].rgba);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    int failed = 0;
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]) && !aar_should_stop(); ++i)
        failed |= run(cases[i], mode);
    glDisableClientState(GL_COLOR_ARRAY);
    glDisableClientState(GL_VERTEX_ARRAY);
    failed |= glGetError() != 0 || aar_should_stop();
    aar_gl_unbind();
    aar_display_close(surface.id);
    return failed;
}
