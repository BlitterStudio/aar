/* SPDX-License-Identifier: MIT */
#include "aar/app.h"
#include "aar/note.h"
#include "../common/canvas.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

AAR_NOTE(0, 0, AAR_GROUP_DISPLAY | AAR_GROUP_INPUT, AAR_GROUP_AUDIO)

enum {
    WIDTH = 320, HEIGHT = 240,
    LEFT = 8, RIGHT = WIDTH - LEFT, TOP = 27, BOTTOM = 211,
    COLS = 8, ROWS = 5, BRICK_W = 32, BRICK_H = 12,
    BRICK_DX = 37, BRICK_DY = 15, BRICK_TOP = 38,
    BRICK_LEFT = (WIDTH - ((COLS - 1) * BRICK_DX + BRICK_W)) / 2,
    PADDLE_Y = 195, PADDLE_HALF = 24, BALL_R = 3, LIVES = 3,
    UNIT = 256,                      /* position and velocity in 1/256 pixels */
    STEP_US = 8333, FRAME_US = 16667, MAX_STEPS = 8, PRESENT_POLL_US = 1000
};

enum mode { TITLE, READY, PLAYING, PAUSED, WON, LOST };
enum input_result { INPUT_QUIT, INPUT_CONTINUE, INPUT_STOP };
enum {
    KEY_LEFT = 1u << 0, KEY_RIGHT = 1u << 1, KEY_A = 1u << 2,
    KEY_D = 1u << 3, KEY_SPACE = 1u << 4, KEY_P = 1u << 5, KEY_R = 1u << 6,
    RAW_REPEAT = 0x0200
};

typedef struct {
    enum mode mode;
    int paddle, ball_x, ball_y, vx, vy;
    unsigned bricks[ROWS];           /* one live-brick bit per column */
    unsigned remaining, lives;
    unsigned keys;
    uint16_t joy_port, joy_buttons;
    int joy_x, focused;
    aar_audio audio;
} game;

/* A short one-shot tone. An unavailable or full ring never stalls the game. */
static void beep(const aar_audio *audio, uint32_t hz, uint32_t ms)
{
    uint32_t write, used, n, phase = 0;

    if (!audio->frames)
        return;
    write = __atomic_load_n(audio->write_frame, __ATOMIC_RELAXED);
    used = write - __atomic_load_n(audio->read_frame, __ATOMIC_ACQUIRE);
    if (used >= audio->frames)
        return;
    n = audio->rate * ms / 1000u;
    if (n > audio->frames - used)
        n = audio->frames - used;
    for (uint32_t i = 0; i < n; ++i, ++write) {
        uint16_t sample = (uint16_t)(phase < audio->rate / 2u ? 3500 : -3500);
        uint32_t slot = write & (audio->frames - 1u);
        uint8_t *dst = (uint8_t *)audio->samples + (size_t)slot * 4u;

        dst[0] = dst[2] = (uint8_t)sample;
        dst[1] = dst[3] = (uint8_t)(sample >> 8);
        phase += hz;
        if (phase >= audio->rate)
            phase -= audio->rate;
    }
    __atomic_store_n(audio->write_frame, write, __ATOMIC_RELEASE);
}

static void dock_ball(game *g)
{
    g->ball_x = g->paddle;
    g->ball_y = (PADDLE_Y - BALL_R - 1) * UNIT;
}

static void new_game(game *g)
{
    g->remaining = ROWS * COLS;
    for (int row = 0; row < ROWS; ++row)
        g->bricks[row] = (1u << COLS) - 1u;
    g->lives = LIVES;
    g->paddle = WIDTH * UNIT / 2;
    g->mode = READY;
    dock_ball(g);
}

static int direction(const game *g)
{
    int left = (g->keys & (KEY_LEFT | KEY_A)) || g->joy_x < 0;
    int right = (g->keys & (KEY_RIGHT | KEY_D)) || g->joy_x > 0;
    return right - left;
}

static void fire(game *g)
{
    if (g->mode == WON || g->mode == LOST)
        new_game(g);
    if (g->mode == PAUSED) {
        g->mode = PLAYING;
    } else if (g->mode == TITLE || g->mode == READY) {
        g->vx = direction(g) < 0 ? -5 * UNIT / 4 : 5 * UNIT / 4;
        g->vy = -2 * UNIT;
        g->mode = PLAYING;
        beep(&g->audio, 660, 34);
    }
}

