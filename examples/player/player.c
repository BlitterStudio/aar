/* Play a FLAC, MP3 or Vorbis file through an AAR decoder and PCM ring. */
/* SPDX-License-Identifier: MIT */
#include <aar/app.h>
#include <aar/note.h>

#include "../common/canvas.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

AAR_NOTE(0, 0, AAR_GROUP_SERVICES, AAR_GROUP_DISPLAY | AAR_GROUP_INPUT | AAR_GROUP_AUDIO)

enum { READ_BYTES = 32 * 1024, PCM_FRAMES = 4096, DRAIN_US = 500 * 1000 };
enum { EXIT_STOPPED = 5, EXIT_INPUT = 10, EXIT_RUNTIME = 20 };
enum { NEED_INPUT = 1, BAD_STREAM, QUIT };

struct reader {
    uint8_t *data;
    int fd;
    uint32_t first, end, capacity, ticket;
    bool synchronous, eof;
};

/* Keep the tail in place unless appending a full read would run off the end. */
static int read_more(struct reader *r)
{
    uint32_t n;
    int rc;
    if (r->ticket) {
        int32_t status;
        rc = aar_file_collect(r->ticket, &status, &n);
        if (rc != AAR_OK)
            return rc;
        r->ticket = 0;
        if (status != AAR_E_NOSYS) {
            rc = status;
            goto complete;
        }
        r->synchronous = true;
    } else {
        uint32_t tail = r->end - r->first;
        if (tail > UINT32_MAX - READ_BYTES)
            return AAR_E_NOSPC;
        uint32_t needed = tail + READ_BYTES;
        if (r->capacity < needed) {
            uint32_t cap = r->capacity <= UINT32_MAX / 2u ? r->capacity * 2u : UINT32_MAX;
            if (cap < needed)
                cap = needed;
            uint8_t *data = realloc(r->data, cap);
            if (!data)
                return AAR_E_NOMEM;
            r->data = data;
            r->capacity = cap;
        }
        if (!tail || r->capacity - r->end < READ_BYTES) {
            if (tail)
                memmove(r->data, r->data + r->first, tail);
            r->first = 0;
            r->end = tail;
        }
        if (!r->synchronous) {
            rc = aar_file_read_async(r->fd, r->data + r->end, READ_BYTES, &r->ticket);
            if (rc == AAR_OK)
                return AAR_E_BUSY;
            if (rc != AAR_E_NOSYS)
                return rc;
            r->synchronous = true;
        }
    }
    rc = aar_file_read(r->fd, r->data + r->end, READ_BYTES, &n);
complete:
    if (rc == AAR_OK) {
        r->end += n;
        r->eof = n < READ_BYTES;
    }
    return rc;
}

static void reader_close(struct reader *r)
{
    if (r->ticket) {
        int32_t status;
        uint32_t n;
        while (aar_file_collect(r->ticket, &status, &n) == AAR_E_BUSY)
            aar_sleep_us(10000);
    }
    (void)aar_file_close(r->fd);
    free(r->data);
}

static uint32_t recognize(const struct reader *r)
{
    const uint8_t *p = r->data;
    if (r->end >= 4 && !memcmp(p, "fLaC", 4))
        return AAR_AUDIO_FLAC;
    if (r->end >= 4 && !memcmp(p, "OggS", 4))
        return AAR_AUDIO_VORBIS;
    if ((r->end >= 3 && !memcmp(p, "ID3", 3)) ||
        (r->end >= 2 && p[0] == 0xff && (p[1] & 0xe0u) == 0xe0u))
        return AAR_AUDIO_MP3;
    return 0;
}

struct song {
    struct reader file;
    uint32_t codec, session, rate, channels, tag_left;
    uint32_t pcm_pos, pcm_end;
    uint64_t frames, consumed;
    bool ended;
    int16_t pcm[PCM_FRAMES * 2];
};

