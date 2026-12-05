/* Loopback tests for the optional network group (spec 8.9).
 * SPDX-License-Identifier: MIT
 */
#include <string.h>

#include "aar/note.h"
#include "conf.h"
#include "conf_net.h"

AAR_NOTE(0, 0, 0, AAR_GROUP_NET)

#define WATCHDOG_MS 3000u
#define TIMEOUT_MS 150u
#define IO_CHUNK 16384u

static const aar_sockaddr loopback = { .family = AAR_AF_INET, .addr = {127, 0, 0, 1} };
static uint8_t data[70000];
static uint8_t received[IO_CHUNK];

static int expect(struct conf_test *t, int rc, int wanted, const char *call)
{
    if (rc != wanted && conf_fail_first(t)) {
        conf_buf_str(&t->why, call);
        conf_buf_str(&t->why, " returned ");
        conf_buf_i64(&t->why, rc);
        conf_buf_str(&t->why, ", expected ");
        conf_buf_i64(&t->why, wanted);
    }
    return rc == wanted;
}

#define EXPECT(call, rc) expect(t, (call), (rc), #call)
#define OK(call) EXPECT(call, AAR_OK)
#define CHECK(cond) conf_check(t, (cond), #cond)

static int is_loopback(const aar_sockaddr *addr)
{
    aar_sockaddr wanted = loopback;

    wanted.port = addr->port;
    return memcmp(addr, &wanted, sizeof wanted) == 0;
}

static void close_socket(int id)
{
    if (id >= AAR_FD_BASE)
        (void)aar_net_close(id);
}

static int open_socket(struct conf_test *t, uint32_t type, uint32_t flags)
{
    int id = aar_net_socket(AAR_AF_INET, type, flags);

    if (!CHECK(id >= AAR_FD_BASE))
        return -1;
    return id;
}

/* A bound UDP socket or TCP listener. Neither uses a fixed port. */
static int endpoint(struct conf_test *t, uint32_t type, uint32_t bufsize, aar_sockaddr *local)
{
    int id = open_socket(t, type, 0);

    if (id < 0)
        return -1;
    if ((bufsize && !OK(aar_net_set_option(id, AAR_SO_RCVBUF, bufsize))) ||
        !OK(aar_net_bind(id, &loopback)) ||
        (type == AAR_SOCK_STREAM && !OK(aar_net_listen(id, 4))) ||
        !OK(aar_net_name(id, AAR_NAME_LOCAL, local)) ||
        !CHECK(is_loopback(local) && local->port != 0) ||
        !OK(aar_net_set_option(id, AAR_SO_RCVTIMEO_MS, WATCHDOG_MS))) {
        close_socket(id);
        return -1;
    }
    return id;
}

struct stream_pair {
    int listener, client, server;
    aar_sockaddr local, remote;
};

static void close_pair(const struct stream_pair *p)
{
    close_socket(p->server);
    close_socket(p->client);
    close_socket(p->listener);
}

static int open_pair(struct conf_test *t, struct stream_pair *p, uint32_t bufsize)
{
    p->client = p->server = -1;
    p->listener = endpoint(t, AAR_SOCK_STREAM, bufsize, &p->local);
    if (p->listener < 0)
        return 0;
    p->client = open_socket(t, AAR_SOCK_STREAM, 0);
    if (p->client >= 0 &&
        (!bufsize || OK(aar_net_set_option(p->client, AAR_SO_SNDBUF, bufsize))) &&
        OK(aar_net_set_option(p->client, AAR_SO_SNDTIMEO_MS, WATCHDOG_MS)) &&
        OK(aar_net_set_option(p->client, AAR_SO_RCVTIMEO_MS, WATCHDOG_MS)) &&
        OK(aar_net_connect(p->client, &p->local))) {
        p->server = aar_net_accept(p->listener, &p->remote);
        if (CHECK(p->server >= AAR_FD_BASE) &&
            OK(aar_net_set_option(p->server, AAR_SO_SNDTIMEO_MS, WATCHDOG_MS)) &&
            OK(aar_net_set_option(p->server, AAR_SO_RCVTIMEO_MS, WATCHDOG_MS)))
            return 1;
    }
    close_pair(p);
    return 0;
}

static int get_option(struct conf_test *t, int id, uint32_t option, uint32_t wanted)
{
    uint32_t value = ~wanted;

    return OK(aar_net_get_option(id, option, &value)) && CHECK(value == wanted);
}

static uint16_t poll_one(struct conf_test *t, int id, uint16_t events, uint32_t us)
{
    aar_pollfd fd = { id, events, UINT16_MAX };
    uint32_t ready = UINT32_MAX;

    if (!OK(aar_net_poll(&fd, 1, us, &ready)))
        return 0;
    CHECK(ready == (fd.revents != 0));
    return fd.revents;
}

static int wait_in(struct conf_test *t, int id)
{
    return CHECK(poll_one(t, id, AAR_POLL_IN, WATCHDOG_MS * 1000u) & AAR_POLL_IN);
}

static int send_all(struct conf_test *t, int id, const char *buf, uint32_t len)
{
    uint32_t n;

    while (len) {
        if (!OK(aar_net_send(id, buf, len, 0, NULL, &n)) || !CHECK(n > 0 && n <= len))
            return 0;
        buf += n;
        len -= n;
    }
    return 1;
}

static void check_wait(struct conf_test *t, uint64_t start, uint32_t min_ms, uint32_t max_ms)
{
    uint64_t ms = (aar_time_us() - start) / 1000u;

    if ((ms < min_ms || ms > max_ms) && conf_fail_first(t)) {
        conf_buf_str(&t->why, "call took ");
        conf_buf_u64(&t->why, ms);
        conf_buf_str(&t->why, " ms");
    }
}

