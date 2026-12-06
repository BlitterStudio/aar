/* Draw and play Snake through the AAR display, input and audio groups. */
/* SPDX-License-Identifier: MIT */
#include <aar/app.h>
#include <aar/note.h>

#include "platform.h"
#include "../common/canvas.h"

AAR_NOTE(0, 0, AAR_GROUP_DISPLAY | AAR_GROUP_INPUT, AAR_GROUP_AUDIO)

static aar_surface surface;
static aar_audio audio;
static ex_canvas canvas;

static enum platform_status status(int rc)
{
    if (rc == AAR_OK)
        return PLATFORM_OK;
    return aar_should_stop() ? PLATFORM_STOPPED : PLATFORM_ERROR;
}

enum platform_status platform_start(int width, int height, const char *title)
{
    int rc = aar_display_open((uint32_t)width, (uint32_t)height, AAR_FMT_BGRA8888,
                              AAR_DISPLAY_WINDOW | AAR_DISPLAY_RESIZABLE |
                              AAR_DISPLAY_CLOSE_REQUEST, &surface);
    if (rc != AAR_OK)
        return status(rc);
    rc = aar_display_set_title(surface.id, title);
    if (rc != AAR_OK && rc != AAR_E_NOSYS) {
        platform_stop();
        return status(rc);
    }
    if (aar_audio_open(AAR_AUDIO_RATE_22050, 2, &audio) != AAR_OK) {
        audio.frames = 0;
        if (aar_should_stop()) {
            platform_stop();
            return PLATFORM_STOPPED;
        }
    }
    return PLATFORM_OK;
}

void platform_stop(void)
{
    if (audio.frames)
        (void)aar_audio_close();
    (void)aar_display_close(surface.id);
}

static enum game_key key_for(uint16_t code)
{
    switch (code) {
    case 0x4c: case 0x11: return GAME_UP;    /* Up, W */
    case 0x4d: case 0x21: return GAME_DOWN;  /* Down, S */
    case 0x4f: case 0x20: return GAME_LEFT;  /* Left, A */
    case 0x4e: case 0x22: return GAME_RIGHT; /* Right, D */
    case 0x19: return GAME_PAUSE;           /* P */
    case 0x40: return GAME_RESTART;         /* Space */
    case 0x45: return GAME_QUIT;            /* Escape */
    default: return GAME_NO_KEY;
    }
}

enum platform_status platform_poll(struct platform_events *out)
{
    aar_event events[PLATFORM_EVENT_CAP];
    uint32_t n;
    int rc = aar_event_poll(events, PLATFORM_EVENT_CAP, &n);
    if (aar_should_stop())
        return PLATFORM_STOPPED;
    if (rc != AAR_OK)
        return PLATFORM_ERROR;
    out->count = 0;
    out->redraw = false;
    for (uint32_t i = 0; i < n; ++i) {
        const aar_event *e = &events[i];
        enum game_key key = GAME_NO_KEY;
        if (e->type == AAR_EV_STOP) {
            return PLATFORM_STOPPED;
        } else if (e->type == AAR_EV_CLOSE_REQUEST) {
            key = GAME_QUIT;
        } else if (e->type == AAR_EV_KEY_DOWN && !(e->buttons & 0x0200u)) {
            key = key_for(e->code);
        } else if (e->type == AAR_EV_RESIZE && (surface.caps & AAR_DISPCAP_RESIZE)) {
            rc = aar_display_resize(surface.id, (uint32_t)e->dx, (uint32_t)e->dy, &surface);
            if (rc != AAR_OK)
                return status(rc);
            out->redraw = true;
        }
        if (key != GAME_NO_KEY)
            out->keys[out->count++] = key;
        if (key == GAME_QUIT)
            break;
    }
    return PLATFORM_OK;
}

uint64_t platform_time_us(void) { return aar_time_us(); }
void platform_sleep_us(uint32_t us) { aar_sleep_us(us); }

void platform_tone(uint32_t hz, uint32_t ms)
{
    if (!audio.frames)
        return;
    uint32_t write = __atomic_load_n(audio.write_frame, __ATOMIC_RELAXED);
    uint32_t used = write - __atomic_load_n(audio.read_frame, __ATOMIC_ACQUIRE);
    if (used >= audio.frames)
        return;
    uint32_t n = audio.rate * ms / 1000u, phase = 0;
    if (n > audio.frames - used)
        n = audio.frames - used;
    for (uint32_t i = 0; i < n; ++i, ++write) {
        uint16_t sample = (uint16_t)(phase < audio.rate / 2u ? 3500 : -3500);
        uint32_t slot = write & (audio.frames - 1u);
        uint8_t *dst = (uint8_t *)audio.samples + (size_t)slot * 4u;
        dst[0] = dst[2] = (uint8_t)sample;
        dst[1] = dst[3] = (uint8_t)(sample >> 8);
        phase += hz;
        if (phase >= audio.rate)
            phase -= audio.rate;
    }
    __atomic_store_n(audio.write_frame, write, __ATOMIC_RELEASE);
}

static void clear(uint32_t rgb) { ex_rect(&canvas, 0, 0, canvas.width, canvas.height, rgb); }
static void rect(int x, int y, int w, int h, uint32_t rgb) { ex_rect(&canvas, x, y, w, h, rgb); }
static void text(int x, int y, const char *s, int scale, uint32_t rgb)
{
    ex_text(&canvas, x, y, s, scale, rgb);
}

const struct game_painter *platform_begin_frame(void)
{
    static struct game_painter p;
    if (!ex_canvas_init(&canvas, &surface))
        return NULL;
    p = (struct game_painter){canvas.width, canvas.height, clear, rect, text};
    return &p;
}

enum platform_status platform_present(void)
{
    int rc = aar_display_flip(surface.id);
    if (rc == AAR_OK)
        rc = aar_display_refresh(&surface);
    if (rc == AAR_OK)
        aar_yield(); /* Let the host runner consume queued PCM even in --demo. */
    return status(rc);
}

int aar_main(int argc, char **argv)
{
    return snake_main(argc, argv);
}