static uint32_t mp3_frame_size(const uint8_t *p)
{
    static const uint16_t kbps[2][16] = {
        {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0},
        {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0}
    };
    static const uint32_t rates[] = {44100, 48000, 32000};
    unsigned version = (p[1] >> 3) & 3u;
    unsigned rate_index = (p[2] >> 2) & 3u;
    bool mpeg1 = version == 3;
    uint32_t bitrate = kbps[mpeg1][p[2] >> 4];
    if (p[0] != 0xff || (p[1] & 0xe6u) != 0xe2u || version == 1 || rate_index == 3 || !bitrate)
        return 0;
    uint32_t rate = rates[rate_index] >> (mpeg1 ? 0u : version == 2 ? 1u : 2u);
    return (mpeg1 ? 144000u : 72000u) * bitrate / rate + ((p[2] >> 1) & 1u);
}

/* MP3 takes exactly one complete MPEG frame, with file tags kept out of the session. */
static int mp3_input(struct song *s, uint32_t *bytes)
{
    struct reader *r = &s->file;
    for (;;) {
        uint32_t n = r->end - r->first;
        const uint8_t *p = r->data + r->first;
        if (s->tag_left) {
            uint32_t skip = s->tag_left < n ? s->tag_left : n;
            r->first += skip;
            s->tag_left -= skip;
            if (s->tag_left)
                return r->eof ? BAD_STREAM : NEED_INPUT;
        } else if (!s->consumed && n >= 3 && !memcmp(p, "ID3", 3)) {
            if (n < 10)
                return r->eof ? BAD_STREAM : NEED_INPUT;
            if ((p[6] | p[7] | p[8] | p[9]) & 0x80u)
                return BAD_STREAM;
            s->tag_left = 10u + ((uint32_t)p[6] << 21) + ((uint32_t)p[7] << 14) +
                          ((uint32_t)p[8] << 7) + p[9];
            if (p[3] == 4 && (p[5] & 0x10u))
                s->tag_left += 10u;
        } else if (n >= 3 && !memcmp(p, "TAG", 3)) {
            if (n > 128 || (r->eof && n != 128))
                return BAD_STREAM;
            if (!r->eof)
                return NEED_INPUT;
            r->first = r->end;
        } else if (!n && r->eof) {
            *bytes = 0;
            return AAR_OK;
        } else {
            if (n < 4)
                return r->eof ? BAD_STREAM : NEED_INPUT;
            *bytes = mp3_frame_size(p);
            if (!*bytes)
                return BAD_STREAM;
            return *bytes <= n ? AAR_OK : r->eof ? BAD_STREAM : NEED_INPUT;
        }
    }
}

static int decode_next(struct song *s)
{
    struct reader *r = &s->file;
    uint32_t bytes = r->end - r->first, flags = 0;
    if (s->codec == AAR_AUDIO_MP3) {
        int rc = mp3_input(s, &bytes);
        if (rc != AAR_OK)
            return rc;
        if (!bytes) {
            s->ended = true;
            return AAR_OK;
        }
    } else if (r->eof) {
        flags = AAR_AUDIO_DECODE_EOF | (bytes ? 0u : AAR_AUDIO_DECODE_DRAIN);
    } else if (!bytes) {
        return NEED_INPUT;
    }

    aar_audio_decode_result got = {0};
    int rc = aar_audio_decode(s->session, r->data + r->first, bytes, flags,
                              s->pcm, PCM_FRAMES, &got);
    if (rc != AAR_OK)
        return rc == AAR_E_IO ? BAD_STREAM : rc;
    if (got.bytes_consumed > bytes || got.frames_written > PCM_FRAMES ||
        (s->codec == AAR_AUDIO_MP3 && got.bytes_consumed != bytes))
        return AAR_E_IO;
    if (got.channels > 2)
        return BAD_STREAM;
    bool format_changed = (got.rate && got.rate != s->rate) ||
                          (got.channels && got.channels != s->channels);
    if (got.rate)
        s->rate = got.rate;
    if (got.channels)
        s->channels = got.channels;
    if (got.frames_written && (!s->rate || !s->channels))
        return AAR_E_IO;
    r->first += got.bytes_consumed;
    s->consumed += got.bytes_consumed;
    s->frames += got.frames_written;
    s->pcm_pos = 0;
    s->pcm_end = got.frames_written;
    if (got.bytes_consumed || got.frames_written || format_changed)
        return AAR_OK;
    if (!r->eof)
        return NEED_INPUT;
    if (bytes)
        return BAD_STREAM;
    /* Audio results have no end bit. An empty EOF drain ends the session. */
    s->ended = true;
    return AAR_OK;
}