static void test_socket(struct conf_test *t)
{
    int a = open_socket(t, AAR_SOCK_STREAM, 0);
    int b = open_socket(t, AAR_SOCK_DGRAM, 0);
    int c = open_socket(t, AAR_SOCK_STREAM, AAR_SOCKF_NONBLOCK);

    CHECK(a != b && b != c && c != a);
    EXPECT(aar_net_socket(0, AAR_SOCK_STREAM, 0), AAR_E_INVAL);
    EXPECT(aar_net_socket(AAR_AF_INET, 3, 0), AAR_E_INVAL);
    EXPECT(aar_net_socket(AAR_AF_INET, AAR_SOCK_STREAM, 2), AAR_E_INVAL);
    if (a >= 0)
        OK(aar_net_close(a));
    if (b >= 0)
        OK(aar_net_close(b));
    if (c >= 0)
        OK(aar_net_close(c));
}

static void test_close(struct conf_test *t)
{
    int id = open_socket(t, AAR_SOCK_DGRAM, 0);
    uint32_t opt;

    if (id >= 0 && OK(aar_net_close(id))) {
        EXPECT(aar_net_close(id), AAR_E_BADF);
        EXPECT(aar_net_get_option(id, AAR_SO_NONBLOCK, &opt), AAR_E_BADF);
    }
    EXPECT(aar_net_close(-1), AAR_E_BADF);
    close_socket(open_socket(t, AAR_SOCK_DGRAM, 0));
}

/* An exclusive open keeps a run by hand from overwriting an existing file. */
static int scratch_open(struct conf_test *t, char *path)
{
    int fd;
    char letter;

    for (letter = 'a'; letter <= 'z'; letter++) {
        path[9] = letter;
        fd = aar_file_open(path, AAR_FILE_READ | AAR_FILE_WRITE | AAR_FILE_CREATE | AAR_FILE_EXCL);
        if (fd != AAR_E_EXIST) {
            CHECK(fd >= AAR_FD_BASE);
            return fd;
        }
    }
    conf_check(t, 0, "all conf-net scratch filenames already exist");
    return -1;
}

static void scratch_close(struct conf_test *t, int fd, const char *path)
{
    if (fd >= AAR_FD_BASE) {
        OK(aar_file_close(fd));
        OK(aar_file_delete(path));
    }
}

static void test_ids(struct conf_test *t)
{
    char path[] = "conf-net-a.tmp";
    int fd = scratch_open(t, path);
    int s = open_socket(t, AAR_SOCK_DGRAM, 0);
    aar_sockaddr addr = loopback;
    uint32_t n;
    char byte = 'a';
    int64_t pos;

    if (fd >= AAR_FD_BASE && s >= 0 && CHECK(fd != s)) {
        EXPECT(aar_file_close(s), AAR_E_BADF);
        EXPECT(aar_file_read(s, &byte, 1, &n), AAR_E_BADF);
        EXPECT(aar_file_write(s, &byte, 1, &n), AAR_E_BADF);
        EXPECT(aar_file_seek(s, 0, AAR_SEEK_SET, &pos), AAR_E_BADF);
        EXPECT(aar_net_close(fd), AAR_E_BADF);
        EXPECT(aar_net_connect(fd, &addr), AAR_E_BADF);
        EXPECT(aar_net_bind(fd, &addr), AAR_E_BADF);
        EXPECT(aar_net_listen(fd, 1), AAR_E_BADF);
        EXPECT(aar_net_accept(fd, NULL), AAR_E_BADF);
        EXPECT(aar_net_send(fd, &byte, 1, AAR_NETF_DONTWAIT, NULL, &n), AAR_E_BADF);
        EXPECT(aar_net_recv(fd, &byte, 1, AAR_NETF_DONTWAIT, NULL, &n), AAR_E_BADF);
        EXPECT(aar_net_shutdown(fd, AAR_SHUT_WR), AAR_E_BADF);
        EXPECT(aar_net_name(fd, AAR_NAME_LOCAL, &addr), AAR_E_BADF);
        EXPECT(aar_net_get_option(fd, AAR_SO_NONBLOCK, &n), AAR_E_BADF);
        EXPECT(aar_net_set_option(fd, AAR_SO_NONBLOCK, 1), AAR_E_BADF);
        OK(aar_file_write(fd, &byte, 1, &n));
        OK(aar_net_close(s));
        s = -1;
    }
    close_socket(s);
    scratch_close(t, fd, path);
}

static void test_bind(struct conf_test *t)
{
    aar_sockaddr local;

    close_socket(endpoint(t, AAR_SOCK_STREAM, 0, &local));
    close_socket(endpoint(t, AAR_SOCK_DGRAM, 0, &local));
}

static void test_bind_errors(struct conf_test *t)
{
    aar_sockaddr local;
    const aar_sockaddr unassigned = { .family = AAR_AF_INET, .addr = {192, 0, 2, 1} };
    int listener = endpoint(t, AAR_SOCK_STREAM, 0, &local);
    int s = open_socket(t, AAR_SOCK_STREAM, 0);

    if (s >= 0 && listener >= 0) {
        EXPECT(aar_net_bind(s, &local), AAR_E_ADDRINUSE);
        EXPECT(aar_net_bind(s, &unassigned), AAR_E_ADDRNOTAVAIL);
    }
    close_socket(s);
    close_socket(listener);
}

static void test_connect(struct conf_test *t)
{
    struct stream_pair p;
    aar_sockaddr addr;

    if (!open_pair(t, &p, 0))
        return;
    CHECK(p.server != p.client && p.server != p.listener);
    if (OK(aar_net_name(p.client, AAR_NAME_LOCAL, &addr)))
        CHECK(memcmp(&addr, &p.remote, sizeof addr) == 0);
    get_option(t, p.server, AAR_SO_NONBLOCK, 0);
    close_pair(&p);
}

static void test_connect_nonblock(struct conf_test *t)
{
    aar_sockaddr local;
    int listener = endpoint(t, AAR_SOCK_STREAM, 0, &local);
    int client = open_socket(t, AAR_SOCK_STREAM, AAR_SOCKF_NONBLOCK);

    if (client >= 0 && listener >= 0) {
        int rc = aar_net_connect(client, &local);

        if (rc == AAR_E_INPROGRESS || expect(t, rc, AAR_OK, "aar_net_connect")) {
            if (rc == AAR_E_INPROGRESS) {
                rc = aar_net_connect(client, &local);
                CHECK(rc == AAR_E_ALREADY || rc == AAR_E_ISCONN);
            }
            CHECK(poll_one(t, client, AAR_POLL_OUT, WATCHDOG_MS * 1000u) & AAR_POLL_OUT);
            get_option(t, client, AAR_SO_ERROR, 0);
            EXPECT(aar_net_connect(client, &local), AAR_E_ISCONN);
        }
    }
    close_socket(client);
    close_socket(listener);
}

