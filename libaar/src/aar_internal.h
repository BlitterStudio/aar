/*
 * Symbols crt0 and the GL wrappers share with the rest of libaar. Not an app
 * header.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef AAR_INTERNAL_H
#define AAR_INTERNAL_H

#include "aar/app.h"

/* crt0 calls this first, with the table pointer the runtime passed in r0 or
 * x0. It also resets the bound GL table. aar_api_ptr is declared in aar/app.h. */
void aar_crt0_bind(const aar_api *api);

/* The table that the last successful aar_gl_bind returned, or NULL. */
const aar_gl *aar_gl_bound(void);

#ifndef AAR_FREESTANDING
/* The descriptor's socket type, or zero. Setting a nonzero type may fail
 * if recording an id needs more memory. Clearing a type cannot fail. */
int aar_sock_kind(int fd);
int aar_sock_set_kind(int fd, int kind);
/* The errno of an AAR_E_* code returned by a socket call. */
int aar_net_errno(int rc);

/* Bound the request by both the AAR count and the POSIX signed result. */
static inline uint32_t aar_socket_chunk(size_t bytes)
{
    const size_t max = (SIZE_MAX >> 1) < UINT32_MAX ? (SIZE_MAX >> 1) : UINT32_MAX;

    return bytes > max ? (uint32_t)max : (uint32_t)bytes;
}
#endif

#endif
