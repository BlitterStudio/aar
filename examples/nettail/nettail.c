/* Follow TCP lines or listen for UDP log messages. */
/* SPDX-License-Identifier: MIT */
#include <aar/app.h>
#include <aar/note.h>

#include "../common/canvas.h"

#include <stdio.h>
#include <string.h>

AAR_NOTE(0, 0, 0, AAR_GROUP_NET | AAR_GROUP_DISPLAY | AAR_GROUP_INPUT)

enum { HISTORY = 64, LINE_BYTES = AAR_DISPLAY_MAX_DIM / 6u, PREFIX_BYTES = 48 };
enum phase { START, CONNECTING, READING, CLOSED, FAILED };

struct tail {
    aar_surface surface;
    aar_locale_info locale;
    enum phase phase;
    int fd, udp, console, dirty;
    uint16_t port;
    char host[AAR_NET_HOST_MAX + 1u];
    char title[AAR_NET_HOST_MAX + 24u];
    char status[96];
    uint64_t bytes, lines;
    unsigned next, count;
    size_t used;
    int overflow, pending_cr;
    char partial[LINE_BYTES];
    char history[HISTORY][PREFIX_BYTES + LINE_BYTES + 2];
};

/* A receive consumes a UDP datagram in one call, even when it does not fit. */
static uint8_t input[65507]; /* Maximum IPv4 UDP payload. */

static int arguments(struct tail *a, int argc, char **argv)
{
    const char *endpoint = NULL;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--udp") && !a->udp)
            a->udp = 1;
        else if (!strcmp(argv[i], "--console") && !a->console)
            a->console = 1;
        else if (!endpoint && argv[i][0] != '-')
            endpoint = argv[i];
        else
            return 0;
    }

    const char *port = endpoint;
    if (!a->udp) {
        const char *colon = endpoint ? strchr(endpoint, ':') : NULL;
        if (!colon || colon == endpoint || (size_t)(colon - endpoint) > AAR_NET_HOST_MAX)
            return 0;
        memcpy(a->host, endpoint, (size_t)(colon - endpoint));
        port = colon + 1;
    }
    if (!port) {
        a->port = 9000;
    } else {
        uint32_t value = 0;
        for (; *port >= '0' && *port <= '9'; ++port) {
            value = value * 10u + (uint32_t)(*port - '0');
            if (value > UINT16_MAX)
                return 0;
        }
        if (*port || !value)
            return 0;
        a->port = (uint16_t)value;
    }
    snprintf(a->title, sizeof a->title, "NetTail %s %s:%u", a->udp ? "UDP" : "TCP",
             a->udp ? "0.0.0.0" : a->host, (unsigned)a->port);
    return 1;
}

static void state(struct tail *a, enum phase phase, const char *status)
{
    a->phase = phase;
    a->dirty = 1;
    snprintf(a->status, sizeof a->status, "%s", status);
}

static void net_error(struct tail *a, const char *operation, int rc)
{
    const char *kind = "error";
    if (rc == AAR_E_ACCES) {
        kind = "offline";
        operation = "start with NET (aar-run) or --net (host runner)";
    } else if (rc == AAR_E_CONNREFUSED) {
        kind = "refused";
    } else if (rc == AAR_E_UNREACH || rc == AAR_E_NOSYS) {
        kind = "offline";
    }
    a->phase = FAILED;
    a->dirty = 1;
    snprintf(a->status, sizeof a->status, "%s: %s (AAR %d)", kind, operation, rc);
    if (!aar_should_stop())
        fprintf(stderr, "nettail: %s\n", a->status);
}

static void restart(struct tail *a)
{
    a->used = 0;
    a->overflow = a->pending_cr = 0;
    state(a, START, a->udp ? "binding" : "resolving");
}

static int close_socket(struct tail *a)
{
    if (a->fd < 0)
        return AAR_OK;
    int rc = aar_net_close(a->fd);
    if (rc != AAR_E_BUSY)
        a->fd = -1;
    return rc;
}

