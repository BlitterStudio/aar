/* View PNG, JPEG and extended WebP images decoded by AAR. */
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
enum { TOP = 28, BOTTOM = 29, PAD = 8 };
enum { KEY_ZERO = 0x0a, KEY_PAD_ZERO = 0x0f, KEY_F = 0x23, KEY_ESC = 0x45 };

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

static int invalid(const char *reason)
{
    fprintf(stderr, "imageview: %s\n", reason);
    return EXIT_INPUT;
}

static int failed(const char *operation, int rc)
{
    if (aar_should_stop())
        return EXIT_STOPPED;
    fprintf(stderr, "imageview: %s (AAR %d)\n", operation, rc);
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
    uint32_t off = 0, got;
    while (off < im->file_bytes) {
        uint32_t want = im->file_bytes - off;
        if (want > READ_BYTES)
            want = READ_BYTES;
        rc = read_some(&r, im->input + off, want, &got);
        if (rc != AAR_OK || got != want)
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

static int decode(struct image *im, const aar_surface *surface)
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

    if (surface)
        (void)aar_display_pointer(surface->id, AAR_POINTER_BUSY, NULL);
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
    if (surface)
        (void)aar_display_pointer(surface->id, AAR_POINTER_DEFAULT, NULL);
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

static double scale(const struct view *v, const struct image *im, const aar_surface *s)
{
    if (v->one_to_one)
        return 1.0;
    if (v->scale != 0)
        return v->scale;
    double sx = (double)s->width / im->width;
    double sy = (double)max_int(1, (int)s->height - TOP - BOTTOM) / im->height;
    return sx < sy ? sx : sy;
}

static struct box placement(const struct view *v, const struct image *im, const aar_surface *s)
{
    double zoom = scale(v, im, s);
    int w = max_int(1, (int)(im->width * zoom + 0.5));
    int h = max_int(1, (int)(im->height * zoom + 0.5));
    int cx = (int)s->width / 2;
    int cy = TOP + max_int(0, (int)s->height - TOP - BOTTOM) / 2;
    return (struct box){cx - w / 2 - (int)(v->pan_x * zoom),
                        cy - h / 2 - (int)(v->pan_y * zoom), w, h};
}

/* Map the centre of a displayed pixel to its nearest source pixel. */
static uint32_t sample(int offset, int extent, uint32_t pixels)
{
    return (2u * (uint32_t)offset + 1u) * pixels / (2u * (uint32_t)extent);
}

static void copy_image(ex_canvas *c, const struct image *im, struct box b, int bottom)
{
    int x0 = max_int(0, b.x), x1 = min_int(c->width, b.x + b.w);
    int y0 = max_int(TOP, b.y), y1 = min_int(bottom, b.y + b.h);
    const uint32_t background = 0x131c2b;
    if (x0 >= x1 || y0 >= y1) {
        ex_rect(c, 0, TOP, c->width, bottom - TOP, background);
        return;
    }
    ex_rect(c, 0, TOP, c->width, y0 - TOP, background);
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

static int draw(aar_surface *s, const struct image *im, const char *name, const struct view *v)
{
    ex_canvas c;
    if (!ex_canvas_init(&c, s))
        return AAR_E_NOSYS;

    int bottom = max_int(TOP, c.height - BOTTOM);
    struct box b = placement(v, im, s);
    copy_image(&c, im, b, bottom);
    ex_rect(&c, 0, 0, c.width, TOP, 0x253650);
    ex_rect(&c, 0, bottom, c.width, c.height - bottom, 0x253650);
    ex_text(&c, PAD, 4, name, 1, 0xffffff);
    char line[128];
    snprintf(line, sizeof line, "%s %" PRIu32 "x%" PRIu32 "  %" PRIu32 " bytes  decoded in %" PRIu64 " ms",
             im->format, im->width, im->height, im->file_bytes, im->decode_ms);
    ex_text(&c, PAD, 16, line, 1, 0xd9e6f4);
    const char *status = (s->caps & AAR_DISPCAP_POINTER_ABS) ? "Pixel: --" : "Pointer position unavailable";
    int x = v->mouse_x, y = v->mouse_y;
    if (v->pointer_known && x >= 0 && x < c.width && y >= TOP && y < bottom &&
        x >= b.x && x < b.x + b.w && y >= b.y && y < b.y + b.h) {
        uint32_t ix = sample(x - b.x, b.w, im->width), iy = sample(y - b.y, b.h, im->height);
        const uint8_t *p = im->tile + 4u * (iy * im->width + ix);
        snprintf(line, sizeof line, "Pixel (%" PRIu32 ", %" PRIu32 ")  RGBA %u %u %u %u",
                 ix, iy, (unsigned)p[2], (unsigned)p[1], (unsigned)p[0], (unsigned)p[3]);
        status = line;
    }
    ex_text(&c, PAD, bottom + 4, status, 1, 0xd9e6f4);
    ex_text(&c, PAD, bottom + 16, (s->caps & AAR_DISPCAP_POINTER_ABS) ?
            "Wheel: zoom   Drag: pan   0: fit   F: 1:1   Esc: quit" :
            "Wheel: zoom   0: fit   F: 1:1   Esc: quit", 1, 0xd9e6f4);
    int rc = aar_display_flip(s->id);
    return rc == AAR_OK ? aar_display_refresh(s) : rc;
}

static int mouse(struct view *v, const struct image *im, const aar_surface *s, const aar_event *e)
{
    if (!(s->caps & AAR_DISPCAP_POINTER_ABS) || !(e->buttons & AAR_MOUSE_ABSOLUTE))
        return 0;
    int x = e->dx, y = e->dy;
    int moved = !v->pointer_known || v->mouse_x != x || v->mouse_y != y;
    int left = (e->buttons & AAR_MOUSE_LEFT) != 0;
    if (v->dragging && moved) {
        double zoom = scale(v, im, s);
        double limit_x = im->width / 2.0, limit_y = im->height / 2.0;
        v->pan_x = clamp(v->pan_x - (x - v->mouse_x) / zoom, -limit_x, limit_x);
        v->pan_y = clamp(v->pan_y - (y - v->mouse_y) / zoom, -limit_y, limit_y);
    }
    if (!left)
        v->dragging = 0;
    else if (x >= 0 && x < (int)s->width && y >= TOP && y < (int)s->height - BOTTOM)
        v->dragging = 1;
    v->pointer_known = 1;
    v->mouse_x = x;
    v->mouse_y = y;
    return moved;
}

static int show(aar_surface *s, const struct image *im, const char *path)
{
    const char *name = path;
    for (const char *p = path; *p; ++p)
        if (*p == ':' || *p == '/')
            name = p + 1;
    struct view v = {0};
    int dirty = 1;
    while (!aar_should_stop()) {
        aar_event events[32];
        uint32_t n;
        int rc = aar_event_poll(events, sizeof events / sizeof events[0], &n);
        if (rc != AAR_OK)
            return failed("could not poll events", rc);
        for (uint32_t i = 0; i < n; ++i) {
            const aar_event *e = &events[i];
            switch (e->type) {
            case AAR_EV_STOP:
                return EXIT_STOPPED;
            case AAR_EV_CLOSE_REQUEST:
                return 0;
            case AAR_EV_KEY_DOWN:
                if (e->code == KEY_ESC)
                    return 0;
                if (e->buttons & 0x0200u)
                    break;
                if (e->code == KEY_F) {
                    v.one_to_one = !v.one_to_one;
                    dirty = 1;
                } else if (e->code == KEY_ZERO || e->code == KEY_PAD_ZERO) {
                    v.scale = v.pan_x = v.pan_y = 0;
                    v.one_to_one = 0;
                    dirty = 1;
                }
                break;
            case AAR_EV_WHEEL:
                if (e->dy) {
                    double before = scale(&v, im, s), zoom = before;
                    int steps = (int)clamp(e->dy, -128, 128);
                    for (; steps < 0; ++steps)
                        zoom *= 1.25;
                    for (; steps > 0; --steps)
                        zoom *= 0.8;
                    double upper = 2.0 * AAR_DISPLAY_MAX_DIM /
                                   max_int((int)im->width, (int)im->height);
                    zoom = clamp(zoom, 1.0 / MAX_IMAGE_DIM, upper < 16.0 ? 16.0 : upper);
                    if (zoom != before) {
                        v.scale = zoom;
                        v.one_to_one = 0;
                        dirty = 1;
                    }
                }
                break;
            case AAR_EV_MOUSE:
                dirty |= mouse(&v, im, s, e);
                break;
            case AAR_EV_ACTIVE:
                if (!e->code) {
                    dirty |= v.pointer_known;
                    v.pointer_known = v.dragging = 0;
                }
                break;
            case AAR_EV_RESIZE:
                if ((s->caps & AAR_DISPCAP_RESIZE) && e->dx > 0 && e->dy > 0 &&
                    e->dx <= (int)AAR_DISPLAY_MAX_DIM && e->dy <= (int)AAR_DISPLAY_MAX_DIM) {
                    rc = aar_display_resize(s->id, (uint32_t)e->dx, (uint32_t)e->dy, s);
                    if (rc != AAR_OK)
                        return failed("could not resize display", rc);
                    v.pointer_known = v.dragging = 0;
                    dirty = 1;
                }
                break;
            default:
                break;
            }
        }
        if (dirty) {
            rc = draw(s, im, name, &v);
            if (rc != AAR_OK)
                return failed("could not present image", rc);
            dirty = 0;
        } else {
            aar_sleep_us(10000u);
        }
    }
    return EXIT_STOPPED;
}

int aar_main(int argc, char **argv)
{
    int check = argc == 3 && !strcmp(argv[1], "--check");
    if (!check && (argc != 2 || !strcmp(argv[1], "--check")))
        return invalid("usage: imageview [--check] IMAGE");
    const char *path = argv[argc - 1];
    if (!*path || strlen(path) > AAR_PATH_MAX)
        return invalid("image path must be 1 to 255 bytes");

    struct image im = {0};
    aar_surface s;
    int opened = 0;
    int status = load(path, &im);
    if (status != 0)
        goto done;
    status = inspect(&im);
    if (status != 0)
        goto done;
    if (check) {
        printf("format %s %" PRIu32 "x%" PRIu32 " %" PRIu32 " bytes\n",
               im.format, im.width, im.height, im.file_bytes);
        fflush(stdout);
    }
    if (!im.width || !im.height || im.width > MAX_IMAGE_DIM || im.height > MAX_IMAGE_DIM ||
        im.width * im.height * 4u > MAX_BYTES) {
        status = invalid("expected nonzero dimensions up to 4096x4096 and a tile up to 48 MiB");
        goto done;
    }
    int rc;
    if (!check) {
        rc = aar_display_open(640, 480, AAR_FMT_BGRA8888,
                              AAR_DISPLAY_WINDOW | AAR_DISPLAY_RESIZABLE |
                              AAR_DISPLAY_POINTER_ABS | AAR_DISPLAY_CLOSE_REQUEST, &s);
        if (rc != AAR_OK) {
            status = failed("could not open display", rc);
            goto done;
        }
        opened = 1;
        (void)aar_display_set_title(s.id, "ImageView");
    }
    rc = decode(&im, opened ? &s : NULL);
    aar_free(im.input);
    im.input = NULL;
    if (aar_should_stop()) {
        status = EXIT_STOPPED;
    } else if (rc == AAR_E_NOSYS) {
        if (check)
            fprintf(stderr, "decoder unavailable (AAR %d)\n", rc);
        else
            fprintf(stderr, "imageview: no %s decoder on this platform (AAR %d)\n", im.format, rc);
        status = EXIT_RUNTIME;
    } else if (rc != AAR_OK) {
        status = failed("could not decode complete image", rc);
    } else if (check) {
        printf("decoded %" PRIu32 "x%" PRIu32 " in %" PRIu64 " ms\n",
               im.width, im.height, im.decode_ms);
    } else {
        status = show(&s, &im, path);
    }

done:
    if (opened)
        (void)aar_display_close(s.id);
    aar_free(im.input);
    aar_free(im.tile);
    return status;
}
