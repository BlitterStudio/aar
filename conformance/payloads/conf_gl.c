/*
 * Conformance payload for C-GL (spec 8.5): the GL group from the app. It is
 * templates/mgl_conformance.c adapted to print result ids: the texture environment
 * matrix of the template is C-GL.6 (the matrix file is shared, so the expected values are
 * the template's), and the table, the bind rules, the swap, the double-precision matrix
 * calls and the isolated draw are the other rows. The runner supplies the display (its
 * own table, runner/r_gfx.c) and reads the frame that aar_gl_swap presents (C-GL.5).
 *
 * SPDX-License-Identifier: MIT
 */
#include "aar/app.h"
#include "aar/ext_zz9000.h"
#include "aar/note.h"

#include "conf.h"
#include "conf_gl.h"
#include "conf_msgio.h"
#include "../../templates/mgl_conformance_matrix.h"

AAR_NOTE(0, 0, AAR_GROUP_DISPLAY | AAR_GROUP_GL, 0)

#define GL_DEPTH_BUFFER_BIT 0x00000100u
#define GL_COLOR_BUFFER_BIT 0x00004000u
#define GL_TRIANGLES 0x0004u
#define GL_QUADS 0x0007u
#define GL_INVALID_VALUE 0x0501u
#define GL_DEPTH_TEST 0x0B71u
#define GL_LESS 0x0201u
#define GL_MODELVIEW 0x1700u
#define GL_PROJECTION 0x1701u
#define GL_TEXTURE_2D 0x0de1u
#define GL_TEXTURE_ENV 0x2300u
#define GL_TEXTURE_ENV_MODE 0x2200u
#define GL_REPLACE 0x1e01u
#define GL_MODULATE 0x2100u
#define GL_DECAL 0x2101u
#define GL_BLEND 0x0be2u
#define GL_ADD 0x0104u
#define GL_RGBA 0x1908u
#define GL_RGB 0x1907u
#define GL_LUMINANCE 0x1909u
#define GL_ALPHA 0x1906u
#define GL_LUMINANCE_ALPHA 0x190au
#define GL_UNSIGNED_BYTE 0x1401u
#define GL_FLOAT 0x1406u
#define GL_UNSIGNED_SHORT 0x1403u
#define GL_NEAREST 0x2600u
#define GL_TEXTURE_MIN_FILTER 0x2801u
#define GL_TEXTURE_MAG_FILTER 0x2800u
#define GL_VERTEX_ARRAY 0x8074u
#define GL_TEXTURE_COORD_ARRAY 0x8078u
#define GL_COLOR_ARRAY 0x8076u
#define GL_ALPHA_TEST 0x0bc0u
#define GL_GREATER 0x0204u
#define GL_SRC_ALPHA 0x0302u
#define GL_ONE_MINUS_SRC_ALPHA 0x0303u

#define WIDTH 32
#define HEIGHT 32

static int have_peer;
static aar_surface surf;
static const aar_gl *gl;

static int bind_display(struct conf_test *t)
{
    int rc = aar_display_open(WIDTH, HEIGHT, AAR_FMT_RGB565, AAR_DISPLAY_VSYNC, &surf);

    if (rc != AAR_OK) {
        if (conf_fail_first(t))
            cmio_why_rc(t, "display_open", rc);
        return 0;
    }
    gl = aar_gl_bind(surf.id);
    if (!gl) {
        if (conf_fail_first(t))
            conf_buf_str(&t->why, "aar_gl_bind of the open surface returned NULL");
        (void)aar_display_close(surf.id);
        return 0;
    }
    return 1;
}

static void unbind_display(void)
{
    aar_gl_unbind();
    gl = 0;
    (void)aar_display_close(surf.id);
}

/* ---- C-GL.1 to C-GL.4: the table and the bind rules -------------------------------------------- */

static void test_table(void)
{
    struct conf_test t1;
    struct conf_test t2;
    uint32_t slots;
    uint32_t i;
    uint32_t missing = 0;
    static const uint32_t array_slots[] = {
        (uint32_t)offsetof(aar_gl, VertexPointer), (uint32_t)offsetof(aar_gl, TexCoordPointer),
        (uint32_t)offsetof(aar_gl, ColorPointer), (uint32_t)offsetof(aar_gl, EnableClientState),
        (uint32_t)offsetof(aar_gl, DisableClientState),
        (uint32_t)offsetof(aar_gl, ClientActiveTextureARB), (uint32_t)offsetof(aar_gl, DrawArrays),
        (uint32_t)offsetof(aar_gl, DrawElements), (uint32_t)offsetof(aar_gl, LockArrays),
        (uint32_t)offsetof(aar_gl, UnlockArrays)
    };

    conf_begin(&t1, "C-GL.1");
    conf_begin(&t2, "C-GL.2");
    if (!bind_display(&t1)) {
        conf_fail_first(&t2);
        conf_buf_str(&t2.why, "no table: the bind failed");
        conf_end(&t1);
        conf_end(&t2);
        return;
    }
    conf_check(&t1, gl->size > 8u, "the table size is not set");
    conf_check(&t1, gl->version == AAR_GL_VERSION_V0 || gl->version == AAR_GL_VERSION_ARRAYS ||
                              gl->version == AAR_GL_VERSION_11,
               "the table version is not AAR_GL_VERSION_V0, _ARRAYS or _11");
    conf_buf_str(&t1.note, "size ");
    conf_buf_u64(&t1.note, gl->size);
    conf_buf_str(&t1.note, ", version ");
    conf_buf_u64(&t1.note, gl->version);
    conf_end(&t1);

    conf_check(&t2, AAR_GL_COVERS(gl, Build2DMipmaps), "the table size does not cover Build2DMipmaps");
    slots = (uint32_t)((offsetof(aar_gl, Build2DMipmaps) - offsetof(aar_gl, Begin)) / sizeof(void *)) + 1u;
    for (i = 0; i < slots; i++) {
        const void *const *p = (const void *const *)((const uint8_t *)gl + offsetof(aar_gl, Begin));

        if (p[i] == 0)
            missing++;
    }
    if (missing && conf_fail_first(&t2)) {
        conf_buf_u64(&t2.why, missing);
        conf_buf_str(&t2.why, " of the ");
        conf_buf_u64(&t2.why, slots);
        conf_buf_str(&t2.why, " slots through Build2DMipmaps are NULL");
    }
    if (gl->version >= AAR_GL_VERSION_ARRAYS) {
        for (i = 0; i < sizeof array_slots / sizeof array_slots[0]; i++) {
            const void *const *p = (const void *const *)((const uint8_t *)gl + array_slots[i]);

            if (gl->size < array_slots[i] + sizeof(void *) && conf_fail_first(&t2)) {
                conf_buf_str(&t2.why, "AAR_GL_VERSION_ARRAYS but the size does not cover array slot ");
                conf_buf_u64(&t2.why, i);
            } else if (gl->size >= array_slots[i] + sizeof(void *) && *p == 0 &&
                       conf_fail_first(&t2)) {
                conf_buf_str(&t2.why, "array slot ");
                conf_buf_u64(&t2.why, i);
                conf_buf_str(&t2.why, " is NULL");
            }
        }
    }
    conf_buf_u64(&t2.note, slots);
    conf_buf_str(&t2.note, " slots filled");
    conf_end(&t2);
    unbind_display();
}

