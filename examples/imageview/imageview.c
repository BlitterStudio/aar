/* View PNG, JPEG and WebP images decoded by AAR. */
/* SPDX-License-Identifier: MIT */
#include <aar/app.h>
#include <aar/note.h>

#include "../common/canvas.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

AAR_NOTE(0, 0, AAR_GROUP_SERVICES, AAR_GROUP_DISPLAY | AAR_GROUP_INPUT)

enum { EXIT_STOPPED = 5, EXIT_INPUT = 10, EXIT_RUNTIME = 20 };
enum { MAX_BYTES = 48 * 1024 * 1024, MAX_IMAGE_DIM = 4096, READ_BYTES = 64 * 1024 };
enum { IMAGE_EOF = 1u, IMAGE_MORE_OUTPUT = 2u }; /* spec 8.6: input and result flags */
enum { TOP = 28, BOTTOM = 24, PAD = 8, WINDOW_W = 640, WINDOW_H = 480 };
enum {
    KEY_ZERO = 0x0a, KEY_MINUS = 0x0b, KEY_PLUS = 0x0c, KEY_PAD_ZERO = 0x0f,
    KEY_O = 0x18, KEY_F = 0x23, KEY_SPACE = 0x40, KEY_TAB = 0x42,
    KEY_ESC = 0x45, KEY_PAD_MINUS = 0x4a, KEY_RIGHT = 0x4e, KEY_LEFT = 0x4f,
    KEY_PAD_PLUS = 0x5e, QUAL_REPEAT = 0x0200,
};
enum {
    CMD_OPEN = 1, CMD_QUIT, CMD_PREVIOUS, CMD_NEXT, CMD_FULLSCREEN,
    CMD_FIT, CMD_ONE_TO_ONE, CMD_ZOOM_IN, CMD_ZOOM_OUT,
    CMD_MANUAL, CMD_2S, CMD_5S, CMD_10S, CMD_30S,
};
static const uint32_t intervals[] = {0, 2, 5, 10, 30};

struct reader {
    int fd, async_ok;
};

struct image {
    uint8_t *input, *tile;
    uint32_t file_bytes, width, height, codec;
    const char *format;
    uint64_t decode_ms;
};

struct view {
    double scale, pan_x, pan_y; /* scale 0 is fit; pan is in image pixels */
    int one_to_one;
    int mouse_x, mouse_y, pointer_known, dragging;
};

struct box {
    int x, y, w, h;
};

struct playlist {
    char **paths;
    char *storage;  /* NULL when paths are borrowed from argv */
    uint32_t count, index;
};

struct viewer {
    struct image image;
    struct view view;
    struct playlist list;
    aar_surface surface;
    uint32_t window_w, window_h, interval;
    uint64_t deadline;
    int fullscreen, dirty, quit, flip_pending;
};

static char diagnostic[160];

static int invalid(const char *reason)
{
    snprintf(diagnostic, sizeof diagnostic, "%s", reason);
    return EXIT_INPUT;
}

static int failed(const char *operation, int rc)
{
    if (aar_should_stop())
        return EXIT_STOPPED;
    snprintf(diagnostic, sizeof diagnostic, "%s (AAR %d)", operation, rc);
    return EXIT_RUNTIME;
}

static int read_some(struct reader *r, void *buf, uint32_t bytes, uint32_t *got)
{
    if (r->async_ok) {
        uint32_t ticket;
        int rc = aar_file_read_async(r->fd, buf, bytes, &ticket);
        if (rc == AAR_OK) {
            int32_t status;
            /* Even on stop, collect to release the borrowed buffer. */
            while ((rc = aar_file_collect(ticket, &status, got)) == AAR_E_BUSY)
                aar_sleep_us(500u);
            if (rc == AAR_OK)
                rc = status;
        }
        if (rc != AAR_E_NOSYS)
            return rc;
        r->async_ok = 0;
    }
    return aar_file_read(r->fd, buf, bytes, got);
}

