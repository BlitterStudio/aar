/* Implement Snake's rules and draw through portable callbacks. */
/* SPDX-License-Identifier: MIT */
#include "game.h"

#include <stdio.h>
#include <string.h>

void game_init(struct game *g)
{
    const unsigned start = 8 * GAME_COLS + 3;
    memset(g->occupied, 0, sizeof g->occupied);
    for (unsigned i = 0; i < 3; ++i) {
        g->body[i] = (uint16_t)(start + i);
        g->occupied[start + i] = 1;
    }
    g->head = 2;
    g->length = 3;
    g->food = start + 3;
    g->score = g->ticks = 0;
    g->random = 1;
    g->direction = g->pending = GAME_RIGHT;
    g->mode = GAME_RUNNING;
}

bool game_input(struct game *g, enum game_key key)
{
    if (key == GAME_RESTART && (g->mode == GAME_LOST || g->mode == GAME_WON)) {
        game_init(g);
        return true;
    }
    if (key == GAME_PAUSE && (g->mode == GAME_RUNNING || g->mode == GAME_PAUSED)) {
        g->mode = g->mode == GAME_RUNNING ? GAME_PAUSED : GAME_RUNNING;
        return true;
    }
    /* Accept one perpendicular turn between moves. Opposite keys pair by bit 0. */
    if (g->mode == GAME_RUNNING && key <= GAME_RIGHT && g->pending == g->direction &&
        key != (enum game_key)(g->direction ^ 1))
        g->pending = key;
    return false;
}

static unsigned next_food(struct game *g)
{
    g->random = g->random * 1664525u + 1013904223u;
    unsigned rank = (g->random >> 16) % (GAME_CELLS - g->length);
    unsigned cell = 0;
    while (g->occupied[cell] || rank-- != 0)
        ++cell;
    return cell;
}

enum game_event game_step(struct game *g)
{
    static const int dx[] = {0, 0, -1, 1}, dy[] = {-1, 1, 0, 0};
    if (g->mode != GAME_RUNNING)
        return GAME_STILL;
    unsigned period = g->length < 14 ? 19 - g->length : 5;
    if (++g->ticks < period)
        return GAME_STILL;
    g->ticks = 0;
    g->direction = g->pending;
    int x = g->body[g->head] % GAME_COLS + dx[g->direction];
    int y = g->body[g->head] / GAME_COLS + dy[g->direction];
    if (x >= 0 && x < GAME_COLS && y >= 0 && y < GAME_ROWS) {
        unsigned next = (unsigned)(y * GAME_COLS + x);
        unsigned tail = g->body[(g->head + GAME_CELLS + 1 - g->length) % GAME_CELLS];
        bool ate = next == g->food;
        /* Stepping onto the tail is legal when it moves away this turn. */
        if (!g->occupied[next] || (!ate && next == tail)) {
            if (!ate)
                g->occupied[tail] = 0;
            g->head = (g->head + 1) % GAME_CELLS;
            g->body[g->head] = (uint16_t)next;
            g->occupied[next] = 1;
            if (!ate)
                return GAME_MOVED;
            ++g->score;
            if (++g->length == GAME_CELLS)
                g->mode = GAME_WON;
            else
                g->food = next_food(g);
            return GAME_ATE;
        }
    }
    g->mode = GAME_LOST;
    return GAME_CRASHED;
}

static void draw_cell(const struct game_painter *p, unsigned cell, int left, int top,
                      int size, uint32_t color)
{
    int fill = size > 1 ? size - 1 : size;
    p->rect(left + (int)(cell % GAME_COLS) * size, top + (int)(cell / GAME_COLS) * size,
            fill, fill, color);
}

static void center(const struct game_painter *p, int y, const char *text, int scale)
{
    p->text((p->width - (int)strlen(text) * 6 * scale) / 2, y, text, scale, 0xf0f6ff);
}

void game_draw(const struct game *g, const struct game_painter *p)
{
    char score[40];
    int cell = (p->width - 12) / GAME_COLS, fit = (p->height - 48) / GAME_ROWS;
    cell = cell < fit ? cell : fit;
    if (cell < 1)
        cell = 1;
    int w = cell * GAME_COLS, h = cell * GAME_ROWS;
    int x = (p->width - w) / 2, y = (p->height - h) / 2;
    p->clear(0x121e32);
    p->rect(x - 1, y - 1, w + 2, h + 2, 0x516789);
    p->rect(x, y, w, h, 0x0b1321);
    if (g->mode != GAME_WON)
        draw_cell(p, g->food, x, y, cell, 0xffaa64);
    for (unsigned i = 0; i < g->length; ++i) {
        unsigned segment = (g->head + GAME_CELLS - i) % GAME_CELLS;
        draw_cell(p, g->body[segment], x, y, cell, i == 0 ? 0xb7f07a : 0x57bf8d);
    }
    (void)snprintf(score, sizeof score, "SCORE %u   LENGTH %u", g->score, g->length);
    center(p, 5, score, p->width >= 264 ? 2 : 1);
    center(p, p->height - 14, "ARROWS/WASD: MOVE   P: PAUSE   ESC: QUIT", 1);
    if (g->mode != GAME_RUNNING) {
        const char *title = g->mode == GAME_PAUSED ? "PAUSED" :
                            g->mode == GAME_WON ? "YOU WIN" : "GAME OVER";
        p->rect((p->width - 158) / 2, p->height / 2 - 22, 158, 44, 0x283953);
        center(p, p->height / 2 - 15, title, 2);
        center(p, p->height / 2 + 7, g->mode == GAME_PAUSED ? "P: RESUME" : "SPACE: PLAY AGAIN", 1);
    }
}