struct player {
    aar_surface surface;
    aar_audio audio;
    uint64_t queued_total;
    bool window, paused, dirty, stats_missing;
};

static int feed_ring(struct player *p, struct song *s, uint32_t *queued)
{
    aar_audio *audio = &p->audio;
    uint32_t read = __atomic_load_n(audio->read_frame, __ATOMIC_ACQUIRE);
    uint32_t write = *audio->write_frame;
    *queued = write - read;
    if (*queued > audio->frames)
        return AAR_E_IO;
    if (p->paused)
        return AAR_OK;
    uint32_t count = audio->frames - *queued;
    uint32_t pending = s->pcm_end - s->pcm_pos;
    if (pending < count)
        count = pending;
    for (uint32_t left = count; left;) {
        uint32_t slot = write & (audio->frames - 1u);
        uint32_t take = audio->frames - slot;
        if (take > left)
            take = left;
        int16_t *dst = audio->samples + slot * 2u;
        const int16_t *src = s->pcm + s->pcm_pos * s->channels;
        if (s->channels == 2) {
            memcpy(dst, src, (size_t)take * 2u * sizeof *dst);
        } else {
            for (uint32_t i = 0; i < take; ++i)
                dst[i * 2u] = dst[i * 2u + 1u] = src[i];
        }
        write += take;
        s->pcm_pos += take;
        left -= take;
    }
    if (count) {
        __atomic_store_n(audio->write_frame, write, __ATOMIC_RELEASE);
        p->queued_total += count;
        *queued += count;
    }
    return AAR_OK;
}

static int controls(struct player *p)
{
    aar_event events[32];
    uint32_t n;
    int rc = aar_event_poll(events, sizeof events / sizeof events[0], &n);
    if (rc != AAR_OK)
        return rc;
    for (uint32_t i = 0; i < n; ++i) {
        const aar_event *e = &events[i];
        if (e->type == AAR_EV_STOP)
            return EXIT_STOPPED;
        if (e->type == AAR_EV_CLOSE_REQUEST || (e->type == AAR_EV_KEY_DOWN && e->code == 0x45))
            return QUIT;
        if (e->type == AAR_EV_KEY_DOWN && e->code == 0x40 && !(e->buttons & 0x0200u)) {
            p->paused = !p->paused;
            p->dirty = true;
        } else if (e->type == AAR_EV_RESIZE && (p->surface.caps & AAR_DISPCAP_RESIZE) &&
                   e->dx > 0 && e->dy > 0) {
            rc = aar_display_resize(p->surface.id, (uint32_t)e->dx, (uint32_t)e->dy, &p->surface);
            if (rc != AAR_OK)
                return rc;
            p->dirty = true;
        }
    }
    return AAR_OK;
}

static const char *basename_of(const char *path)
{
    const char *name = path;
    for (; *path; ++path)
        if (*path == ':' || *path == '/')
            name = path + 1;
    return name;
}

static int draw(struct player *p, const char *path, const char *codec, const struct song *s,
                uint64_t seconds, uint32_t underruns)
{
    ex_canvas c;
    char line[96];
    if (!ex_canvas_init(&c, &p->surface))
        return AAR_E_NOSYS;
    ex_rect(&c, 0, 0, c.width, c.height, 0x131c2b);
    ex_rect(&c, 0, 0, c.width, 40, 0x253650);
    ex_text(&c, 8, 6, "AAR Player", 2, 0x7ce0bb);
    ex_text(&c, 8, 26, basename_of(path), 1, 0xffffff);
    if (s->rate)
        snprintf(line, sizeof line, "%s  %" PRIu32 " Hz  %" PRIu32 " ch",
                 codec, s->rate, s->channels);
    else
        snprintf(line, sizeof line, "%s  Reading audio header", codec);
    ex_text(&c, 8, 49, line, 2, 0xffffff);
    snprintf(line, sizeof line, "Fed: %" PRIu64 " KiB   Played: %02" PRIu64 ":%02" PRIu64,
             s->consumed / 1024u, seconds / 60u, seconds % 60u);
    ex_text(&c, 8, 72, line, 1, 0xd9e6f4);
    if (p->stats_missing)
        snprintf(line, sizeof line, "Underruns: unavailable");
    else
        snprintf(line, sizeof line, "Underruns: %" PRIu32, underruns);
    ex_text(&c, 8, 86, line, 1, 0xd9e6f4);
    ex_text(&c, 8, 105, s->ended ? "Finishing" : p->paused ? "Feed paused" : "Playing",
            1, 0x7ce0bb);
    ex_text(&c, 8, 120, "Space: pause/resume   Esc: quit", 1, 0xd9e6f4);
    int rc = aar_display_flip(p->surface.id);
    return rc == AAR_OK ? aar_display_refresh(&p->surface) : rc;
}

