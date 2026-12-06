/* Report the AAR runtime, display, locale, clocks, memory and files. */
/* SPDX-License-Identifier: MIT */
#include <aar/app.h>
#include <aar/note.h>

#include "../common/canvas.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define OPTIONAL_GROUPS (AAR_GROUP_DISPLAY | AAR_GROUP_INPUT)
#define COUNT(a) (sizeof(a) / sizeof((a)[0]))
AAR_NOTE(0, 0, 0, OPTIONAL_GROUPS)

enum { SUCCESS = 0, STOPPED = 5, USAGE = 10, FAILED = 20 };
enum page { PLATFORM, DISPLAY, LOCALE, CLOCK, FILES, PAGES };
static const char *const titles[PAGES] = {
    "Platform", "Display", "Locale and environment", "Clock and memory", "Files"
};

/* The Shell streams the report; the window keeps only the current page. */
struct report {
    char *data;
    size_t len, cap;
    int text, failed;
};

static void append(struct report *r, const char *s, size_t n)
{
    if (r->failed || !n)
        return;
    if (r->text) {
        r->failed = fwrite(s, 1, n, stdout) != n;
        return;
    }
    if (n > SIZE_MAX - r->len) {
        r->failed = 1;
        return;
    }
    size_t need = r->len + n;
    if (need > r->cap) {
        size_t cap = r->cap <= SIZE_MAX / 2 ? r->cap * 2 : SIZE_MAX;
        if (cap < 512)
            cap = 512;
        if (cap < need)
            cap = need;
        char *data = realloc(r->data, cap);
        if (!data) {
            r->failed = 1;
            return;
        }
        r->data = data;
        r->cap = cap;
    }
    memcpy(r->data + r->len, s, n);
    r->len = need;
}

static void put(struct report *r, const char *s)
{
    append(r, s, strlen(s));
}

static void print(struct report *r, const char *fmt, ...)
{
    char buf[128];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= sizeof buf)
        r->failed = 1;
    else
        append(r, buf, (size_t)n);
}

/* Preserve arbitrary file and ENV bytes without sending controls to the Shell
 * or losing information in the window's ASCII font. */
static void quoted(struct report *r, const char *s, size_t n)
{
    static const char hex[] = "0123456789ABCDEF";
    put(r, "\"");
    size_t start = 0;
    for (size_t i = 0; i < n && !r->failed; ++i) {
        unsigned ch = (unsigned char)s[i];
        if (ch >= ' ' && ch <= '~' && ch != '"' && ch != '\\')
            continue;
        append(r, s + start, i - start);
        if (ch < ' ' || ch > '~') {
            char escape[] = {'\\', 'x', hex[ch >> 4], hex[ch & 15u]};
            append(r, escape, sizeof escape);
        } else {
            char escape[] = {'\\', (char)ch};
            append(r, escape, sizeof escape);
        }
        start = i + 1;
    }
    append(r, s + start, n - start);
    put(r, "\"");
}

static void number(struct report *r, const char *label, int known,
                   uint64_t value, const char *unit)
{
    if (known)
        print(r, "%s: %" PRIu64 "%s\n", label, value, unit);
    else
        print(r, "%s: unknown\n", label);
}

static void field(struct report *r, const char *label, const char *value)
{
    print(r, "%s: %s\n", label, value);
}

struct bit_name { uint32_t bit; const char *name; };
static const struct bit_name groups[] = {
    {AAR_GROUP_DISPLAY, "Display"}, {AAR_GROUP_INPUT, "Input"},
    {AAR_GROUP_AUDIO, "Audio"}, {AAR_GROUP_GL, "GL"},
    {AAR_GROUP_SERVICES, "Services"}, {AAR_GROUP_NET, "Net"}
};

