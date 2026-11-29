/*
 * Stereo square-wave tone. It uses the normal aar_audio ring, so whatever
 * route the platform chooses needs no app-side changes. The pitch follows the
 * granted rate.
 *
 * SPDX-License-Identifier: MIT
 */
#include "aar/app.h"
#include "aar/note.h"

#include <stdio.h>
#include <string.h>

AAR_NOTE(0, 0, AAR_GROUP_AUDIO, 0)

#define TONE_HZ 440u

int aar_main(int argc, char **argv)
{
    aar_audio audio;
    uint32_t phase = 0u;
    uint32_t rate = AAR_AUDIO_RATE_22050;
    uint32_t half_cycle;
    int rc;

    if (argc == 2 && strcmp(argv[1], "44100") == 0)
        rate = AAR_AUDIO_RATE_44100;
    else if (argc == 2 && strcmp(argv[1], "48000") == 0)
        rate = AAR_AUDIO_RATE_48000;
    else if (argc > 1 && (argc != 2 || strcmp(argv[1], "22050") != 0)) {
        fputs("Usage: tone [22050|44100|48000]\n", stderr);
        return 20;
    }
    rc = aar_audio_open(rate, 2u, &audio);
    if (rc != AAR_OK) {
        if (aar_should_stop())
            return 0;
        return 20;
    }
    printf("Granted %u Hz stereo, %u frames\n", (unsigned)audio.rate, (unsigned)audio.frames);
    fflush(stdout);
    half_cycle = audio.rate / 2u;
    while (!aar_should_stop()) {
        /* Acquire the runtime's read index before reusing the slots it freed. */
        uint32_t read = __atomic_load_n(audio.read_frame, __ATOMIC_ACQUIRE);
        uint32_t write = *audio.write_frame;
        uint32_t used = write - read;
        uint32_t frames;

        if (used > audio.frames)
            break;
        frames = audio.frames - used;
        if (frames > 128u)
            frames = 128u;
        if (frames == 0u) {
            aar_yield();
            continue;
        }
        while (frames--) {
            int16_t value = phase < half_cycle ? 12000 : -12000;
            uint32_t slot = write & (audio.frames - 1u);

            audio.samples[slot * 2u] = value;
            audio.samples[slot * 2u + 1u] = value;
            write++;
            phase += TONE_HZ;
            if (phase >= audio.rate)
                phase -= audio.rate;
        }
        /* Release: the PCM stores above are ordered before the new index. */
        __atomic_store_n(audio.write_frame, write, __ATOMIC_RELEASE);
        aar_yield();
    }
    (void)aar_audio_close();
    return 0;
}