static int failure(const char *what, int rc, int code)
{
    if (aar_should_stop())
        return EXIT_STOPPED;
    fprintf(stderr, "player: %s (AAR %d)\n", what, rc);
    return code;
}

static int decoder_failure(const char *codec, bool check, int rc)
{
    if (aar_should_stop())
        return EXIT_STOPPED;
    if (rc == AAR_E_NOSYS) {
        if (check) {
            printf("codec %s\n", codec);
            fflush(stdout);
            fprintf(stderr, "decoder unavailable (AAR %d)\n", rc);
        } else {
            fprintf(stderr, "player: this platform has no %s decoder (AAR %d)\n", codec, rc);
        }
        return EXIT_RUNTIME;
    }
    if (rc == BAD_STREAM)
        return failure("invalid audio stream", AAR_E_INVAL, EXIT_INPUT);
    return failure("audio decode failed", rc, EXIT_RUNTIME);
}

static int play(struct player *p, struct song *s, const char *path, const char *codec, bool check)
{
    uint64_t shown_kib = 0, shown_seconds = 0;
    uint32_t shown_underruns = 0;
    uint32_t drain_queued = UINT32_MAX;
    uint64_t drain_since = 0;
    bool need_input = false;
    if (!check) {
        int rc = aar_display_open(448, 142, AAR_FMT_BGRA8888,
                                  AAR_DISPLAY_WINDOW | AAR_DISPLAY_CLOSE_REQUEST |
                                  AAR_DISPLAY_RESIZABLE, &p->surface);
        if (rc != AAR_OK)
            return failure("could not open window", rc, EXIT_RUNTIME);
        (void)aar_display_set_title(p->surface.id, "AAR Player");
        p->window = p->dirty = true;
    }
    while (!aar_should_stop()) {
        int rc;
        if (p->window) {
            rc = controls(p);
            if (rc == EXIT_STOPPED)
                return rc;
            if (rc == QUIT)
                return AAR_OK;
            if (rc != AAR_OK)
                return failure("window input or resize failed", rc, EXIT_RUNTIME);
        }
        uint32_t queued = 0;
        bool waiting = false;
        /* Small codec frames can take many calls to keep a PCM period filled. */
        for (unsigned step = 0; step < 64 && !aar_should_stop(); ++step) {
            if (need_input && (!p->paused || s->file.ticket)) {
                rc = read_more(&s->file);
                if (rc == AAR_OK)
                    need_input = false;
                else if (rc == AAR_E_BUSY)
                    waiting = true;
                else
                    return failure("could not read song", rc, EXIT_RUNTIME);
            }
            if (!p->paused && !need_input && !s->ended && s->pcm_pos == s->pcm_end) {
                uint32_t rate = s->rate, channels = s->channels;
                rc = decode_next(s);
                if (rc == NEED_INPUT)
                    need_input = true;
                else if (rc != AAR_OK)
                    return decoder_failure(codec, check, rc);
                p->dirty |= s->rate != rate || s->channels != channels || s->ended;
                if (check) {
                    s->pcm_pos = s->pcm_end;
                } else if (s->rate) {
                    if (!p->audio.frames) {
                        rc = aar_audio_open(s->rate, 2, &p->audio);
                        if (rc != AAR_OK)
                            return failure("could not open stereo audio at the song's rate", rc, EXIT_RUNTIME);
                    }
                    if (p->audio.rate != s->rate)
                        return failure("audio output does not match the song's rate", AAR_E_INVAL, EXIT_RUNTIME);
                }
            }
            if (p->audio.frames) {
                rc = feed_ring(p, s, &queued);
                if (rc != AAR_OK)
                    return failure("invalid audio ring position", rc, EXIT_RUNTIME);
            }
            if (waiting || p->paused || s->ended || s->pcm_pos != s->pcm_end)
                break;
        }
        if (aar_should_stop())
            return EXIT_STOPPED;

        if (s->ended && s->pcm_pos == s->pcm_end) {
            /* A consumer that plays in periods leaves the last partial period
             * in the ring. The song is over when the ring is empty or its
             * queue has not shrunk for half a second. */
            uint64_t now = aar_time_us();
            if (queued < drain_queued) {
                drain_queued = queued;
                drain_since = now;
            } else if (!queued || now - drain_since >= DRAIN_US) {
                if (!s->rate || !s->channels)
                    return decoder_failure(codec, check, BAD_STREAM);
                if (check)
                    printf("codec %s %" PRIu32 " Hz %" PRIu32 " ch %" PRIu64 " frames %" PRIu64
                           " bytes consumed\n", codec, s->rate, s->channels, s->frames, s->consumed);
                return AAR_OK;
            }
        }
        if (check) {
            if (waiting)
                aar_sleep_us(10000);
            continue;
        }
        uint64_t seconds = p->audio.frames ? (p->queued_total - queued) / p->audio.rate : 0;
        uint64_t kib = s->consumed / 1024u;
        aar_audio_stats stats = {.size = sizeof stats};
        if (p->audio.frames && !p->stats_missing) {
            rc = aar_audio_get_stats(&stats);
            if (rc == AAR_E_NOSYS)
                p->stats_missing = p->dirty = true;
            else if (rc != AAR_OK)
                return failure("could not read audio statistics", rc, EXIT_RUNTIME);
        }
        if (p->dirty || shown_kib != kib || shown_seconds != seconds ||
            shown_underruns != stats.underruns) {
            rc = draw(p, path, codec, s, seconds, stats.underruns);
            if (rc != AAR_OK)
                return failure("could not draw window", rc, EXIT_RUNTIME);
            shown_kib = kib;
            shown_seconds = seconds;
            shown_underruns = stats.underruns;
            p->dirty = false;
        } else {
            aar_sleep_us(10000);
        }
    }
    return EXIT_STOPPED;
}