static void names(struct report *r, uint32_t mask,
                  const struct bit_name *bits, size_t count)
{
    if (!mask) {
        put(r, "none");
        return;
    }
    const char *sep = "";
    for (size_t i = 0; i < count; ++i) {
        if (mask & bits[i].bit) {
            print(r, "%s%s", sep, bits[i].name);
            mask &= ~bits[i].bit;
            sep = " ";
        }
    }
    if (mask)
        print(r, "%sunknown (0x%08" PRIx32 ")", sep, mask);
}

static void platform_report(struct report *r)
{
    static const struct bit_name flags[] = {
        {AAR_INFOF_ISOLATED, "isolated"}, {AAR_INFOF_SHARED_COHERENT, "shared coherent"}
    };
    static const struct bit_name cpu_a32[] = {
        {AAR_CPU_A32_VFPV4, "VFPv4"}, {AAR_CPU_A32_IDIV, "IDIV"}, {AAR_CPU_A32_FP16, "FP16"}
    };
    static const struct bit_name cpu_a64[] = {
        {AAR_CPU_A64_CRC32, "CRC32"}, {AAR_CPU_A64_LSE, "LSE"}, {AAR_CPU_A64_AES, "AES"},
        {AAR_CPU_A64_SHA, "SHA"}, {AAR_CPU_A64_DOTPROD, "DotProd"}, {AAR_CPU_A64_FP16, "FP16"}
    };
    aar_info info = {.size = sizeof info};
    int ok = aar_get_info(&info) == AAR_OK;
    uint32_t version = aar_api_ptr->version;
    print(r, "API: %" PRIu32 ".%" PRIu32 "\n", version >> 16, version & 0xffffu);
    field(r, "Profile", !ok ? "unknown" : info.profile == AAR_PROFILE_A32 ? "A32" :
          info.profile == AAR_PROFILE_A64 ? "A64" : "unknown");
    uint32_t platform = ok ? info.platform_id : aar_api_ptr->platform_id;
    print(r, "Platform ID: %" PRIu32 " (%s)\n", platform,
          platform == AAR_PLATFORM_ZZ9000 ? "ZZ9000" : "unknown");
    put(r, "Available groups: ");
    names(r, ok ? info.groups : aar_api_ptr->groups, groups, COUNT(groups));
    put(r, "\nRequired app groups: none\nOptional app groups: ");
    names(r, OPTIONAL_GROUPS, groups, COUNT(groups));
    put(r, "\nRuntime flags: ");
    if (ok)
        names(r, info.flags, flags, COUNT(flags));
    else
        put(r, "unknown");
    put(r, "\nCPU features: ");
    if (ok) {
        print(r, "0x%08" PRIx32 " ", info.cpu_features);
        if (info.profile == AAR_PROFILE_A32)
            names(r, info.cpu_features, cpu_a32, COUNT(cpu_a32));
        else if (info.profile == AAR_PROFILE_A64)
            names(r, info.cpu_features, cpu_a64, COUNT(cpu_a64));
        else
            put(r, "unknown");
    } else {
        put(r, "unknown");
    }
    put(r, "\n\n");
    number(r, "Heap granule", ok && info.heap_granule, info.heap_granule, " B");
    number(r, "Shared granule", ok && info.shared_granule, info.shared_granule, " B");
    number(r, "Shared limit", ok, info.shared_limit, " B");
    number(r, "Shared used", ok, info.shared_used, " B");
    number(r, "Message capacity", ok && info.msg_capacity, info.msg_capacity, " per direction");
    number(r, "Sleep granule", ok && info.sleep_granule_us, info.sleep_granule_us, " us");
    number(r, "Stall limit", ok && info.stall_limit_ms, info.stall_limit_ms, " ms");
    number(r, "Stop grace", ok, info.stop_grace_ms, " ms");
    number(r, "Open files or lists (each)", ok && info.max_files, info.max_files, "");
    number(r, "Open sockets", ok && (info.max_sockets || !(info.groups & AAR_GROUP_NET)),
           info.max_sockets, "");
    /* Exact launcher limits are Amiga-side AARQuery data, not app API fields. */
    print(r, "\nArgument limit: unknown (at least %u)\n", AAR_MIN_ARGS);
    print(r, "Argument bytes: unknown (at least %u with NUL)\n", AAR_MIN_ARG_BYTES);
    put(r, "Image limit: unknown (at least 16 MiB)\nCPU weight range: unknown\n");
}