static void open_socket(struct tail *a)
{
    aar_info info = { .size = sizeof info };
    int rc = aar_get_info(&info);
    if (rc != AAR_OK) {
        net_error(a, "platform info", rc);
        return;
    }
    if (!(info.groups & AAR_GROUP_NET)) {
        net_error(a, "AAR_GROUP_NET is unavailable", AAR_E_NOSYS);
        return;
    }

    aar_sockaddr address = { .family = AAR_AF_INET };
    if (!a->udp) {
        uint32_t found;
        rc = aar_net_resolve(a->host, AAR_AF_INET, &address, 1, &found);
        if (rc == AAR_OK && !found)
            rc = AAR_E_NOHOST;
        if (rc != AAR_OK) {
            const char *why = rc == AAR_E_NOHOST ? "host not found" :
                              rc == AAR_E_NOSYS ? "name resolution is unavailable" : "resolve";
            net_error(a, why, rc);
            return;
        }
    }
    address.port = a->port;
    a->fd = aar_net_socket(AAR_AF_INET, a->udp ? AAR_SOCK_DGRAM : AAR_SOCK_STREAM,
                          AAR_SOCKF_NONBLOCK);
    if (a->fd < 0) {
        net_error(a, "open socket", a->fd);
        return;
    }
    rc = a->udp ? aar_net_bind(a->fd, &address) : aar_net_connect(a->fd, &address);
    if (rc == AAR_OK)
        state(a, READING, a->udp ? "listening" : "connected");
    else if (!a->udp && rc == AAR_E_INPROGRESS)
        state(a, CONNECTING, "connecting");
    else
        net_error(a, a->udp ? "bind" : "connect", rc);
}

static void peer_label(char *label, size_t size, const aar_sockaddr *peer)
{
    snprintf(label, size, "%u.%u.%u.%u:%u ", (unsigned)peer->addr[0],
             (unsigned)peer->addr[1], (unsigned)peer->addr[2],
             (unsigned)peer->addr[3], (unsigned)peer->port);
}

/* The example font only has ASCII glyphs. */
static char separator(const char *text, char fallback)
{
    return text[0] >= ' ' && text[0] <= '~' ? text[0] : fallback;
}

static void time_label(const struct tail *a, char *label, size_t size)
{
    int64_t us;
    if (aar_time_unix_us(&us) != AAR_OK) {
        snprintf(label, size, "[time unknown] ");
        return;
    }
    const int64_t day = INT64_C(86400000000);
    int64_t local = us % day + (int64_t)a->locale.utc_offset_min * 60000000;
    local %= day;
    if (local < 0)
        local += day;
    unsigned ms = (unsigned)(local / 1000);
    snprintf(label, size, "%02u:%02u:%02u%c%03u ", ms / 3600000, ms / 60000 % 60,
             ms / 1000 % 60, separator(a->locale.decimal_point, '.'), ms % 1000);
}

static void print_chunk(const struct tail *a, const aar_sockaddr *peer)
{
    if (!a->overflow && peer) {
        char label[24];
        peer_label(label, sizeof label, peer);
        fputs(label, stdout);
    }
    fwrite(a->partial, 1, a->used, stdout);
}

static void append(struct tail *a, uint8_t ch, const aar_sockaddr *peer)
{
    if (a->used == sizeof a->partial) {
        if (!a->console) {
            a->overflow = 1;
            return;
        }
        print_chunk(a, peer);
        a->used = 0;
        a->overflow = 1;
    }
    a->partial[a->used++] = ch == '\t' ? ' ' : ch >= ' ' && ch <= '~' ? (char)ch : '?';
}

static void finish_line(struct tail *a, const aar_sockaddr *peer, char *label)
{
    if (a->console) {
        print_chunk(a, peer);
        putchar('\n');
    } else {
        if (!label[0]) {
            time_label(a, label, PREFIX_BYTES);
            if (peer) {
                size_t len = strlen(label);
                peer_label(label + len, PREFIX_BYTES - len, peer);
            }
        }
        snprintf(a->history[a->next], sizeof a->history[0], "%s%.*s%s", label,
                 (int)a->used, a->partial, a->overflow ? ">" : "");
        a->next = (a->next + 1) % HISTORY;
        if (a->count < HISTORY)
            ++a->count;
    }
    ++a->lines;
    a->used = 0;
    a->overflow = a->pending_cr = 0;
}

