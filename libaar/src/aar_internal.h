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
/* Cooperative threads (threads.c). Until the app creates its first thread
 * the hooks are NULL, and aar_yield and aar_sleep_us call the runtime
 * directly. Once set, aar_yield first runs the app's other ready threads,
 * and aar_sleep_us blocks only the calling thread while the others run.
 * aar_runtime_sleep_us is the runtime's sleep_us, which the scheduler calls
 * when no thread is ready. aar.c defines these without referring to
 * threads.c, so a build of aar.c alone (the host runner) links nothing more. */
extern void (*aar_thread_yield_hook)(void);
extern void (*aar_thread_sleep_hook)(uint32_t us);
void aar_runtime_sleep_us(uint32_t us);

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