int aar_main(int argc, char **argv)
{
    static struct song song;
    struct player player = {0};
    bool check = argc > 1 && !strcmp(argv[1], "--check");
    int arg = check ? 2 : 1;
    if (argc != arg + 1 || !argv[arg][0] || argv[arg][0] == '-') {
        fputs("Usage: player [--check] SONG\n", stderr);
        return EXIT_INPUT;
    }
    const char *path = argv[arg];
    song.file.fd = aar_file_open(path, AAR_FILE_READ);
    if (song.file.fd < 0)
        return failure("could not open song", song.file.fd,
                       song.file.fd == AAR_E_INVAL || song.file.fd == AAR_E_NOENT ?
                       EXIT_INPUT : EXIT_RUNTIME);
    int rc;
    do {
        rc = read_more(&song.file);
        if (rc == AAR_E_BUSY)
            aar_sleep_us(10000);
    } while (rc == AAR_E_BUSY && !aar_should_stop());

    if (rc != AAR_OK) {
        rc = failure("could not read song", rc, EXIT_RUNTIME);
    } else if (!(song.codec = recognize(&song.file))) {
        rc = failure("expected a FLAC, MP3 or Vorbis song", AAR_E_INVAL, EXIT_INPUT);
    } else {
        const char *codec = song.codec == AAR_AUDIO_FLAC ? "FLAC" :
                            song.codec == AAR_AUDIO_MP3 ? "MP3" : "Vorbis";
        rc = aar_audio_decode_open(song.codec, &song.session);
        if (rc == AAR_OK) {
            rc = play(&player, &song, path, codec, check);
            if (player.audio.frames)
                (void)aar_audio_close();
            if (player.window)
                (void)aar_display_close(player.surface.id);
            (void)aar_audio_decode_close(song.session);
        } else {
            rc = decoder_failure(codec, check, rc);
        }
    }
    reader_close(&song.file);
    return rc;
}
