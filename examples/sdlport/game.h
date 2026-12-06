/* Define Snake's state, controls and drawing callbacks. */
/* SPDX-License-Identifier: MIT */
#ifndef SNAKE_GAME_H
#define SNAKE_GAME_H

#include <stdbool.h>
#include <stdint.h>

enum { GAME_WIDTH = 320, GAME_HEIGHT = 240, GAME_STEP_US = 10000 };
enum { GAME_COLS = 24, GAME_ROWS = 16, GAME_CELLS = GAME_COLS * GAME_ROWS };

enum game_key {
    GAME_UP, GAME_DOWN, GAME_LEFT, GAME_RIGHT, GAME_PAUSE,
    GAME_RESTART, GAME_QUIT, GAME_NO_KEY
};
enum game_event { GAME_STILL, GAME_MOVED, GAME_ATE, GAME_CRASHED };
enum game_mode { GAME_RUNNING, GAME_PAUSED, GAME_LOST, GAME_WON };

struct game {
    uint16_t body[GAME_CELLS];
    uint8_t occupied[GAME_CELLS];
    uint32_t random;
    unsigned head, food, length, score, ticks;
    enum game_key direction, pending;
    enum game_mode mode;
};

struct game_painter {
    int width, height;
    void (*clear)(uint32_t rgb);
    void (*rect)(int x, int y, int w, int h, uint32_t rgb);
    void (*text)(int x, int y, const char *text, int scale, uint32_t rgb);
};

void game_init(struct game *g);
bool game_input(struct game *g, enum game_key key);
enum game_event game_step(struct game *g);
void game_draw(const struct game *g, const struct game_painter *p);

#endif
