/* Expand a gzip or zlib stream and publish the result to the Amiga client. */
/* SPDX-License-Identifier: MIT */
#include <aar/app.h>
#include <aar/note.h>
#include <aar/transport.h>

#include "protocol.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

AAR_NOTE(0, 0, AAR_GROUP_SERVICES, 0)

_Static_assert(EXP_MSG_BYTES == AAR_MSG_BYTES, "expander message size");

enum { READ_BYTES = 16 * 1024, COPY_BYTES = 256 * 1024 };

struct reader {
    int fd;
    int async_ok;
};

static int read_some(struct reader *r, void *buf, uint32_t len, uint32_t *got)
{
    if (r->async_ok) {
        uint32_t ticket;
        int rc;
        do {
            rc = aar_file_read_async(r->fd, buf, len, &ticket);
            if (rc == AAR_E_BUSY)
                aar_sleep_us(500);
        } while (rc == AAR_E_BUSY && !aar_should_stop());
        if (rc == AAR_OK) {
            int32_t status;
            while ((rc = aar_file_collect(ticket, &status, got)) == AAR_E_BUSY)
                aar_sleep_us(500);
            if (rc != AAR_OK)
                return rc;
            rc = status;
        }
        /* Either the runtime or the client can lack asynchronous reads. */
        if (rc != AAR_E_NOSYS)
            return rc;
        r->async_ok = 0;
    }
    return aar_file_read(r->fd, buf, len, got);
}

static int read_file(const char *path, uint8_t **data, size_t *bytes)
{
    aar_stat st;
    int rc = aar_file_stat(path, &st);
    if (rc != AAR_OK)
        return rc;
    if (st.mode != AAR_MODE_FILE || st.size < 2)
        return AAR_E_INVAL;
    if ((uint64_t)(size_t)st.size != st.size)
        return AAR_E_NOSPC;
    *bytes = (size_t)st.size;
    *data = malloc(*bytes);
    if (!*data)
        return AAR_E_NOMEM;

    int fd = aar_file_open(path, AAR_FILE_READ);
    if (fd < 0)
        return fd;
    struct reader r = { .fd = fd, .async_ok = 1 };
    for (size_t pos = 0; pos < *bytes;) {
        uint32_t len = *bytes - pos > READ_BYTES ? READ_BYTES : (uint32_t)(*bytes - pos);
        uint32_t got;
        if (aar_should_stop()) {
            rc = AAR_E_IO;
            break;
        }
        rc = read_some(&r, *data + pos, len, &got);
        if (rc != AAR_OK)
            break;
        if (got < len) {
            rc = AAR_E_IO; /* File shrank after stat. */
            break;
        }
        pos += got;
    }
    if (rc != AAR_E_TIMEDOUT) {
        int close_rc = aar_file_close(fd);
        if (rc == AAR_OK)
            rc = close_rc;
    }
    return rc;
}

/* gzip (RFC 1952) by its magic; zlib (RFC 1950) by a valid header: method 8,
 * a window of at most 32 KiB, and a 16-bit value that is a multiple of 31. */
static uint32_t get_algorithm(const uint8_t *data)
{
    if (data[0] == 0x1f && data[1] == 0x8b)
        return AAR_COMPRESS_GZIP;
    uint32_t cmf = data[0], flg = data[1];
    if ((cmf & 0x0fu) == 8u && (cmf >> 4) <= 7u && ((cmf << 8) | flg) % 31u == 0u)
        return AAR_COMPRESS_ZLIB;
    return AAR_COMPRESS_NONE;
}

static uint32_t initial_size(uint32_t algorithm, const uint8_t *data, size_t bytes)
{
    if (algorithm == AAR_COMPRESS_GZIP && bytes >= 18) {
        const uint8_t *p = data + bytes - 4;
        uint32_t size = p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
        if (size > EXP_MAX_BYTES)
            return EXP_MAX_BYTES;
        return size ? size : 1;
    }
    if (bytes >= EXP_MAX_BYTES / 4u)
        return EXP_MAX_BYTES;
    return bytes < 16u * 1024u ? 64u * 1024u : (uint32_t)bytes * 4u;
}