static void toggle_pause(game *g)
{
    if (g->mode == PLAYING)
        g->mode = PAUSED;
    else if (g->mode == PAUSED)
        g->mode = PLAYING;
}

static unsigned key_bit(uint16_t code)
{
    switch (code) {                  /* Amiga raw codes, without the up bit */
    case 0x4f: return KEY_LEFT;
    case 0x4e: return KEY_RIGHT;
    case 0x20: return KEY_A;
    case 0x22: return KEY_D;
    case 0x40: return KEY_SPACE;
    case 0x19: return KEY_P;
    case 0x13: return KEY_R;
    default: return 0;
    }
}

static void joystick(game *g, const aar_event *event)
{
    const unsigned pause = AAR_JOY_PLAY | AAR_JOY_BUTTON2;
    uint16_t buttons = (uint16_t)(event->buttons & (pause | AAR_JOY_BUTTON1));
    unsigned pressed;

    /* One player: keep the current port until its controls are released. */
    if ((g->joy_x || g->joy_buttons) && g->joy_port != event->code)
        return;
    g->joy_port = event->code;
    g->joy_x = event->dx;
    pressed = (unsigned)buttons & ~(unsigned)g->joy_buttons;
    g->joy_buttons = buttons;
    if (pressed & pause)
        toggle_pause(g);
    else if (pressed & AAR_JOY_BUTTON1)
        fire(g);
}

/* An input_result, or a negative AAR error. */
static int input(game *g)
{
    aar_event events[24];
    uint32_t n;
    do {
        int rc = aar_event_poll(events, 24, &n);
        if (rc != AAR_OK)
            return rc;
        for (uint32_t i = 0; i < n; ++i) {
            const aar_event *event = &events[i];
            unsigned key;

            if (event->type == AAR_EV_STOP)
                return INPUT_STOP;
            if (event->type == AAR_EV_ACTIVE) {
                g->focused = event->code != 0;
                if (!g->focused) {
                    g->keys = 0;
                    g->joy_x = 0;
                    g->joy_buttons = 0;
                    if (g->mode == PLAYING)
                        g->mode = PAUSED;
                }
            } else if (g->focused) {
                switch (event->type) {
                case AAR_EV_KEY_UP:
                    g->keys &= ~key_bit(event->code);
                    break;
                case AAR_EV_KEY_DOWN:
                    if (event->code == 0x45) /* Escape */
                        return INPUT_QUIT;
                    key = key_bit(event->code);
                    if ((event->buttons & RAW_REPEAT) || (g->keys & key))
                        break;
                    g->keys |= key;
                    if (key == KEY_SPACE)
                        fire(g);
                    else if (key == KEY_P)
                        toggle_pause(g);
                    else if (key == KEY_R)
                        new_game(g);
                    break;
                case AAR_EV_JOY:
                    joystick(g, event);
                    break;
                default:
                    break;
                }
            }
        }
    } while (n == 24);
    return INPUT_CONTINUE;
}

static int clamp(int x, int lo, int hi)
{
    return x < lo ? lo : x > hi ? hi : x;
}

static int brick_x(int col)
{
    return BRICK_LEFT + col * BRICK_DX;
}

static int brick_y(int row)
{
    return BRICK_TOP + row * BRICK_DY;
}

static int hit_brick(game *g)
{
    int x0 = g->ball_x - BALL_R * UNIT, x1 = g->ball_x + BALL_R * UNIT;
    int y0 = g->ball_y - BALL_R * UNIT, y1 = g->ball_y + BALL_R * UNIT;

    for (int row = 0; row < ROWS; ++row) {
        int y = brick_y(row);
        if (!g->bricks[row] || y1 <= y * UNIT || y0 >= (y + BRICK_H) * UNIT)
            continue;
        for (int col = 0; col < COLS; ++col) {
            unsigned bit = 1u << col;
            int x = brick_x(col);
            if (!(g->bricks[row] & bit) || x1 <= x * UNIT || x0 >= (x + BRICK_W) * UNIT)
                continue;
            g->bricks[row] &= ~bit;
            if (--g->remaining == 0) {
                g->mode = WON;
                beep(&g->audio, 990, 92);
            } else {
                beep(&g->audio, 880, 26);
            }
            return 1;
        }
    }
    return 0;
}