static void test_nonblock(struct conf_test *t)
{
    aar_sockaddr local;
    int listener = endpoint(t, AAR_SOCK_STREAM, 0, &local);
    int client = open_socket(t, AAR_SOCK_STREAM, 0);
    int datagram = open_socket(t, AAR_SOCK_DGRAM, AAR_SOCKF_NONBLOCK);
    uint32_t n;

    if (datagram >= 0) {
        get_option(t, datagram, AAR_SO_NONBLOCK, 1);
        EXPECT(aar_net_recv(datagram, received, 1, 0, NULL, &n), AAR_E_AGAIN);
        OK(aar_net_set_option(datagram, AAR_SO_NONBLOCK, 0));
        get_option(t, datagram, AAR_SO_NONBLOCK, 0);
    }
    if (listener >= 0 && client >= 0) {
        get_option(t, listener, AAR_SO_NONBLOCK, 0);
        OK(aar_net_set_option(listener, AAR_SO_NONBLOCK, 1));
        get_option(t, listener, AAR_SO_NONBLOCK, 1);
        EXPECT(aar_net_accept(listener, NULL), AAR_E_AGAIN);
        OK(aar_net_set_option(client, AAR_SO_SNDTIMEO_MS, WATCHDOG_MS));
        if (OK(aar_net_connect(client, &local)) && wait_in(t, listener)) {
            int accepted = aar_net_accept(listener, NULL);

            if (CHECK(accepted >= AAR_FD_BASE)) {
                get_option(t, accepted, AAR_SO_NONBLOCK, 0);
                close_socket(accepted);
            }
        }
    }
    close_socket(client);
    close_socket(listener);
    close_socket(datagram);
}

static void test_dontwait(struct conf_test *t)
{
    struct stream_pair p;
    uint32_t n;
    uint64_t start;

    if (!open_pair(t, &p, 0))
        return;
    start = aar_time_us();
    EXPECT(aar_net_recv(p.server, received, 1, AAR_NETF_DONTWAIT | AAR_NETF_PEEK, NULL, &n), AAR_E_AGAIN);
    check_wait(t, start, 0, 1000);
    if (OK(aar_net_send(p.client, "x", 1, AAR_NETF_DONTWAIT, NULL, &n)) && CHECK(n == 1) &&
        wait_in(t, p.server) && OK(aar_net_recv(p.server, received, 1, AAR_NETF_DONTWAIT, NULL, &n)))
        CHECK(n == 1 && received[0] == 'x');
    EXPECT(aar_net_send(p.client, "x", 1, 0x80, NULL, &n), AAR_E_INVAL);
    EXPECT(aar_net_recv(p.server, received, 1, 0x80, NULL, &n), AAR_E_INVAL);
    close_pair(&p);
}

static void test_stream(struct conf_test *t)
{
    static const char message[] = "0123456789";
    struct stream_pair p;
    aar_sockaddr from;
    uint32_t n = UINT32_MAX, done = 0;

    if (!open_pair(t, &p, 0))
        return;
    OK(aar_net_send(p.client, "", 0, 0, NULL, &n));
    CHECK(n == 0);
    if (send_all(t, p.client, message, sizeof message)) {
        while (done < sizeof message) {
            uint32_t room = sizeof message - done;

            if (room > 4)
                room = 4;
            if (!OK(aar_net_recv(p.server, received + done, room, 0, &from, &n)) ||
                !CHECK(n > 0 && n <= room))
                break;
            CHECK(memcmp(&from, &p.remote, sizeof from) == 0);
            done += n;
        }
        CHECK(done == sizeof message && memcmp(received, message, sizeof message) == 0);
    }
    if (send_all(t, p.server, "x", 1) && OK(aar_net_recv(p.client, received, 1, 0, NULL, &n)))
        CHECK(n == 1 && received[0] == 'x');
    {
        int rc = aar_net_send(p.client, "x", 1, 0, &p.local, &n);

        if (rc != AAR_E_ISCONN && EXPECT(rc, AAR_OK) && CHECK(n == 1) &&
            OK(aar_net_recv(p.server, received, 1, 0, NULL, &n)))
            CHECK(n == 1 && received[0] == 'x');
    }
    close_pair(&p);
}

/* Fill a small TCP window with the receiver idle, then drain the accepted
 * bytes. Send may make partial progress even with a small buffer. */
static void backpressure(struct conf_test *t, int blocking)
{
    struct stream_pair p;
    uint32_t n, sent = 0, got = 0;
    int rc = AAR_OK;
    uint64_t start;

    if (!open_pair(t, &p, 8192))
        return;
    if (blocking)
        OK(aar_net_set_option(p.client, AAR_SO_SNDTIMEO_MS, TIMEOUT_MS));
    else
        OK(aar_net_set_option(p.client, AAR_SO_NONBLOCK, 1));
    for (uint32_t attempts = 0; attempts < 512; attempts++) {
        start = aar_time_us();
        rc = aar_net_send(p.client, data, IO_CHUNK, 0, NULL, &n);
        if (rc == AAR_E_AGAIN && blocking)
            check_wait(t, start, 100, 2000);
        if (rc != AAR_OK || !CHECK(n > 0 && n <= IO_CHUNK))
            break;
        sent += n;
    }
    expect(t, rc, AAR_E_AGAIN, "send with the receiver idle");
    if (!blocking && rc == AAR_E_AGAIN) {
        OK(aar_net_set_option(p.client, AAR_SO_NONBLOCK, 0));
        start = aar_time_us();
        do {
            rc = aar_net_send(p.client, data, IO_CHUNK, AAR_NETF_DONTWAIT, NULL, &n);
            if (rc != AAR_OK || !CHECK(n > 0 && n <= IO_CHUNK))
                break;
            sent += n;
        } while (aar_time_us() - start < 1000000u && sent < 8u * 1024u * 1024u);
        expect(t, rc, AAR_E_AGAIN, "DONTWAIT send on the blocking socket");
        while (got < sent) {
            uint32_t want = sent - got < IO_CHUNK ? sent - got : IO_CHUNK;

            if (!OK(aar_net_recv(p.server, received, want, 0, NULL, &n)) ||
                !CHECK(n > 0 && n <= want) || !CHECK(memcmp(received, data, n) == 0))
                break;
            got += n;
        }
        CHECK(got == sent);
    }
    close_pair(&p);
}

