/*
 * random_bytes (spec 7.6): the operating system's generator, getentropy or, on
 * Windows, BCryptGenRandom.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _WIN32
#define _DEFAULT_SOURCE 1
#endif
#include "host_internal.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <bcrypt.h>
#else
#include <sys/types.h>
#include <sys/random.h>
#include <unistd.h>
#endif

static int api_random_bytes(void *buf, uint32_t len)
{
    if (!buf || len == 0u || len > AAR_RANDOM_MAX)
        return AAR_E_INVAL;
#ifdef _WIN32
    if (BCryptGenRandom(NULL, (PUCHAR)buf, len, BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
        return AAR_E_IO;
#else
    if (getentropy(buf, len) != 0)
        return AAR_E_IO;
#endif
    return AAR_OK;
}

void host_random_bind(aar_api *api)
{
    api->random_bytes = api_random_bytes;
}
