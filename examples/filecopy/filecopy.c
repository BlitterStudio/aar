/* Copy a regular file with a responsive progress window. */
/* SPDX-License-Identifier: MIT */
#include <aar/app.h>
#include <aar/note.h>

#include "../common/canvas.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

AAR_NOTE(0, 0, AAR_GROUP_DISPLAY, AAR_GROUP_INPUT)

#define PATH_BYTES (AAR_PATH_MAX + 1u)
#define CHUNK_BYTES (16u * 1024u)

enum { COPIED = 0, CANCELLED = 5, INVALID = 10, FAILED = 20 };
enum { RAW_C = 0x33, RAW_ESCAPE = 0x45, QUAL_CONTROL = 0x0008, PAD = 12 };

struct copy {
    aar_surface surface;
    const char *source;
    char dest[PATH_BYTES];
    aar_stat stamp;
    uint64_t done, started;
    uint32_t ticket, count;
    int in, out;
    int writing, synchronous, cancelled;
};

/* The single buffer is borrowed by either the read or the write until collect. */
static uint8_t buffer[CHUNK_BYTES];

static int separator(char ch)
{
    return ch == '/' || ch == ':';
}

static const char *basename_of(const char *path)
{
    const char *name = path;
    for (; *path; ++path)
        if (separator(*path))
            name = path + 1;
    return name;
}

static int destination(struct copy *c, const char *arg, int replace, const char **why)
{
    aar_stat st;
    int rc = aar_file_stat(arg, &st);
    size_t n = strlen(arg);
    int create_dir = rc == AAR_E_NOENT && separator(arg[n - 1]);
    if (rc != AAR_OK && rc != AAR_E_NOENT)
        return rc;
    memcpy(c->dest, arg, n + 1);
    if (create_dir || (rc == AAR_OK && st.mode == AAR_MODE_DIR)) {
        const char *name = basename_of(c->source);
        size_t len = strlen(name);
        int slash = !separator(arg[n - 1]);
        if (!len || n + (size_t)slash + len > AAR_PATH_MAX)
            return AAR_E_INVAL;
        if (create_dir) {
            /* On AmigaDOS retain a volume/assign colon, not the joining slash. */
            if (arg[n - 1] == '/')
                c->dest[n - 1] = '\0';
            rc = aar_dir_create(c->dest);
            c->dest[n - 1] = arg[n - 1];
            if (rc != AAR_OK) {
                *why = "could not create destination directory";
                return rc;
            }
        }
        if (slash)
            c->dest[n++] = '/';
        memcpy(c->dest + n, name, len + 1);
        rc = aar_file_stat(c->dest, &st);
    }
    if (rc == AAR_E_NOENT)
        return AAR_OK;
    if (rc != AAR_OK)
        return rc;
    if (st.mode != AAR_MODE_FILE) {
        *why = "destination name is not a regular file";
        return AAR_E_INVAL;
    }
    if (!replace) {
        *why = "destination already exists; use REPLACE to overwrite";
        return AAR_E_EXIST;
    }
    return AAR_OK;
}

static int open_new(const char *path)
{
    return aar_file_open(path, AAR_FILE_WRITE | AAR_FILE_CREATE | AAR_FILE_EXCL);
}

static int open_stage(const char *dest, char *stage)
{
    const char *name = basename_of(dest);
    size_t dir = (size_t)(name - dest);
    uint32_t token = (uint32_t)aar_time_us();
    if (dir + sizeof "c00000000.tmp" > PATH_BYTES)
        return AAR_E_INVAL;
    memcpy(stage, dest, dir);
    for (unsigned attempt = 0; attempt < 16; ++attempt, ++token) {
        /* Use a short sibling name distinct from the target on AmigaDOS too. */
        char prefix = *name == 'c' || *name == 'C' ? 'x' : 'c';
        (void)snprintf(stage + dir, PATH_BYTES - dir, "%c%08" PRIx32 ".tmp", prefix, token);
        int fd = open_new(stage);
        if (fd != AAR_E_EXIST)
            return fd;
    }
    return AAR_E_EXIST;
}