static void step(game *g)
{
    int old_x, old_y;

    if (g->mode != READY && g->mode != PLAYING)
        return;
    g->paddle = clamp(g->paddle + direction(g) * (5 * UNIT / 2),
                      (LEFT + PADDLE_HALF) * UNIT, (RIGHT - PADDLE_HALF) * UNIT);
    if (g->mode == READY) {
        dock_ball(g);
        return;
    }

    /* Each move is shorter than the ball radius. Resolve one axis at a time
     * so a brick's side reverses vx and its top or bottom reverses vy. */
    old_x = g->ball_x;
    g->ball_x += g->vx;
    if (g->ball_x < (LEFT + BALL_R) * UNIT || g->ball_x > (RIGHT - BALL_R) * UNIT) {
        g->ball_x = clamp(g->ball_x, (LEFT + BALL_R) * UNIT, (RIGHT - BALL_R) * UNIT);
        g->vx = -g->vx;
        beep(&g->audio, 330, 16);
    } else if (hit_brick(g)) {
        g->ball_x = old_x;
        g->vx = -g->vx;
        if (g->mode == WON)
            return;
    }

    old_y = g->ball_y;
    g->ball_y += g->vy;
    if (g->ball_y < (TOP + BALL_R) * UNIT) {
        g->ball_y = (TOP + BALL_R) * UNIT;
        g->vy = -g->vy;
        beep(&g->audio, 330, 16);
    } else if (g->vy > 0 && old_y <= (PADDLE_Y - BALL_R) * UNIT &&
               g->ball_y >= (PADDLE_Y - BALL_R) * UNIT &&
               g->ball_x > g->paddle - (PADDLE_HALF + BALL_R) * UNIT &&
               g->ball_x < g->paddle + (PADDLE_HALF + BALL_R) * UNIT) {
        int vx = 2 * (g->ball_x - g->paddle) / (PADDLE_HALF + BALL_R);
        g->ball_y = (PADDLE_Y - BALL_R) * UNIT;
        g->vy = -g->vy;
        /* Bounce away from the contact point, but never straight up. */
        if (vx > -UNIT / 3 && vx < UNIT / 3)
            vx = vx < 0 || (vx == 0 && g->vx < 0) ? -UNIT / 3 : UNIT / 3;
        g->vx = vx;
        beep(&g->audio, 510, 22);
    } else if (hit_brick(g)) {
        g->ball_y = old_y;
        g->vy = -g->vy;
    } else if (g->ball_y >= (BOTTOM + BALL_R) * UNIT) {
        beep(&g->audio, 155, 72);
        if (--g->lives == 0) {
            g->mode = LOST;
        } else {
            g->mode = READY;
            dock_ball(g);
        }
    }
}

static void centered(ex_canvas *c, int y, const char *text, int scale, uint32_t color)
{
    int w = ((int)strlen(text) * 6 - 1) * scale;
    ex_text(c, (WIDTH - w) / 2, y, text, scale, color);
}

static void card(ex_canvas *c, const char *title, const char *rule, const char *action)
{
    ex_rect(c, 48, 122, 224, 59, 0x283953);
    ex_rect(c, 49, 123, 222, 57, 0x101a2b);
    centered(c, 130, title, 2, 0xffd482);
    centered(c, 150, rule, 1, 0xc3d3e6);
    centered(c, 164, action, 1, 0xf3f7ff);
}

static const char *outcome_name(uint32_t outcome)
{
    switch (outcome) {
    case AAR_PRESENT_ACKNOWLEDGED: return "AAR_PRESENT_ACKNOWLEDGED";
    case AAR_PRESENT_REPLACED:     return "AAR_PRESENT_REPLACED";
    case AAR_PRESENT_UNCONFIRMED:  return "AAR_PRESENT_UNCONFIRMED";
    default:                       return "UNKNOWN PRESENT OUTCOME";
    }
}

/* Drains the feedback queue and keeps the newest result. *after_us is the
 * wait from that frame's submission to its acknowledgement, or 0 when the
 * result belongs to an older frame. Returns the last poll's error, if any. */
static int collect_feedback(aar_present_result *present, uint64_t pending_id,
                            uint64_t submitted_us, uint64_t *after_us)
{
    int rc;

    do {
        rc = aar_display_present_poll(present);
        if (rc > 0) {
            *after_us = present->frame_id == pending_id
                ? present->completed_us - submitted_us : 0u;
        }
    } while (rc > 0);
    return rc;
}

