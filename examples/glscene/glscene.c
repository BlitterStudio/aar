/* Draw a lit checkerboard cube and a fogged grid with AAR's GL context. */
/* SPDX-License-Identifier: MIT */
#include <aar/app.h>
#include <aar/note.h>

#include "../common/font5x7.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

AAR_NOTE(0, 0, AAR_GROUP_DISPLAY | AAR_GROUP_GL, AAR_GROUP_INPUT)

/* The AAR GL header declares the calls without a system GL header. */
enum {
    GL_LINES = 0x0001, GL_TRIANGLES = 0x0004, GL_QUADS = 0x0007,
    GL_DEPTH_BUFFER_BIT = 0x0100, GL_COLOR_BUFFER_BIT = 0x4000,
    GL_BACK = 0x0405, GL_FRONT = 0x0404, GL_CULL_FACE = 0x0b44,
    GL_LIGHTING = 0x0b50, GL_FOG = 0x0b60, GL_FOG_START = 0x0b63,
    GL_FOG_END = 0x0b64, GL_FOG_MODE = 0x0b65, GL_FOG_COLOR = 0x0b66,
    GL_DEPTH_TEST = 0x0b71, GL_UNPACK_ALIGNMENT = 0x0cf5,
    GL_TEXTURE_2D = 0x0de1, GL_AMBIENT = 0x1200, GL_POSITION = 0x1203,
    GL_COMPILE = 0x1300, GL_UNSIGNED_BYTE = 0x1401, GL_FLOAT = 0x1406,
    GL_AMBIENT_AND_DIFFUSE = 0x1602, GL_MODELVIEW = 0x1700,
    GL_PROJECTION = 0x1701, GL_RGBA = 0x1908, GL_MODULATE = 0x2100,
    GL_TEXTURE_ENV_MODE = 0x2200, GL_TEXTURE_ENV = 0x2300,
    GL_VENDOR = 0x1f00, GL_RENDERER = 0x1f01, GL_VERSION = 0x1f02,
    GL_LINEAR = 0x2601, GL_TEXTURE_MAG_FILTER = 0x2800,
    GL_TEXTURE_MIN_FILTER = 0x2801, GL_LIGHT0 = 0x4000,
    GL_VERTEX_ARRAY = 0x8074, GL_COLOR_ARRAY = 0x8076
};

#define GL_HAS(table, slot) (AAR_GL_COVERS(table, slot) && (table)->slot != NULL)
#define FLOOR_Y (-1.7f)

enum { WIDTH = 640, HEIGHT = 480, TEX_SIZE = 16, GRID_RADIUS = 8,
       GRID_VERTICES = (2 * GRID_RADIUS + 1) * 4, FRAME_US = 20000 };
enum { KEY_MINUS = 0x0b, KEY_EQUALS_PLUS = 0x0c, KEY_SPACE = 0x40,
       KEY_ESCAPE = 0x45, KEY_KP_MINUS = 0x4a, KEY_UP = 0x4c,
       KEY_DOWN, KEY_RIGHT, KEY_LEFT, KEY_KP_PLUS = 0x5e,
       QUAL_REPEAT = 0x0200 };

struct grid_vertex { float xyz[3], rgba[4]; };

struct scene {
    uint32_t texture, landmark;
    bool arrays, lock_arrays, lighting, fog, bitmap;
    float pitch, yaw, distance, spin;
    struct grid_vertex grid[GRID_VERTICES];
};

static const float sky[4] = { 0.055f, 0.093f, 0.14f, 1.0f };