static void test_backpressure(struct conf_test *t)
{
    memset(data, 0xa5, IO_CHUNK);
    backpressure(t, 0);
}

static void test_eof(struct conf_test *t)
{
    struct stream_pair p;
    uint32_t n;

    if (!open_pair(t, &p, 0))
        return;
    if (send_all(t, p.client, "x", 1) && OK(aar_net_shutdown(p.client, AAR_SHUT_WR)) &&
        OK(aar_net_recv(p.server, received, 1, 0, NULL, &n))) {
        CHECK(n == 1 && received[0] == 'x');
        n = UINT32_MAX;
        if (OK(aar_net_recv(p.server, received, 1, 0, NULL, &n)))
            CHECK(n == 0);
        if (send_all(t, p.server, "y", 1) && OK(aar_net_recv(p.client, received, 1, 0, NULL, &n)))
            CHECK(n == 1 && received[0] == 'y');
    }
    close_pair(&p);
}

static void test_peek(struct conf_test *t)
{
    struct stream_pair p;
    uint32_t n;

    if (!open_pair(t, &p, 0))
        return;
    get_option(t, p.server, AAR_SO_NREAD, 0);
    if (send_all(t, p.client, "x", 1) && wait_in(t, p.server)) {
        get_option(t, p.server, AAR_SO_NREAD, 1);
        if (OK(aar_net_recv(p.server, received, 1, AAR_NETF_PEEK, NULL, &n)))
            CHECK(n == 1 && received[0] == 'x');
        get_option(t, p.server, AAR_SO_NREAD, 1);
        received[0] = 0;
        if (OK(aar_net_recv(p.server, received, 1, 0, NULL, &n)))
            CHECK(n == 1 && received[0] == 'x');
        get_option(t, p.server, AAR_SO_NREAD, 0);
    }
    close_pair(&p);
}

static void test_shutdown(struct conf_test *t)
{
    int s = open_socket(t, AAR_SOCK_STREAM, 0);
    struct stream_pair p;

    if (s >= 0) {
        EXPECT(aar_net_shutdown(s, AAR_SHUT_WR), AAR_E_NOTCONN);
        close_socket(s);
    }
    if (open_pair(t, &p, 0)) {
        EXPECT(aar_net_shutdown(p.client, 3), AAR_E_INVAL);
        OK(aar_net_shutdown(p.client, AAR_SHUT_RDWR));
        close_pair(&p);
    }
}

static void test_names(struct conf_test *t)
{
    int s = open_socket(t, AAR_SOCK_STREAM, 0);
    aar_sockaddr addr;
    struct stream_pair p;

    if (s >= 0) {
        EXPECT(aar_net_name(s, AAR_NAME_PEER, &addr), AAR_E_NOTCONN);
        EXPECT(aar_net_name(s, 2, &addr), AAR_E_INVAL);
        close_socket(s);
    }
    if (!open_pair(t, &p, 0))
        return;
    if (OK(aar_net_name(p.client, AAR_NAME_PEER, &addr)))
        CHECK(memcmp(&addr, &p.local, sizeof addr) == 0);
    if (OK(aar_net_name(p.server, AAR_NAME_LOCAL, &addr)))
        CHECK(memcmp(&addr, &p.local, sizeof addr) == 0);
    if (OK(aar_net_name(p.server, AAR_NAME_PEER, &addr)))
        CHECK(memcmp(&addr, &p.remote, sizeof addr) == 0);
    close_pair(&p);
}

static void test_options(struct conf_test *t)
{
    static const uint32_t bools[] = { AAR_SO_REUSEADDR, AAR_SO_KEEPALIVE, AAR_TCP_NODELAY };
    static const uint32_t timeouts[] = { AAR_SO_RCVTIMEO_MS, AAR_SO_SNDTIMEO_MS };
    static const uint32_t buffers[] = { AAR_SO_RCVBUF, AAR_SO_SNDBUF };
    int s = open_socket(t, AAR_SOCK_STREAM, 0);
    int d = open_socket(t, AAR_SOCK_DGRAM, 0);
    uint32_t i, value;

    if (s >= 0) {
        for (i = 0; i < sizeof bools / sizeof bools[0]; i++) {
            int rc;

            OK(aar_net_set_option(s, bools[i], 1));
            get_option(t, s, bools[i], 1);
            rc = aar_net_set_option(s, bools[i], 0);
            if (bools[i] == AAR_TCP_NODELAY && rc == AAR_E_NOSYS)
                get_option(t, s, AAR_TCP_NODELAY, 1);
            else if (expect(t, rc, AAR_OK, "aar_net_set_option"))
                get_option(t, s, bools[i], 0);
        }
        for (i = 0; i < sizeof timeouts / sizeof timeouts[0]; i++) {
            get_option(t, s, timeouts[i], 0);
            OK(aar_net_set_option(s, timeouts[i], 250));
            get_option(t, s, timeouts[i], 250);
            OK(aar_net_set_option(s, timeouts[i], 0));
            get_option(t, s, timeouts[i], 0);
        }
        for (i = 0; i < sizeof buffers / sizeof buffers[0]; i++) {
            value = 0;
            OK(aar_net_set_option(s, buffers[i], 32768));
            if (OK(aar_net_get_option(s, buffers[i], &value)))
                CHECK(value > 0);
        }
        get_option(t, s, AAR_SO_ERROR, 0);
    }
    if (d >= 0) {
        OK(aar_net_set_option(d, AAR_SO_BROADCAST, 1));
        get_option(t, d, AAR_SO_BROADCAST, 1);
        OK(aar_net_set_option(d, AAR_SO_BROADCAST, 0));
        get_option(t, d, AAR_SO_BROADCAST, 0);
    }
    close_socket(s);
    close_socket(d);
}