static int load(const char *path, struct image *im)
{
    aar_stat st;
    int rc = aar_file_stat(path, &st);
    if (rc == AAR_E_NOENT)
        return invalid("image file not found");
    if (rc != AAR_OK)
        return failed("could not stat image file", rc);
    if (st.mode != AAR_MODE_FILE || st.size == 0)
        return invalid("expected a nonempty image file");
    if (st.size > MAX_BYTES)
        return invalid("image file exceeds 48 MiB");
    im->file_bytes = (uint32_t)st.size;
    im->input = aar_alloc(im->file_bytes, sizeof(void *));
    if (!im->input)
        return failed("could not allocate file buffer", AAR_E_NOMEM);

    struct reader r = {aar_file_open(path, AAR_FILE_READ), 1};
    if (r.fd < 0)
        return failed("could not open image file", r.fd);
    uint32_t off = 0, got = 0;
    while (off < im->file_bytes) {
        uint32_t want = im->file_bytes - off;
        if (want > READ_BYTES)
            want = READ_BYTES;
        rc = read_some(&r, im->input + off, want, &got);
        if (rc != AAR_OK || got == 0 || got > want)
            break;
        off += got;
    }
    uint8_t extra;
    if (off == im->file_bytes)
        rc = read_some(&r, &extra, 1, &got);
    int close_rc = aar_file_close(r.fd);
    if (rc != AAR_OK)
        return failed("could not read image file", rc);
    if (off != im->file_bytes || got != 0)
        return invalid("image file changed length while reading");
    return close_rc == AAR_OK ? 0 : failed("could not close image file", close_rc);
}

static uint32_t be16(const uint8_t *p)
{
    return (uint32_t)p[0] << 8 | p[1];
}

static uint32_t be32(const uint8_t *p)
{
    return be16(p) << 16 | be16(p + 2);
}

static uint32_t le24(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16;
}

static uint32_t le32(const uint8_t *p)
{
    return le24(p) | (uint32_t)p[3] << 24;
}

static int jpeg_size(struct image *im)
{
    const uint8_t *p = im->input + 2, *end = im->input + im->file_bytes;
    while (p < end && *p++ == 0xff) {
        while (p < end && *p == 0xff)
            ++p;
        if (p == end)
            break;
        unsigned marker = *p++;
        if (marker == 0x01 || (marker >= 0xd0 && marker <= 0xd7))
            continue;
        if (marker == 0 || (marker >= 0xd8 && marker <= 0xda) || end - p < 2)
            break;
        uint32_t len = be16(p);
        if (len < 2 || len > (uint32_t)(end - p))
            break;
        if (marker == 0xc0 || marker == 0xc1 || marker == 0xc2) {
            if (len < 8 || !p[7] || len != 8u + 3u * p[7])
                break;
            im->height = be16(p + 3);
            im->width = be16(p + 5);
            return 0;
        }
        p += len;
    }
    return invalid("JPEG has no valid SOF0, SOF1 or SOF2 header before its scans");
}

static int webp_size(struct image *im)
{
    const uint8_t *p = im->input;
    uint64_t end = 8u + (uint64_t)le32(p + 4);
    if (end < 12 || end > im->file_bytes)
        return invalid("invalid WebP RIFF size");
    uint32_t left = (uint32_t)end - 12u;
    for (p += 12; left >= 8;) {
        uint32_t size = le32(p + 4);
        uint64_t chunk = 8u + (uint64_t)size + (size & 1u);
        if (chunk > left)
            break;
        if (!memcmp(p, "VP8X", 4)) {
            if (size != 10)
                break;
            im->width = 1u + le24(p + 12);
            im->height = 1u + le24(p + 15);
            return 0;
        }
        if (!memcmp(p, "VP8 ", 4)) {
            /* The lossy key frame: its tag, the start code, then 14-bit sizes. */
            if (size < 10 || memcmp(p + 11, "\x9d\x01\x2a", 3))
                break;
            im->width = (p[14] | (uint32_t)p[15] << 8) & 0x3fffu;
            im->height = (p[16] | (uint32_t)p[17] << 8) & 0x3fffu;
            return im->width && im->height ? 0 : invalid("WebP has a zero size");
        }
        if (!memcmp(p, "VP8L", 4)) {
            /* The lossless header: its signature, then two 14-bit sizes. */
            if (size < 5 || p[8] != 0x2f)
                break;
            uint32_t bits = le32(p + 9);
            im->width = 1u + (bits & 0x3fffu);
            im->height = 1u + ((bits >> 14) & 0x3fffu);
            return 0;
        }
        p += (uint32_t)chunk;
        left -= (uint32_t)chunk;
    }
    return invalid("WebP has no VP8, VP8L or VP8X image");
}