static void dimensions(struct report *r, uint32_t w, uint32_t h)
{
    if (w && h)
        print(r, "%" PRIu32 "x%" PRIu32, w, h);
    else
        put(r, "unknown");
}

static void refresh_rate(struct report *r, uint32_t mhz)
{
    if (mhz)
        print(r, "%" PRIu32 ".%03" PRIu32 " Hz", mhz / 1000u, mhz % 1000u);
    else
        put(r, "unknown");
}

/* A platform can list one resolution under several mode ids; show it once. */
static bool same_mode(const aar_display_mode *a, const aar_display_mode *b)
{
    return a->width == b->width && a->height == b->height &&
           a->refresh_mhz == b->refresh_mhz && a->formats == b->formats &&
           (a->flags & AAR_MODEF_PREFERRED) == (b->flags & AAR_MODEF_PREFERRED);
}

static void display_report(struct report *r, const aar_surface *surface)
{
    static const struct bit_name flags[] = {
        {AAR_DISPINFO_WINDOW, "window"}, {AAR_DISPINFO_SCALED, "scaled"},
        {AAR_DISPINFO_ACTIVE, "active"}
    };
    static const struct bit_name formats[] = {
        {1u << AAR_FMT_RGB565, "RGB565"}, {1u << AAR_FMT_BGRA8888, "BGRA8888"},
        {1u << AAR_FMT_CLUT8, "CLUT8"}
    };
    aar_display_info info = {.size = sizeof info};
    if (surface && aar_display_get_info(surface->id, &info) == AAR_OK) {
        put(r, "Window: ");
        dimensions(r, info.width, info.height);
        put(r, "\nWindow refresh: ");
        refresh_rate(r, info.refresh_mhz);
        put(r, "\nScreen: ");
        dimensions(r, info.screen_width, info.screen_height);
        put(r, "\nFlags: ");
        names(r, info.flags, flags, COUNT(flags));
        put(r, "\n");
    } else {
        put(r, "Window: unknown\nWindow refresh: unknown\nScreen: unknown\nFlags: unknown\n");
    }

    aar_display_mode small[16] = {{0}};
    aar_display_mode *modes = small;
    uint32_t n = 0, cap = COUNT(small);
    int rc = aar_display_modes(modes, cap, &n);
    if (rc == AAR_E_NOSPC && n > cap) {
        modes = calloc(n, sizeof *modes);
        if (!modes) {
            r->failed = 1;
            return;
        }
        cap = n;
        rc = aar_display_modes(modes, cap, &n);
    }
    if (rc == AAR_OK || rc == AAR_E_NOSPC) {
        uint32_t i = 0, shown = 0;
        for (; i < n && i < cap; ++i) {
            uint32_t j = 0;
            if (!modes[i].width && !modes[i].height && rc == AAR_E_NOSPC)
                break;
            while (j < i && !same_mode(&modes[j], &modes[i]))
                ++j;
            if (j == i)
                ++shown;
        }
        number(r, "\nDisplay modes", 1, shown, "");
        for (i = 0; i < n && i < cap && !r->failed; ++i) {
            uint32_t j = 0;
            if (!modes[i].width && !modes[i].height && rc == AAR_E_NOSPC)
                break;
            while (j < i && !same_mode(&modes[j], &modes[i]))
                ++j;
            if (j < i)
                continue;
            dimensions(r, modes[i].width, modes[i].height);
            put(r, "  ");
            refresh_rate(r, modes[i].refresh_mhz);
            if (modes[i].flags & AAR_MODEF_PREFERRED)
                put(r, " (preferred)");
            put(r, "\n  Formats: ");
            if (modes[i].formats)
                names(r, modes[i].formats, formats, COUNT(formats));
            else
                put(r, "unknown");
            put(r, "\n");
        }
        if (i < n)
            put(r, "Remaining modes: unknown\n");
    } else {
        field(r, "\nDisplay modes", "unknown");
    }
    if (modes != small)
        free(modes);
}