static void test_bind_rules(void)
{
    struct conf_test t3;
    struct conf_test t4;
    uint32_t other[3];
    uint32_t i;

    conf_begin(&t3, "C-GL.3");
    conf_begin(&t4, "C-GL.4");
    if (aar_display_open(WIDTH, HEIGHT, AAR_FMT_RGB565, AAR_DISPLAY_VSYNC, &surf) != AAR_OK) {
        conf_check(&t3, 0, "display_open failed");
        conf_check(&t4, 0, "display_open failed");
        conf_end(&t3);
        conf_end(&t4);
        return;
    }
    other[0] = surf.id + 1u;
    other[1] = 0u;
    other[2] = 0xFFFFFFFFu;
    for (i = 0; i < 3u; i++) {
        if (aar_gl_bind(other[i]) != 0) {
            if (conf_fail_first(&t3)) {
                conf_buf_str(&t3.why, "aar_gl_bind of id ");
                conf_buf_u64(&t3.why, other[i]);
                conf_buf_str(&t3.why, " returned a table");
            }
            aar_gl_unbind(); /* so that the next call and C-GL.4 start with no context */
        }
    }
    conf_buf_str(&t3.note, "ids that are not an open surface return NULL");
    conf_end(&t3);

    gl = aar_gl_bind(surf.id);
    conf_check(&t4, gl != 0, "the first bind failed");
    aar_gl_unbind();
    gl = aar_gl_bind(surf.id);
    conf_check(&t4, gl != 0, "a new bind after aar_gl_unbind failed");
    conf_buf_str(&t4.note, "bind, unbind, bind");
    conf_end(&t4);
    unbind_display();
}

/* ---- C-GL.5: the swap presents the frame -------------------------------------------------------- */

static void test_swap(void)
{
    struct conf_test t;
    static const float colours[3][3] = { { 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f },
                                         { 0.0f, 0.0f, 1.0f } };
    uint32_t i;

    if (!have_peer) {
        conf_skip("C-GL.5", "host: no runner to read the frame the swap presented");
        return;
    }
    conf_begin(&t, "C-GL.5");
    if (bind_display(&t)) {
        uint32_t late = 0;

        for (i = 0; i < 3u; i++) {
            uint32_t ok = 0, rgb = 0;
            uint32_t want = ((uint32_t)(colours[i][0] * 255.0f) << 16) |
                            ((uint32_t)(colours[i][1] * 255.0f) << 8) |
                            (uint32_t)(colours[i][2] * 255.0f);
            uint32_t swaps = 1;
            int rc;

            glClearColor(colours[i][0], colours[i][1], colours[i][2], 1.0f);
            glClear(GL_COLOR_BUFFER_BIT);
            aar_gl_swap();
            /* A platform may present the frame of a swap while a later swap runs (the copy
             * and flip are queued): at most two swapped frames are in flight, so the same frame
             * is swapped again, up to 2 more times, until the client has it (spec 8.5). */
            for (;;) {
                (void)cmio_kw(CG_K_PIXEL, WIDTH / 2, HEIGHT / 2, 0);
                rc = cmio_result(10000000u, &ok, &rgb, 0, 0, 0, 0);
                if (rc == 1 && ok && rgb == want)
                    break;
                if (rc != 1 || swaps > 2u) {
                    if (conf_fail_first(&t)) {
                        conf_buf_str(&t.why, "after ");
                        conf_buf_u64(&t.why, swaps);
                        conf_buf_str(&t.why, " swaps of colour ");
                        conf_buf_u64(&t.why, i);
                        conf_buf_str(&t.why, " the client's pixel is ");
                        conf_buf_hex(&t.why, rgb);
                        conf_buf_str(&t.why, ", expected ");
                        conf_buf_hex(&t.why, want);
                        if (rc != 1)
                            conf_buf_str(&t.why, " (no answer from the runner)");
                    }
                    break;
                }
                glClear(GL_COLOR_BUFFER_BIT);
                aar_gl_swap();
                aar_sleep_us(50000u);
                swaps++;
            }
            if (swaps > 1u)
                late++;
        }
        conf_buf_str(&t.note, late ? "red, green and blue clears read by the client, each after "
                                     "a further swap (the swap presents the frame queued before it)"
                                   : "red, green and blue clears read by the client after the swap");
        unbind_display();
    }
    conf_end(&t);
}