static void draw_path(ex_canvas *cv, int y, const char *label, const char *path)
{
    size_t len = strlen(path);
    int x = PAD + 42;
    int cells = (cv->width - x - PAD) / 6;
    ex_text(cv, PAD, y, label, 1, 0xaac0d8);
    if (cells <= 0)
        return;
    if (cells > 3 && len > (size_t)cells) {
        ex_text(cv, x, y, "...", 1, 0xe7f0ff);
        x += 18;
        path += len - (size_t)(cells - 3);
    }
    ex_text(cv, x, y, path, 1, 0xe7f0ff);
}

static int draw(struct copy *c, const char *status)
{
    ex_canvas cv;
    char line[80];
    if (!ex_canvas_init(&cv, &c->surface))
        return AAR_E_NOSYS;
    ex_rect(&cv, 0, 0, cv.width, cv.height, 0x132235);
    ex_text(&cv, PAD, 10, "FILE COPY", 2, 0x8be4c1);
    draw_path(&cv, 36, "From:", c->source);
    draw_path(&cv, 50, "To:", c->dest);
    (void)snprintf(line, sizeof line, "%" PRIu64 " / %" PRIu64 " bytes", c->done, c->stamp.size);
    ex_text(&cv, PAD, 70, line, 1, 0xe7f0ff);
    uint64_t elapsed = aar_time_us() - c->started;
    double rate = elapsed ? (double)c->done * 1000000.0 / (double)elapsed : 0.0;
    (void)snprintf(line, sizeof line, "%.0f bytes/s", rate);
    ex_text(&cv, PAD, 84, line, 1, 0xe7f0ff);
    int width = cv.width - 2 * PAD;
    double fraction = c->stamp.size ? (double)c->done / (double)c->stamp.size : 1.0;
    ex_rect(&cv, PAD, 100, width, 15, 0x314962);
    ex_rect(&cv, PAD, 100, (int)(width * fraction), 15, 0x58cca1);
    ex_text(&cv, PAD, 127, status, 1, 0xaac0d8);
    int rc = aar_display_flip(c->surface.id);
    return rc == AAR_OK ? aar_display_refresh(&c->surface) : rc;
}

static int poll_input(struct copy *c, int *dirty)
{
    aar_event events[16];
    const aar_event *resize = NULL;
    uint32_t n;
    int rc = aar_event_poll(events, sizeof events / sizeof events[0], &n);
    if (rc != AAR_OK)
        return rc;
    if (aar_should_stop()) {
        c->cancelled = 1;
        return AAR_OK;
    }
    for (uint32_t i = 0; i < n; ++i) {
        const aar_event *e = &events[i];
        if (e->type == AAR_EV_STOP || e->type == AAR_EV_CLOSE_REQUEST ||
            (e->type == AAR_EV_KEY_DOWN && (e->code == RAW_ESCAPE ||
             (e->code == RAW_C && (e->buttons & QUAL_CONTROL))))) {
            c->cancelled = 1;
            return AAR_OK;
        }
        if (e->type == AAR_EV_RESIZE && e->dx > 0 && e->dy > 0)
            resize = e;
    }
    if (resize && (c->surface.caps & AAR_DISPCAP_RESIZE)) {
        rc = aar_display_resize(c->surface.id, (uint32_t)resize->dx, (uint32_t)resize->dy, &c->surface);
        *dirty = rc == AAR_OK;
    }
    return rc;
}

static int step(struct copy *c, int *dirty, const char **why)
{
    uint32_t n = 0;
    int rc;
    *why = c->writing ? "write failed" : "read failed";
    if (!c->writing && !c->ticket) {
        uint64_t left = c->stamp.size - c->done;
        c->count = left < CHUNK_BYTES ? (uint32_t)left : CHUNK_BYTES;
    }
    if (c->synchronous) {
        rc = c->writing ? aar_file_write(c->out, buffer, c->count, &n) :
                          aar_file_read(c->in, buffer, c->count, &n);
    } else {
        if (c->ticket) {
            int32_t status;
            rc = aar_file_collect(c->ticket, &status, &n);
            if (rc == AAR_E_BUSY)
                return AAR_OK;
            c->ticket = 0;
            if (rc == AAR_OK)
                rc = status;
        } else {
            rc = c->writing ? aar_file_write_async(c->out, buffer, c->count, &c->ticket) :
                              aar_file_read_async(c->in, buffer, c->count, &c->ticket);
            if (rc == AAR_OK || rc == AAR_E_BUSY)
                return AAR_OK;
        }
        /* A client can decline the operation at submission or at collection. */
        if (rc == AAR_E_NOSYS && n == 0) {
            c->synchronous = 1;
            *dirty = 1;
            return AAR_OK;
        }
    }
    if (rc != AAR_OK)
        return rc;
    if (n != c->count) {
        *why = c->writing ? "short write" : "short read; source ended early";
        return AAR_E_IO;
    }
    if (c->writing) {
        c->done += n;
        *dirty = 1;
    }
    c->writing = !c->writing;
    return AAR_OK;
}