static int inspect(struct image *im)
{
    const uint8_t *p = im->input;
    uint32_t n = im->file_bytes;
    if (n >= 4 && !memcmp(p, "\x89PNG", 4)) {
        im->format = "PNG";
        im->codec = AAR_IMAGE_PNG;
        if (n < 33 || memcmp(p, "\x89PNG\r\n\x1a\n", 8) ||
            be32(p + 8) != 13 || memcmp(p + 12, "IHDR", 4))
            return invalid("invalid PNG IHDR header");
        im->width = be32(p + 16);
        im->height = be32(p + 20);
        return 0;
    }
    if (n >= 3 && !memcmp(p, "\xff\xd8\xff", 3)) {
        im->format = "JPEG";
        im->codec = AAR_IMAGE_JPEG;
        return jpeg_size(im);
    }
    if (n >= 12 && !memcmp(p, "RIFF", 4) && !memcmp(p + 8, "WEBP", 4)) {
        im->format = "WebP";
        im->codec = AAR_IMAGE_WEBP;
        return webp_size(im);
    }
    return invalid("expected PNG, JPEG or WebP magic");
}

static int decode(struct image *im)
{
    uint32_t bytes = im->width * im->height * 4u;
    im->tile = aar_alloc(bytes, sizeof(void *));
    if (!im->tile)
        return AAR_E_NOMEM;
    aar_image_params params = {
        .codec = im->codec, .output_format = AAR_FMT_BGRA8888,
        .stride = im->width * 4u, .rows = im->height, .tile_bytes = bytes,
        .flags = 0, .tile = im->tile
    };
    aar_image_result result;
    uint32_t session;
    int rc = aar_image_open(&params, &session, &result);
    if (rc != AAR_OK)
        return rc;

    uint64_t start = aar_time_us();
    /* Spec 8.6: submit what the decoder left over, then drain with empty
     * calls, until a call with the end flag consumed all input and reports
     * no pending output. */
    const uint8_t *input = im->input;
    uint32_t left = im->file_bytes;
    for (unsigned calls = 0;; ++calls) {
        rc = aar_image_decode(session, input, left, IMAGE_EOF, &result);
        if (rc != AAR_OK)
            break;
        if (result.bytes_consumed > left) {
            rc = AAR_E_IO;
            break;
        }
        input += result.bytes_consumed;
        left -= result.bytes_consumed;
        if (!left && !(result.flags & IMAGE_MORE_OUTPUT))
            break;
        if (calls == 4096u) {
            rc = AAR_E_IO;
            break;
        }
    }
    im->decode_ms = (aar_time_us() - start) / 1000u;
    int close_rc = aar_image_close(session);
    if (rc != AAR_OK)
        return rc;
    if (left || (result.flags & IMAGE_MORE_OUTPUT) ||
        result.image_width != im->width || result.image_height != im->height)
        return AAR_E_IO;
    return close_rc;
}

static int min_int(int a, int b) { return a < b ? a : b; }
static int max_int(int a, int b) { return a > b ? a : b; }
static double clamp(double x, double lo, double hi)
{
    return x < lo ? lo : x > hi ? hi : x;
}

static double scale(const struct view *v, const struct image *im, const aar_surface *s,
                    int fullscreen)
{
    if (v->one_to_one)
        return 1.0;
    if (v->scale != 0)
        return v->scale;
    double sx = (double)s->width / im->width;
    double sy = (double)max_int(1, (int)s->height - (fullscreen ? 0 : TOP + BOTTOM)) / im->height;
    return sx < sy ? sx : sy;
}

static struct box placement(const struct view *v, const struct image *im, const aar_surface *s,
                            int top, int bottom, int fullscreen)
{
    double zoom = scale(v, im, s, fullscreen);
    int w = max_int(1, (int)(im->width * zoom + 0.5));
    int h = max_int(1, (int)(im->height * zoom + 0.5));
    int cx = (int)s->width / 2;
    int cy = top + (bottom - top) / 2;
    return (struct box){cx - w / 2 - (int)(v->pan_x * zoom),
                        cy - h / 2 - (int)(v->pan_y * zoom), w, h};
}

/* Map the centre of a displayed pixel to its nearest source pixel. */
static uint32_t sample(int offset, int extent, uint32_t pixels)
{
    return (2u * (uint32_t)offset + 1u) * pixels / (2u * (uint32_t)extent);
}

