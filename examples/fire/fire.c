/* SPDX-License-Identifier: MIT */
#include <aar/app.h>
#include <aar/note.h>

#include "../common/font5x7.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

AAR_NOTE(0, 0, AAR_GROUP_DISPLAY | AAR_GROUP_INPUT, 0)

enum {
    WIDTH = 320, HEIGHT = 240, FRAME_US = 16667,
    RAMP_STEPS = 27, WHITE = 4 * RAMP_STEPS, COLORS = WHITE + 1,
    HOT_STEP = 32, SPARK_WIDTH = 8,
    KEY_SPACE = 0x40, KEY_ESCAPE = 0x45, KEY_UP = 0x4c, KEY_DOWN = 0x4d,
    QUAL_REPEAT = 0x0200
};
enum input_result { INPUT_QUIT, INPUT_CONTINUE, INPUT_STOP };

struct fire {
    uint32_t hot, random;
    bool burning;
};

static int error(const char *operation, int rc)
{
    fprintf(stderr, "fire: %s (AAR %d)\n", operation, rc);
    return 20;
}

static bool drawable(const aar_surface *s)
{
    if (s->layout != AAR_LAYOUT_CLUT8) {
        fprintf(stderr, "fire: expected CLUT8, got layout %" PRIu32 "\n", s->layout);
        return false;
    }
    if (!s->back || s->pitch < WIDTH) {
        fputs("fire: no writable 320-pixel back buffer\n", stderr);
        return false;
    }
    return true;
}

static int set_palette(uint32_t id)
{
    uint32_t rgb[COLORS];

    for (uint32_t i = 0; i < RAMP_STEPS; ++i) {
        uint32_t t = i * 255u / RAMP_STEPS;
        rgb[i] = t << 16;                                             /* black to red */
        rgb[RAMP_STEPS + i] = 0xff0000u | (i * 128u / RAMP_STEPS) << 8; /* red to orange */
        rgb[2 * RAMP_STEPS + i] = 0xff0000u | (128u + i * 127u / RAMP_STEPS) << 8;
        rgb[3 * RAMP_STEPS + i] = 0xffff00u | t;                       /* yellow to white */
    }
    rgb[WHITE] = 0xffffffu;
    return aar_display_set_palette(id, 0, COLORS, rgb);
}

static int input(struct fire *f)
{
    aar_event events[16];
    uint32_t n;

    do {
        int rc = aar_event_poll(events, 16, &n);
        if (rc != AAR_OK)
            return rc;
        for (uint32_t i = 0; i < n; ++i) {
            const aar_event *e = &events[i];
            if (e->type == AAR_EV_STOP)
                return INPUT_STOP;
            if (e->type != AAR_EV_KEY_DOWN)
                continue;
            switch (e->code) {
            case KEY_ESCAPE: return INPUT_QUIT;
            case KEY_UP:
                if (f->hot < WIDTH)
                    f->hot += HOT_STEP;
                break;
            case KEY_DOWN:
                if (f->hot > 0)
                    f->hot -= HOT_STEP;
                break;
            case KEY_SPACE:
                if (!(e->buttons & QUAL_REPEAT))
                    f->burning = !f->burning;
                break;
            }
        }
    } while (n == 16);
    return INPUT_CONTINUE;
}

static void seed_row(uint8_t *row, struct fire *f)
{
    uint32_t hot = f->burning ? f->hot : 0u;
    uint32_t left = (WIDTH - hot) / 2u;
    uint32_t right = left + hot;

    memset(row, 0, left);
    for (uint32_t x = left; x < right; x += SPARK_WIDTH) {
        f->random = f->random * 1664525u + 1013904223u;
        memset(row + x, WHITE - (int)(f->random >> 26), SPARK_WIDTH);
    }
    memset(row + right, 0, WIDTH - right);
}

static void spread_row(uint8_t *row, int32_t y)
{
    const uint8_t *below = row + WIDTH;
    const uint8_t *farther = y == HEIGHT - 2 ? below : below + WIDTH;

    row[0] = row[WIDTH - 1] = 0;
    for (int32_t x = 1; x < WIDTH - 1; ++x) {
        uint32_t avg = (uint32_t)(below[x - 1] + below[x] + below[x + 1] + farther[x]) / 4u;
        row[x] = (uint8_t)(avg ? avg - 1u : 0u);
    }
}