static int copy_data(struct copy *c, const char **why)
{
    int dirty = 1;
    c->started = aar_time_us();
    for (;;) {
        *why = "could not handle window events";
        int rc = poll_input(c, &dirty);
        if (rc != AAR_OK || c->cancelled)
            return rc;
        if (!dirty && c->done == c->stamp.size)
            return AAR_OK;
        if (c->done != c->stamp.size) {
            rc = step(c, &dirty, why);
            if (rc != AAR_OK)
                return rc;
        }
        if (dirty) {
            *why = "could not display progress";
            rc = draw(c, c->synchronous ? "Synchronous fallback (16 KiB) - Esc cancels" :
                                         "Asynchronous copy - Esc cancels");
            if (rc != AAR_OK)
                return rc;
            dirty = 0;
        } else {
            aar_sleep_us(10000);
        }
    }
}

static int close_files(struct copy *c)
{
    if (c->ticket) {
        int32_t status;
        uint32_t n;
        while (aar_file_collect(c->ticket, &status, &n) == AAR_E_BUSY && !aar_should_stop())
            aar_sleep_us(10000);
    }
    int out_rc = c->out >= 0 ? aar_file_close(c->out) : AAR_OK;
    int in_rc = c->in >= 0 ? aar_file_close(c->in) : AAR_OK;
    return out_rc != AAR_OK ? out_rc : in_rc;
}

static int save_metadata(const struct copy *c, const char *path, int *no_comments, const char **why)
{
    uint8_t comment[AAR_FILE_COMMENT_MAX];
    uint32_t n;
    *why = "could not read the source comment";
    int rc = aar_file_get_comment(c->source, comment, sizeof comment, &n);
    if (rc == AAR_OK) {
        *why = "could not preserve the comment";
        rc = aar_file_set_comment(path, comment, n);
        if (rc == AAR_E_NOSYS && !n)
            *no_comments = 1;
        else if (rc != AAR_OK)
            return rc;
    } else if (rc == AAR_E_NOSYS) {
        *no_comments = 1;
    } else {
        return rc;
    }
    *why = "could not preserve the modification time";
    rc = aar_file_set_date(path, c->stamp.mtime);
    if (rc != AAR_OK)
        return rc;
    *why = "could not preserve the protection bits";
    return aar_file_set_protect(path, c->stamp.protect);
}

static int report(int code, const char *why, int rc, const char *leftover)
{
    if (leftover)
        fprintf(stderr, "filecopy: %s (AAR %d); partial output left at '%s'\n", why, rc, leftover);
    else if (rc != AAR_OK)
        fprintf(stderr, "filecopy: %s (AAR %d)\n", why, rc);
    else
        fprintf(stderr, "filecopy: %s\n", why);
    return code;
}