static void environment(struct report *r, const char *name)
{
    char small[128];
    char *value = small;
    uint32_t n = 0;
    int rc = aar_env_get(name, value, sizeof small, &n);
    if (rc == AAR_E_NOSPC && n >= sizeof small && n < UINT32_MAX) {
        value = malloc((size_t)n + 1u);
        if (!value) {
            r->failed = 1;
            return;
        }
        rc = aar_env_get(name, value, n + 1u, &n);
    }
    put(r, "ENV:");
    quoted(r, name, strlen(name));
    put(r, " = ");
    if (rc == AAR_OK)
        quoted(r, value, n);
    else
        put(r, "unknown");
    put(r, "\n");
    if (value != small)
        free(value);
}

static void locale_string(struct report *r, const char *label, const char *value)
{
    print(r, "%s: ", label);
    if (*value)
        quoted(r, value, strlen(value));
    else
        put(r, "unknown");
    put(r, "\n");
}

static void locale_report(struct report *r, int count, char **extra)
{
    static const char *const defaults[] = {"LANG", "TZ", "TERM"};
    aar_locale_info locale = {.size = sizeof locale};
    int ok = aar_get_locale_info(&locale) == AAR_OK;
    locale_string(r, "Language", ok ? locale.language : "");
    locale_string(r, "Country", ok ? locale.country : "");
    locale_string(r, "Decimal point", ok ? locale.decimal_point : "");
    locale_string(r, "Group separator", ok ? locale.group_separator : "");
    if (ok && (locale.flags & AAR_LOCALEF_OFFSET_KNOWN))
        print(r, "UTC offset: %+" PRId32 " min\n", locale.utc_offset_min);
    else
        field(r, "UTC offset", "unknown");
    put(r, "\n");
    for (size_t i = 0; i < COUNT(defaults) && !r->failed && !aar_should_stop(); ++i)
        environment(r, defaults[i]);
    for (int i = 0; i < count && !r->failed && !aar_should_stop(); ++i)
        environment(r, extra[i]);
}

static void date(struct report *r, int known, int64_t seconds, const char *suffix)
{
    /* Bound gmtime's calendar range and account for libc's own time_t width. */
    if (known && seconds >= INT64_C(-62135596800) && seconds <= INT64_C(253402300799)) {
        time_t t = (time_t)seconds;
        struct tm *tm = (int64_t)t == seconds ? gmtime(&t) : NULL;
        if (tm) {
            print(r, "%04d-%02d-%02d %02d:%02d:%02d%s", tm->tm_year + 1900,
                  tm->tm_mon + 1, tm->tm_mday, tm->tm_hour, tm->tm_min, tm->tm_sec, suffix);
            return;
        }
    }
    put(r, "unknown");
}

