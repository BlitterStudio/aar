/* SPDX-License-Identifier: MIT */
#ifndef AAR_EXAMPLE_CANVAS_H
#define AAR_EXAMPLE_CANVAS_H

#include <aar/app.h>
#include "font5x7.h"

/* The example apps redraw into the current back buffer after each refresh. */
typedef struct ex_canvas {
    int width, height;
    uint8_t *pixels;
    uint32_t pitch;
    uint32_t layout;
} ex_canvas;

static inline int ex_canvas_init(ex_canvas *c, const aar_surface *surface)
{
    if (!surface->back || !surface->width || !surface->height ||
        surface->width > AAR_DISPLAY_MAX_DIM || surface->height > AAR_DISPLAY_MAX_DIM ||
        surface->pitch < 4u * surface->width ||
        (surface->layout != AAR_LAYOUT_BGRA8888 && surface->layout != AAR_LAYOUT_RGBA8888))
        return 0;
    *c = (ex_canvas){ (int)surface->width, (int)surface->height, surface->back,
                      surface->pitch, surface->layout };
    return 1;
}

/* Colour arguments use 0xRRGGBB, regardless of the granted byte layout. */
static inline void ex_rect(ex_canvas *c, int x, int y, int w, int h, uint32_t rgb)
{
    if (w <= 0 || h <= 0)
        return;
    if (x < 0) {
        w += x;
        x = 0;
    }
    if (y < 0) {
        h += y;
        y = 0;
    }
    if (w <= 0 || h <= 0 || x >= c->width || y >= c->height)
        return;
    if (w > c->width - x)
        w = c->width - x;
    if (h > c->height - y)
        h = c->height - y;

    uint8_t r = (uint8_t)(rgb >> 16), g = (uint8_t)(rgb >> 8), b = (uint8_t)rgb;
    uint8_t first = c->layout == AAR_LAYOUT_RGBA8888 ? r : b;
    uint8_t third = c->layout == AAR_LAYOUT_RGBA8888 ? b : r;
    for (int row = y; row < y + h; ++row) {
        uint8_t *pixel = c->pixels + (size_t)row * c->pitch + (size_t)x * 4u;
        for (int col = 0; col < w; ++col, pixel += 4) {
            pixel[0] = first;
            pixel[1] = g;
            pixel[2] = third;
            pixel[3] = 255;
        }
    }
}

/* One glyph from the shared 5x7 font, drawn as scale by scale blocks. */
static inline void ex_glyph(ex_canvas *c, int x, int y, int ch, int scale, uint32_t rgb)
{
    const uint8_t *rows = ex_font_rows(ch);
    for (int row = 0; row < 7; ++row) {
        uint8_t bits = rows[row];
        for (int col = 0; bits != 0; ++col, bits = (uint8_t)((bits << 1) & 31))
            if (bits & 16)
                ex_rect(c, x + col * scale, y + row * scale, scale, scale, rgb);
    }
}

static inline void ex_text(ex_canvas *c, int x, int y, const char *text, int scale, uint32_t rgb)
{
    for (; *text && x < c->width; ++text, x += 6 * scale)
        ex_glyph(c, x, y, (unsigned char)*text, scale, rgb);
}

#endif