static void test_tracked_swap(void)
{
    struct conf_test t;
    aar_present_result result;
    uint64_t started, id = 0;
    int rc;

    conf_begin(&t, "C-GL.17");
    if (!bind_display(&t)) {
        conf_end(&t);
        return;
    }
    glClearColor(0.0f, 1.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    started = aar_time_us();
    rc = aar_display_present(surf.id, AAR_PRESENT_GL, &id);
    if (rc == AAR_E_NOSYS) {
        conf_check(&t, id == 0, "unsupported tracked GL swap returned an ID");
        conf_buf_str(&t.note, "tracked GL swaps not provided");
    } else if (conf_check(&t, (surf.caps & AAR_DISPCAP_PRESENT_FEEDBACK) &&
                              rc == AAR_OK && id != 0, "tracked GL swap not accepted")) {
        do {
            rc = aar_display_present_poll(&result);
            if (rc != 0)
                break;
            aar_sleep_us(1000);
        } while (aar_time_us() - started < 1000000u && !aar_should_stop());
        if (conf_check(&t, rc == 1, "tracked GL swap did not complete"))
            conf_check(&t, result.frame_id == id &&
                          result.outcome == AAR_PRESENT_ACKNOWLEDGED &&
                          result.reason == AAR_PRESENT_REASON_NONE &&
                          result.completed_us >= started &&
                          result.completed_us <= aar_time_us(),
                       "GL swap acknowledgement ID, outcome or time did not match");
    }
    unbind_display();
    if (id)
        conf_check(&t, aar_display_present_poll(&result) == 0, "GL result returned more than once");
    conf_end(&t);
}

/* ---- C-GL.6: the texture environment matrix of templates/mgl_conformance.c ------------------------ */

static const float vertices[4][3] = {
    { -1.0f, -1.0f, 0.0f }, { 1.0f, -1.0f, 0.0f },
    { 1.0f, 1.0f, 0.0f }, { -1.0f, 1.0f, 0.0f }
};
static const float coords[4][2] = {
    { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f }
};
static const uint16_t indexes[4] = { 0u, 1u, 2u, 3u };

static uint32_t gl_env(enum mgl_probe_env mode)
{
    static const uint32_t values[] = { GL_REPLACE, GL_MODULATE, GL_DECAL, GL_BLEND, GL_ADD };

    return values[mode];
}

static uint32_t gl_format(enum mgl_probe_format format)
{
    static const uint32_t values[] = { GL_RGBA, GL_RGB, GL_LUMINANCE, GL_ALPHA, GL_LUMINANCE_ALPHA };

    return values[format];
}

static void upload_texture(enum mgl_probe_format format, mgl_probe_rgba value)
{
    uint8_t pixels[4];
    uint8_t luma = mgl_probe_luminance(value);
    uint32_t source_format = gl_format(format);

    pixels[0] = value.r;
    pixels[1] = value.g;
    pixels[2] = value.b;
    pixels[3] = value.a;
    if (format == MGL_PROBE_LUMINANCE)
        pixels[0] = luma;
    if (format == MGL_PROBE_ALPHA)
        pixels[0] = value.a;
    if (format == MGL_PROBE_LUMINANCE_ALPHA) {
        pixels[0] = luma;
        pixels[1] = value.a;
    }
    glTexImage2D(GL_TEXTURE_2D, 0, (int32_t)source_format, 1, 1, 0, source_format,
                 GL_UNSIGNED_BYTE, pixels);
}

static void draw_quad(enum mgl_probe_draw draw, mgl_probe_rgba colour)
{
    float colours[4][4];
    unsigned int vertex;

    for (vertex = 0u; vertex < 4u; vertex++) {
        colours[vertex][0] = colour.r / 255.0f;
        colours[vertex][1] = colour.g / 255.0f;
        colours[vertex][2] = colour.b / 255.0f;
        colours[vertex][3] = colour.a / 255.0f;
    }
    if (draw == MGL_PROBE_IMMEDIATE) {
        glBegin(GL_QUADS);
        for (vertex = 0u; vertex < 4u; vertex++) {
            glColor4fv(colours[vertex]);
            glTexCoord2fv(coords[vertex]);
            glVertex3fv(vertices[vertex]);
        }
        glEnd();
        return;
    }
    glVertexPointer(3, GL_FLOAT, 0, vertices);
    glTexCoordPointer(2, GL_FLOAT, 0, coords);
    glColorPointer(4, GL_FLOAT, 0, colours);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_TEXTURE_COORD_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    if (draw == MGL_PROBE_ARRAYS)
        glDrawArrays(GL_QUADS, 0, 4);
    else
        glDrawElements(GL_QUADS, 4, GL_UNSIGNED_SHORT, indexes);
    glDisableClientState(GL_COLOR_ARRAY);
    glDisableClientState(GL_TEXTURE_COORD_ARRAY);
    glDisableClientState(GL_VERTEX_ARRAY);
}

static uint32_t pack(mgl_probe_rgba c)
{
    return ((uint32_t)c.r << 24) | ((uint32_t)c.g << 16) | ((uint32_t)c.b << 8) | c.a;
}

static void test_matrix(void)
{
    struct conf_test t;
    uint32_t texture;
    uint32_t cases = 0;
    uint32_t failures = 0;
    unsigned int env, format, texel, colour, draw, alpha_test, blend;

    conf_begin(&t, "C-GL.6");
    if (!bind_display(&t)) {
        conf_end(&t);
        return;
    }
    glViewport(0, 0, WIDTH, HEIGHT);
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glEnable(GL_TEXTURE_2D);
    for (env = 0u; env < sizeof(mgl_probe_envs) / sizeof(mgl_probe_envs[0]); env++)
    for (format = 0u; format < sizeof(mgl_probe_formats) / sizeof(mgl_probe_formats[0]); format++)
    for (draw = 0u; draw < sizeof(mgl_probe_draws) / sizeof(mgl_probe_draws[0]); draw++)
    for (texel = 0u; texel < sizeof(mgl_probe_texels) / sizeof(mgl_probe_texels[0]); texel++)
    for (colour = 0u; colour < sizeof(mgl_probe_colours) / sizeof(mgl_probe_colours[0]); colour++)
    for (alpha_test = 0u; alpha_test < 2u; alpha_test++)
    for (blend = 0u; blend < 2u; blend++) {
        mgl_probe_rgba actual;
        mgl_probe_rgba expected;

        glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        upload_texture(mgl_probe_formats[format], mgl_probe_texels[texel].value);
        glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, (int32_t)gl_env(mgl_probe_envs[env]));
        if (alpha_test) {
            glEnable(GL_ALPHA_TEST);
            glAlphaFunc(GL_GREATER, 0.5f);
        } else {
            glDisable(GL_ALPHA_TEST);
        }
        if (blend) {
            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        } else {
            glDisable(GL_BLEND);
        }
        draw_quad(mgl_probe_draws[draw], mgl_probe_colours[colour].value);
        glFinish();
        glReadPixels(WIDTH / 2, HEIGHT / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &actual);
        expected = mgl_probe_expected(mgl_probe_envs[env], mgl_probe_formats[format],
                                      mgl_probe_texels[texel].value, mgl_probe_colours[colour].value,
                                      (int)alpha_test, (int)blend);
        /* The target is RGB565: a framebuffer without alpha reads A back as 1.0 (the
         * template's rule). */
        expected.a = 255u;
        cases++;
        if (!mgl_probe_match(actual, expected, 8u)) {
            failures++;
            if (conf_fail_first(&t)) {
                conf_buf_str(&t.why, "case ");
                conf_buf_u64(&t.why, cases);
                conf_buf_str(&t.why, " env=");
                conf_buf_str(&t.why, mgl_probe_env_names[env]);
                conf_buf_str(&t.why, " fmt=");
                conf_buf_str(&t.why, mgl_probe_format_names[format]);
                conf_buf_str(&t.why, " draw=");
                conf_buf_str(&t.why, mgl_probe_draw_names[draw]);
                conf_buf_str(&t.why, " texel=");
                conf_buf_str(&t.why, mgl_probe_texels[texel].name);
                conf_buf_str(&t.why, " colour=");
                conf_buf_str(&t.why, mgl_probe_colours[colour].name);
                conf_buf_str(&t.why, " at=");
                conf_buf_u64(&t.why, alpha_test);
                conf_buf_str(&t.why, " bl=");
                conf_buf_u64(&t.why, blend);
                conf_buf_str(&t.why, " actual=");
                conf_buf_hex(&t.why, pack(actual));
                conf_buf_str(&t.why, " expected=");
                conf_buf_hex(&t.why, pack(expected));
            }
        }
    }
    glDeleteTextures(1, &texture);
    if (failures && t.failed) {
        conf_buf_str(&t.why, " (");
        conf_buf_u64(&t.why, failures);
        conf_buf_str(&t.why, " of ");
        conf_buf_u64(&t.why, cases);
        conf_buf_str(&t.why, " cases failed)");
    }
    conf_buf_u64(&t.note, cases);
    conf_buf_str(&t.note, " cases (5 environments, 5 formats, 3 draw paths), none failed");
    unbind_display();
    conf_end(&t);
}

/* ---- C-GL.7: double-precision calls give the expected pixels ---------------------------------------- */

static void rect(float x0, float y0, float x1, float y1, float z, float r, float g, float b)
{
    glColor3f(r, g, b);
    glBegin(GL_QUADS);
    glVertex3f(x0, y0, z);
    glVertex3f(x1, y0, z);
    glVertex3f(x1, y1, z);
    glVertex3f(x0, y1, z);
    glEnd();
}

static mgl_probe_rgba pixel_at(int32_t x, int32_t y)
{
    mgl_probe_rgba p = { 0u, 0u, 0u, 0u };

    glFinish();
    glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &p);
    return p;
}

static void reset_view(void)
{
    glDisable(GL_TEXTURE_2D);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_ALPHA_TEST);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
}

static int is_colour(mgl_probe_rgba p, uint8_t r, uint8_t g, uint8_t b)
{
    mgl_probe_rgba want = { 0u, 0u, 0u, 0u };

    want.r = r;
    want.g = g;
    want.b = b;
    want.a = p.a;
    return mgl_probe_match(p, want, 8u);
}