static void test_options_invalid(struct conf_test *t)
{
    int s = open_socket(t, AAR_SOCK_STREAM, 0);
    uint32_t value;

    if (s < 0)
        return;
    EXPECT(aar_net_set_option(s, 99, 1), AAR_E_INVAL);
    EXPECT(aar_net_get_option(s, 99, &value), AAR_E_INVAL);
    EXPECT(aar_net_set_option(s, AAR_SO_ERROR, 0), AAR_E_INVAL);
    EXPECT(aar_net_set_option(s, AAR_SO_NREAD, 0), AAR_E_INVAL);
    close_socket(s);
}

static int datagram_send(struct conf_test *t, int s, const char *buf, uint32_t len,
                         const aar_sockaddr *to)
{
    uint32_t n;

    return OK(aar_net_send(s, buf, len, 0, to, &n)) && CHECK(n == len);
}

static void test_udp(struct conf_test *t)
{
    aar_sockaddr first, second, from;
    int a = endpoint(t, AAR_SOCK_DGRAM, 0, &first);
    int b = endpoint(t, AAR_SOCK_DGRAM, 0, &second);
    uint32_t n;

    if (a >= 0 && b >= 0 && datagram_send(t, a, "abcdef", 6, &second) &&
        datagram_send(t, a, "1234", 4, &second)) {
        if (OK(aar_net_recv(b, received, 3, AAR_NETF_PEEK, &from, &n)))
            CHECK(n == 3 && memcmp(received, "abc", 3) == 0);
        if (OK(aar_net_recv(b, received, 3, 0, &from, &n)) &&
            CHECK(n == 3 && memcmp(received, "abc", 3) == 0) &&
            CHECK(memcmp(&from, &first, sizeof from) == 0)) {
            if (OK(aar_net_recv(b, received, 8, 0, NULL, &n)))
                CHECK(n == 4 && memcmp(received, "1234", 4) == 0);
            EXPECT(aar_net_recv(b, received, 8, AAR_NETF_DONTWAIT, NULL, &n), AAR_E_AGAIN);
            if (datagram_send(t, b, "y", 1, &from) && OK(aar_net_recv(a, received, 1, 0, NULL, &n)))
                CHECK(n == 1 && received[0] == 'y');
        }
    }
    close_socket(a);
    close_socket(b);
}

static void test_udp_connect(struct conf_test *t)
{
    aar_sockaddr local, peer;
    int a = endpoint(t, AAR_SOCK_DGRAM, 0, &local);
    int b = open_socket(t, AAR_SOCK_DGRAM, AAR_SOCKF_NONBLOCK);
    uint32_t n;

    if (a >= 0 && b >= 0 && OK(aar_net_connect(b, &local))) {
        if (OK(aar_net_name(b, AAR_NAME_PEER, &peer)))
            CHECK(memcmp(&peer, &local, sizeof peer) == 0);
        if (datagram_send(t, b, "x", 1, NULL) && OK(aar_net_recv(a, received, 1, 0, NULL, &n)))
            CHECK(n == 1 && received[0] == 'x');
    }
    close_socket(a);
    close_socket(b);
}

static void test_udp_oversize(struct conf_test *t)
{
    aar_sockaddr local;
    int a = endpoint(t, AAR_SOCK_DGRAM, 0, &local);
    uint32_t n;

    if (a >= 0) {
        EXPECT(aar_net_send(a, data, sizeof data, 0, &local, &n), AAR_E_NOSPC);
        close_socket(a);
    }
}

static void test_poll_ready(struct conf_test *t)
{
    struct stream_pair p;
    int client;
    uint32_t n;

    if (!open_pair(t, &p, 0))
        return;
    CHECK(poll_one(t, p.client, AAR_POLL_IN | AAR_POLL_OUT, 0) == AAR_POLL_OUT);
    CHECK(poll_one(t, p.client, AAR_POLL_IN, 0) == 0);
    CHECK(poll_one(t, p.listener, AAR_POLL_IN, 0) == 0);
    client = open_socket(t, AAR_SOCK_STREAM, 0);
    if (client >= 0 && OK(aar_net_set_option(client, AAR_SO_SNDTIMEO_MS, WATCHDOG_MS)) &&
        OK(aar_net_connect(client, &p.local)) && send_all(t, p.server, "x", 1) &&
        wait_in(t, p.client) && wait_in(t, p.listener)) {
        aar_pollfd f[] = { {p.server, AAR_POLL_IN, UINT16_MAX},
                           {p.client, AAR_POLL_IN, UINT16_MAX},
                           {p.listener, AAR_POLL_IN, UINT16_MAX} };

        CHECK(poll_one(t, p.client, 0, 0) == 0);
        if (OK(aar_net_poll(f, 3, 0, &n))) {
            CHECK(n == 2);
            CHECK(f[0].revents == 0 && f[1].revents == AAR_POLL_IN && f[2].revents == AAR_POLL_IN);
        }
    }
    close_socket(client);
    close_pair(&p);
}