static int expand(uint32_t algorithm, const uint8_t *data, size_t bytes,
                  uint8_t **output, uint32_t *total)
{
    uint32_t capacity = initial_size(algorithm, data, bytes);
    while (!aar_should_stop()) {
        uint8_t *buf = malloc(capacity);
        if (!buf)
            return AAR_E_NOMEM;
        aar_service_result result;
        int rc = aar_decompress(algorithm, 0, data, bytes, buf, capacity, &result);
        if (rc == AAR_OK) {
            if (result.bytes_consumed != bytes)
                rc = AAR_E_INVAL;
            else if (result.bytes_written > capacity)
                rc = AAR_E_IO;
            else {
                *output = buf;
                *total = (uint32_t)result.bytes_written;
                return AAR_OK;
            }
        }
        free(buf);
        if (rc != AAR_E_NOSPC || capacity == EXP_MAX_BYTES)
            return rc;
        capacity = capacity > EXP_MAX_BYTES / 2u ? EXP_MAX_BYTES : capacity * 2u;
    }
    return AAR_E_IO;
}

static int print_check(const char *format, size_t bytes, const uint8_t *data, uint32_t total)
{
    static const char hex[] = "0123456789abcdef";
    uint8_t digest[32];
    char text[65];
    int rc = aar_sha256(data, total, digest);
    if (rc != AAR_OK)
        return rc;
    for (unsigned i = 0; i < sizeof digest; ++i) {
        text[2u * i] = hex[digest[i] >> 4];
        text[2u * i + 1u] = hex[digest[i] & 15u];
    }
    text[64] = '\0';
    return printf("expander: %s %zu -> %" PRIu32 " bytes sha256 %s\n", format, bytes, total,
                  text) < 0 || fflush(stdout) == EOF ? AAR_E_IO : AAR_OK;
}

static int send_message(uint32_t kind, uint32_t token, uint32_t value)
{
    uint8_t msg[EXP_MSG_BYTES];
    exp_message(msg, kind, token, value);
    while (!aar_should_stop()) {
        int rc = aar_msg_send(msg);
        if (rc != AAR_E_BUSY)
            return rc;
        aar_sleep_us(1000);
    }
    return AAR_E_IO;
}

static int start_shared(aar_shared *block, uint32_t granule, uint32_t total)
{
    int rc = aar_shared_alloc((uint64_t)granule + total, 0, 0, block);
    if (rc != AAR_OK)
        return rc;
    uint32_t *progress = block->ptr;
    __atomic_store_n(progress, 0, __ATOMIC_RELEASE);
    rc = aar_publish(progress, sizeof *progress);
    if (rc == AAR_OK)
        rc = send_message(EXP_MAP, block->haddr, total);
    if (rc != AAR_OK)
        (void)aar_shared_free(block->ptr); /* No client knows this token. */
    return rc;
}

static int publish_data(const aar_shared *block, uint32_t granule, const uint8_t *data,
                        uint32_t total)
{
    uint32_t *progress = block->ptr;
    uint8_t *payload = (uint8_t *)block->ptr + granule;
    for (uint32_t ready = 0; ready < total;) {
        if (aar_should_stop())
            return AAR_E_IO;
        uint32_t count = total - ready > COPY_BYTES ? COPY_BYTES : total - ready;
        memcpy(payload + ready, data + ready, count);
        int rc = aar_publish(payload + ready, count);
        if (rc != AAR_OK)
            return rc;
        ready += count;
        __atomic_store_n(progress, AAR_NATIVE_BIG_ENDIAN ? ready : aar_bswap32(ready),
                         __ATOMIC_RELEASE);
        rc = aar_publish(progress, sizeof *progress);
        if (rc != AAR_OK)
            return rc;
    }
    return AAR_OK;
}

static int wait_release(uint32_t token)
{
    uint8_t msg[EXP_MSG_BYTES];
    while (!aar_should_stop()) {
        int rc = aar_msg_wait(1000000);
        if (rc == AAR_E_TIMEDOUT)
            continue;
        if (rc != AAR_OK)
            return rc;
        rc = aar_msg_poll(msg);
        if (rc < 0)
            return rc;
        if (rc == 1 && exp_valid(msg) && exp_get(msg, 1) == EXP_RELEASE &&
            exp_get(msg, 2) == token && !exp_get(msg, 3))
            return AAR_OK;
    }
    return AAR_E_IO;
}