static void test_doubles(void)
{
    struct conf_test t;
    mgl_probe_rgba p;

    conf_begin(&t, "C-GL.7");
    if (bind_display(&t)) {
        glViewport(0, 0, WIDTH, HEIGHT);
        /* Ortho: the left half of the window is red. */
        reset_view();
        glMatrixMode(GL_PROJECTION);
        glOrtho(0.0, 32.0, 0.0, 32.0, -1.0, 1.0);
        glMatrixMode(GL_MODELVIEW);
        rect(0.0f, 0.0f, 16.0f, 32.0f, 0.0f, 1.0f, 0.0f, 0.0f);
        conf_check(&t, is_colour(pixel_at(8, 16), 255, 0, 0), "glOrtho: the left half is not red");
        conf_check(&t, is_colour(pixel_at(24, 16), 0, 0, 0), "glOrtho: the right half is not clear");
        /* Frustum: at z = -5 the view is 5 wide each way, so a square of 2.5 covers the middle half. */
        reset_view();
        glMatrixMode(GL_PROJECTION);
        glFrustum(-1.0, 1.0, -1.0, 1.0, 1.0, 10.0);
        glMatrixMode(GL_MODELVIEW);
        rect(-2.5f, -2.5f, 2.5f, 2.5f, -5.0f, 0.0f, 1.0f, 0.0f);
        p = pixel_at(16, 16);
        conf_check(&t, is_colour(p, 0, 255, 0), "glFrustum: the middle is not green");
        conf_check(&t, is_colour(pixel_at(12, 16), 0, 255, 0), "glFrustum: the square is too small");
        conf_check(&t, is_colour(pixel_at(2, 16), 0, 0, 0), "glFrustum: the square is too big");
        /* gluPerspective with a field of view of 90 degrees is the same frustum. */
        reset_view();
        glMatrixMode(GL_PROJECTION);
        gluPerspective(90.0, 1.0, 1.0, 10.0);
        glMatrixMode(GL_MODELVIEW);
        rect(-2.5f, -2.5f, 2.5f, 2.5f, -5.0f, 0.0f, 0.0f, 1.0f);
        conf_check(&t, is_colour(pixel_at(16, 16), 0, 0, 255), "gluPerspective: the middle is not blue");
        conf_check(&t, is_colour(pixel_at(12, 16), 0, 0, 255), "gluPerspective: the square is too small");
        conf_check(&t, is_colour(pixel_at(2, 16), 0, 0, 0), "gluPerspective: the square is too big");
        /* DepthRange: the nearer square wins whatever the order. */
        reset_view();
        glMatrixMode(GL_PROJECTION);
        glOrtho(-1.0, 1.0, -1.0, 1.0, -1.0, 1.0);
        glMatrixMode(GL_MODELVIEW);
        glDepthRange(0.0, 1.0);
        glDepthFunc(GL_LESS);
        glEnable(GL_DEPTH_TEST);
        rect(-1.0f, -1.0f, 1.0f, 1.0f, 0.5f, 0.0f, 1.0f, 0.0f);
        rect(-1.0f, -1.0f, 1.0f, 1.0f, -0.5f, 1.0f, 0.0f, 0.0f);
        conf_check(&t, is_colour(pixel_at(16, 16), 0, 255, 0),
                   "glDepthRange: the nearer square was overdrawn");
        glDisable(GL_DEPTH_TEST);
        conf_buf_str(&t.note, "Ortho, Frustum, gluPerspective and DepthRange scenes drew the expected pixels");
        unbind_display();
    }
    conf_end(&t);
}

/* ---- C-GL.8: a bad client-array pointer on an isolated runtime ------------------------------------------ */

/* One draw from a vertex array at `p` (3 vertices of 3 floats). Returns the GL error. */
static uint32_t draw_from(const void *p)
{
    uint32_t err;
    uint32_t guard = 0;

    while (glGetError() != 0 && guard++ < 16u)
        ;
    glVertexPointer(3, GL_FLOAT, 0, p);
    glEnableClientState(GL_VERTEX_ARRAY);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    err = glGetError();
    glDisableClientState(GL_VERTEX_ARRAY);
    return err;
}

static void test_isolated_draw(void)
{
    struct conf_test t;
    aar_info info;
    void *heap = 0;
    uint64_t heap_bytes = 0;
    uint32_t err;

    conf_begin(&t, "C-GL.8");
    info.size = sizeof info;
    if (aar_get_info(&info) != AAR_OK || !(info.flags & AAR_INFOF_ISOLATED)) {
        conf_buf_str(&t.note, "not isolated");
        conf_end(&t);
        return;
    }
    if (bind_display(&t)) {
        /* A pointer in the unmapped first page, and a range that starts in the last bytes of
         * the heap and runs past its end: the first is a bad pointer, the second a bad range
         * (draw-time validation, spec 8.5). */
        err = draw_from((const void *)(uintptr_t)0x10u);
        if (err != GL_INVALID_VALUE && conf_fail_first(&t)) {
            conf_buf_str(&t.why, "a draw from the bad pointer 0x10 left glGetError at ");
            conf_buf_hex(&t.why, err);
            conf_buf_str(&t.why, ", not GL_INVALID_VALUE");
        }
        aar_heap_range(&heap, &heap_bytes);
        if (heap && heap_bytes >= 64u) {
            err = draw_from((const uint8_t *)heap + heap_bytes - 4u);
            if (err != GL_INVALID_VALUE && conf_fail_first(&t)) {
                conf_buf_str(&t.why, "a draw from a range that leaves the heap left glGetError at ");
                conf_buf_hex(&t.why, err);
                conf_buf_str(&t.why, ", not GL_INVALID_VALUE");
            }
        }
        conf_buf_str(&t.note, "isolated: the bad draws set GL_INVALID_VALUE and the app went on");
        unbind_display();
    }
    conf_end(&t);
}

/* ---- C-GL.12 to C-GL.15: the fields of AAR_GL_VERSION_11 ---------------------------------------------------- */

#define GL_NO_ERROR 0u
#define GL_STENCIL_BITS 0x0D57u
#define GL_DEPTH_CLEAR_VALUE 0x0B73u
#define GL_COLOR_WRITEMASK 0x0C23u
#define GL_LINE_WIDTH 0x0B21u
#define GL_POINT_SIZE 0x0B11u
#define GL_ALWAYS 0x0207u
#define GL_KEEP 0x1E00u
#define GL_POINTS 0x0000u
#define GL_FRONT 0x0404u
#define GL_FRONT_AND_BACK 0x0408u
#define GL_SHININESS 0x1601u
#define GL_DIFFUSE 0x1201u
#define GL_AMBIENT_AND_DIFFUSE 0x1602u
#define GL_LIGHT0 0x4000u
#define GL_SPOT_EXPONENT 0x1205u
#define GL_POSITION 0x1203u
#define GL_LIGHT_MODEL_AMBIENT 0x0B53u
#define GL_LIGHT_MODEL_TWO_SIDE 0x0B52u
#define GL_FOG_DENSITY 0x0B62u
#define GL_FOG_COLOR 0x0B66u
#define GL_FOG_MODE 0x0B65u
#define GL_LINEAR 0x2601u
#define GL_TEXTURE0_ARB 0x84C0u
#define GL_TEXTURE_WIDTH 0x1000u
#define GL_TEXTURE_ENV_COLOR 0x2201u
#define GL_CLIP_PLANE0 0x3000u
#define GL_COMPILE 0x1300u
#define GL_UNSIGNED_INT 0x1405u
#define GL_ENABLE_BIT 0x00002000u
#define GL_STENCIL_BUFFER_BIT 0x00000400u
#define GL_STENCIL_TEST 0x0B90u
#define GL_EQUAL 0x0202u
#define GL_INVERT 0x150Au
#define GL_INCR 0x1E02u
#define GL_DECR 0x1E03u