static void upload_checker(uint32_t *texture)
{
    static const uint8_t colours[2][4] = {
        { 36, 104, 151, 255 }, { 183, 239, 249, 255 }
    };
    uint8_t pixels[TEX_SIZE][TEX_SIZE][4];

    for (int y = 0; y < TEX_SIZE; ++y)
        for (int x = 0; x < TEX_SIZE; ++x)
            memcpy(pixels[y][x], colours[((x / 4) ^ (y / 4)) & 1], 4);
    glGenTextures(1, texture);
    glBindTexture(GL_TEXTURE_2D, *texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, TEX_SIZE, TEX_SIZE, 0,
                 GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
}

static void init_grid(struct scene *scene)
{
    struct grid_vertex *v = scene->grid;
    const float r = GRID_RADIUS;

    for (int i = -GRID_RADIUS; i <= GRID_RADIUS; ++i) {
        float tone = i == 0 ? 0.56f : 0.26f;
        for (int j = 0; j < 4; ++j) {
            float end = (j & 1) ? r : -r;
            *v++ = (struct grid_vertex){
                { j < 2 ? (float)i : end, FLOOR_Y, j < 2 ? end : (float)i },
                { tone, tone + 0.12f, tone + 0.18f, 1.0f }
            };
        }
    }
    if (scene->arrays) {
        glVertexPointer(3, GL_FLOAT, sizeof(*v), scene->grid[0].xyz);
        glColorPointer(4, GL_FLOAT, sizeof(*v), scene->grid[0].rgba);
    }
}

static void draw_grid(const struct scene *scene)
{
    if (scene->arrays) {
        glEnableClientState(GL_VERTEX_ARRAY);
        glEnableClientState(GL_COLOR_ARRAY);
        if (scene->lock_arrays)
            glLockArrays(0, GRID_VERTICES);
        glDrawArrays(GL_LINES, 0, GRID_VERTICES);
        if (scene->lock_arrays)
            glUnlockArrays();
        glDisableClientState(GL_COLOR_ARRAY);
        glDisableClientState(GL_VERTEX_ARRAY);
    } else {
        glBegin(GL_LINES);
        for (int i = 0; i < GRID_VERTICES; ++i) {
            glColor4fv(scene->grid[i].rgba);
            glVertex3fv(scene->grid[i].xyz);
        }
        glEnd();
    }
}

static void draw_landmark(void)
{
    static const float base[4][3] = {
        { -2.8f, FLOOR_Y, 0.9f }, { -1.6f, FLOOR_Y, 0.9f },
        { -1.6f, FLOOR_Y, -0.3f }, { -2.8f, FLOOR_Y, -0.3f }
    };
    static const float colour[4][3] = {
        { 0.95f, 0.62f, 0.22f }, { 0.76f, 0.30f, 0.12f },
        { 0.60f, 0.25f, 0.11f }, { 0.90f, 0.45f, 0.18f }
    };

    glBegin(GL_TRIANGLES);
    for (int i = 0; i < 4; ++i) {
        glColor3fv(colour[i]);
        glVertex3fv(base[i]);
        glVertex3fv(base[(i + 1) % 4]);
        glVertex3f(-2.2f, -0.12f, 0.3f);
    }
    glEnd();
}

static void draw_cube(const struct scene *scene)
{
    static const float corner[8][3] = {
        { -1, -1, -1 }, { 1, -1, -1 }, { 1, 1, -1 }, { -1, 1, -1 },
        { -1, -1,  1 }, { 1, -1,  1 }, { 1, 1,  1 }, { -1, 1,  1 }
    };
    static const uint8_t face[6][4] = {
        { 4, 5, 6, 7 }, { 1, 0, 3, 2 }, { 5, 1, 2, 6 },
        { 0, 4, 7, 3 }, { 7, 6, 2, 3 }, { 0, 1, 5, 4 }
    };
    static const float normal[6][3] = {
        { 0, 0, 1 }, { 0, 0, -1 }, { 1, 0, 0 },
        { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }
    };
    static const float uv[4][2] = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
    static const float shade[6] = { 0.92f, 0.66f, 0.74f, 0.82f, 1.0f, 0.52f };

    glRotatef(scene->spin, 0, 1, 0);
    glRotatef(17, 1, 0, 0);
    glEnable(GL_TEXTURE_2D);
    if (scene->lighting)
        glEnable(GL_LIGHTING);
    glBegin(GL_QUADS);
    for (int f = 0; f < 6; ++f) {
        if (scene->lighting)
            glNormal3fv(normal[f]);
        else
            glColor3f(shade[f], shade[f], shade[f]);
        for (int j = 0; j < 4; ++j) {
            glTexCoord2fv(uv[j]);
            glVertex3fv(corner[face[f][j]]);
        }
    }
    glEnd();
    glDisable(GL_TEXTURE_2D);
    if (scene->lighting)
        glDisable(GL_LIGHTING);
}

static void init_scene(struct scene *scene, const aar_gl *gl)
{
    static const float light[4] = { -0.65f, 1.0f, 0.85f, 0.0f };
    static const float ambient[4] = { 0.27f, 0.29f, 0.33f, 1.0f };
    static const float material[4] = { 0.85f, 0.90f, 0.94f, 1.0f };

    scene->arrays = GL_HAS(gl, VertexPointer) && GL_HAS(gl, ColorPointer) &&
                    GL_HAS(gl, EnableClientState) && GL_HAS(gl, DrawArrays) &&
                    GL_HAS(gl, DisableClientState);
    scene->lock_arrays = GL_HAS(gl, LockArrays) && GL_HAS(gl, UnlockArrays);
    scene->lighting = GL_HAS(gl, Lightfv) && GL_HAS(gl, Materialfv) &&
                      GL_HAS(gl, Normal3fv);
    scene->fog = GL_HAS(gl, Fogi) && GL_HAS(gl, Fogf) && GL_HAS(gl, Fogfv);
    scene->bitmap = GL_HAS(gl, RasterPos2i) && GL_HAS(gl, Bitmap);

    upload_checker(&scene->texture);
    init_grid(scene);
    if (GL_HAS(gl, GenLists) && GL_HAS(gl, NewList) && GL_HAS(gl, EndList) &&
        GL_HAS(gl, CallList)) {
        scene->landmark = glGenLists(1);
        if (scene->landmark) {
            glNewList(scene->landmark, GL_COMPILE);
            draw_landmark();
            glEndList();
        }
    }
    glClearColor(sky[0], sky[1], sky[2], sky[3]);
    glCullFace(GL_BACK);
    glEnable(GL_CULL_FACE);
    if (scene->lighting) {
        glMatrixMode(GL_MODELVIEW);
        glLoadIdentity();
        glLightfv(GL_LIGHT0, GL_POSITION, light);
        glLightfv(GL_LIGHT0, GL_AMBIENT, ambient);
        glMaterialfv(GL_FRONT, GL_AMBIENT_AND_DIFFUSE, material);
        glEnable(GL_LIGHT0);
    }
    if (scene->fog) {
        glFogi(GL_FOG_MODE, GL_LINEAR);
        glFogf(GL_FOG_START, 4.0f);
        glFogf(GL_FOG_END, 16.0f);
        glFogfv(GL_FOG_COLOR, sky);
    }
    if (scene->bitmap)
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
}

static void draw_caption(int32_t w, int32_t h)
{
    static const char caption[] = "GL SCENE   ARROWS ORBIT   +/- ZOOM   SPACE PAUSE/PLAY   ESC QUIT";

    /* RasterIX's bitmap path does not support fog. */
    glDisable(GL_DEPTH_TEST);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0, w, 0, h, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glColor3f(0.94f, 0.97f, 1.0f);
    glRasterPos2i(12, h - 18);
    for (const char *p = caption; *p; ++p) {
        const uint8_t *rows = ex_font_rows(*p);
        uint8_t bits[7];

        /* GL takes bottom-up rows with the leftmost bit in bit 7. */
        for (int row = 0; row < 7; ++row)
            bits[row] = (uint8_t)(rows[6 - row] << 3);
        glBitmap(5, 7, 0, 0, 6, 0, bits);
    }
}

static void draw_scene(const struct scene *scene, const aar_surface *surface)
{
    int32_t w = (int32_t)surface->width, h = (int32_t)surface->height;
    double right = 0.42 * (double)w / h;

    glViewport(0, 0, w, h);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    if (scene->fog)
        glEnable(GL_FOG);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glFrustum(-right, right, -0.42, 0.42, 1, 30);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glTranslatef(0, 0, -scene->distance);
    glRotatef(scene->pitch, 1, 0, 0);
    glRotatef(scene->yaw, 0, 1, 0);
    draw_grid(scene);
    if (scene->landmark)
        glCallList(scene->landmark);
    else
        draw_landmark();
    draw_cube(scene);
    if (scene->fog)
        glDisable(GL_FOG);
    if (scene->bitmap)
        draw_caption(w, h);
}

static int frame_status(uint32_t frame)
{
    uint32_t error = glGetError();

    if (!error)
        return 0;
    fprintf(stderr, "glscene: frame %" PRIu32 ": GL error 0x%04" PRIx32 "\n", frame, error);
    return 20;
}

static int check_scene(struct scene *scene, const aar_surface *surface)
{
    const char *vendor = (const char *)glGetString(GL_VENDOR);
    const char *renderer = (const char *)glGetString(GL_RENDERER);
    const char *version = (const char *)glGetString(GL_VERSION);

    for (uint32_t frame = 1; frame <= 3; ++frame) {
        if (aar_should_stop()) {
            fputs("glscene: check stopped before three frames\n", stderr);
            return 20;
        }
        draw_scene(scene, surface);
        glFinish(); /* Complete the rendering without a scanout wait. */
        if (frame_status(frame))
            return 20;
        scene->spin += 12.0f;
    }
    if (!vendor || !renderer || !version) {
        fputs("glscene: could not read GL identity strings\n", stderr);
        return 20;
    }
    printf("glscene: frames=3 error=0 %s %s %.40s\n", vendor, renderer, version);
    return 0;
}

static float clamp(float value, float min, float max)
{
    return value < min ? min : value > max ? max : value;
}

static float wrap(float angle)
{
    return angle < 0.0f ? angle + 360.0f : angle >= 360.0f ? angle - 360.0f : angle;
}

static bool control(struct scene *scene, const aar_event *event, bool *moving)
{
    switch (event->code) {
    case KEY_UP:    scene->pitch = clamp(scene->pitch + 5.0f, 8.0f, 75.0f); break;
    case KEY_DOWN:  scene->pitch = clamp(scene->pitch - 5.0f, 8.0f, 75.0f); break;
    case KEY_LEFT:  scene->yaw = wrap(scene->yaw - 5.0f); break;
    case KEY_RIGHT: scene->yaw = wrap(scene->yaw + 5.0f); break;
    case KEY_EQUALS_PLUS:
    case KEY_KP_PLUS:  scene->distance = clamp(scene->distance - 0.5f, 4.0f, 12.0f); break;
    case KEY_MINUS:
    case KEY_KP_MINUS: scene->distance = clamp(scene->distance + 0.5f, 4.0f, 12.0f); break;
    case KEY_SPACE:
        if (event->buttons & QUAL_REPEAT)
            return false;
        *moving = !*moving;
        return false;
    default:
        return false;
    }
    return true;
}

static int play_scene(struct scene *scene, aar_surface *surface)
{
    bool moving = true, dirty = true;
    uint64_t last = aar_time_us();
    uint32_t frame = 0;

    while (!aar_should_stop()) {
        aar_event events[16];
        uint32_t n;
        bool was_moving = moving;
        int rc = aar_event_poll(events, 16, &n);

        if (rc != AAR_OK) {
            fprintf(stderr, "glscene: event poll failed (%d)\n", rc);
            return 20;
        }
        for (uint32_t i = 0; i < n; ++i) {
            const aar_event *e = &events[i];
            if (e->type == AAR_EV_STOP)
                return 5;
            if (e->type == AAR_EV_CLOSE_REQUEST ||
                (e->type == AAR_EV_KEY_DOWN && e->code == KEY_ESCAPE))
                return 0;
            if (e->type == AAR_EV_RESIZE && (surface->caps & AAR_DISPCAP_RESIZE) &&
                e->dx > 0 && e->dy > 0) {
                rc = aar_display_resize(surface->id, (uint32_t)e->dx, (uint32_t)e->dy, surface);
                if (rc != AAR_OK) {
                    if (aar_should_stop())
                        return 5;
                    fprintf(stderr, "glscene: display resize failed (%d)\n", rc);
                    return 20;
                }
                dirty = true;
            }
            if (e->type == AAR_EV_KEY_DOWN && control(scene, e, &moving))
                dirty = true;
        }
        uint64_t now = aar_time_us();
        if (moving != was_moving)
            last = now;
        if (moving && now - last >= FRAME_US) {
            scene->spin = wrap(scene->spin + (float)((now - last) % 6000000u) * 0.00006f);
            last = now;
            dirty = true;
        }
        if (!dirty) {
            aar_sleep_us(10000);
            continue;
        }
        draw_scene(scene, surface);
        aar_gl_swap();
        if (frame_status(++frame))
            return 20;
        dirty = false;
    }
    return 5;
}

int aar_main(int argc, char **argv)
{
    aar_surface surface;
    struct scene scene = { .pitch = 24.0f, .yaw = 15.0f, .distance = 7.0f, .spin = 26.0f };
    bool check = argc == 2 && strcmp(argv[1], "--check") == 0;
    int rc;

    if (argc != 1 && !check) {
        fputs("usage: glscene [--check]\n", stderr);
        return 10;
    }
    rc = aar_display_open(WIDTH, HEIGHT, AAR_FMT_BGRA8888,
                          AAR_DISPLAY_WINDOW | AAR_DISPLAY_RESIZABLE |
                          AAR_DISPLAY_CLOSE_REQUEST | (check ? 0u : AAR_DISPLAY_VSYNC),
                          &surface);
    if (rc != AAR_OK) {
        fprintf(stderr, "glscene: display open failed (%d)\n", rc);
        return 20;
    }
    (void)aar_display_set_title(surface.id, "AAR GL scene");
    const aar_gl *gl = aar_gl_bind(surface.id);
    if (!gl) {
        fputs("glscene: aar_gl_bind returned NULL (no GL context)\n", stderr);
        aar_display_close(surface.id);
        return 20;
    }
    init_scene(&scene, gl);
    rc = check ? check_scene(&scene, &surface) : play_scene(&scene, &surface);
    if (scene.landmark && GL_HAS(gl, DeleteLists))
        glDeleteLists(scene.landmark, 1);
    glDeleteTextures(1, &scene.texture);
    aar_gl_unbind();
    aar_display_close(surface.id);
    return rc;
}