static void draw_present_status(ex_canvas *c, const aar_present_result *present,
                                uint64_t after_us)
{
    char status[sizeof "AAR_PRESENT_ACKNOWLEDGED AFTER 18446744073709551615US"];

    if (!present->frame_id) {
        centered(c, 212, "WAITING FOR PRESENT FEEDBACK", 1, 0xffd482);
    } else if (after_us) {
        snprintf(status, sizeof status, "%s AFTER %" PRIu64 "US",
                 outcome_name(present->outcome), after_us);
        centered(c, 212, status, 1, 0xffd482);
    } else {
        centered(c, 212, outcome_name(present->outcome), 1, 0xffd482);
    }
}

static void draw(ex_canvas *c, const game *g, const aar_present_result *present,
                 uint64_t after_us)
{
    static const uint32_t colors[ROWS] = {0xf47488, 0xfba66d, 0xffd275, 0x60dbb6, 0x69bafa};
    unsigned points = (ROWS * COLS - g->remaining) * 10u;
    char score[] = "SCORE 000";
    char lives[] = "LIVES 0";
    int px = g->paddle / UNIT, bx = g->ball_x / UNIT, by = g->ball_y / UNIT;

    score[6] = (char)('0' + points / 100u);
    score[7] = (char)('0' + points / 10u % 10u);
    score[8] = (char)('0' + points % 10u);
    lives[6] = (char)('0' + g->lives);
    ex_rect(c, 0, 0, c->width, c->height, 0x131e30);
    ex_rect(c, LEFT - 1, TOP - 1, RIGHT - LEFT + 2, BOTTOM - TOP + 2, 0x2d3f58);
    ex_rect(c, LEFT, TOP, RIGHT - LEFT, BOTTOM - TOP, 0x0b121f);
    ex_text(c, 8, 6, "BREAKOUT", 2, 0xf3f7ff);
    ex_text(c, 157, 10, score, 1, 0xc3d3e6);
    ex_text(c, 269, 10, lives, 1, 0xffd482);
    for (int row = 0; row < ROWS; ++row) {
        for (int col = 0; col < COLS; ++col) {
            if (g->bricks[row] & (1u << col)) {
                int x = brick_x(col), y = brick_y(row);
                ex_rect(c, x, y, BRICK_W, BRICK_H, colors[row]);
                ex_rect(c, x, y + BRICK_H - 2, BRICK_W, 2, 0x334961);
            }
        }
    }
    ex_rect(c, px - PADDLE_HALF, PADDLE_Y, 2 * PADDLE_HALF, 6, 0x92d8ff);
    ex_rect(c, px - PADDLE_HALF, PADDLE_Y + 4, 2 * PADDLE_HALF, 2, 0x4e90bb);
    if (g->mode != LOST && by - BALL_R < BOTTOM) {
        int y = by - BALL_R;
        ex_rect(c, bx - BALL_R, y, 2 * BALL_R,
                clamp(BOTTOM - y, 0, 2 * BALL_R), 0xfff0bc);
    }
    switch (g->mode) {
    case TITLE:
        card(c, "BRICK BREAKER", "CLEAR ALL 40 BRICKS", "SPACE / FIRE TO START");
        break;
    case READY:
        card(c, "READY", "MOVE THE PADDLE TO AIM", "SPACE / FIRE TO LAUNCH");
        break;
    case PAUSED:
        card(c, "PAUSED", "YOUR GAME IS ON HOLD", "P / SPACE / FIRE TO RESUME");
        break;
    case WON:
        card(c, "BOARD CLEAR", "ALL BRICKS BROKEN", "SPACE / FIRE TO PLAY AGAIN");
        break;
    case LOST:
        card(c, "GAME OVER", "NO LIVES LEFT", "SPACE / FIRE TO PLAY AGAIN");
        break;
    case PLAYING:
        break;
    }
    if (present)
        draw_present_status(c, present, after_us);
    centered(c, present ? 221 : 217, "MOVE: ARROWS, A/D OR STICK", 1, 0xc3d3e6);
    centered(c, present ? 231 : 229, "P / PLAY: PAUSE   R: RESET   ESC: QUIT", 1, 0xc3d3e6);
}

static int game_error(const char *operation, int rc)
{
    fprintf(stderr, "breakout: %s (AAR %d)\n", operation, rc);
    return 20;
}