static void receive_lines(struct tail *a, uint32_t n, const aar_sockaddr *peer)
{
    char label[PREFIX_BYTES] = "";
    uint64_t previous = a->lines;
    for (uint32_t i = 0; i < n; ++i) {
        uint8_t ch = input[i];
        if (ch == '\n') {
            finish_line(a, peer, label);
        } else {
            if (a->pending_cr)
                append(a, '\r', peer);
            a->pending_cr = ch == '\r';
            if (!a->pending_cr)
                append(a, ch, peer);
        }
    }
    /* A datagram is self-contained; a stream only ends on EOF. */
    if ((peer || !n) && (a->used || a->pending_cr)) {
        if (a->pending_cr)
            append(a, '\r', peer);
        finish_line(a, peer, label);
    }
    a->bytes += n;
    a->dirty = 1;
    if (a->console && ((a->lines != previous && fflush(stdout) == EOF) || ferror(stdout)))
        net_error(a, "write stdout", AAR_E_IO);
}

static int socket_error(int fd)
{
    uint32_t error;
    int rc = aar_net_get_option(fd, AAR_SO_ERROR, &error);
    return rc == AAR_OK ? (int32_t)error : rc;
}

static int network_tick(struct tail *a)
{
    if (a->phase != READING && a->phase != CONNECTING) {
        int rc = close_socket(a);
        if (rc == AAR_E_BUSY)
            return 0;
        if (rc != AAR_OK && a->phase != FAILED) {
            net_error(a, "close socket", rc);
            return 1;
        }
        if (a->phase != START)
            return 0;
        open_socket(a);
        return 1;
    }

    aar_pollfd fd = { a->fd, a->phase == CONNECTING ? AAR_POLL_OUT : AAR_POLL_IN, 0 };
    uint32_t ready;
    int rc = aar_net_poll(&fd, 1, 0, &ready);
    if (rc != AAR_OK || (fd.revents & AAR_POLL_NVAL)) {
        net_error(a, "poll", rc != AAR_OK ? rc : AAR_E_BADF);
    } else if (!ready) {
        return 0;
    } else if (a->phase == CONNECTING) {
        /* Writability marks completion, not necessarily success. */
        rc = socket_error(a->fd);
        if (rc == AAR_OK)
            state(a, READING, "connected");
        else
            net_error(a, "connect", rc);
    } else {
        aar_sockaddr sender;
        uint32_t n = 0;
        rc = aar_net_recv(a->fd, input, a->udp ? sizeof input : 4096u, 0,
                          a->udp ? &sender : NULL, &n);
        if (rc == AAR_E_AGAIN) {
            if (!(fd.revents & AAR_POLL_ERR))
                return 0;
            rc = socket_error(a->fd);
            if (rc == AAR_OK)
                return 0;
        }
        if (rc != AAR_OK) {
            net_error(a, "receive", rc);
        } else if (!a->udp && !n) {
            receive_lines(a, 0, NULL);
            if (a->phase != FAILED)
                state(a, CLOSED, "closed");
        } else if (n) {
            receive_lines(a, n, a->udp ? &sender : NULL);
        } else {
            return 0;
        }
    }
    return 1;
}

static const char *grouped(char out[27], uint64_t n, char sep)
{
    unsigned i = 26, digits = 0;
    out[i] = '\0';
    do {
        if (sep && digits == 3) {
            out[--i] = sep;
            digits = 0;
        }
        out[--i] = (char)('0' + n % 10);
        n /= 10;
        ++digits;
    } while (n);
    return out + i;
}

static void draw_row(ex_canvas *c, int y, const char *text, uint32_t color)
{
    int cols = (c->width - 16) / 6;
    if (cols <= 0)
        return;
    if (strlen(text) <= (size_t)cols) {
        ex_text(c, 8, y, text, 1, color);
    } else {
        for (int i = 0; i < cols - 1; ++i)
            ex_glyph(c, 8 + 6 * i, y, (unsigned char)text[i], 1, color);
        ex_glyph(c, 8 + 6 * (cols - 1), y, '>', 1, color);
    }
}