static void copy_image(ex_canvas *c, const struct image *im, struct box b, int top, int bottom)
{
    int x0 = max_int(0, b.x), x1 = min_int(c->width, b.x + b.w);
    int y0 = max_int(top, b.y), y1 = min_int(bottom, b.y + b.h);
    const uint32_t background = 0x131c2b;
    if (x0 >= x1 || y0 >= y1) {
        ex_rect(c, 0, top, c->width, bottom - top, background);
        return;
    }
    ex_rect(c, 0, top, c->width, y0 - top, background);
    ex_rect(c, 0, y1, c->width, bottom - y1, background);
    ex_rect(c, 0, y0, x0, y1 - y0, background);
    ex_rect(c, x1, y0, c->width - x1, y1 - y0, background);

    uint16_t columns[AAR_DISPLAY_MAX_DIM];
    for (int x = x0; x < x1; ++x)
        columns[x] = (uint16_t)(4u * sample(x - b.x, b.w, im->width));
    unsigned blue = c->layout == AAR_LAYOUT_BGRA8888 ? 0u : 2u;
    for (int y = y0; y < y1; ++y) {
        const uint8_t *row = im->tile + 4u * im->width * sample(y - b.y, b.h, im->height);
        uint8_t *dst = c->pixels + (size_t)y * c->pitch + 4u * (unsigned)x0;
        for (int x = x0; x < x1; ++x, dst += 4) {
            const uint8_t *src = row + columns[x];
            dst[0] = src[blue];
            dst[1] = src[1];
            dst[2] = src[2u - blue];
            dst[3] = src[3];
        }
    }
}

static const char *image_name(const struct playlist *p)
{
    if (!p->count)
        return "No picture open";
    const char *name = p->paths[p->index];
    for (const char *c = name; *c; ++c)
        if (*c == ':' || *c == '/')
            name = c + 1;
    return name;
}

/* Keep at most one flip in flight. A failed presentation can leave the
 * pages in their original order: never submit the wrong one. */
static int finish_flip(struct viewer *a)
{
    if (!a->flip_pending)
        return AAR_OK;
    int rc;
    while ((rc = aar_display_flip_idle()) == 0) {
        if (aar_should_stop())
            return AAR_E_IO;
        aar_yield();
    }
    if (rc < 0)
        return rc;
    void *next = a->surface.front;
    rc = aar_display_refresh(&a->surface);
    if (rc != AAR_OK)
        return rc;
    a->flip_pending = 0;
    return a->surface.back == next ? AAR_OK : AAR_E_IO;
}

static int draw(struct viewer *a)
{
    aar_surface *s = &a->surface;
    const struct image *im = &a->image;
    const struct view *v = &a->view;
    ex_canvas c;
    if (!ex_canvas_init(&c, s))
        return AAR_E_NOSYS;
    if (a->flip_pending)
        c.pixels = s->front;

    int top = a->fullscreen ? 0 : min_int(TOP, c.height);
    int bottom = a->fullscreen ? c.height : max_int(top, c.height - BOTTOM);
    struct box b = {0};
    if (im->tile) {
        b = placement(v, im, s, top, bottom, a->fullscreen);
        copy_image(&c, im, b, top, bottom);
    } else {
        ex_rect(&c, 0, top, c.width, bottom - top, 0x131c2b);
        ex_text(&c, PAD, top + 8, diagnostic[0] ? diagnostic :
                "Choose Project > Open to select pictures.", 1, 0xffffff);
    }

    if (!a->fullscreen) {
        char line[128];
        ex_rect(&c, 0, 0, c.width, top, 0x253650);
        ex_rect(&c, 0, bottom, c.width, c.height - bottom, 0x253650);
        ex_text(&c, PAD, 4, image_name(&a->list), 1, 0xffffff);
        if (im->tile) {
            snprintf(line, sizeof line, "%s  %" PRIu32 " x %" PRIu32 "   %" PRIu32 " of %" PRIu32,
                     im->format, im->width, im->height, a->list.index + 1u, a->list.count);
            ex_text(&c, PAD, 16, line, 1, 0xd9e6f4);
        }
        const char *status = "Left / Right: browse   +/-: zoom   Tab: fullscreen   0: fit";
        int x = v->mouse_x, y = v->mouse_y;
        if (diagnostic[0] && im->tile) {
            status = diagnostic;
        } else if (im->tile && v->pointer_known &&
                   x >= 0 && x < c.width && y >= top && y < bottom &&
                   x >= b.x && x < b.x + b.w && y >= b.y && y < b.y + b.h) {
            uint32_t ix = sample(x - b.x, b.w, im->width), iy = sample(y - b.y, b.h, im->height);
            const uint8_t *p = im->tile + 4u * (iy * im->width + ix);
            snprintf(line, sizeof line, "Pixel (%" PRIu32 ", %" PRIu32 ")  RGBA %u %u %u %u",
                     ix, iy, (unsigned)p[2], (unsigned)p[1], (unsigned)p[0], (unsigned)p[3]);
            status = line;
        }
        ex_text(&c, PAD, bottom + 7, status, 1, 0xd9e6f4);
    }
    int rc = finish_flip(a);
    if (rc != AAR_OK)
        return rc;
    if (s->caps & AAR_DISPCAP_RENDER_AHEAD) {
        rc = aar_display_flip_async(s->id);
        a->flip_pending = rc == AAR_OK;
        return rc;
    }
    rc = aar_display_flip(s->id);
    return rc == AAR_OK ? aar_display_refresh(s) : rc;
}

