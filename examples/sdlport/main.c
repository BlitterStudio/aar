/* Run the same fixed-step game loop on either platform. */
/* SPDX-License-Identifier: MIT */
#include "platform.h"

#include <stdio.h>
#include <string.h>

enum { MAX_CATCH_UP = 8, DEMO_STEPS = 360 };

static enum game_key demo_key(unsigned step)
{
    /* Eat, turn up, pause and resume, hit the wall, then restart and eat twice. */
    switch (step) {
    case 16: return GAME_UP;
    case 65: case 85: return GAME_PAUSE;
    case 175: return GAME_RESTART;
    case 281: return GAME_DOWN;
    default: return GAME_NO_KEY;
    }
}

static int run(bool demo)
{
    struct game g;
    game_init(&g);
    bool dirty = true;
    unsigned steps = 0;
    const uint64_t max_lag = GAME_STEP_US * MAX_CATCH_UP;
    uint64_t last = demo ? 0 : platform_time_us(), lag = 0;
    while (!demo || steps < DEMO_STEPS) {
        struct platform_events events;
        enum platform_status rc = platform_poll(&events);
        if (rc != PLATFORM_OK) {
            if (rc == PLATFORM_ERROR)
                fputs("snake: could not poll input or resize the window\n", stderr);
            return rc;
        }
        dirty |= events.redraw;
        for (unsigned i = 0; i < events.count; ++i) {
            if (events.keys[i] == GAME_QUIT)
                return PLATFORM_OK;
            if (!demo)
                dirty |= game_input(&g, events.keys[i]);
        }
        if (demo) {
            dirty |= game_input(&g, demo_key(steps++));
            lag = GAME_STEP_US;
        } else {
            uint64_t now = platform_time_us(), elapsed = now - last;
            last = now;
            /* Discard excess wall time after a stall without changing the step size. */
            lag = elapsed > max_lag - lag ? max_lag : lag + elapsed;
        }
        while (lag >= GAME_STEP_US) {
            enum game_event event = game_step(&g);
            if (event == GAME_ATE)
                platform_tone(880, 45);
            else if (event == GAME_CRASHED)
                platform_tone(165, 115);
            dirty |= event != GAME_STILL;
            lag -= GAME_STEP_US;
        }
        if (dirty) {
            const struct game_painter *p = platform_begin_frame();
            if (p) {
                game_draw(&g, p);
                rc = platform_present();
            } else {
                rc = PLATFORM_ERROR;
            }
            if (rc != PLATFORM_OK) {
                if (rc == PLATFORM_ERROR)
                    fputs("snake: could not draw or present the frame\n", stderr);
                return rc;
            }
            dirty = false;
        }
        if (!demo) {
            uint64_t spent = platform_time_us() - last;
            if (spent < GAME_STEP_US - lag)
                platform_sleep_us((uint32_t)(GAME_STEP_US - lag - spent));
        }
    }
    printf("snake score=%u length=%u steps=%u\n", g.score, g.length, steps);
    return PLATFORM_OK;
}

int snake_main(int argc, char **argv)
{
    bool demo = argc == 2 && strcmp(argv[1], "--demo") == 0;
    if (argc != 1 && !demo) {
        fputs("usage: snake [--demo]\n", stderr);
        return 10;
    }
    enum platform_status rc = platform_start(GAME_WIDTH, GAME_HEIGHT, "Snake");
    if (rc != PLATFORM_OK) {
        if (rc == PLATFORM_ERROR)
            fputs("snake: could not start the display\n", stderr);
        return rc;
    }
    int code = run(demo);
    platform_stop();
    return code;
}
