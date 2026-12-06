/* Draw and play Snake on a PC using SDL2. */
/* SPDX-License-Identifier: MIT */
#define SDL_MAIN_HANDLED
#include <SDL.h>

#include "platform.h"
#include "../common/font5x7.h"

#include <signal.h>
#include <stdlib.h>

static SDL_Window *window;
static SDL_Renderer *renderer;
static SDL_Texture *texture;
static SDL_AudioDeviceID audio;
static uint32_t *pixels;
static volatile sig_atomic_t interrupted;
static struct game_painter painter;
enum { PCM_RATE = 22050 };

static void on_interrupt(int signum)
{
    (void)signum;
    interrupted = 1;
}

static void rect(int x, int y, int w, int h, uint32_t rgb)
{
    SDL_Rect bounds = {0, 0, painter.width, painter.height}, wanted = {x, y, w, h}, fill;
    if (!SDL_IntersectRect(&bounds, &wanted, &fill))
        return;
    uint32_t pixel = 0xff000000u | rgb;
    for (int row = fill.y; row < fill.y + fill.h; ++row) {
        uint32_t *dst = pixels + (size_t)row * (size_t)painter.width + (size_t)fill.x;
        for (int col = 0; col < fill.w; ++col)
            dst[col] = pixel;
    }
}

static void clear(uint32_t rgb)
{
    rect(0, 0, painter.width, painter.height, rgb);
}

static void text(int x, int y, const char *s, int scale, uint32_t rgb)
{
    for (; *s && x < painter.width; ++s, x += 6 * scale) {
        const uint8_t *rows = ex_font_rows((unsigned char)*s);
        for (int row = 0; row < 7; ++row) {
            unsigned bits = rows[row];
            for (int col = 0; col < 5; ++col)
                if (bits & (16u >> col))
                    rect(x + col * scale, y + row * scale, scale, scale, rgb);
        }
    }
}

enum platform_status platform_start(int width, int height, const char *title)
{
    SDL_SetMainReady();
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER) != 0 || signal(SIGINT, on_interrupt) == SIG_ERR)
        goto failed;
    window = SDL_CreateWindow(title, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, width, height, 0);
    if (!window || !(renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_SOFTWARE)))
        goto failed;
    texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING,
                                width, height);
    if (!texture || !(pixels = malloc((size_t)width * (size_t)height * sizeof *pixels)))
        goto failed;
    painter = (struct game_painter){width, height, clear, rect, text};
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) == 0) {
        SDL_AudioSpec want = {.freq = PCM_RATE, .format = AUDIO_S16SYS, .channels = 2, .samples = 512};
        audio = SDL_OpenAudioDevice(NULL, 0, &want, NULL, 0);
        if (audio)
            SDL_PauseAudioDevice(audio, 0);
    }
    return PLATFORM_OK;
failed:
    platform_stop();
    return interrupted ? PLATFORM_STOPPED : PLATFORM_ERROR;
}

void platform_stop(void)
{
    if (audio)
        SDL_CloseAudioDevice(audio);
    free(pixels);
    if (texture)
        SDL_DestroyTexture(texture);
    if (renderer)
        SDL_DestroyRenderer(renderer);
    if (window)
        SDL_DestroyWindow(window);
    SDL_Quit();
}

static enum game_key key_for(SDL_Scancode code)
{
    switch (code) {
    case SDL_SCANCODE_UP: case SDL_SCANCODE_W: return GAME_UP;
    case SDL_SCANCODE_DOWN: case SDL_SCANCODE_S: return GAME_DOWN;
    case SDL_SCANCODE_LEFT: case SDL_SCANCODE_A: return GAME_LEFT;
    case SDL_SCANCODE_RIGHT: case SDL_SCANCODE_D: return GAME_RIGHT;
    case SDL_SCANCODE_P: return GAME_PAUSE;
    case SDL_SCANCODE_SPACE: return GAME_RESTART;
    case SDL_SCANCODE_ESCAPE: return GAME_QUIT;
    default: return GAME_NO_KEY;
    }
}

enum platform_status platform_poll(struct platform_events *out)
{
    SDL_Event e;
    out->count = 0;
    out->redraw = false;
    for (unsigned i = 0; i < PLATFORM_EVENT_CAP && SDL_PollEvent(&e); ++i) {
        enum game_key key = GAME_NO_KEY;
        if (e.type == SDL_QUIT) {
            key = GAME_QUIT;
        } else if (e.type == SDL_WINDOWEVENT && e.window.event == SDL_WINDOWEVENT_EXPOSED) {
            out->redraw = true;
        } else if (e.type == SDL_KEYDOWN && !e.key.repeat) {
            if (e.key.keysym.scancode == SDL_SCANCODE_C && (e.key.keysym.mod & KMOD_CTRL))
                return PLATFORM_STOPPED;
            key = key_for(e.key.keysym.scancode);
        }
        if (key != GAME_NO_KEY)
            out->keys[out->count++] = key;
        if (key == GAME_QUIT)
            break;
    }
    return interrupted ? PLATFORM_STOPPED : PLATFORM_OK;
}

uint64_t platform_time_us(void)
{
    static uint32_t last;
    static uint64_t elapsed;
    uint32_t now = SDL_GetTicks();
    elapsed += now - last; /* Unsigned subtraction also handles SDL's 32-bit wrap. */
    last = now;
    return elapsed * 1000u;
}

void platform_sleep_us(uint32_t us)
{
    SDL_Delay((us + 999u) / 1000u);
}

void platform_tone(uint32_t hz, uint32_t ms)
{
    if (!audio)
        return;
    int16_t pcm[256][2];
    uint32_t left = PCM_RATE * ms / 1000u, phase = 0;
    while (left) {
        uint32_t n = left < 256 ? left : 256;
        for (uint32_t i = 0; i < n; ++i) {
            pcm[i][0] = pcm[i][1] = phase < PCM_RATE / 2u ? 3500 : -3500;
            phase = (phase + hz) % PCM_RATE;
        }
        if (SDL_QueueAudio(audio, pcm, n * sizeof pcm[0]) != 0)
            break;
        left -= n;
    }
}

const struct game_painter *platform_begin_frame(void)
{
    return &painter;
}

enum platform_status platform_present(void)
{
    if (SDL_UpdateTexture(texture, NULL, pixels, painter.width * (int)sizeof *pixels) != 0 ||
        SDL_RenderCopy(renderer, texture, NULL, NULL) != 0)
        return PLATFORM_ERROR;
    SDL_RenderPresent(renderer);
    return PLATFORM_OK;
}

int main(int argc, char **argv)
{
    return snake_main(argc, argv);
}