static void clock_report(struct report *r)
{
    aar_locale_info locale = {.size = sizeof locale};
    int local = aar_get_locale_info(&locale) == AAR_OK &&
                (locale.flags & AAR_LOCALEF_OFFSET_KNOWN);
    int64_t us = 0;
    int utc = aar_time_unix_us(&us) == AAR_OK;
    int64_t seconds = us / 1000000 - (us % 1000000 < 0);
    put(r, "UTC time: ");
    date(r, utc, seconds, "Z");
    put(r, "\nLocal time: ");
    date(r, utc && local, seconds + (int64_t)locale.utc_offset_min * 60, "");
    if (utc && local)
        print(r, " (UTC%+" PRId32 " min)", locale.utc_offset_min);
    put(r, "\n");
    number(r, "Monotonic clock", AAR_API_COVERS(aar_api_ptr, time_us) && aar_api_ptr->time_us,
           aar_time_us(), " us");

    void *base;
    uint64_t bytes;
    aar_heap_range(&base, &bytes);
    put(r, "\n");
    if (base)
        print(r, "Heap base: 0x%" PRIxPTR "\n", (uintptr_t)base);
    else
        field(r, "Heap base", "unknown");
    number(r, "Heap span", base != NULL, bytes, " B");
    aar_heap_info heap = {0};
    int ok = aar_get_heap_info(&heap) == AAR_OK;
    number(r, "Committed private memory", ok, heap.committed, " B");
    number(r, "Private memory limit", ok, heap.limit, " B");
    number(r, "Pool free", ok, heap.pool_free, " B");
}

static void files_report(struct report *r)
{
    aar_volume_info volume = {.size = sizeof volume};
    int ok = aar_get_volume_info(".", &volume) == AAR_OK;
    number(r, "Volume size", ok, volume.total_bytes, " B");
    number(r, "Volume free", ok, volume.free_bytes, " B");
    put(r, "\nDirectory .\n");
    int list = aar_file_list_open(".");
    if (list < 0) {
        field(r, "Directory entries", "unknown");
        return;
    }
    put(r, "  Size / Modified UTC / Amiga protection\n");
    aar_dirent entry;
    int rc = AAR_OK, any = 0;
    while (!r->failed && !aar_should_stop() &&
           (rc = aar_file_list_next(list, &entry)) == AAR_OK) {
        aar_stat st = {0};
        ok = aar_file_stat(entry.name, &st) == AAR_OK;
        any = 1;
        if (entry.mode == AAR_MODE_DIR)
            put(r, "[DIR] ");
        else if (entry.mode != AAR_MODE_FILE)
            put(r, "[unknown] ");
        quoted(r, entry.name, strlen(entry.name));
        put(r, "\n  ");
        if (ok)
            print(r, "%" PRIu64 " B", st.size);
        else
            put(r, "unknown");
        put(r, "  ");
        date(r, ok && st.mtime != 0, st.mtime, "Z");
        if (ok)
            print(r, "  0x%08" PRIx32 "\n", st.protect);
        else
            put(r, "  unknown\n");
    }
    int closed = aar_file_list_close(list);
    if (aar_should_stop())
        return;
    if (rc != AAR_E_NOENT || closed != AAR_OK)
        field(r, "Remaining entries", "unknown");
    else if (!any)
        put(r, "  (empty)\n");
}

static void page_report(struct report *r, int page, const aar_surface *surface,
                        int count, char **extra)
{
    if (r->text)
        print(r, "%s%s\n", page == PLATFORM ? "" : "\n", titles[page]);
    switch (page) {
    case PLATFORM: platform_report(r); break;
    case DISPLAY: display_report(r, surface); break;
    case LOCALE: locale_report(r, count, extra); break;
    case CLOCK: clock_report(r); break;
    case FILES: files_report(r); break;
    }
}

static int error(const char *message)
{
    fprintf(stderr, "sysinfo: %s\n", message);
    return FAILED;
}

static int text_report(int count, char **extra)
{
    struct report r = {.text = 1};
    for (int page = 0; page < PAGES && !r.failed && !aar_should_stop(); ++page)
        page_report(&r, page, NULL, count, extra);
    if (aar_should_stop())
        return STOPPED;
    if (r.failed || fflush(stdout) == EOF)
        return error("could not complete the text report");
    return SUCCESS;
}

enum { PAD = 8, BODY_Y = 34, FOOTER = 24 };
struct layout { int scale, pitch, rows; size_t cols; };