static void test_poll_special(struct conf_test *t)
{
    char path[] = "conf-net-a.tmp";
    int fd = scratch_open(t, path);
    int d = open_socket(t, AAR_SOCK_DGRAM, 0);
    int closed = open_socket(t, AAR_SOCK_DGRAM, 0);
    uint32_t n = UINT32_MAX;
    uint64_t start = aar_time_us();

    if (OK(aar_net_poll(NULL, 0, 100000, &n))) {
        CHECK(n == 0);
        check_wait(t, start, 80, 2000);
    }
    if (d >= 0) {
        start = aar_time_us();
        CHECK(poll_one(t, d, AAR_POLL_IN, 0) == 0);
        check_wait(t, start, 0, 1000);
        start = aar_time_us();
        CHECK(poll_one(t, d, AAR_POLL_IN, 100000) == 0);
        check_wait(t, start, 80, 2000);
    }
    if (closed >= 0 && OK(aar_net_close(closed)) && fd >= AAR_FD_BASE) {
        aar_pollfd f[] = { {-1, AAR_POLL_IN, UINT16_MAX},
                           {closed, 0, UINT16_MAX}, {fd, 0, UINT16_MAX} };

        if (OK(aar_net_poll(f, 3, 0, &n))) {
            CHECK(n == 2);
            CHECK(f[0].revents == 0 && f[1].revents == AAR_POLL_NVAL && f[2].revents == AAR_POLL_NVAL);
        }
    }
    close_socket(d);
    scratch_close(t, fd, path);
}

static void test_poll_invalid(struct conf_test *t)
{
    aar_pollfd f[AAR_NET_POLL_MAX + 1u];
    uint32_t i, n;
    int s = open_socket(t, AAR_SOCK_DGRAM, 0);

    if (s >= 0) {
        f[0] = (aar_pollfd){ s, AAR_POLL_IN | AAR_POLL_HUP, 0 };
        EXPECT(aar_net_poll(f, 1, 0, &n), AAR_E_INVAL);
        close_socket(s);
    }
    for (i = 0; i < AAR_NET_POLL_MAX + 1u; i++)
        f[i] = (aar_pollfd){ -1, 0, UINT16_MAX };
    if (OK(aar_net_poll(f, AAR_NET_POLL_MAX, 0, &n)))
        CHECK(n == 0);
    EXPECT(aar_net_poll(f, AAR_NET_POLL_MAX + 1u, 0, &n), AAR_E_INVAL);
}

static void test_hup(struct conf_test *t)
{
    struct stream_pair p;
    uint32_t n = UINT32_MAX;

    if (!open_pair(t, &p, 0))
        return;
    OK(aar_net_close(p.client));
    p.client = -1;
    if (wait_in(t, p.server) && OK(aar_net_recv(p.server, received, 1, 0, NULL, &n)))
        CHECK(n == 0);
    CHECK(poll_one(t, p.server, 0, WATCHDOG_MS * 1000u) & AAR_POLL_HUP);
    close_pair(&p);
}

static void test_rcvtimeo(struct conf_test *t)
{
    struct stream_pair p;
    uint64_t start;
    uint32_t n;

    if (!open_pair(t, &p, 0))
        return;
    OK(aar_net_set_option(p.server, AAR_SO_RCVTIMEO_MS, TIMEOUT_MS));
    start = aar_time_us();
    EXPECT(aar_net_recv(p.server, received, 1, 0, NULL, &n), AAR_E_AGAIN);
    check_wait(t, start, 100, 2000);
    OK(aar_net_set_option(p.listener, AAR_SO_RCVTIMEO_MS, TIMEOUT_MS));
    start = aar_time_us();
    EXPECT(aar_net_accept(p.listener, NULL), AAR_E_AGAIN);
    check_wait(t, start, 100, 2000);
    close_pair(&p);
}

static void test_sndtimeo(struct conf_test *t)
{
    backpressure(t, 1);
}

static void test_refused(struct conf_test *t)
{
    aar_sockaddr local;
    int bound = open_socket(t, AAR_SOCK_STREAM, 0);
    int s = open_socket(t, AAR_SOCK_STREAM, 0);
    int async = open_socket(t, AAR_SOCK_STREAM, AAR_SOCKF_NONBLOCK);

    /* Keep this port reserved, but never listen on it. */
    if (bound >= 0 && OK(aar_net_bind(bound, &loopback)) &&
        OK(aar_net_name(bound, AAR_NAME_LOCAL, &local))) {
        if (s >= 0 && OK(aar_net_set_option(s, AAR_SO_SNDTIMEO_MS, WATCHDOG_MS)))
            EXPECT(aar_net_connect(s, &local), AAR_E_CONNREFUSED);
        if (async >= 0) {
            int rc = aar_net_connect(async, &local);

            if (rc == AAR_E_INPROGRESS) {
                uint16_t events = poll_one(t, async, AAR_POLL_OUT, WATCHDOG_MS * 1000u);

                CHECK((events & (AAR_POLL_OUT | AAR_POLL_ERR)) == (AAR_POLL_OUT | AAR_POLL_ERR));
                get_option(t, async, AAR_SO_ERROR, (uint32_t)AAR_E_CONNREFUSED);
                get_option(t, async, AAR_SO_ERROR, 0);
            } else {
                expect(t, rc, AAR_E_CONNREFUSED, "non-blocking connect to an unlistened port");
            }
        }
    }
    close_socket(bound);
    close_socket(s);
    close_socket(async);
}

static void test_reset(struct conf_test *t)
{
    struct stream_pair p;
    uint32_t n, i;
    int rc = AAR_OK;

    if (!open_pair(t, &p, 0))
        return;
    OK(aar_net_close(p.server));
    p.server = -1;
    for (i = 0; i < 50; i++) {
        rc = aar_net_send(p.client, "x", 1, 0, NULL, &n);
        if (rc != AAR_OK)
            break;
        aar_sleep_us(20000);
    }
    expect(t, rc, AAR_E_CONNRESET, "send after peer close");
    close_pair(&p);
}

static void test_numeric(struct conf_test *t)
{
    static const uint32_t families[] = {0, AAR_AF_INET};
    aar_sockaddr addr;
    uint32_t n, i;

    for (i = 0; i < 2; i++) {
        if (OK(aar_net_resolve("127.0.0.1", families[i], &addr, 1, &n)))
            CHECK(n == 1 && is_loopback(&addr) && addr.port == 0);
    }
}

static int is_loop6(const aar_sockaddr *addr)
{
    static const aar_sockaddr ipv6 = { .family = AAR_AF_INET6, .addr = {[15] = 1} };

    return memcmp(addr, &ipv6, sizeof ipv6) == 0;
}