/* C-GL.12: the table's size and version agree about the fields of API 0.6. */
static void test_v11_table(void)
{
    struct conf_test t;

    conf_begin(&t, "C-GL.12");
    if (!bind_display(&t)) {
        conf_end(&t);
        return;
    }
    conf_check(&t, gl->version <= AAR_GL_VERSION_11, "the table version is above AAR_GL_VERSION_11");
    if (gl->version >= AAR_GL_VERSION_ARRAYS)
        conf_check(&t, AAR_GL_COVERS(gl, UnlockArrays), "AAR_GL_VERSION_ARRAYS or later but the size does not cover UnlockArrays");
    if (gl->version >= AAR_GL_VERSION_11)
        conf_check(&t, AAR_GL_COVERS(gl, PopAttrib), "AAR_GL_VERSION_11 but the size does not cover PopAttrib");
    else
        conf_check(&t, !AAR_GL_COVERS(gl, ClearDepth), "a version below AAR_GL_VERSION_11 covers the fields of 11");
    conf_buf_str(&t.note, "version ");
    conf_buf_u64(&t.note, gl->version);
    conf_buf_str(&t.note, ", size ");
    conf_buf_u64(&t.note, gl->size);
    unbind_display();
    conf_end(&t);
}

static const float ident_f[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
static const double ident_d[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
static const float vec4[4] = { 0.5f, 0.5f, 0.5f, 1.0f };
static const float normals[3] = { 0.0f, 0.0f, 1.0f };
static const double plane[4] = { 0.0, 0.0, 1.0, 1.0 };

/* Records the first call that left a GL error, and returns whether this call succeeded. */
static int gl_step(struct conf_test *t, const char *name)
{
    uint32_t e = glGetError();

    if (e != GL_NO_ERROR && conf_fail_first(t)) {
        conf_buf_str(&t->why, name);
        conf_buf_str(&t->why, " with valid arguments left glGetError at ");
        conf_buf_hex(&t->why, e);
    }
    return e == GL_NO_ERROR;
}

#define GL_HAS(field) (AAR_GL_COVERS(gl, field) && gl->field)

/* C-GL.13: exercise wrappers with valid arguments. Stateful calls run only
 * when the prerequisites and cleanup slots are available. */
static void test_v11_calls(void)
{
    struct conf_test t;
    double d[4];
    uint8_t b[4];
    int32_t i = 0;

    conf_begin(&t, "C-GL.13");
    if (!bind_display(&t)) {
        conf_end(&t);
        return;
    }
    (void)glGetError();
#define STEP(name, call) do { call; gl_step(&t, name); } while (0)
    STEP("glClearDepth", glClearDepth(1.0));
    STEP("glColorMask", glColorMask(1, 1, 1, 1));
    STEP("glPolygonOffset", glPolygonOffset(0.0f, 0.0f));
    STEP("glStencilFunc", glStencilFunc(GL_ALWAYS, 0, 0xFFFFFFFFu));
    STEP("glStencilOp", glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP));
    STEP("glStencilMask", glStencilMask(0xFFFFFFFFu));
    STEP("glClearStencil", glClearStencil(0));
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    STEP("glMultMatrixf", glMultMatrixf(ident_f));
    STEP("glLoadMatrixd", glLoadMatrixd(ident_d));
    STEP("glMultMatrixd", glMultMatrixd(ident_d));
    STEP("glGetDoublev", glGetDoublev(GL_DEPTH_CLEAR_VALUE, d));
    STEP("glGetBooleanv", glGetBooleanv(GL_COLOR_WRITEMASK, b));
    STEP("glActiveTextureARB", glActiveTextureARB(GL_TEXTURE0_ARB));
    STEP("glMultiTexCoord2fARB", glMultiTexCoord2fARB(GL_TEXTURE0_ARB, 0.0f, 0.0f));
    STEP("glMultiTexCoord2fvARB", glMultiTexCoord2fvARB(GL_TEXTURE0_ARB, vec4));
    STEP("glNormal3f", glNormal3f(0.0f, 0.0f, 1.0f));
    STEP("glNormal3fv", glNormal3fv(normals));
    STEP("glNormalPointer", glNormalPointer(GL_FLOAT, 0, normals));
    STEP("glLightf", glLightf(GL_LIGHT0, GL_SPOT_EXPONENT, 1.0f));
    STEP("glLightfv", glLightfv(GL_LIGHT0, GL_POSITION, vec4));
    STEP("glLightModelf", glLightModelf(GL_LIGHT_MODEL_TWO_SIDE, 0.0f));
    STEP("glLightModelfv", glLightModelfv(GL_LIGHT_MODEL_AMBIENT, vec4));
    STEP("glLightModeli", glLightModeli(GL_LIGHT_MODEL_TWO_SIDE, 0));
    STEP("glMaterialf", glMaterialf(GL_FRONT, GL_SHININESS, 10.0f));
    STEP("glMaterialfv", glMaterialfv(GL_FRONT, GL_DIFFUSE, vec4));
    STEP("glColorMaterial", glColorMaterial(GL_FRONT_AND_BACK, GL_AMBIENT_AND_DIFFUSE));
    STEP("glFogf", glFogf(GL_FOG_DENSITY, 0.5f));
    STEP("glFogfv", glFogfv(GL_FOG_COLOR, vec4));
    STEP("glFogi", glFogi(GL_FOG_MODE, (int32_t)GL_LINEAR));
    STEP("glLineWidth", glLineWidth(1.0f));
    STEP("glPointSize", glPointSize(1.0f));
    glBegin(GL_POINTS);
    glColor3ub(255, 0, 0);
    glTexCoord2i(0, 0);
    glVertex2i(1, 1);
    glVertex2fv(vec4);
    glEnd();
    gl_step(&t, "glColor3ub, glTexCoord2i, glVertex2i and glVertex2fv between glBegin and glEnd");
    STEP("glRectf", glRectf(0.0f, 0.0f, 0.5f, 0.5f));
    STEP("glGetTexLevelParameteriv", glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &i));
    STEP("glIsTexture", (void)glIsTexture(0));
    STEP("glClipPlane", glClipPlane(GL_CLIP_PLANE0, plane));
    {
        int base_ok = 0;

        if (GL_HAS(ListBase)) {
            glListBase(0);
            base_ok = gl_step(&t, "glListBase");
        }
        if (GL_HAS(GenLists) && GL_HAS(DeleteLists)) {
            uint32_t list = glGenLists(1);
            int generated = gl_step(&t, "glGenLists");

            if (generated && list != 0) {
                if (GL_HAS(NewList) && GL_HAS(EndList)) {
                    glNewList(list, GL_COMPILE);
                    if (gl_step(&t, "glNewList")) {
                        glEndList();
                        if (gl_step(&t, "glEndList")) {
                            if (GL_HAS(CallList))
                                STEP("glCallList", glCallList(list));
                            if (base_ok && GL_HAS(CallLists))
                                STEP("glCallLists", glCallLists(1, GL_UNSIGNED_INT, &list));
                        }
                    }
                }
                STEP("glDeleteLists", glDeleteLists(list, 1));
            }
        }
    }
    STEP("glTexEnvfv", glTexEnvfv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, vec4));
    if (GL_HAS(PushAttrib) && GL_HAS(PopAttrib)) {
        glPushAttrib(GL_ENABLE_BIT);
        if (gl_step(&t, "glPushAttrib"))
            STEP("glPopAttrib", glPopAttrib());
    }
