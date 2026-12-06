/* SPDX-License-Identifier: MIT */
#include <aar/app.h>
#include <aar/note.h>

#include "protocol.h"

#include <stdio.h>
#include <string.h>

AAR_NOTE(0, 0, 0, 0)

_Static_assert(WV_MSG_BYTES == AAR_MSG_BYTES, "waveform message size");

enum { READ_BYTES = 16 * 1024, READY_COLUMNS = 16 };
enum { EXIT_CANCELLED = 5, EXIT_INPUT = 10, EXIT_RUNTIME = 20 };

struct wave {
    uint64_t data_offset;
    uint32_t rate, frames, columns, channels, align;
};

struct shared_sink {
    aar_shared block;
    uint32_t columns, published;
};

typedef int (*emit_peak)(void *ctx, uint32_t column, int min, int max);

static unsigned le16(const uint8_t *p)
{
    return (unsigned)p[0] | (unsigned)p[1] << 8;
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)le16(p) | (uint32_t)le16(p + 2) << 16;
}

/* Reads go through asynchronous transfers when the client has them, so the
 * client's own event loop returns while a read is pending. A client without
 * them is found on the first read and served synchronously from then on. */
struct reader {
    int fd;
    int async_ok;
};

/* One transfer; *got is the confirmed byte count. Zero bytes is end of file. */
static int read_some(struct reader *r, void *buf, uint32_t bytes, uint32_t *got)
{
    uint32_t ticket, n = 0;
    int32_t status = AAR_E_IO;
    int rc;

    if (r->async_ok) {
        rc = aar_file_read_async(r->fd, buf, bytes, &ticket);
        if (rc == AAR_OK) {
            /* Collect to the end, on stop too: the buffer is borrowed until then. */
            while ((rc = aar_file_collect(ticket, &status, &n)) == AAR_E_BUSY)
                aar_sleep_us(500u);
            if (rc == AAR_OK && status != AAR_E_NOSYS) {
                *got = n;
                return status == AAR_OK && n == 0 ? AAR_E_INVAL : status;
            }
            if (rc == AAR_OK)
                rc = status;
        }
        /* A runtime without the slots answers the submission with AAR_E_NOSYS;
         * a client without nonblocking file I/O answers the collection. */
        if (rc != AAR_E_NOSYS)
            return rc;
        r->async_ok = 0;
        static const char note[] =
            "waveform-worker: no asynchronous reads here; reading synchronously";
        aar_log(note, sizeof note - 1u);
    }
    rc = aar_file_read(r->fd, buf, bytes, got);
    return rc == AAR_OK && *got == 0 ? AAR_E_INVAL : rc;
}

static int read_exact(struct reader *r, void *buf, uint32_t bytes)
{
    uint8_t *p = buf;
    while (bytes) {
        uint32_t n;
        int rc = read_some(r, p, bytes, &n);
        if (rc != AAR_OK)
            return rc;
        p += n;
        bytes -= n;
    }
    return AAR_OK;
}

static int seek_to(int fd, uint64_t offset)
{
    int64_t pos;
    return aar_file_seek(fd, (int64_t)offset, AAR_SEEK_SET, &pos);
}

static int read_format(struct wave *wave, const uint8_t *fmt)
{
    unsigned channels = le16(fmt + 2);
    uint32_t rate = le32(fmt + 4);
    unsigned align = le16(fmt + 12);
    if (le16(fmt) != 1 || (channels != 1 && channels != 2) || !rate ||
        le16(fmt + 14) != 16 || align != channels * 2u ||
        le32(fmt + 8) != (uint64_t)rate * align)
        return AAR_E_INVAL;

    wave->channels = channels;
    wave->rate = rate;
    wave->align = align;
    return AAR_OK;
}