static int mouse(struct view *v, const struct image *im, const aar_surface *s, const aar_event *e,
                 int fullscreen)
{
    if (!(s->caps & AAR_DISPCAP_POINTER_ABS) || !(e->buttons & AAR_MOUSE_ABSOLUTE))
        return 0;
    int x = e->dx, y = e->dy;
    int moved = !v->pointer_known || v->mouse_x != x || v->mouse_y != y;
    int left = (e->buttons & AAR_MOUSE_LEFT) != 0;
    int panned = v->dragging && moved;
    if (panned) {
        double zoom = scale(v, im, s, fullscreen);
        double limit_x = im->width / 2.0, limit_y = im->height / 2.0;
        v->pan_x = clamp(v->pan_x - (x - v->mouse_x) / zoom, -limit_x, limit_x);
        v->pan_y = clamp(v->pan_y - (y - v->mouse_y) / zoom, -limit_y, limit_y);
    }
    if (!left)
        v->dragging = 0;
    else if (x >= 0 && x < (int)s->width && y >= (fullscreen ? 0 : TOP) &&
             y < (int)s->height - (fullscreen ? 0 : BOTTOM))
        v->dragging = 1;
    v->pointer_known = 1;
    v->mouse_x = x;
    v->mouse_y = y;
    return fullscreen ? panned : moved;
}

static void clear_image(struct image *im)
{
    aar_free(im->input);
    aar_free(im->tile);
    *im = (struct image){0};
}

static int read_image(const char *path, struct image *im, int check)
{
    diagnostic[0] = '\0';
    if (!*path || strlen(path) > AAR_PATH_MAX)
        return invalid("image path must be 1 to 255 bytes");
    int status = load(path, im);
    if (!status)
        status = inspect(im);
    if (status)
        return status;
    if (check) {
        printf("format %s %" PRIu32 "x%" PRIu32 " %" PRIu32 " bytes\n",
               im->format, im->width, im->height, im->file_bytes);
        fflush(stdout);
    }
    if (!im->width || !im->height || im->width > MAX_IMAGE_DIM || im->height > MAX_IMAGE_DIM ||
        im->width * im->height * 4u > MAX_BYTES)
        return invalid("expected nonzero dimensions up to 4096x4096 and a tile up to 48 MiB");
    int rc = decode(im);
    aar_free(im->input);
    im->input = NULL;
    if (aar_should_stop())
        return EXIT_STOPPED;
    if (rc == AAR_E_NOSYS) {
        snprintf(diagnostic, sizeof diagnostic, "%s decoder unavailable (AAR %d)", im->format, rc);
        return EXIT_RUNTIME;
    }
    return rc == AAR_OK ? 0 : failed("could not decode complete image", rc);
}

static void fit(struct view *v)
{
    v->scale = v->pan_x = v->pan_y = 0;
    v->one_to_one = 0;
}

static void arm_slideshow(struct viewer *a)
{
    a->deadline = a->interval && a->list.count > 1 ?
        aar_time_us() + UINT64_C(1000000) * intervals[a->interval] : 0;
}

static void load_current(struct viewer *a)
{
    clear_image(&a->image);
    a->view = (struct view){0};
    (void)aar_display_pointer(a->surface.id, AAR_POINTER_BUSY, NULL);
    if (read_image(a->list.paths[a->list.index], &a->image, 0) != 0)
        clear_image(&a->image);
    (void)aar_display_pointer(a->surface.id, AAR_POINTER_DEFAULT, NULL);
    arm_slideshow(a);
    a->dirty = 1;
}

static void free_playlist(struct playlist *p)
{
    if (p->storage) {
        aar_free(p->paths);
        aar_free(p->storage);
    }
    *p = (struct playlist){0};
}