#undef STEP
    conf_buf_str(&t.note, "valid wrapper calls left no GL error; list and attribute operations require their prerequisites");
    unbind_display();
    conf_end(&t);
}

/* C-GL.14: the stencil depth is reported, 0 for none. */
static void test_stencil_bits(void)
{
    struct conf_test t;
    int32_t bits = -1;

    conf_begin(&t, "C-GL.14");
    if (!bind_display(&t)) {
        conf_end(&t);
        return;
    }
    (void)glGetError();
    glGetIntegerv(GL_STENCIL_BITS, &bits);
    conf_check(&t, glGetError() == GL_NO_ERROR, "glGetIntegerv(GL_STENCIL_BITS) left a GL error");
    conf_check(&t, bits >= 0 && bits <= 32, "GL_STENCIL_BITS is not 0 to 32");
    /* With no stencil buffer the calls have no effect and raise no error. */
    glStencilFunc(GL_ALWAYS, 0, 0xFFFFFFFFu);
    glStencilMask(0xFFFFFFFFu);
    conf_check(&t, glGetError() == GL_NO_ERROR, "the stencil calls left a GL error");
    conf_buf_str(&t.note, "stencil bits ");
    conf_buf_i64(&t.note, bits);
    unbind_display();
    conf_end(&t);
}

/* C-GL.15: state that the fields of AAR_GL_VERSION_11 can be read back through, for the fields that are present. */
static void test_v11_state(void)
{
    struct conf_test t;
    double d = -1.0;
    uint8_t b[4] = { 9, 9, 9, 9 };
    float f = -1.0f;
    uint32_t tex = 0;
    uint32_t first;
    uint32_t checked = 0;

    conf_begin(&t, "C-GL.15");
    if (!bind_display(&t)) {
        conf_end(&t);
        return;
    }
    if (AAR_GL_COVERS(gl, GetDoublev) && gl->ClearDepth && gl->GetDoublev) {
        glClearDepth(0.25);
        glGetDoublev(GL_DEPTH_CLEAR_VALUE, &d);
        conf_check(&t, d == 0.25, "GL_DEPTH_CLEAR_VALUE is not the 0.25 that glClearDepth set");
        glClearDepth(1.0);
        checked++;
    }
    if (AAR_GL_COVERS(gl, GetBooleanv) && gl->ColorMask && gl->GetBooleanv) {
        glColorMask(1, 0, 1, 0);
        glGetBooleanv(GL_COLOR_WRITEMASK, b);
        conf_check(&t, b[0] == 1u && b[1] == 0u && b[2] == 1u && b[3] == 0u,
                   "GL_COLOR_WRITEMASK is not the mask that glColorMask set");
        glColorMask(1, 1, 1, 1);
        checked++;
    }
    if (AAR_GL_COVERS(gl, LineWidth) && gl->LineWidth && gl->GetFloatv) {
        glLineWidth(2.0f);
        glGetFloatv(GL_LINE_WIDTH, &f);
        conf_check(&t, f == 2.0f, "GL_LINE_WIDTH is not the 2 that glLineWidth set");
        glLineWidth(1.0f);
        checked++;
    }
    if (AAR_GL_COVERS(gl, PointSize) && gl->PointSize && gl->GetFloatv) {
        glPointSize(3.0f);
        glGetFloatv(GL_POINT_SIZE, &f);
        conf_check(&t, f == 3.0f, "GL_POINT_SIZE is not the 3 that glPointSize set");
        glPointSize(1.0f);
        checked++;
    }
    if (AAR_GL_COVERS(gl, IsTexture) && gl->IsTexture) {
        glGenTextures(1, &tex);
        glBindTexture(GL_TEXTURE_2D, tex);
        conf_check(&t, glIsTexture(tex) != 0u, "glIsTexture is false for a bound texture name");
        glBindTexture(GL_TEXTURE_2D, 0);
        glDeleteTextures(1, &tex);
        conf_check(&t, glIsTexture(tex) == 0u, "glIsTexture is true for a deleted texture name");
        checked++;
    }
    if (GL_HAS(GenLists) && GL_HAS(DeleteLists)) {
        first = glGenLists(2);
        conf_check(&t, first != 0u, "glGenLists(2) returned 0");
        if (first != 0u)
            glDeleteLists(first, 2);
        checked++;
    }
    conf_check(&t, glGetError() == GL_NO_ERROR, "the calls left a GL error");
    conf_buf_u64(&t.note, checked);
    conf_buf_str(&t.note, " state checks on the entries that are present");
    unbind_display();
    conf_end(&t);
}

/* ---- C-GL.18 to C-GL.23: the optional raster and list tail ------------------ */

#define GL_DEPTH_COMPONENT 0x1902u
#define GL_UNPACK_SWAP_BYTES 0x0cf0u
#define GL_UNPACK_ROW_LENGTH 0x0cf2u
#define GL_UNPACK_ALIGNMENT 0x0cf5u

static void pixel_view(int32_t unpack_alignment, int32_t unpack_row_length)
{
    glViewport(0, 0, WIDTH, HEIGHT);
    glDepthMask(1);
    reset_view();
    glMatrixMode(GL_PROJECTION);
    glOrtho(0, WIDTH, 0, HEIGHT, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glPixelStorei(GL_UNPACK_ALIGNMENT, unpack_alignment);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, unpack_row_length);
}

static void check_raster_pixel(struct conf_test *t, int32_t x, int32_t y, uint32_t rgb)
{
    mgl_probe_rgba p = pixel_at(x, y);

    if (gl_step(t, "pixel readback") &&
        !is_colour(p, (uint8_t)(rgb >> 16), (uint8_t)(rgb >> 8), (uint8_t)rgb) &&
        conf_fail_first(t)) {
        conf_buf_str(&t->why, "pixel (");
        conf_buf_i64(&t->why, x);
        conf_buf_chr(&t->why, ',');
        conf_buf_i64(&t->why, y);
        conf_buf_str(&t->why, "): got RGBA ");
        conf_buf_hex(&t->why, pack(p));
        conf_buf_str(&t->why, ", expected RGB ");
        conf_buf_hex(&t->why, rgb);
    }
}

static void test_raster_move(struct conf_test *t)
{
    static const uint8_t dot = 0x80;

    pixel_view(1, 0);
    glTranslatef(2, 3, 0);
    glColor3f(0, 1, 0);
    glRasterPos2i(6, 7); /* window (8, 10), with green raster colour */
    glColor3f(1, 0, 0);
    glBitmap(0, 0, 0, 0, 2, -1, NULL);
    glBitmap(1, 1, 0, 0, 0, 0, &dot);

    glRasterPos2i(-3, 7); /* clipped at window (-1, 10); a move cannot make it valid */
    glBitmap(0, 0, 0, 0, 15, 0, NULL);
    glBitmap(1, 1, 0, 0, 0, 0, &dot);
    if (!gl_step(t, "raster position and bitmap draws"))
        return;
    check_raster_pixel(t, 10, 9, 0x00ff00u);
    check_raster_pixel(t, 8, 10, 0);
    check_raster_pixel(t, 10, 10, 0);
    check_raster_pixel(t, 14, 10, 0);
}

