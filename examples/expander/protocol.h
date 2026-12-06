/* Wire messages for the expander worker and Amiga client. */
/* SPDX-License-Identifier: MIT */
#ifndef AAR_EXAMPLE_EXPANDER_PROTOCOL_H
#define AAR_EXAMPLE_EXPANDER_PROTOCOL_H

#include <stdint.h>

#define EXP_MAGIC UINT32_C(0x45585031) /* EXP1 */

enum { EXP_MSG_BYTES = 32, EXP_MIB = 1024 * 1024, EXP_MAX_BYTES = 64 * EXP_MIB };
enum { EXP_CANCELLED = 5, EXP_INPUT = 10, EXP_FAILED = 20 };

/* Big-endian magic, kind, token and value, then four zero words.
 * MAP: total payload bytes; END: AAR result (token 0 for a pre-MAP error);
 * RELEASE: value 0, after the client unmaps. */
enum { EXP_MAP = 1, EXP_END, EXP_RELEASE };

static inline uint32_t exp_get(const uint8_t *msg, unsigned word)
{
    const uint8_t *p = msg + 4u * word;
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static inline void exp_message(uint8_t *msg, uint32_t kind, uint32_t token, uint32_t value)
{
    const uint32_t words[] = { EXP_MAGIC, kind, token, value, 0, 0, 0, 0 };
    for (unsigned i = 0; i < EXP_MSG_BYTES / 4u; ++i) {
        uint32_t w = words[i];
        *msg++ = (uint8_t)(w >> 24);
        *msg++ = (uint8_t)(w >> 16);
        *msg++ = (uint8_t)(w >> 8);
        *msg++ = (uint8_t)w;
    }
}

static inline int exp_valid(const uint8_t *msg)
{
    return exp_get(msg, 0) == EXP_MAGIC && !exp_get(msg, 4) && !exp_get(msg, 5) &&
           !exp_get(msg, 6) && !exp_get(msg, 7);
}

#endif