static void select_pictures(struct viewer *a)
{
    const char *initial = a->list.count ? a->list.paths[a->list.index] : NULL;
    char *result = aar_alloc(AAR_FILE_REQUEST_MULTI_MAX, sizeof(void *));
    int rc = result ? aar_file_request(AAR_FILE_REQUEST_MULTI, "Open Pictures", initial,
                                      result, AAR_FILE_REQUEST_MULTI_MAX) : AAR_E_NOMEM;
    int multi = rc != AAR_E_INVAL && rc != AAR_E_NOSYS;
    if (!multi)
        rc = aar_file_request(0, "Open Picture", initial, result, AAR_PATH_MAX + 1u);
    if (rc == 1) {
        uint32_t count = 1;
        if (multi) {
            for (const char *p = result + strlen(result) + 1u; *p; p += strlen(p) + 1u)
                ++count;
        }
        char **paths = aar_alloc(count * sizeof(*paths), sizeof(void *));
        if (paths) {
            char *p = result;
            for (uint32_t i = 0; i < count; ++i) {
                paths[i] = p;
                p += strlen(p) + 1u;
            }
            free_playlist(&a->list);
            a->list = (struct playlist){paths, result, count, 0};
            load_current(a);
            return;
        }
        rc = AAR_E_NOMEM;
    }
    aar_free(result);
    switch (rc) {
    case 0: break;                            /* Cancel keeps the current list and picture. */
    case AAR_E_NOSYS: invalid("File requester unavailable. Open pictures from the Shell."); break;
    case AAR_E_ACCES: invalid("The selected picture is outside the launcher's file access."); break;
    case AAR_E_NOSPC: invalid("Selection too large. Open fewer pictures."); break;
    default: (void)failed("could not open the file requester", rc); break;
    }
    arm_slideshow(a);
    a->dirty = 1;
}

static void step_picture(struct viewer *a, int forward)
{
    struct playlist *p = &a->list;
    if (p->count < 2)
        return;
    if (forward)
        p->index = p->index + 1u == p->count ? 0 : p->index + 1u;
    else
        p->index = p->index ? p->index - 1u : p->count - 1u;
    load_current(a);
}

static void install_menu(const struct viewer *a)
{
    if (!(a->surface.caps & AAR_DISPCAP_WINDOW))
        return;
    const uint8_t disabled = a->list.count < 2 ? AAR_MENU_DISABLED : 0;
    aar_menu_entry menu[] = {
        { .kind = AAR_MENU_TITLE, .label = "Project" },
        { .kind = AAR_MENU_ITEM, .id = CMD_OPEN, .shortcut = 'O', .label = "Open..." },
        { .kind = AAR_MENU_ITEM, .id = CMD_QUIT, .shortcut = 'Q', .label = "Quit" },
        { .kind = AAR_MENU_TITLE, .label = "View" },
        { .kind = AAR_MENU_ITEM, .id = CMD_PREVIOUS, .flags = disabled, .label = "Previous Picture" },
        { .kind = AAR_MENU_ITEM, .id = CMD_NEXT, .flags = disabled, .label = "Next Picture" },
        { .kind = AAR_MENU_SEPARATOR },
        { .kind = AAR_MENU_ITEM, .id = CMD_FULLSCREEN, .label = "Fullscreen" },
        { .kind = AAR_MENU_ITEM, .id = CMD_FIT, .label = "Fit Picture" },
        { .kind = AAR_MENU_ITEM, .id = CMD_ONE_TO_ONE, .label = "Actual Size" },
        { .kind = AAR_MENU_ITEM, .id = CMD_ZOOM_IN, .label = "Zoom In" },
        { .kind = AAR_MENU_ITEM, .id = CMD_ZOOM_OUT, .label = "Zoom Out" },
        { .kind = AAR_MENU_TITLE, .label = "Slideshow" },
        { .kind = AAR_MENU_ITEM, .id = CMD_MANUAL, .label = "Manual" },
        { .kind = AAR_MENU_ITEM, .id = CMD_2S, .label = "Every 2 Seconds" },
        { .kind = AAR_MENU_ITEM, .id = CMD_5S, .label = "Every 5 Seconds" },
        { .kind = AAR_MENU_ITEM, .id = CMD_10S, .label = "Every 10 Seconds" },
        { .kind = AAR_MENU_ITEM, .id = CMD_30S, .label = "Every 30 Seconds" },
    };
    for (size_t i = 0; i < sizeof menu / sizeof menu[0]; ++i) {
        if (menu[i].id >= CMD_MANUAL && menu[i].id <= CMD_30S)
            menu[i].flags = AAR_MENU_CHECKABLE |
                (menu[i].id == CMD_MANUAL + a->interval ? AAR_MENU_CHECKED : 0);
    }
    (void)aar_display_set_menu(a->surface.id, menu, sizeof menu / sizeof menu[0]);
}

