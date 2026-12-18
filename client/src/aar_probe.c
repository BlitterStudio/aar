/*
 * The image probe. See aar_probe.h. The checks are the image rules of the AAR
 * standard in loader/aar_image.c, applied as the loader applies them: the
 * section headers are neither required nor read, so an image without them is
 * accepted. The probe reports the note in the structure of aar.library and does
 * not load anything. client/tests/probe_corpus.py runs it over the corpus of
 * tests/aar_check_test.py and over mutations of it, against the rules of
 * tools/aar-check that do not read section headers.
 *
 * SPDX-License-Identifier: MIT
 */
#include <string.h>

#include "aar_probe.h"
#include "../../loader/aar_image.h"

/* The caller's 32-bit reader or a block of memory, behind aar_image's reader.
 * With a cache, the first `half` bytes of the file stay in `head` and the rest
 * is read through `win`, `half` bytes at a time (see aar_probe.h). */
struct source {
    aar_probe_read_fn fn;
    void *user;
    const uint8_t *mem;
    uint32_t length;
    uint8_t *head, *win;         /* NULL: no cache */
    uint32_t half;
    uint32_t head_len;           /* 0 until the head is read */
    uint32_t win_off, win_len;
};

/* count <= 512 <= half bytes at offset, inside the file. A read that runs past
 * what the head or the window holds keeps the bytes they have and reads the
 * rest from where they end, so a walk over a table goes on where the file
 * stands and the reader is not asked to seek back. */
static int cache_read(struct source *s, uint32_t offset, void *dst, uint32_t count)
{
    uint32_t keep = 0, want;
    int rc;

    if (!s->head_len) {
        want = s->length < s->half ? s->length : s->half;
        rc = s->fn(s->user, 0, s->head, want);
        if (rc < 0)
            return rc;
        s->head_len = want;
    }
    if (offset < s->head_len && count <= s->head_len - offset) {
        memcpy(dst, s->head + offset, count);
        return AAR_OK;
    }
    if (s->win_len && offset >= s->win_off && offset - s->win_off < s->win_len) {
        uint32_t at = offset - s->win_off;

        if (count <= s->win_len - at) {
            memcpy(dst, s->win + at, count);
            return AAR_OK;
        }
        /* A read that runs past a full window starts in its last 511 bytes,
         * and a window that is not full ends the file; half >= 1024 keeps
         * the two ranges apart. */
        keep = s->win_len - at;
        memcpy(s->win, s->win + at, keep);
    } else if (offset < s->head_len) {
        keep = s->head_len - offset;
        memcpy(s->win, s->head + offset, keep);
    }
    want = s->length - offset < s->half ? s->length - offset : s->half;
    s->win_len = 0;
    rc = s->fn(s->user, offset + keep, s->win + keep, want - keep);
    if (rc < 0)
        return rc;
    s->win_off = offset;
    s->win_len = want;
    memcpy(dst, s->win, count);
    return AAR_OK;
}

static int source_read(void *user, uint64_t offset, void *dst, uint32_t count)
{
    struct source *s = (struct source *)user;

    if (!s->fn) {
        memcpy(dst, s->mem + (size_t)offset, count);
        return AAR_OK;
    }
    /* aar_image only asks for bytes inside the length, below 4 GiB here. */
    if (s->head)
        return cache_read(s, (uint32_t)offset, dst, count);
    return s->fn(s->user, (uint32_t)offset, dst, count);
}

/* Runs every check and, on success, copies the note into the caller's
 * structure, bounded by its size. */
static int run(struct source *src, uint32_t length, AARImageInfo *info,
               const char **why)
{
    struct aar_image_info image;
    AARImageInfo full;
    ULONG keep;
    int rc;

    if (why)
        *why = NULL;
    if (!info || info->size < 4)
        return AAR_E_INVAL;
    rc = aar_image_check(source_read, src, length, 0, &image, why);
    /* The probe checks the image's own profile, not the platform's profiles. */
    if (rc == AAR_E_PROFILE)
        return AAR_E_INVAL;
    if (rc != AAR_OK)
        return rc;
    memset(&full, 0, sizeof(full));
    full.size = sizeof(full);
    full.profile = image.profile;
    full.api_major = image.api_major;
    full.api_minor_required = image.api_minor_required;
    full.stack_bytes = image.stack_bytes;
    full.min_heap_mib = image.min_heap_mib;
    full.groups_required = image.groups_required;
    full.groups_optional = image.groups_optional;
    full.note_version = image.note_version;
    full.image_bytes = (ULONG)length;
    keep = info->size;
    memcpy(info, &full, keep < sizeof(full) ? keep : sizeof(full));
    info->size = keep;
    return AAR_OK;
}

int aar_probe_source(aar_probe_read_fn read, void *user, uint32_t length,
                     void *cache, uint32_t cache_bytes, AARImageInfo *info,
                     const char **why)
{
    struct source src;

    if (!read) {
        if (why)
            *why = NULL;
        return AAR_E_INVAL;
    }
    memset(&src, 0, sizeof(src));
    src.fn = read;
    src.user = user;
    src.length = length;
    if (cache && cache_bytes >= AAR_PROBE_CACHE_MIN) {
        src.half = cache_bytes / 2u;
        src.head = (uint8_t *)cache;
        src.win = src.head + src.half;
    }
    return run(&src, length, info, why);
}

int aar_probe_memory_why(const void *data, uint32_t length, AARImageInfo *info,
                         const char **why)
{
    struct source src;

    if (!data && length) {
        if (why)
            *why = NULL;
        return AAR_E_INVAL;
    }
    memset(&src, 0, sizeof(src));
    src.mem = (const uint8_t *)data;
    return run(&src, length, info, why);
}

int aar_probe_memory(const void *data, uint32_t length, AARImageInfo *info)
{
    return aar_probe_memory_why(data, length, info, NULL);
}