static void heat_frame(uint8_t *heat, struct fire *f, bool first)
{
    seed_row(heat + (HEIGHT - 1) * WIDTH, f);
    if (first) {
        /* Warm-start from the source so one submitted frame already shows fire. */
        for (int32_t y = HEIGHT - 2; y >= 0; --y)
            spread_row(heat + y * WIDTH, y);
    } else {
        /* Work top to bottom so the rows below still hold their old heat. */
        for (int32_t y = 0; y < HEIGHT - 1; ++y)
            spread_row(heat + y * WIDTH, y);
    }
}

static void text(const aar_surface *s, uint32_t x, uint32_t y, const char *label)
{
    uint8_t *at = (uint8_t *)s->back + (size_t)y * s->pitch + x;

    for (; *label; ++label, at += 6) {
        const uint8_t *rows = ex_font_rows((unsigned char)*label);
        for (uint32_t r = 0; r < 7; ++r) {
            uint8_t *pixel = at + (size_t)r * s->pitch;
            for (uint32_t c = 0; c < 5; ++c)
                pixel[c] = (rows[r] & (16u >> c)) ? WHITE : 0u;
        }
    }
}

static void draw(const aar_surface *s, const uint8_t *heat)
{
    uint8_t *back = s->back;

    for (uint32_t y = 0; y < HEIGHT; ++y)
        memcpy(back + (size_t)y * s->pitch, heat + y * WIDTH, WIDTH);
    if (s->caps & AAR_DISPCAP_LATEST) {
        char count[sizeof "DROPPED 4294967295"];
        snprintf(count, sizeof count, "DROPPED %" PRIu32, aar_display_latest_dropped());
        text(s, WIDTH - 8u - 6u * (uint32_t)strlen(count), 8, count);
    }
    text(s, 8, 20, "UP/DOWN: HEAT  SPACE: BURN  ESC: QUIT");
}

static int run(aar_surface *s, uint8_t *heat, bool check)
{
    struct fire f = { .hot = 7 * HOT_STEP, .random = 1, .burning = true };
    bool first = true, vsync = true;

    while (!aar_should_stop()) {
        int rc;
        if (!check) {
            rc = input(&f);
            if (rc < 0)
                return error("event poll failed", rc);
            if (rc != INPUT_CONTINUE)
                return rc == INPUT_STOP ? 5 : 0;
        }
        uint64_t deadline = aar_time_us() + FRAME_US;
        heat_frame(heat, &f, first);
        first = false;
        draw(s, heat);
        rc = aar_display_flip(s->id);
        if (rc != AAR_OK)
            return aar_should_stop() ? 5 : error("flip failed", rc);
        if (check) {
            printf("fire: layout %" PRIu32 " palette set %d colours\n", s->layout, COLORS);
            return 0;
        }
        if (aar_should_stop())
            break;
        rc = aar_display_refresh(s);
        if (rc != AAR_OK)
            return error("display refresh failed", rc);
        if (!drawable(s))
            return 20;
        if (vsync) {
            rc = aar_display_vsync();
            if (rc == AAR_E_NOSYS)
                vsync = false;
            else if (rc != AAR_OK)
                return error("vsync hint failed", rc);
        }
        /* A successful hint may not wait at all. Bound the frame rate either way. */
        uint64_t now = aar_time_us();
        if (now < deadline)
            aar_sleep_us((uint32_t)(deadline - now));
    }
    return 5;
}

int aar_main(int argc, char **argv)
{
    aar_surface surface;
    bool check = argc == 2 && strcmp(argv[1], "--check") == 0;
    int rc;

    if (argc != 1 && !check) {
        fputs("usage: fire [--check]\n", stderr);
        return 10;
    }
    rc = aar_display_open(WIDTH, HEIGHT, AAR_FMT_CLUT8, AAR_DISPLAY_LATEST, &surface);
    if (rc != AAR_OK && rc != AAR_E_NOSYS)
        return aar_should_stop() ? 5 : error("display open failed", rc);
    if (rc == AAR_E_NOSYS || !(surface.caps & AAR_DISPCAP_CLUT8)) {
        fputs("fire: this display has no 8-bit mode\n", stderr);
        if (rc == AAR_OK)
            (void)aar_display_close(surface.id);
        return 20;
    }

    int result = 20;
    if (drawable(&surface)) {
        rc = set_palette(surface.id);
        if (rc != AAR_OK) {
            result = error("could not set the palette", rc);
        } else {
            uint8_t *heat = aar_alloc(WIDTH * HEIGHT, sizeof(void *));
            if (heat) {
                result = run(&surface, heat, check);
                aar_free(heat);
            } else {
                fputs("fire: could not allocate the heat buffer\n", stderr);
            }
        }
    }
    (void)aar_display_close(surface.id);
    return result;
}