static int open_display(struct viewer *a, uint32_t w, uint32_t h, int fullscreen)
{
    uint32_t flags = AAR_DISPLAY_POINTER_ABS | AAR_DISPLAY_CLOSE_REQUEST;
    if (!fullscreen)
        flags |= AAR_DISPLAY_WINDOW | AAR_DISPLAY_RESIZABLE | AAR_DISPLAY_VSYNC;
    int rc = aar_display_open(w, h, AAR_FMT_BGRA8888, flags, &a->surface);
    if (rc != AAR_OK)
        return rc;
    a->fullscreen = fullscreen;
    (void)aar_display_set_title(a->surface.id, "Image Viewer");
    install_menu(a);
    a->view.pointer_known = a->view.dragging = 0;
    a->dirty = 1;
    return AAR_OK;
}

static int switch_display(struct viewer *a)
{
    uint32_t w = a->window_w, h = a->window_h;
    int rc = finish_flip(a);
    if (rc != AAR_OK)
        return rc;
    if (!a->fullscreen) {
        aar_display_info info = { .size = sizeof(info) };
        if (aar_display_get_info(a->surface.id, &info) == AAR_OK &&
            info.screen_width && info.screen_width <= AAR_DISPLAY_MAX_DIM &&
            info.screen_height && info.screen_height <= AAR_DISPLAY_MAX_DIM) {
            w = info.screen_width;
            h = info.screen_height;
        }
    }
    rc = aar_display_close(a->surface.id);
    if (rc != AAR_OK)
        return rc;
    a->surface.id = 0;
    /* Closing the display leaves input that was queued for it in the runtime. */
    while (!aar_should_stop()) {
        aar_event events[32];
        uint32_t count;
        rc = aar_event_poll(events, sizeof events / sizeof events[0], &count);
        if (rc != AAR_OK)
            return rc;
        for (uint32_t i = 0; i < count; ++i)
            if (events[i].type == AAR_EV_STOP)
                return AAR_E_IO;
        if (count < sizeof events / sizeof events[0])
            return open_display(a, w, h, !a->fullscreen);
    }
    return AAR_E_IO;
}

static void zoom_steps(struct viewer *a, int steps)
{
    if (!steps || !a->image.tile)
        return;
    struct view *v = &a->view;
    double before = scale(v, &a->image, &a->surface, a->fullscreen), zoom = before;
    steps = (int)clamp(steps, -128, 128);
    for (; steps > 0; --steps)
        zoom *= 1.25;
    for (; steps < 0; ++steps)
        zoom *= 0.8;
    /* Bound the scaled dimensions, not the scale factor. A very small
     * picture can already be magnified many times in Fit mode. */
    double upper = (16.0 * AAR_DISPLAY_MAX_DIM) /
                   max_int((int)a->image.width, (int)a->image.height);
    zoom = clamp(zoom, 1.0 / MAX_IMAGE_DIM, upper);
    if (zoom != before) {
        v->scale = zoom;
        v->one_to_one = 0;
        a->dirty = 1;
    }
}

static int command(struct viewer *a, unsigned id)
{
    switch (id) {
    case CMD_OPEN:
        select_pictures(a);
        install_menu(a);
        break;
    case CMD_QUIT: a->quit = 1; break;
    case CMD_PREVIOUS: step_picture(a, 0); break;
    case CMD_NEXT: step_picture(a, 1); break;
    case CMD_FULLSCREEN: return switch_display(a);
    case CMD_FIT: fit(&a->view); a->dirty = 1; break;
    case CMD_ONE_TO_ONE:
        fit(&a->view);
        a->view.one_to_one = 1;
        a->dirty = 1;
        break;
    case CMD_ZOOM_IN: zoom_steps(a, 1); break;
    case CMD_ZOOM_OUT: zoom_steps(a, -1); break;
    case CMD_MANUAL: case CMD_2S: case CMD_5S: case CMD_10S: case CMD_30S:
        a->interval = id - CMD_MANUAL;
        arm_slideshow(a);
        install_menu(a);
        break;
    }
    return AAR_OK;
}