static struct layout layout(const aar_surface *surface)
{
    int w = (int)surface->width, h = (int)surface->height;
    int scale = w >= 600 ? 2 : 1;
    int pitch = 9 * scale;
    int cols = (w - 2 * PAD) / (6 * scale);
    int rows = (h - BODY_Y - FOOTER) / pitch;
    return (struct layout){scale, pitch, rows > 0 ? rows : 0,
                           cols > 0 ? (size_t)cols : 1u};
}

static size_t row_end(const struct report *r, size_t pos, size_t cols)
{
    while (pos < r->len && cols && r->data[pos] != '\n') {
        ++pos;
        --cols;
    }
    return pos;
}

static size_t previous_row(const struct report *r, size_t pos, size_t cols)
{
    if (!pos)
        return 0;
    if (r->data[pos - 1] != '\n')
        return pos - cols;
    size_t end = pos - 1, start = end;
    while (start && r->data[start - 1] != '\n')
        --start;
    return end == start ? start : start + (end - start - 1) / cols * cols;
}

static size_t scroll(const struct report *r, const aar_surface *surface,
                     size_t top, int steps)
{
    struct layout l = layout(surface);
    if (steps < 0) {
        while (steps++ < 0 && top)
            top = previous_row(r, top, l.cols);
    } else if (steps > 0) {
        size_t bottom = r->len;
        for (int row = 0; row < l.rows && bottom; ++row)
            bottom = previous_row(r, bottom, l.cols);
        while (steps-- > 0 && top < bottom) {
            top = row_end(r, top, l.cols);
            if (top < r->len && r->data[top] == '\n')
                ++top;
        }
    }
    return top;
}

static int draw(aar_surface *surface, const struct report *r, int page, size_t top)
{
    ex_canvas c;
    if (!ex_canvas_init(&c, surface))
        return AAR_E_NOSYS;
    struct layout l = layout(surface);
    ex_rect(&c, 0, 0, c.width, c.height, 0x111c29);
    ex_rect(&c, 0, 0, c.width, BODY_Y - 4, 0x20354c);
    char heading[40];
    (void)snprintf(heading, sizeof heading, "%d/5  %s", page + 1, titles[page]);
    ex_text(&c, PAD, 8, heading, l.scale, 0xc3ebff);
    for (int row = 0; row < l.rows && top < r->len; ++row) {
        size_t end = row_end(r, top, l.cols);
        int x = PAD;
        for (; top < end; ++top, x += 6 * l.scale)
            ex_glyph(&c, x, BODY_Y + row * l.pitch, r->data[top], l.scale, 0xf0f4f8);
        if (top < r->len && r->data[top] == '\n')
            ++top;
    }
    if (c.height >= BODY_Y + FOOTER) {
        ex_rect(&c, 0, c.height - FOOTER, c.width, FOOTER, 0x20354c);
        ex_text(&c, PAD, c.height - FOOTER + 5,
                "1-5 / Left-Right   Wheel / Up-Down   Esc", l.scale, 0xc3ebff);
    }
    int rc = aar_display_flip(surface->id);
    return rc == AAR_OK ? aar_display_refresh(surface) : rc;
}

/* Breaks each line longer than cols at its last space, so a row never cuts
 * a word. A word longer than a row stays for the draw's hard cut. Runs once
 * per page, after the report is built; the text report is not wrapped. */
static void wrap(struct report *r, size_t cols)
{
    size_t col = 0, space = 0;
    for (size_t i = 0; i < r->len; ++i) {
        char ch = r->data[i];
        if (ch == '\n') {
            col = 0;
            space = 0;
            continue;
        }
        if (col == cols) {
            /* The row is full: break at its last space, or here in a long word. */
            col = 0;
            if (space) {
                r->data[space - 1] = '\n';
                col = i - space;
            }
            space = 0;
        }
        if (ch == ' ')
            space = i + 1;
        ++col;
    }
}