static void test_localhost(struct conf_test *t)
{
    static const uint32_t families[] = {0, AAR_AF_INET};
    aar_sockaddr out[AAR_NET_RESOLVE_MAX];
    uint32_t n, i, j;

    for (i = 0; i < 2; i++) {
        int loop = 0;

        if (!OK(aar_net_resolve("localhost", families[i], out, AAR_NET_RESOLVE_MAX, &n)) ||
            !CHECK(n > 0 && n <= AAR_NET_RESOLVE_MAX))
            continue;
        for (j = 0; j < n; j++) {
            CHECK(out[j].family == AAR_AF_INET || (!families[i] && out[j].family == AAR_AF_INET6));
            CHECK(out[j].port == 0);
            loop |= (out[j].family == AAR_AF_INET && out[j].addr[0] == 127) || is_loop6(&out[j]);
        }
        CHECK(loop);
    }
    if (OK(aar_net_resolve("localhost", 0, out, 1, &n)))
        CHECK(n == 1);
}

static void test_nohost(struct conf_test *t)
{
    aar_sockaddr addr;
    uint32_t n;
    int rc = aar_net_resolve("nonexistent.invalid", 0, &addr, 1, &n);

    if (rc == AAR_E_TIMEDOUT)
        conf_buf_str(&t->note, "resolver returned AAR_E_TIMEDOUT instead of a negative answer");
    else
        expect(t, rc, AAR_E_NOHOST, "resolve nonexistent.invalid");
}

static void test_resolve_limits(struct conf_test *t)
{
    char host[AAR_NET_HOST_MAX + 2u];
    aar_sockaddr out[AAR_NET_RESOLVE_MAX + 1u];
    uint32_t n;

    memset(host, 'a', sizeof host - 1);
    host[sizeof host - 1] = '\0';
    EXPECT(aar_net_resolve(host, 0, out, 1, &n), AAR_E_INVAL);
    EXPECT(aar_net_resolve("", 0, out, 1, &n), AAR_E_INVAL);
    EXPECT(aar_net_resolve("127.0.0.1", 0, out, 0, &n), AAR_E_INVAL);
    EXPECT(aar_net_resolve("127.0.0.1", 0, out, AAR_NET_RESOLVE_MAX + 1u, &n), AAR_E_INVAL);
    EXPECT(aar_net_resolve("127.0.0.1", 99, out, 1, &n), AAR_E_INVAL);
}

static void test_ipv6(struct conf_test *t)
{
    int s = aar_net_socket(AAR_AF_INET6, AAR_SOCK_STREAM, 0);
    int d = aar_net_socket(AAR_AF_INET6, AAR_SOCK_DGRAM, 0);
    aar_sockaddr addr;
    uint32_t n;
    int rc = aar_net_resolve("::1", AAR_AF_INET6, &addr, 1, &n);

    CHECK(s >= AAR_FD_BASE || s == AAR_E_NOSYS);
    CHECK(d >= AAR_FD_BASE || d == AAR_E_NOSYS);
    CHECK(rc == AAR_E_NOSYS || (rc == AAR_OK && n == 1 && is_loop6(&addr)));
    close_socket(s);
    close_socket(d);
}

static void test_capacity(struct conf_test *t)
{
    int ids[AAR_MIN_SOCKETS];
    uint32_t n = 0, i;

    while (n < AAR_MIN_SOCKETS) {
        int id = open_socket(t, AAR_SOCK_DGRAM, 0);

        if (id < 0)
            break;
        for (i = 0; i < n; i++)
            CHECK(ids[i] != id);
        ids[n++] = id;
    }
    while (n)
        close_socket(ids[--n]);
}

static void test_long_wait(struct conf_test *t)
{
    uint32_t n = UINT32_MAX;
    uint64_t start = aar_time_us();

    if (OK(aar_net_poll(NULL, 0, 35000000u, &n))) {
        CHECK(n == 0);
        check_wait(t, start, 34000, 60000);
    }
}

/* All modes but main are judged by the client through the exit code. */
static int run_policy(void)
{
    aar_sockaddr addr;
    uint32_t n;
    int rc = aar_net_socket(AAR_AF_INET, AAR_SOCK_STREAM, 0);

    close_socket(rc);
    if (rc == AAR_E_ACCES)
        rc = aar_net_resolve("127.0.0.1", 0, &addr, 1, &n);
    if (rc == AAR_E_ACCES)
        rc = aar_net_poll(NULL, 0, 0, &n);
    return rc == AAR_E_ACCES ? CONF_NET_OK : rc >= 0 ? CONF_NET_POLICY_SERVED : CONF_NET_POLICY_CODE;
}

static int run_stop(struct conf_test *t, const char *variant)
{
    struct stream_pair p;
    uint32_t n;
    uint64_t start, elapsed;
    int accept = strcmp(variant, CONF_NET_VARIANT_STOP_ACCEPT) == 0;
    int rc;

    if (!open_pair(t, &p, 0))
        return CONF_NET_SETUP;
    rc = aar_net_set_option(accept ? p.listener : p.server, AAR_SO_RCVTIMEO_MS, 0);
    if (rc != AAR_OK) {
        close_pair(&p);
        return CONF_NET_SETUP;
    }
    start = aar_time_us();
    if (conf_peer_send(CONF_NET_PARKED) != AAR_OK) {
        close_pair(&p);
        return CONF_NET_STOP_PEER;
    }
    if (accept) {
        rc = aar_net_accept(p.listener, NULL);
    } else if (strcmp(variant, CONF_NET_VARIANT_STOP_POLL) == 0) {
        aar_pollfd f = { p.server, AAR_POLL_IN, 0 };

        rc = aar_net_poll(&f, 1, AAR_NET_WAIT_FOREVER, &n);
    } else {
        rc = aar_net_recv(p.server, received, 1, 0, NULL, &n);
    }
    elapsed = (aar_time_us() - start) / 1000u;
    /* Stop may also refuse explicit closes; the claim owns cleanup. */
    if (elapsed < CONF_NET_STOP_MIN_MS)
        return CONF_NET_STOP_RETURNED;
    if (rc != AAR_E_IO)
        return CONF_NET_STOP_CODE;
    if (elapsed > CONF_NET_STOP_MAX_MS)
        return CONF_NET_STOP_LATE;
    return CONF_NET_OK;
}