static unsigned key_command(const struct viewer *a, unsigned code)
{
    switch (code) {
    case KEY_ESC: return a->fullscreen ? CMD_FULLSCREEN : CMD_QUIT;
    case KEY_TAB: return CMD_FULLSCREEN;
    case KEY_RIGHT: case KEY_SPACE: return CMD_NEXT;
    case KEY_LEFT: return CMD_PREVIOUS;
    case KEY_O: return CMD_OPEN;
    case KEY_F: return a->view.one_to_one ? CMD_FIT : CMD_ONE_TO_ONE;
    case KEY_PLUS: case KEY_PAD_PLUS: return CMD_ZOOM_IN;
    case KEY_MINUS: case KEY_PAD_MINUS: return CMD_ZOOM_OUT;
    case KEY_ZERO: case KEY_PAD_ZERO: return CMD_FIT;
    default: return 0;
    }
}

static int show(struct viewer *a)
{
    aar_surface *s = &a->surface;
    while (!a->quit && !aar_should_stop()) {
        aar_event events[32];
        uint32_t n;
        int rc = aar_event_poll(events, sizeof events / sizeof events[0], &n);
        if (rc != AAR_OK)
            return failed("could not poll events", rc);
        for (uint32_t i = 0; i < n && !a->quit; ++i) {
            const aar_event *e = &events[i];
            unsigned cmd = 0;
            switch (e->type) {
            case AAR_EV_STOP: return EXIT_STOPPED;
            case AAR_EV_CLOSE_REQUEST: return 0;
            case AAR_EV_MENU: cmd = e->code; break;
            case AAR_EV_KEY_DOWN:
                if (!(e->buttons & QUAL_REPEAT))
                    cmd = key_command(a, e->code);
                break;
            case AAR_EV_WHEEL: zoom_steps(a, -e->dy); break;
            case AAR_EV_MOUSE:
                if (a->image.tile)
                    a->dirty |= mouse(&a->view, &a->image, s, e, a->fullscreen);
                break;
            case AAR_EV_ACTIVE:
                if (!e->code) {
                    a->dirty |= a->view.pointer_known;
                    a->view.pointer_known = a->view.dragging = 0;
                }
                break;
            case AAR_EV_RESIZE:
                if (!a->fullscreen && (s->caps & AAR_DISPCAP_RESIZE) &&
                    e->dx > 0 && e->dy > 0 &&
                    e->dx <= (int)AAR_DISPLAY_MAX_DIM && e->dy <= (int)AAR_DISPLAY_MAX_DIM) {
                    rc = finish_flip(a);
                    if (rc == AAR_OK)
                        rc = aar_display_resize(s->id, (uint32_t)e->dx, (uint32_t)e->dy, s);
                    if (rc != AAR_OK)
                        return failed("could not resize display", rc);
                    a->window_w = s->width;
                    a->window_h = s->height;
                    a->view.pointer_known = a->view.dragging = 0;
                    a->dirty = 1;
                }
                break;
            default: break;
            }
            if (cmd) {
                rc = command(a, cmd);
                if (rc != AAR_OK)
                    return failed("could not switch display mode", rc);
                if (cmd == CMD_FULLSCREEN)
                    break; /* Discard input queued for the old surface. */
            }
        }
        if (a->quit || aar_should_stop())
            break;
        if (a->deadline && aar_time_us() >= a->deadline)
            step_picture(a, 1);
        if (a->dirty) {
            rc = draw(a);
            if (rc != AAR_OK)
                return failed("could not present image", rc);
            a->dirty = 0;
        } else {
            aar_sleep_us(10000u);
        }
    }
    return a->quit ? 0 : EXIT_STOPPED;
}

int aar_main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "--check")) {
        struct image im = {0};
        int status = argc == 3 ? read_image(argv[2], &im, 1) :
                     invalid("usage: imageview --check IMAGE");
        if (!status)
            printf("decoded %" PRIu32 "x%" PRIu32 " in %" PRIu64 " ms\n",
                   im.width, im.height, im.decode_ms);
        else if (diagnostic[0])
            fprintf(stderr, "imageview: %s\n", diagnostic);
        clear_image(&im);
        return status;
    }

    struct viewer a = { .window_w = WINDOW_W, .window_h = WINDOW_H };
    if (argc > 1)
        a.list = (struct playlist){argv + 1, NULL, (uint32_t)(argc - 1), 0};
    int rc = open_display(&a, a.window_w, a.window_h, 0);
    int status;
    if (rc != AAR_OK) {
        status = failed("could not open display", rc);
    } else {
        if (a.list.count)
            load_current(&a);
        status = show(&a);
    }
    if (a.surface.id)
        (void)aar_display_close(a.surface.id);
    clear_image(&a.image);
    free_playlist(&a.list);
    if (status == EXIT_RUNTIME && diagnostic[0])
        fprintf(stderr, "imageview: %s\n", diagnostic);
    return status;
}
