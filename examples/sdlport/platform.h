/* Define the platform services used by the shared Snake loop. */
/* SPDX-License-Identifier: MIT */
#ifndef SNAKE_PLATFORM_H
#define SNAKE_PLATFORM_H

#include "game.h"

enum platform_status { PLATFORM_OK = 0, PLATFORM_STOPPED = 5, PLATFORM_ERROR = 20 };
enum { PLATFORM_EVENT_CAP = 64 };

struct platform_events {
    enum game_key keys[PLATFORM_EVENT_CAP];
    unsigned count;
    bool redraw;
};

enum platform_status platform_start(int width, int height, const char *title);
void platform_stop(void);
enum platform_status platform_poll(struct platform_events *out);
uint64_t platform_time_us(void);
void platform_sleep_us(uint32_t us);
void platform_tone(uint32_t hz, uint32_t ms);
/* Get the painter for the current writable frame, or NULL if unusable. */
const struct game_painter *platform_begin_frame(void);
enum platform_status platform_present(void);

int snake_main(int argc, char **argv);

#endif