static int inspect_wave(struct reader *r, uint64_t file_size, struct wave *wave)
{
    int fd = r->fd;
    uint8_t header[16];
    if (file_size < 12)
        return AAR_E_INVAL;
    int rc = read_exact(r, header, 12);
    if (rc != AAR_OK)
        return rc;
    uint64_t end = 8u + (uint64_t)le32(header + 4);
    if (memcmp(header, "RIFF", 4) || memcmp(header + 8, "WAVE", 4) ||
        end < 12 || end > file_size)
        return AAR_E_INVAL;

    uint32_t data_bytes = 0;
    uint64_t pos = 12;
    while (pos < end) {
        if (aar_should_stop())
            return AAR_E_IO;
        if (end - pos < 8)
            return AAR_E_INVAL;
        rc = read_exact(r, header, 8);
        if (rc != AAR_OK)
            return rc;
        pos += 8;
        uint32_t size = le32(header + 4);
        uint64_t next = pos + size + (size & 1u);
        if (next > end)
            return AAR_E_INVAL;

        if (!memcmp(header, "fmt ", 4)) {
            if (wave->align || size < sizeof header)
                return AAR_E_INVAL;
            rc = read_exact(r, header, sizeof header);
            if (rc != AAR_OK)
                return rc;
            rc = read_format(wave, header);
            if (rc != AAR_OK)
                return rc;
            pos += sizeof header;
        } else if (!memcmp(header, "data", 4)) {
            if (data_bytes || !size)
                return AAR_E_INVAL;
            wave->data_offset = pos;
            data_bytes = size;
        }
        if (pos != next && next < end) {
            rc = seek_to(fd, next);
            if (rc != AAR_OK)
                return rc;
        }
        pos = next;
    }

    if (!wave->align || !data_bytes || data_bytes % wave->align)
        return AAR_E_INVAL;
    wave->frames = data_bytes / wave->align;
    wave->columns = wave->frames < WV_MAX_COLUMNS ? wave->frames : WV_MAX_COLUMNS;
    return AAR_OK;
}

static int scan_peaks(struct reader *r, const struct wave *wave, emit_peak emit, void *ctx)
{
    int fd = r->fd;
    uint8_t buf[READ_BYTES];
    if (aar_should_stop())
        return AAR_E_IO;
    int rc = seek_to(fd, wave->data_offset);
    if (rc != AAR_OK)
        return rc;

    uint32_t frame = 0, column = 0;
    uint32_t edge = wave->frames / wave->columns;
    int min = INT16_MAX, max = INT16_MIN;
    while (frame < wave->frames) {
        if (aar_should_stop())
            return AAR_E_IO;
        uint32_t bytes = (wave->frames - frame) * wave->align;
        if (bytes > sizeof buf)
            bytes = sizeof buf;
        rc = read_exact(r, buf, bytes);
        if (rc != AAR_OK)
            return rc;

        uint32_t chunk_end = frame + bytes / wave->align;
        const uint8_t *p = buf;
        while (frame < chunk_end) {
            uint32_t until = edge < chunk_end ? edge : chunk_end;
            const uint8_t *end = p + (until - frame) * wave->align;
            for (; p < end; p += 2) {
                unsigned bits = le16(p);
                int sample = bits < 32768u ? (int)bits : (int)bits - 65536;
                if (sample < min)
                    min = sample;
                if (sample > max)
                    max = sample;
            }
            frame = until;
            if (frame == edge) {
                rc = emit(ctx, column++, min, max);
                if (rc != AAR_OK)
                    return rc;
                if (column < wave->columns)
                    edge = (uint32_t)((uint64_t)(column + 1u) * wave->frames / wave->columns);
                min = INT16_MAX;
                max = INT16_MIN;
            }
        }
    }
    return AAR_OK;
}

static int csv_peak(void *ctx, uint32_t column, int min, int max)
{
    (void)ctx;
    (void)column;
    return printf("%d,%d\n", min, max) < 0 ? AAR_E_IO : AAR_OK;
}

static int send_message(const uint8_t *msg)
{
    while (!aar_should_stop()) {
        int rc = aar_msg_send(msg);
        if (rc != AAR_E_BUSY)
            return rc;
        aar_sleep_us(1000u);
    }
    return AAR_E_IO;
}

static int start_shared(struct shared_sink *sink, const struct wave *wave)
{
    sink->columns = wave->columns;
    int rc = aar_shared_alloc(wave->columns * WV_PEAK_BYTES, 0, 0, &sink->block);
    if (rc != AAR_OK)
        return rc;

    uint8_t msg[WV_MSG_BYTES];
    wv_message(msg, WV_MAP, sink->block.haddr);
    wv_put(msg, 3, wave->columns);
    wv_put(msg, 4, wave->rate);
    wv_put(msg, 5, wave->frames);
    wv_put(msg, 6, wave->channels);
    rc = send_message(msg);
    if (rc != AAR_OK)
        (void)aar_shared_free(sink->block.ptr); /* The token was never sent. */
    return rc;
}

static int shared_peak(void *ctx, uint32_t column, int min, int max)
{
    struct shared_sink *sink = ctx;
    uint8_t *peaks = sink->block.ptr;
    wv_put_peak(peaks + column * WV_PEAK_BYTES, min, max);
    uint32_t done = column + 1u;
    uint32_t count = done - sink->published;
    if (count < READY_COLUMNS && done < sink->columns)
        return AAR_OK;

    int rc = aar_publish(peaks + sink->published * WV_PEAK_BYTES, count * WV_PEAK_BYTES);
    if (rc != AAR_OK)
        return rc;
    uint8_t msg[WV_MSG_BYTES];
    wv_message(msg, WV_READY, sink->block.haddr);
    wv_put(msg, 3, done);
    rc = send_message(msg);
    if (rc == AAR_OK)
        sink->published = done;
    return rc;
}