static int finish_shared(const aar_shared *block, int result)
{
    int rc = send_message(EXP_END, block->haddr, (uint32_t)result);
    if (rc == AAR_OK)
        rc = wait_release(block->haddr);
    if (rc == AAR_OK) {
        rc = aar_shared_free(block->ptr);
        if (result != AAR_OK)
            rc = result;
        if (rc == AAR_OK)
            return 0;
        fprintf(stderr, "expander: could not finish shared output (AAR %d)\n", rc);
    } else if (aar_should_stop()) {
        fputs("expander: cancelled\n", stderr);
        return EXP_CANCELLED;
    } else {
        /* The client may still hold the map. Only the owner can now stop us. */
        fprintf(stderr, "expander: buffer handoff failed (AAR %d); cancel to close\n", rc);
        while (!aar_should_stop())
            aar_sleep_us(100000);
    }
    return EXP_FAILED;
}

static int fail(int check, int rc, int code, const char *why)
{
    if (aar_should_stop()) {
        fputs("expander: cancelled\n", stderr);
        return EXP_CANCELLED;
    }
    if (!check)
        (void)send_message(EXP_END, 0, (uint32_t)rc);
    fprintf(stderr, "expander: %s (AAR %d)\n", why, rc);
    return code;
}

int aar_main(int argc, char **argv)
{
    int check = argc == 3 && !strcmp(argv[1], "--check");
    if ((!check && (argc != 2 || !strcmp(argv[1], "--check"))) ||
        !argv[argc - 1][0] || strlen(argv[argc - 1]) > AAR_PATH_MAX) {
        fputs("Usage: expander-worker [--check] INPUT\n", stderr);
        return EXP_INPUT;
    }

    uint8_t *data = NULL, *output = NULL;
    size_t bytes;
    uint32_t total;
    int rc = read_file(argv[argc - 1], &data, &bytes);
    if (rc != AAR_OK) {
        free(data);
        return fail(check, rc, rc == AAR_E_INVAL ? EXP_INPUT : EXP_FAILED,
                    rc == AAR_E_INVAL ? "expected a gzip or zlib file" : "could not read input");
    }
    uint32_t algorithm = get_algorithm(data);
    if (algorithm == AAR_COMPRESS_NONE) {
        free(data);
        return fail(check, AAR_E_INVAL, EXP_INPUT, "expected a gzip or zlib file");
    }
    const char *format = algorithm == AAR_COMPRESS_GZIP ? "gzip" : "zlib";
    rc = expand(algorithm, data, bytes, &output, &total);
    free(data);
    if (rc != AAR_OK) {
        if (rc == AAR_E_NOSYS && !aar_should_stop()) {
            if (!check)
                (void)send_message(EXP_END, 0, (uint32_t)rc);
            fprintf(stderr, "expander: %s %zu bytes: decompressor unavailable (AAR %d)\n",
                    format, bytes, rc);
            return EXP_FAILED;
        }
        return fail(check, rc, rc == AAR_E_INVAL ? EXP_INPUT : EXP_FAILED,
                    rc == AAR_E_NOSPC ? "expanded file exceeds 64 MiB" : "could not decompress input");
    }

    if (check) {
        rc = print_check(format, bytes, output, total);
        free(output);
        return rc == AAR_OK ? 0 : fail(check, rc, EXP_FAILED, "could not hash or print result");
    }

    aar_info info = { .size = sizeof(info) };
    aar_shared block;
    rc = aar_get_info(&info);
    if (rc == AAR_OK)
        rc = start_shared(&block, info.shared_granule, total);
    if (rc != AAR_OK) {
        free(output);
        return fail(check, rc, EXP_FAILED, "could not share output");
    }
    int result = publish_data(&block, info.shared_granule, output, total);
    free(output);
    return finish_shared(&block, result);
}
