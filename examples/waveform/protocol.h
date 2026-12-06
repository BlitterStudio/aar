/* SPDX-License-Identifier: MIT */
#ifndef AAR_EXAMPLE_WAVEFORM_PROTOCOL_H
#define AAR_EXAMPLE_WAVEFORM_PROTOCOL_H

#include <stdint.h>

#define WV_MAGIC UINT32_C(0x57415631) /* WAV1 */

enum { WV_WORDS = 8, WV_MSG_BYTES = 32, WV_PEAK_BYTES = 4, WV_MAX_COLUMNS = 512 };

/* Words 0..2 are magic, kind and token. Remaining words, in order: */
enum wv_kind {
    WV_MAP = 1, /* columns, sample rate, input frame count, channels, 0 */
    WV_READY,   /* completed columns, zeros */
    WV_END,     /* AAR result, zeros; after this, the worker won't write */
    WV_RELEASE  /* zeros; the last consumer has unmapped the block */
};

/* Decode bytes rather than overlaying a structure on either ABI. */
static inline uint32_t wv_get(const uint8_t *msg, unsigned word)
{
    const uint8_t *p = msg + 4u * word;
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static inline void wv_put(uint8_t *msg, unsigned word, uint32_t value)
{
    uint8_t *p = msg + 4u * word;
    p[0] = (uint8_t)(value >> 24);
    p[1] = (uint8_t)(value >> 16);
    p[2] = (uint8_t)(value >> 8);
    p[3] = (uint8_t)value;
}

static inline void wv_message(uint8_t *msg, uint32_t kind, uint32_t token)
{
    wv_put(msg, 0, WV_MAGIC);
    wv_put(msg, 1, kind);
    wv_put(msg, 2, token);
    for (unsigned i = 3; i < WV_WORDS; ++i)
        wv_put(msg, i, 0);
}

static inline void wv_put_peak(uint8_t *dest, int min, int max)
{
    uint16_t lo = (uint16_t)min, hi = (uint16_t)max;
    dest[0] = (uint8_t)(lo >> 8);
    dest[1] = (uint8_t)lo;
    dest[2] = (uint8_t)(hi >> 8);
    dest[3] = (uint8_t)hi;
}

static inline int wv_get_i16(const uint8_t *src)
{
    unsigned bits = (unsigned)src[0] << 8 | src[1];
    return bits < 32768u ? (int)bits : (int)bits - 65536;
}

#endif