int aar_main(int argc, char **argv)
{
    aar_surface surface;
    aar_info info = { .size = sizeof(info) };
    game g = { .focused = 1 };
    aar_present_result present = {0};
    uint64_t last, next_frame, lag = 0;
    uint64_t present_after_us = 0, pending_id = 0, submitted_us = 0;
    const uint64_t max_lag = STEP_US * MAX_STEPS;
    const char *failure = NULL;
    bool submitted = false;
    int rc, result = 5;

    (void)argv;
    if (argc > 1) {
        fputs("usage: breakout\n", stderr);
        return 10;
    }
    rc = aar_display_open(WIDTH, HEIGHT, AAR_FMT_BGRA8888,
                          AAR_DISPLAY_VSYNC | AAR_DISPLAY_WINDOW, &surface);
    if (rc != AAR_OK)
        return aar_should_stop() ? 5 : game_error("display open failed", rc);
    const bool async = (surface.caps & AAR_DISPCAP_ASYNC) != 0;
    const bool feedback = (surface.caps & AAR_DISPCAP_PRESENT_FEEDBACK) != 0;
    (void)aar_display_set_title(surface.id, "AAR Breakout");
    if (aar_get_info(&info) == AAR_OK && (info.groups & AAR_GROUP_AUDIO) &&
        aar_audio_open(AAR_AUDIO_RATE_22050, 2, &g.audio) != AAR_OK)
        g.audio.frames = 0;

    new_game(&g);
    g.mode = TITLE;
    last = next_frame = aar_time_us();
    while (!aar_should_stop()) {
        uint64_t now, elapsed, wake;

        rc = input(&g);
        if (rc < 0) {
            failure = "event poll failed";
            break;
        }
        if (rc != INPUT_CONTINUE) {
            result = rc == INPUT_STOP ? 5 : 0;
            break;
        }
        if (submitted) {
            rc = async ? aar_display_flip_idle() : 1;
            if (rc < 0) {
                failure = "flip idle check failed";
                break;
            }
            if (rc == 1) {
                rc = aar_display_refresh(&surface);
                if (rc != AAR_OK) {
                    failure = "display refresh failed";
                    break;
                }
                submitted = false;
            }
        }
        if (feedback &&
            collect_feedback(&present, pending_id, submitted_us, &present_after_us) < 0) {
            failure = "present feedback poll failed";
            break;
        }
        now = aar_time_us();
        elapsed = now - last;
        last = now;
        /* Drop excess elapsed time after a stall, not simulation step size. */
        lag += elapsed > max_lag ? max_lag : elapsed;
        if (lag > max_lag)
            lag = max_lag;
        while (lag >= STEP_US) {
            step(&g);
            lag -= STEP_US;
        }
        if (!submitted && now >= next_frame) {
            ex_canvas canvas;
            if (!ex_canvas_init(&canvas, &surface)) {
                failure = "no writable 32-bit back buffer";
                rc = AAR_E_IO;
                break;
            }
            draw(&canvas, &g, feedback ? &present : NULL, present_after_us);
            if (feedback) {
                uint64_t frame_id;
                /* A full feedback queue is emptied by the poll, then retried. */
                do {
                    submitted_us = aar_time_us();
                    rc = aar_display_present(surface.id, async ? AAR_PRESENT_ASYNC : 0u,
                                             &frame_id);
                } while (rc == AAR_E_BUSY &&
                         collect_feedback(&present, pending_id, submitted_us,
                                          &present_after_us) > 0);
                if (rc == AAR_OK)
                    pending_id = frame_id;
            } else if (async) {
                /* Async is available on some runtimes without tracked presents. */
                rc = aar_display_flip_async(surface.id);
            } else {
                rc = aar_display_flip(surface.id);
            }
            if (rc < 0) {
                failure = "frame submission failed";
                break;
            }
            submitted = true;
            next_frame += FRAME_US;
            if (next_frame <= now)
                next_frame = now + FRAME_US;
        }
        wake = last + (STEP_US - lag);
        if (async && submitted) {
            /* Keep servicing input while the runtime owns the back buffer. */
            if (wake > last + PRESENT_POLL_US)
                wake = last + PRESENT_POLL_US;
        } else if (wake > next_frame) {
            wake = next_frame;
        }
        now = aar_time_us();
        if (wake > now)
            aar_sleep_us((uint32_t)(wake - now));
        else
            aar_yield();
    }
    if (g.audio.frames)
        (void)aar_audio_close();
    (void)aar_display_close(surface.id);
    return failure ? game_error(failure, rc) : result;
}