static int window_report(aar_surface *surface)
{
    enum { ESC = 0x45, UP = 0x4c, DOWN = 0x4d, RIGHT = 0x4e, LEFT = 0x4f, Q = 0x10 };
    struct report r = {0};
    int page = PLATFORM, loaded = -1, rc = AAR_OK;
    int stopped = 0;
    size_t top = 0;
    while (!aar_should_stop()) {
        aar_event event;
        uint32_t n;
        int steps = 0, dirty = 0;
        rc = aar_event_poll(&event, 1, &n);
        if (rc != AAR_OK)
            break;
        if (n) {
            if (event.type == AAR_EV_STOP) {
                stopped = 1;
                break;
            }
            if (event.type == AAR_EV_CLOSE_REQUEST)
                break;
            if (event.type == AAR_EV_KEY_DOWN) {
                if (event.code == ESC || event.code == Q)
                    break;
                if (event.code >= 1 && event.code <= PAGES)
                    page = event.code - 1;
                else if (event.code == LEFT)
                    page = (page + PAGES - 1) % PAGES;
                else if (event.code == RIGHT)
                    page = (page + 1) % PAGES;
                else if (event.code == UP || event.code == DOWN)
                    steps = event.code == UP ? -1 : 1;
            } else if (event.type == AAR_EV_WHEEL) {
                steps = (int)event.dy * 3;
            } else if (event.type == AAR_EV_RESIZE && (surface->caps & AAR_DISPCAP_RESIZE) &&
                       event.dx > 0 && event.dy > 0) {
                aar_surface resized;
                rc = aar_display_resize(surface->id, (uint32_t)event.dx, (uint32_t)event.dy, &resized);
                if (rc != AAR_OK)
                    break;
                *surface = resized;
                top = 0;
                dirty = 1;
                loaded = -1;
            } else if (event.type == AAR_EV_ACTIVE && page == DISPLAY) {
                loaded = -1;
            }
        }
        if (loaded != page) {
            r.len = 0;
            page_report(&r, page, surface, 0, NULL);
            wrap(&r, layout(surface).cols);
            if (r.failed || aar_should_stop())
                break;
            loaded = page;
            top = 0;
            dirty = 1;
        }
        size_t next = steps ? scroll(&r, surface, top, steps) : top;
        if (dirty || next != top) {
            top = next;
            rc = draw(surface, &r, page, top);
            if (rc != AAR_OK)
                break;
        } else {
            aar_sleep_us(10000);
        }
    }
    free(r.data);
    int close_rc = aar_display_close(surface->id);
    if (stopped || aar_should_stop())
        return STOPPED;
    if (r.failed)
        return error("could not build the report page");
    return rc == AAR_OK && close_rc == AAR_OK ? SUCCESS : error("window operation failed");
}

int aar_main(int argc, char **argv)
{
    if (argc > 1) {
        if (strcmp(argv[1], "--text") != 0) {
            fputs("Usage: sysinfo [--text [NAME ...]]\n", stderr);
            return USAGE;
        }
        for (int i = 2; i < argc; ++i) {
            size_t n = strlen(argv[i]);
            if (!n || n > 255) {
                fputs("sysinfo: ENV names must be 1 to 255 bytes\n", stderr);
                return USAGE;
            }
        }
        return text_report(argc - 2, argv + 2);
    }
    if (aar_should_stop())
        return STOPPED;

    aar_surface surface;
    int rc = aar_display_open(640, 360, AAR_FMT_BGRA8888,
                              AAR_DISPLAY_WINDOW | AAR_DISPLAY_RESIZABLE |
                              AAR_DISPLAY_CLOSE_REQUEST, &surface);
    if (rc == AAR_OK) {
        ex_canvas c;
        if ((surface.caps & AAR_DISPCAP_WINDOW) && ex_canvas_init(&c, &surface)) {
            (void)aar_display_set_title(surface.id, "AAR Sysinfo");
            return window_report(&surface);
        }
        if (aar_display_close(surface.id) != AAR_OK && !aar_should_stop())
            return error("could not close the unusable display");
    }
    return text_report(0, NULL);
}