static int wait_release(uint32_t token)
{
    uint8_t msg[WV_MSG_BYTES];
    while (!aar_should_stop()) {
        int rc = aar_msg_wait(1000000u);
        if (rc == AAR_E_TIMEDOUT)
            continue;
        if (rc != AAR_OK)
            return rc;
        rc = aar_msg_poll(msg);
        if (rc < 0)
            return rc;
        if (rc == 1 && wv_get(msg, 0) == WV_MAGIC && wv_get(msg, 1) == WV_RELEASE &&
            wv_get(msg, 2) == token && !wv_get(msg, 3) && !wv_get(msg, 4) &&
            !wv_get(msg, 5) && !wv_get(msg, 6) && !wv_get(msg, 7))
            return AAR_OK;
    }
    return AAR_E_IO;
}

static int report_result(int rc)
{
    if (aar_should_stop()) {
        fputs("waveform-worker: cancelled\n", stderr);
        return EXIT_CANCELLED;
    }
    if (rc == AAR_OK)
        return 0;
    if (rc == AAR_E_INVAL) {
        fputs("waveform-worker: expected a non-empty 16-bit PCM RIFF/WAVE file (mono or stereo)\n",
              stderr);
        return EXIT_INPUT;
    }
    fprintf(stderr, "waveform-worker: I/O or runtime error (AAR %d)\n", rc);
    return EXIT_RUNTIME;
}

static int finish_shared(const struct shared_sink *sink, int result)
{
    uint8_t msg[WV_MSG_BYTES];
    wv_message(msg, WV_END, sink->block.haddr);
    wv_put(msg, 3, (uint32_t)result);
    int rc = send_message(msg);
    if (rc == AAR_OK)
        rc = wait_release(sink->block.haddr);
    if (rc == AAR_OK) {
        rc = aar_shared_free(sink->block.ptr);
        return report_result(result != AAR_OK ? result : rc);
    }
    if (aar_should_stop())
        return report_result(rc);

    /* The client could still be reading. Only the owner can now stop us. */
    fprintf(stderr, "waveform-worker: IPC failed (AAR %d); cancel to close\n", rc);
    while (!aar_should_stop())
        aar_sleep_us(100000u);
    return EXIT_RUNTIME;
}

int aar_main(int argc, char **argv)
{
    int csv = argc == 3 && !strcmp(argv[1], "--csv");
    if ((!csv && (argc != 2 || !strcmp(argv[1], "--csv"))) ||
        !argv[argc - 1][0] || strlen(argv[argc - 1]) > AAR_PATH_MAX) {
        fputs("Usage: waveform-worker [--csv] input.wav\n", stderr);
        return EXIT_INPUT;
    }
    if (aar_should_stop())
        return report_result(AAR_E_IO);

    const char *path = argv[argc - 1];
    aar_stat stat;
    int rc = aar_file_stat(path, &stat);
    if (rc != AAR_OK || stat.mode != AAR_MODE_FILE)
        return report_result(rc != AAR_OK ? rc : AAR_E_INVAL);
    int fd = aar_file_open(path, AAR_FILE_READ);
    if (fd < 0)
        return report_result(fd);

    struct wave wave = {0};
    struct shared_sink sink = {0};
    struct reader reader = { .fd = fd, .async_ok = 1 };
    int mapped = 0;
    rc = inspect_wave(&reader, stat.size, &wave);
    if (rc == AAR_OK) {
        if (csv) {
            if (fputs("min,max\n", stdout) == EOF)
                rc = AAR_E_IO;
        } else {
            rc = start_shared(&sink, &wave);
            mapped = rc == AAR_OK;
        }
    }
    if (rc == AAR_OK)
        rc = scan_peaks(&reader, &wave, csv ? csv_peak : shared_peak, &sink);
    /* A timed-out file ID cannot be used again; teardown collects it. */
    if (rc != AAR_E_TIMEDOUT) {
        int close_rc = aar_file_close(fd);
        if (rc == AAR_OK)
            rc = close_rc;
    }
    if (csv && rc == AAR_OK && fflush(stdout) == EOF)
        rc = AAR_E_IO;
    return mapped ? finish_shared(&sink, rc) : report_result(rc);
}