static int draw(struct tail *a)
{
    ex_canvas c;
    if (!ex_canvas_init(&c, &a->surface))
        return AAR_E_NOSYS;
    char counters[80], bytes[27], lines[27];
    char sep = a->locale.group_separator[0] ? separator(a->locale.group_separator, ' ') : 0;
    snprintf(counters, sizeof counters, "Bytes: %s   Lines: %s", grouped(bytes, a->bytes, sep),
             grouped(lines, a->lines, sep));

    ex_rect(&c, 0, 0, c.width, c.height, 0x141d2a);
    ex_rect(&c, 0, 0, c.width, 42, 0x26374e);
    draw_row(&c, 6, a->title, 0xffffff);
    draw_row(&c, 18, a->status, a->phase == FAILED ? 0xffc079 : 0x7ce0bb);
    draw_row(&c, 30, counters, 0xd9e6f4);
    int footer = c.height - 16;
    int visible = (footer - 46) / 12;
    if (visible > (int)a->count)
        visible = (int)a->count;
    for (int i = 0; i < visible; ++i) {
        unsigned row = (a->next + HISTORY - (unsigned)(visible - i)) % HISTORY;
        draw_row(&c, 46 + i * 12, a->history[row], 0xd9e6f4);
    }
    if (footer >= 42) {
        ex_rect(&c, 0, footer, c.width, 16, 0x26374e);
        draw_row(&c, footer + 4, a->udp ? "R Rebind   C Clear   Esc Quit" :
                                         "R Reconnect   C Clear   Esc Quit", 0xffffff);
    }
    int rc = aar_display_flip(a->surface.id);
    return rc == AAR_OK ? aar_display_refresh(&a->surface) : rc;
}

int aar_main(int argc, char **argv)
{
    static struct tail a;
    int rc = AAR_OK, result = 0;
    a.fd = -1;
    if (!arguments(&a, argc, argv)) {
        fputs("Usage: nettail [--console] HOST:PORT | nettail --udp [--console] [PORT]\n", stderr);
        return 10;
    }
    if (!a.console) {
        rc = aar_display_open(640, 360, AAR_FMT_BGRA8888, AAR_DISPLAY_WINDOW |
                              AAR_DISPLAY_RESIZABLE | AAR_DISPLAY_CLOSE_REQUEST, &a.surface);
        if (rc != AAR_OK) {
            if (aar_should_stop())
                return 5;
            fprintf(stderr, "nettail: open display (AAR %d); try --console\n", rc);
            return 20;
        }
        a.locale.size = sizeof a.locale;
        if (aar_get_locale_info(&a.locale) != AAR_OK)
            a.locale = (aar_locale_info){0};
        (void)aar_display_set_title(a.surface.id, a.title);
    }
    restart(&a);

    while (!aar_should_stop()) {
        aar_event events[16];
        uint32_t n;
        rc = aar_event_poll(events, sizeof events / sizeof events[0], &n);
        if (rc != AAR_OK)
            break;
        for (uint32_t i = 0; i < n; ++i) {
            const aar_event *e = &events[i];
            if (e->type == AAR_EV_STOP) {
                result = 5;
                goto done;
            }
            if (a.console)
                continue;
            if (e->type == AAR_EV_CLOSE_REQUEST)
                goto done;
            if (e->type == AAR_EV_RESIZE && (a.surface.caps & AAR_DISPCAP_RESIZE)) {
                rc = aar_display_resize(a.surface.id, (uint32_t)e->dx, (uint32_t)e->dy, &a.surface);
                if (rc != AAR_OK)
                    goto done;
                a.dirty = 1;
            } else if (e->type == AAR_EV_KEY_DOWN && !(e->buttons & 0x0200u)) {
                switch (e->code) {
                case 0x13: restart(&a); break; /* R */
                case 0x33: /* C */
                    a.count = 0;
                    a.bytes = a.lines = 0;
                    a.dirty = 1;
                    break;
                case 0x45: goto done; /* Esc */
                }
            }
        }
        if (!a.console && a.dirty) {
            rc = draw(&a);
            if (rc != AAR_OK)
                break;
            a.dirty = 0;
        }
        int progress = network_tick(&a);
        if (a.console && a.fd < 0 && (a.phase == CLOSED || a.phase == FAILED)) {
            result = a.phase == FAILED ? 20 : 0;
            break;
        }
        if (!progress)
            aar_sleep_us(10000);
    }

done:
    if (aar_should_stop())
        result = 5;
    else if (rc != AAR_OK) {
        fprintf(stderr, "nettail: window or event update (AAR %d)\n", rc);
        result = 20;
    }
    (void)close_socket(&a);
    if (!a.console)
        (void)aar_display_close(a.surface.id);
    return result;
}