int aar_main(int argc, char **argv)
{
    if ((argc != 3 && argc != 4) || (argc == 4 && strcmp(argv[3], "REPLACE") != 0))
        return report(INVALID, "Usage: filecopy SOURCE DEST [REPLACE]", AAR_OK, NULL);
    if (!argv[1][0] || !argv[2][0] || strlen(argv[1]) > AAR_PATH_MAX || strlen(argv[2]) > AAR_PATH_MAX)
        return report(INVALID, "paths must be 1 to 255 bytes", AAR_OK, NULL);

    struct copy c = {.source = argv[1], .in = -1, .out = -1};
    int rc = aar_file_stat(c.source, &c.stamp);
    if (rc != AAR_OK)
        return report(aar_should_stop() ? CANCELLED : rc == AAR_E_NOENT ? INVALID : FAILED,
                      "could not stat source", rc, NULL);
    if (c.stamp.mode != AAR_MODE_FILE)
        return report(INVALID, "source is not a regular file", AAR_OK, NULL);

    int replace = argc == 4;
    const char *why = "could not resolve destination";
    rc = destination(&c, argv[2], replace, &why);
    if (rc != AAR_OK)
        return report(aar_should_stop() ? CANCELLED :
                      (rc == AAR_E_INVAL || rc == AAR_E_EXIST) ? INVALID : FAILED, why, rc, NULL);

    rc = aar_display_open(520, 154, AAR_FMT_BGRA8888,
                          AAR_DISPLAY_WINDOW | AAR_DISPLAY_RESIZABLE | AAR_DISPLAY_CLOSE_REQUEST,
                          &c.surface);
    if (rc != AAR_OK)
        return report(aar_should_stop() ? CANCELLED : FAILED, "could not open progress window", rc, NULL);
    (void)aar_display_set_title(c.surface.id, "File Copy");

    char stage[PATH_BYTES];
    const char *output = replace ? stage : c.dest;
    int no_comments = 0, metadata_set = 0, result = FAILED;
    why = "could not open source";
    if (aar_should_stop())
        c.cancelled = 1;
    else
        c.in = aar_file_open(c.source, AAR_FILE_READ);
    if (c.in >= 0) {
        why = replace ? "could not create temporary sibling" : "could not create destination";
        c.out = replace ? open_stage(c.dest, stage) : open_new(c.dest);
        rc = c.out;
        if (c.out >= 0)
            rc = copy_data(&c, &why);
        else if (!replace && rc == AAR_E_EXIST) {
            why = "destination already exists; use REPLACE to overwrite";
            result = INVALID;
        } else if (rc == AAR_E_INVAL) {
            result = INVALID;
        }
    } else if (!c.cancelled) {
        rc = c.in;
    }

    if (c.cancelled && c.ticket && !aar_should_stop())
        (void)draw(&c, "Cancelling - waiting for pending I/O");
    int close_rc = close_files(&c);
    if (!c.cancelled && rc == AAR_OK) {
        why = "could not close copied files";
        rc = close_rc;
        if (rc == AAR_OK && !aar_should_stop()) {
            rc = save_metadata(&c, output, &no_comments, &why);
            metadata_set = rc == AAR_OK;
        }
        if (metadata_set && replace) {
            /* An existing directory is never a replacement target. */
            aar_stat current;
            why = "could not replace destination";
            rc = aar_file_stat(c.dest, &current);
            if (rc == AAR_OK && current.mode != AAR_MODE_FILE)
                rc = AAR_E_INVAL;
            else if (rc == AAR_OK || rc == AAR_E_NOENT)
                rc = aar_file_rename(stage, c.dest, AAR_RENAME_REPLACE);
        }
        if (metadata_set && rc == AAR_OK)
            result = COPIED;
    }

    const char *leftover = NULL;
    if (result != COPIED) {
        int cancelled = c.cancelled || aar_should_stop();
        if (c.out >= 0) {
            /* A hard stop can refuse mutations, including cleanup. */
            if (metadata_set && (c.stamp.protect & AAR_PROT_DELETE) && !aar_should_stop())
                (void)aar_file_set_protect(output, c.stamp.protect & ~(AAR_PROT_DELETE | AAR_PROT_WRITE));
            int del_rc = aar_file_delete(output);
            if (del_rc != AAR_OK && del_rc != AAR_E_NOENT) {
                leftover = output;
                if (cancelled)
                    rc = del_rc;
            }
        }
        if (cancelled) {
            result = CANCELLED;
            why = leftover ? "cancelled" : c.out >= 0 ? "cancelled; partial output removed" : "cancelled";
            if (!leftover)
                rc = AAR_OK;
        }
    }

    if (c.out >= 0 && !aar_should_stop()) {
        char status[96];
        const char *end = result == COPIED ? "Copied" : result == CANCELLED ? "Cancelled" : "Copy failed";
        (void)snprintf(status, sizeof status, "%s%s%s%s", end,
                       c.synchronous ? " - synchronous fallback" : "",
                       no_comments ? " - comments unsupported" : "",
                       leftover ? " - partial output remains" : "");
        (void)draw(&c, status);
    }
    (void)aar_display_close(c.surface.id);
    return result == COPIED ? COPIED : report(result, why, rc, leftover);
}