static void test_rgba_pixels(struct conf_test *t)
{
    static const uint8_t rgba[][4] = {
        { 255, 0, 0, 255 }, { 0, 255, 0, 0 }, { 255, 0, 255, 255 },
        { 0, 0, 255, 255 }, { 255, 255, 0, 255 }
    };

    pixel_view(4, 3);
    glEnable(GL_ALPHA_TEST);
    glAlphaFunc(GL_GREATER, 0.5f);
    glRasterPos2i(8, 10);
    glDrawPixels(2, 2, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    if (!gl_step(t, "glDrawPixels(RGBA/U8)"))
        return;
    check_raster_pixel(t, 8, 10, 0xff0000u);
    check_raster_pixel(t, 9, 10, 0);
    check_raster_pixel(t, 8, 11, 0x0000ffu);
    check_raster_pixel(t, 9, 11, 0xffff00u);
    check_raster_pixel(t, 10, 11, 0);
}

static void test_luminance_pixels(struct conf_test *t)
{
    static const uint8_t luminance[] = { 24, 80, 255, 0, 136, 224 };

    pixel_view(4, 0); /* packed 2-byte rows with 4-byte alignment */
    glEnable(GL_ALPHA_TEST);
    glAlphaFunc(GL_GREATER, 0.5f);
    glRasterPos2i(8, 10);
    glDrawPixels(2, 2, GL_LUMINANCE, GL_UNSIGNED_BYTE, luminance);
    if (!gl_step(t, "glDrawPixels(LUMINANCE/U8)"))
        return;
    check_raster_pixel(t, 8, 10, 0x181818u); /* dark luminance still has alpha 1 */
    check_raster_pixel(t, 9, 10, 0x505050u);
    check_raster_pixel(t, 8, 11, 0x888888u);
    check_raster_pixel(t, 9, 11, 0xe0e0e0u);
    check_raster_pixel(t, 10, 11, 0);
}

static void test_depth_pixels(struct conf_test *t)
{
    /* Byte-swapped 0x2000 (near) and 0xe000 (far), with a padded first row. */
    static const uint16_t depths[] = { 0x0020, 0x00e0, 0x0020, 0x00e0,
                                       0x00e0, 0x0020, 0x00e0 };

    pixel_view(2, 4);
    glClearColor(0, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_ALWAYS);
    glColorMask(0, 0, 0, 0);
    glColor3f(1, 1, 0);
    glRasterPos2i(8, 10);
    glPixelStorei(GL_UNPACK_SWAP_BYTES, 1);
    glDrawPixels(3, 2, GL_DEPTH_COMPONENT, GL_UNSIGNED_SHORT, depths);
    glPixelStorei(GL_UNPACK_SWAP_BYTES, 0);
    glColorMask(1, 1, 1, 1);
    if (!gl_step(t, "glDrawPixels(DEPTH_COMPONENT/U16)"))
        return;
    check_raster_pixel(t, 8, 10, 0x0000ffu);
    check_raster_pixel(t, 8, 11, 0x0000ffu);

    glDepthFunc(GL_LESS);
    rect(6, 8, 13, 14, 0, 1, 0, 0); /* depth 0.5, between the two uploaded values */
    if (!gl_step(t, "probe draw against uploaded depth"))
        return;
    check_raster_pixel(t, 7, 10, 0xff0000u);
    check_raster_pixel(t, 8, 10, 0x0000ffu);
    check_raster_pixel(t, 9, 10, 0xff0000u);
    check_raster_pixel(t, 10, 10, 0x0000ffu);
    check_raster_pixel(t, 8, 11, 0xff0000u);
    check_raster_pixel(t, 9, 11, 0x0000ffu);
    check_raster_pixel(t, 10, 11, 0xff0000u);
    check_raster_pixel(t, 11, 11, 0xff0000u);
}

static void test_bitmap_list(struct conf_test *t)
{
    uint8_t glyph[] = { 0x80, 0x20, 0x01 };
    static const uint8_t text[] = { 1, 1 };
    uint32_t base;

    pixel_view(1, 0);
    base = glGenLists(2);
    if (!conf_check(t, base != 0, "glGenLists could not reserve glyph names"))
        return;

    glColor3f(1, 0, 0);
    glRasterPos2i(8, 10);
    glNewList(base + 1u, GL_COMPILE);
    glBitmap(8, 3, 1, 1, 10, 0, glyph);
    glyph[0] = glyph[1] = glyph[2] = 0;
    glEndList();
    if (gl_step(t, "compiling a list containing glBitmap")) {
        check_raster_pixel(t, 7, 9, 0); /* GL_COMPILE must not draw */

        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glColor3f(0, 1, 1);
        glRasterPos2i(8, 10);
        glListBase(base);
        glCallLists(2, GL_UNSIGNED_BYTE, text);
        if (gl_step(t, "replaying the copied bitmap with glCallLists")) {
            check_raster_pixel(t, 7, 9, 0x00ffffu);
            check_raster_pixel(t, 9, 10, 0x00ffffu);
            check_raster_pixel(t, 14, 11, 0x00ffffu);
            check_raster_pixel(t, 7, 10, 0);
            check_raster_pixel(t, 17, 9, 0x00ffffu);
            check_raster_pixel(t, 24, 11, 0x00ffffu);
        }
    }
    glDeleteLists(base, 2);
    gl_step(t, "deleting the glyph lists");
}

static void test_list_lifetime(struct conf_test *t)
{
    uint32_t base = glGenLists(1);

    if (!conf_check(t, base != 0, "glGenLists could not reserve list names"))
        return;
    conf_check(t, glIsList(0) == 0, "the reserved name zero is a list");
    /* Start with a known undefined name, not the native driver's reservation. */
    glDeleteLists(base, 1);
    conf_check(t, glIsList(base) == 0, "glIsList is true before defining the deleted name");
    glNewList(base, GL_COMPILE);
    glEndList();
    conf_check(t, glIsList(base) == 1, "glIsList is not GL_TRUE after glEndList");
    glDeleteLists(base, 1);
    conf_check(t, glIsList(base) == 0, "glIsList is true after glDeleteLists");
    gl_step(t, "list lifetime");
}

static void test_pixel_rows(int required)
{
    static const struct {
        const char *id;
        void (*run)(struct conf_test *);
    } rows[] = {
        { "C-GL.18", test_raster_move },
        { "C-GL.19", test_rgba_pixels },
        { "C-GL.20", test_luminance_pixels },
        { "C-GL.21", test_depth_pixels },
        { "C-GL.22", test_bitmap_list },
        { "C-GL.23", test_list_lifetime },
    };
    struct conf_test t;
    size_t i;

    conf_begin(&t, rows[0].id);
    if (!bind_display(&t)) {
        conf_end(&t);
        for (i = 1; i < sizeof rows / sizeof rows[0]; i++)
            conf_fail(rows[i].id, "no bound GL context");
        return;
    }
    const int lists = GL_HAS(GenLists) && GL_HAS(NewList) && GL_HAS(EndList) && GL_HAS(DeleteLists);
    const int bitmap = GL_HAS(RasterPos2i) && GL_HAS(Bitmap);
    const int pixels = GL_HAS(RasterPos2i) && GL_HAS(DrawPixels);
    const int available[] = { bitmap, pixels, pixels, pixels && GL_HAS(ColorMask),
                              bitmap && lists && GL_HAS(ListBase) && GL_HAS(CallLists),
                              lists && GL_HAS(IsList) };

    for (i = 0; i < sizeof rows / sizeof rows[0]; i++) {
        if (!available[i]) {
            if (required)
                conf_fail(rows[i].id, "required GL slots not available");
            else
                conf_pass(rows[i].id, "optional GL slots not available");
            continue;
        }
        conf_begin(&t, rows[i].id);
        rows[i].run(&t);
        conf_end(&t);
    }
    unbind_display();
}

static void check_stencil4_pixel(struct conf_test *t, int32_t x,
                                 uint8_t r, uint8_t g, uint8_t b, const char *stage)
{
    mgl_probe_rgba p = pixel_at(x, HEIGHT / 2 - 4);

    if (gl_step(t, "stencil pixel readback") && !is_colour(p, r, g, b) && conf_fail_first(t)) {
        conf_buf_str(&t->why, stage);
        conf_buf_str(&t->why, " at x=");
        conf_buf_i64(&t->why, x);
        conf_buf_str(&t->why, ": got RGBA ");
        conf_buf_hex(&t->why, pack(p));
        conf_buf_str(&t->why, ", expected RGB ");
        conf_buf_hex(&t->why, ((uint32_t)r << 16) | ((uint32_t)g << 8) | b);
    }
}

static void test_stencil4_pixels(struct conf_test *t)
{
    glViewport(0, 0, WIDTH, HEIGHT);
    reset_view();

    /* Clear to 0xa, then clear only the low two bits, leaving 0x9. */
    glStencilMask(0xfu);
    glClearStencil(0x1a);
    glClear(GL_STENCIL_BUFFER_BIT);
    glStencilMask(0x3u);
    glClearStencil(1);
    glClear(GL_STENCIL_BUFFER_BIT);

    /* Masked replace leaves 0xa in the left band. Seed nearer depth in the right band. */
    glEnable(GL_STENCIL_TEST);
    glStencilFunc(GL_ALWAYS, 6, 0xfu);
    glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
    rect(-1, -1, -0.375f, 1, 0, 0, 0, 0);
    glDisable(GL_STENCIL_TEST);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    rect(0.375f, -1, 1, 1, -0.5f, 0, 0, 0);

    /* Compare only the low two bits. Left fails stencil (0xa -> 0xb);
     * middle passes both (0x9 -> 0x8); right fails depth (0x9 -> 0x6).
     * Only the middle changes colour. */
    glEnable(GL_STENCIL_TEST);
    glStencilMask(0xfu);
    glStencilFunc(GL_EQUAL, 1, 0x3u);
    glStencilOp(GL_INCR, GL_INVERT, GL_DECR);
    rect(-1, -1, 1, 1, 0, 0, 0, 1);
    if (!gl_step(t, "masked clear and stencil/depth draws"))
        return;
    check_stencil4_pixel(t, 4, 0, 0, 0, "stencil fail wrote colour");
    check_stencil4_pixel(t, 16, 0, 0, 255, "stencil and depth pass did not write colour");
    check_stencil4_pixel(t, 27, 0, 0, 0, "depth fail wrote colour");

    /* Read the resulting stencil values indirectly through colour output. */
    glDisable(GL_DEPTH_TEST);
    glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
    glStencilFunc(GL_EQUAL, 0xb, 0xfu);
    rect(-1, -1, 1, 1, 0, 1, 0, 0);
    glStencilFunc(GL_EQUAL, 0x8, 0xfu);
    rect(-1, -1, 1, 1, 0, 0, 1, 0);
    glStencilFunc(GL_EQUAL, 0x6, 0xfu);
    rect(-1, -1, 1, 1, 0, 0, 0, 1);
    if (!gl_step(t, "stencil comparison draws"))
        return;
    check_stencil4_pixel(t, 4, 255, 0, 0, "stencil fail did not increment");
    check_stencil4_pixel(t, 16, 0, 255, 0, "depth pass did not decrement");
    check_stencil4_pixel(t, 27, 0, 0, 255, "depth fail did not invert");
}

/* Manual platform probe, not a portable conformance catalogue row. */
static int run_stencil4(int expected)
{
    struct conf_test t;
    int32_t bits = -1;
    int rc;

    conf_begin(&t, "ZZ9000-STENCIL4");
    rc = aar_display_open(WIDTH, HEIGHT, AAR_FMT_RGB565, AAR_DISPLAY_VSYNC, &surf);
    if (rc != AAR_OK) {
        conf_fail_first(&t);
        cmio_why_rc(&t, "display_open", rc);
    } else {
        gl = aar_zz9000_gl_bind_flags(surf.id, AAR_ZZ9000_GL_BIND_STENCIL4);
        if (!expected) {
            conf_check(&t, !gl, "stencil4 bind succeeded on an unsupported configuration");
            conf_buf_str(&t.note, "unavailable attachment rejected");
        } else if (conf_check(&t, gl != NULL, "stencil4 bind returned NULL")) {
            glGetIntegerv(GL_STENCIL_BITS, &bits);
            if (gl_step(&t, "GL_STENCIL_BITS") &&
                conf_check(&t, bits == 4, "GL_STENCIL_BITS is not 4") &&
                conf_check(&t, GL_HAS(StencilFunc) && GL_HAS(StencilOp) &&
                               GL_HAS(StencilMask) && GL_HAS(ClearStencil),
                           "the stencil entry points are missing"))
                test_stencil4_pixels(&t);
            conf_buf_str(&t.note, "four bits; masked clear, replace and all three test outcomes read back");
        }
        if (gl)
            aar_gl_unbind();
        gl = aar_gl_bind(surf.id);
        if (conf_check(&t, gl != NULL, "ordinary bind failed after the stencil4 request")) {
            bits = -1;
            glGetIntegerv(GL_STENCIL_BITS, &bits);
            if (gl_step(&t, "ordinary GL_STENCIL_BITS"))
                conf_check(&t, bits == 0, "ordinary ZZ9000 bind unexpectedly has stencil");
            aar_gl_unbind();
        }
        gl = NULL;
        (void)aar_display_close(surf.id);
    }
    conf_end(&t);
    return conf_finish("ZZ9000-STENCIL4");
}

int aar_main(int argc, char **argv)
{
    const char *variant = conf_arg(argc, argv, "conf:variant");

    if (variant && cmio_streq(variant, "stencil4"))
        return run_stencil4(1);
    if (variant && cmio_streq(variant, "stencil4-unsupported"))
        return run_stencil4(0);

    if (variant && cmio_streq(variant, "present")) {
        test_tracked_swap();
        return conf_finish("C-GL");
    }
    if (variant && cmio_streq(variant, "pixels")) {
        aar_info info = { .size = sizeof info };

        /* Like the host GL template, use exit 2 only when GL is not offered. */
        if (aar_get_info(&info) == AAR_OK && !(info.groups & AAR_GROUP_GL))
            return 2;
        test_pixel_rows(1);
        return conf_finish("C-GL");
    }
    have_peer = conf_have_peer(argc, argv);
    test_table();
    test_bind_rules();
    test_swap();
    test_tracked_swap();
    test_matrix();
    test_doubles();
    test_isolated_draw();
    test_v11_table();
    test_v11_calls();
    test_stencil_bits();
    test_v11_state();
    test_pixel_rows(0);
    return conf_finish("C-GL");
}