static int run_leak(struct conf_test *t)
{
    aar_sockaddr tcp, udp;
    uint8_t msg[AAR_MSG_BYTES] = CONF_NET_PORT;

    if (endpoint(t, AAR_SOCK_STREAM, 0, &tcp) < 0 || endpoint(t, AAR_SOCK_DGRAM, 0, &udp) < 0)
        return CONF_NET_SETUP;
    msg[16] = (uint8_t)tcp.port;
    msg[17] = (uint8_t)(tcp.port >> 8);
    msg[20] = (uint8_t)udp.port;
    msg[21] = (uint8_t)(udp.port >> 8);
    return aar_msg_send(msg) == AAR_OK ? CONF_NET_OK : CONF_NET_STOP_PEER;
}

static int run_rebind(struct conf_test *t, int argc, char **argv)
{
    aar_sockaddr addr = loopback;
    uint32_t tcp, udp;
    int s, d, rc;

    if (!conf_arg_u32(argc, argv, CONF_NET_ARG_TCP, &tcp) ||
        !conf_arg_u32(argc, argv, CONF_NET_ARG_UDP, &udp) ||
        tcp == 0 || tcp > UINT16_MAX || udp == 0 || udp > UINT16_MAX)
        return CONF_NET_SETUP;
    s = open_socket(t, AAR_SOCK_STREAM, 0);
    d = open_socket(t, AAR_SOCK_DGRAM, 0);
    if (s < 0 || d < 0)
        return CONF_NET_SETUP;
    addr.port = (uint16_t)tcp;
    rc = aar_net_bind(s, &addr);
    if (rc == AAR_OK) {
        addr.port = (uint16_t)udp;
        rc = aar_net_bind(d, &addr);
    }
    close_socket(s);
    close_socket(d);
    return rc == AAR_OK ? CONF_NET_OK : rc == AAR_E_ADDRINUSE ? CONF_NET_LEAK_INUSE : CONF_NET_LEAK_BIND;
}

static const struct {
    const char *id;
    void (*fn)(struct conf_test *t);
    int peer;
} tests[] = {
    {"C-NET.1", test_socket, 0},
    {"C-NET.2", test_close, 0},
    {"C-NET.3", test_ids, 0},
    {"C-NET.4", test_bind, 0},
    {"C-NET.5", test_bind_errors, 0},
    {"C-NET.6", test_connect, 0},
    {"C-NET.7", test_connect_nonblock, 0},
    {"C-NET.8", test_nonblock, 0},
    {"C-NET.9", test_dontwait, 0},
    {"C-NET.10", test_stream, 0},
    {"C-NET.11", test_backpressure, 0},
    {"C-NET.12", test_eof, 0},
    {"C-NET.13", test_peek, 0},
    {"C-NET.14", test_shutdown, 0},
    {"C-NET.15", test_names, 0},
    {"C-NET.16", test_options, 0},
    {"C-NET.17", test_options_invalid, 0},
    {"C-NET.18", test_udp, 0},
    {"C-NET.19", test_udp_connect, 0},
    {"C-NET.20", test_udp_oversize, 0},
    {"C-NET.21", test_poll_ready, 0},
    {"C-NET.22", test_poll_special, 0},
    {"C-NET.23", test_poll_invalid, 0},
    {"C-NET.24", test_hup, 0},
    {"C-NET.25", test_rcvtimeo, 0},
    {"C-NET.26", test_sndtimeo, 0},
    {"C-NET.27", test_refused, 0},
    {"C-NET.28", test_reset, 0},
    {"C-NET.29", test_numeric, 0},
    {"C-NET.30", test_localhost, 0},
    {"C-NET.31", test_nohost, 0},
    {"C-NET.32", test_resolve_limits, 0},
    {"C-NET.33", test_ipv6, 0},
    {"C-NET.34", test_capacity, 0},
    {"C-NET.35", test_long_wait, 1},
};

int aar_main(int argc, char **argv)
{
    aar_info info = { .size = sizeof info };
    const char *variant = conf_arg(argc, argv, "conf:variant");
    struct conf_test test;
    uint32_t i;
    int have_peer = conf_have_peer(argc, argv);
    int have_info = aar_get_info(&info) == AAR_OK;

    if (variant && strcmp(variant, CONF_NET_VARIANT_MAIN) != 0) {
        if (!have_info || !(info.groups & AAR_GROUP_NET))
            return CONF_NET_NO_GROUP;
        conf_begin(&test, variant);
        if (strcmp(variant, CONF_NET_VARIANT_POLICY) == 0)
            return run_policy();
        if (strcmp(variant, CONF_NET_VARIANT_LEAK) == 0)
            return run_leak(&test);
        if (strcmp(variant, CONF_NET_VARIANT_LEAK2) == 0)
            return run_rebind(&test, argc, argv);
        if (strcmp(variant, CONF_NET_VARIANT_STOP_RECV) == 0 ||
            strcmp(variant, CONF_NET_VARIANT_STOP_ACCEPT) == 0 ||
            strcmp(variant, CONF_NET_VARIANT_STOP_POLL) == 0)
            return run_stop(&test, variant);
        return CONF_NET_BAD_VARIANT;
    }
    for (i = 0; i < sizeof tests / sizeof tests[0]; i++) {
        if (!have_info) {
            conf_fail(tests[i].id, "aar_get_info failed");
        } else if (!(info.groups & AAR_GROUP_NET)) {
            conf_skip(tests[i].id, "host: AAR_GROUP_NET is not declared");
        } else if (tests[i].peer && !have_peer) {
            conf_skip(tests[i].id, "host: the 35 second wait runs with the Amiga runner");
        } else {
            conf_begin(&test, tests[i].id);
            tests[i].fn(&test);
            conf_end(&test);
        }
    }
    return conf_finish("C-NET");
}
