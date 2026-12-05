/*
 * Unit checks for the network group of the host runner. Includes net.c
 * directly, over real loopback sockets, and replaces the host seams: the
 * options, the clock, the pump and the stop request.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "../src/net.c"

#include <stdio.h>
#include <SDL_timer.h>

static struct host_options options;
static int stop_flag;
static int stop_at_pump;   /* stop once this many pumps have run; 0: never */
static int pumps;
static aar_api api;
static uint64_t clock_origin;

struct host_options *host_options(void)
{
    return &options;
}

uint64_t host_time_us(void)
{
    return (SDL_GetPerformanceCounter() - clock_origin) * 1000000ull /
           SDL_GetPerformanceFrequency();
}

int host_stop_requested(void)
{
    return stop_flag || (stop_at_pump != 0 && pumps >= stop_at_pump);
}

void host_pump(void)
{
    pumps++;
}

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            fprintf(stderr, "net_unit: %s:%d: %s\n", __FILE__, __LINE__,     \
                    #cond);                                                  \
            exit(1);                                                         \
        }                                                                    \
    } while (0)

#define CHECK_RC(call, want)                                                 \
    do {                                                                     \
        int rc_ = (call);                                                    \
        if (rc_ != (want)) {                                                 \
            fprintf(stderr, "net_unit: %s:%d: %s = %d, want %d\n", __FILE__, \
                    __LINE__, #call, rc_, (int)(want));                      \
            exit(1);                                                         \
        }                                                                    \
    } while (0)

static void make_addr4(aar_sockaddr *a, uint16_t port)
{
    memset(a, 0, sizeof *a);
    a->family = AAR_AF_INET;
    a->port = port;
    a->addr[0] = 127;
    a->addr[3] = 1;
}

static uint64_t now_us(void)
{
    return host_time_us();
}

/* A socket bound to 127.0.0.1 and a free port; *port is the port. */
static int bound_socket(uint32_t type, uint32_t flags, uint16_t *port)
{
    aar_sockaddr a;
    int s = api.net_socket(AAR_AF_INET, type, flags);

    CHECK(s >= HOST_SOCK_BASE);
    make_addr4(&a, 0);
    CHECK_RC(api.net_bind(s, &a), AAR_OK);
    CHECK_RC(api.net_name(s, AAR_NAME_LOCAL, &a), AAR_OK);
    CHECK(a.family == AAR_AF_INET && a.port != 0);
    CHECK(a.addr[0] == 127 && a.addr[3] == 1);
    *port = a.port;
    return s;
}

static uint32_t option(int s, uint32_t o)
{
    uint32_t v = 0xdeadbeefu;

    CHECK_RC(api.net_get_option(s, o, &v), AAR_OK);
    return v;
}

/* A listening non-blocking socket and a connected pair (client blocking,
 * server side as accepted). */
static void tcp_pair(int *listener, int *client, int *server, uint16_t *port)
{
    aar_sockaddr a;
    aar_sockaddr peer;
    aar_sockaddr local;

    *listener = bound_socket(AAR_SOCK_STREAM, 0, port);
    CHECK_RC(api.net_listen(*listener, 4), AAR_OK);
    *client = api.net_socket(AAR_AF_INET, AAR_SOCK_STREAM, 0);
    CHECK(*client >= HOST_SOCK_BASE);
    make_addr4(&a, *port);
    CHECK_RC(api.net_connect(*client, &a), AAR_OK);
    *server = api.net_accept(*listener, &peer);
    CHECK(*server >= HOST_SOCK_BASE && *server != *client &&
          *server != *listener);
    CHECK_RC(api.net_name(*client, AAR_NAME_LOCAL, &local), AAR_OK);
    CHECK(peer.family == AAR_AF_INET && peer.port == local.port &&
          memcmp(peer.addr, local.addr, 4) == 0);
    CHECK(option(*server, AAR_SO_NONBLOCK) == 0);
}

static void test_policy_off(void)
{
    aar_sockaddr a;
    aar_pollfd pf = { HOST_SOCK_BASE, AAR_POLL_IN, 0 };
    uint32_t n = 0;
    uint32_t v = 0;
    char buf[4];

    options.net = 0;
    make_addr4(&a, 1);
    CHECK_RC(api.net_socket(AAR_AF_INET, AAR_SOCK_STREAM, 0), AAR_E_ACCES);
    CHECK_RC(api.net_close(HOST_SOCK_BASE), AAR_E_ACCES);
    CHECK_RC(api.net_connect(HOST_SOCK_BASE, &a), AAR_E_ACCES);
    CHECK_RC(api.net_bind(HOST_SOCK_BASE, &a), AAR_E_ACCES);
    CHECK_RC(api.net_listen(HOST_SOCK_BASE, 1), AAR_E_ACCES);
    CHECK_RC(api.net_accept(HOST_SOCK_BASE, NULL), AAR_E_ACCES);
    CHECK_RC(api.net_send(HOST_SOCK_BASE, "x", 1, 0, NULL, &n), AAR_E_ACCES);
    CHECK_RC(api.net_recv(HOST_SOCK_BASE, buf, 4, 0, NULL, &n), AAR_E_ACCES);
    CHECK_RC(api.net_shutdown(HOST_SOCK_BASE, AAR_SHUT_RDWR), AAR_E_ACCES);
    CHECK_RC(api.net_name(HOST_SOCK_BASE, AAR_NAME_LOCAL, &a), AAR_E_ACCES);
    CHECK_RC(api.net_set_option(HOST_SOCK_BASE, AAR_SO_NONBLOCK, 1), AAR_E_ACCES);
    CHECK_RC(api.net_get_option(HOST_SOCK_BASE, AAR_SO_NONBLOCK, &v), AAR_E_ACCES);
    CHECK_RC(api.net_poll(&pf, 1, 0, &n), AAR_E_ACCES);
    CHECK_RC(api.net_resolve("127.0.0.1", 0, &a, 1, &n), AAR_E_ACCES);
    options.net = 1;
}

static void test_socket_args_and_ids(void)
{
    int ids[HOST_SOCK_COUNT];
    int i;
    int extra;

    CHECK_RC(api.net_socket(0, AAR_SOCK_STREAM, 0), AAR_E_INVAL);
    CHECK_RC(api.net_socket(AAR_AF_INET, 0, 0), AAR_E_INVAL);
    CHECK_RC(api.net_socket(AAR_AF_INET, 3, 0), AAR_E_INVAL);
    CHECK_RC(api.net_socket(AAR_AF_INET, AAR_SOCK_STREAM, 2), AAR_E_INVAL);
    /* The ids sit above the file ids, in AAR_FD_BASE.. */
    for (i = 0; i < HOST_SOCK_COUNT; i++) {
        ids[i] = api.net_socket(AAR_AF_INET, i & 1 ? AAR_SOCK_DGRAM : AAR_SOCK_STREAM,
                                i == 2 ? AAR_SOCKF_NONBLOCK : 0);
        CHECK(ids[i] >= AAR_FD_BASE + (int)AAR_MIN_FILES && ids[i] < 64);
        CHECK(option(ids[i], AAR_SO_NONBLOCK) == (i == 2 ? 1u : 0u));
    }
    CHECK_RC(api.net_socket(AAR_AF_INET, AAR_SOCK_STREAM, 0), AAR_E_NOMEM);
    CHECK_RC(api.net_close(ids[5]), AAR_OK);
    CHECK_RC(api.net_close(ids[5]), AAR_E_BADF);
    extra = api.net_socket(AAR_AF_INET, AAR_SOCK_STREAM, 0);
    CHECK(extra == ids[5]);
    for (i = 0; i < HOST_SOCK_COUNT; i++)
        CHECK_RC(api.net_close(ids[i]), AAR_OK);
}

static void test_badf(void)
{
    static const int bad[] = { -1, 0, 1, 2, AAR_FD_BASE, AAR_FD_BASE + 5,
                               HOST_SOCK_BASE - 1, HOST_SOCK_BASE,
                               HOST_SOCK_BASE + HOST_SOCK_COUNT, 1000 };
    aar_sockaddr a;
    uint32_t n = 0;
    uint32_t v = 0;
    char buf[4];
    size_t i;

    make_addr4(&a, 1);
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        int s = bad[i];

        CHECK_RC(api.net_close(s), AAR_E_BADF);
        CHECK_RC(api.net_connect(s, &a), AAR_E_BADF);
        CHECK_RC(api.net_bind(s, &a), AAR_E_BADF);
        CHECK_RC(api.net_listen(s, 1), AAR_E_BADF);
        CHECK_RC(api.net_accept(s, NULL), AAR_E_BADF);
        CHECK_RC(api.net_send(s, "x", 1, 0, NULL, &n), AAR_E_BADF);
        CHECK_RC(api.net_recv(s, buf, 4, 0, NULL, &n), AAR_E_BADF);
        CHECK_RC(api.net_shutdown(s, AAR_SHUT_RDWR), AAR_E_BADF);
        CHECK_RC(api.net_name(s, AAR_NAME_LOCAL, &a), AAR_E_BADF);
        CHECK_RC(api.net_set_option(s, AAR_SO_NONBLOCK, 1), AAR_E_BADF);
        CHECK_RC(api.net_get_option(s, AAR_SO_NONBLOCK, &v), AAR_E_BADF);
    }
}

static void test_tcp_blocking(void)
{
    int l, c, s;
    uint16_t port;
    char buf[64];
    uint32_t n = 0;
    aar_sockaddr a, from;
    uint64_t t0;

    tcp_pair(&l, &c, &s, &port);
    make_addr4(&a, port);
    CHECK_RC(api.net_connect(c, &a), AAR_E_ISCONN);
    CHECK_RC(api.net_name(c, AAR_NAME_PEER, &from), AAR_OK);
    CHECK(from.port == port);

    CHECK_RC(api.net_send(c, "hello", 5, 0, NULL, &n), AAR_OK);
    CHECK(n == 5);
    CHECK_RC(api.net_send(c, "", 0, 0, NULL, &n), AAR_OK);
    CHECK(n == 0);
    CHECK_RC(api.net_send(c, "x", 1, 0, &a, &n), AAR_E_ISCONN);
    /* Blocking recv: the bytes are there, so it returns at once. */
    memset(&from, 0xff, sizeof from);
    CHECK_RC(api.net_recv(s, buf, sizeof buf, AAR_NETF_PEEK, &from, &n), AAR_OK);
    CHECK(n == 5 && memcmp(buf, "hello", 5) == 0);
    CHECK(from.family == AAR_AF_INET && from.port != 0);
    CHECK(option(s, AAR_SO_NREAD) == 5);
    CHECK_RC(api.net_recv(s, buf, 2, 0, NULL, &n), AAR_OK);
    CHECK(n == 2 && memcmp(buf, "he", 2) == 0);
    CHECK_RC(api.net_recv(s, buf, sizeof buf, 0, NULL, &n), AAR_OK);
    CHECK(n == 3 && memcmp(buf, "llo", 3) == 0);

    /* DONTWAIT and a non-blocking socket do not park. */
    CHECK_RC(api.net_recv(s, buf, sizeof buf, AAR_NETF_DONTWAIT, NULL, &n), AAR_E_AGAIN);
    CHECK_RC(api.net_set_option(s, AAR_SO_NONBLOCK, 1), AAR_OK);
    CHECK_RC(api.net_recv(s, buf, sizeof buf, 0, NULL, &n), AAR_E_AGAIN);
    CHECK_RC(api.net_set_option(s, AAR_SO_NONBLOCK, 0), AAR_OK);

    /* A receive timeout ends a parked recv with AGAIN. */
    CHECK_RC(api.net_set_option(s, AAR_SO_RCVTIMEO_MS, 60), AAR_OK);
    CHECK(option(s, AAR_SO_RCVTIMEO_MS) == 60);
    t0 = now_us();
    CHECK_RC(api.net_recv(s, buf, sizeof buf, 0, NULL, &n), AAR_E_AGAIN);
    CHECK(now_us() - t0 >= 50000u);
    CHECK(now_us() - t0 < 2000000u);
    CHECK(n == 0);
    CHECK_RC(api.net_set_option(s, AAR_SO_RCVTIMEO_MS, 0), AAR_OK);

    /* Orderly close reports both EOF and HUP. */
    CHECK_RC(api.net_close(c), AAR_OK);
    {
        aar_pollfd pf = { s, AAR_POLL_IN, 0 };
        uint32_t ready = 0;

        CHECK_RC(api.net_poll(&pf, 1, 500000, &ready), AAR_OK);
        CHECK(ready == 1 && (pf.revents & AAR_POLL_IN) && (pf.revents & AAR_POLL_HUP));
    }
    CHECK_RC(api.net_recv(s, buf, sizeof buf, 0, NULL, &n), AAR_OK);
    CHECK(n == 0);
    CHECK_RC(api.net_recv(s, buf, 0, 0, NULL, &n), AAR_OK);
    CHECK_RC(api.net_close(s), AAR_OK);
    CHECK_RC(api.net_close(l), AAR_OK);
}

static void test_tcp_nonblocking_connect(void)
{
    int l, c, s, rc;
    uint16_t port;
    aar_sockaddr a;
    aar_pollfd pf;
    uint32_t ready = 0;
    uint32_t v;

    l = bound_socket(AAR_SOCK_STREAM, AAR_SOCKF_NONBLOCK, &port);
    CHECK_RC(api.net_listen(l, 4), AAR_OK);
    CHECK_RC(api.net_accept(l, &a), AAR_E_AGAIN);
    pf.id = l;
    pf.events = AAR_POLL_IN;
    pf.revents = 0;
    CHECK_RC(api.net_poll(&pf, 1, 0, &ready), AAR_OK);
    CHECK(ready == 0 && pf.revents == 0);

    c = api.net_socket(AAR_AF_INET, AAR_SOCK_STREAM, AAR_SOCKF_NONBLOCK);
    CHECK(c >= HOST_SOCK_BASE);
    make_addr4(&a, port);
    rc = api.net_connect(c, &a);
    CHECK(rc == AAR_OK || rc == AAR_E_INPROGRESS);
    pf.id = c;
    pf.events = AAR_POLL_OUT;
    pf.revents = 0;
    CHECK_RC(api.net_poll(&pf, 1, 2000000, &ready), AAR_OK);
    CHECK(ready == 1 && (pf.revents & AAR_POLL_OUT));
    CHECK(option(c, AAR_SO_ERROR) == 0);
    make_addr4(&a, port);
    CHECK_RC(api.net_connect(c, &a), AAR_E_ISCONN);

    /* The listener has a pending connection now. */
    pf.id = l;
    pf.events = AAR_POLL_IN;
    pf.revents = 0;
    CHECK_RC(api.net_poll(&pf, 1, 2000000, &ready), AAR_OK);
    CHECK(ready == 1 && pf.revents == AAR_POLL_IN);
    s = api.net_accept(l, NULL);
    CHECK(s >= HOST_SOCK_BASE);
    CHECK(option(s, AAR_SO_NONBLOCK) == 0);
    v = option(l, AAR_SO_NONBLOCK);
    CHECK(v == 1);
    CHECK_RC(api.net_close(c), AAR_OK);
    CHECK_RC(api.net_close(s), AAR_OK);
    CHECK_RC(api.net_close(l), AAR_OK);
}

static void test_connect_refused(void)
{
    uint16_t port;
    int dead = bound_socket(AAR_SOCK_STREAM, 0, &port);
    int c;
    aar_sockaddr a;
    aar_pollfd pf;
    uint32_t ready = 0;
    int rc;

    /* Keep the port reserved but don't listen on it. */
    make_addr4(&a, port);

    c = api.net_socket(AAR_AF_INET, AAR_SOCK_STREAM, 0);
    CHECK_RC(api.net_connect(c, &a), AAR_E_CONNREFUSED);
    CHECK_RC(api.net_close(c), AAR_OK);

    c = api.net_socket(AAR_AF_INET, AAR_SOCK_STREAM, AAR_SOCKF_NONBLOCK);
    rc = api.net_connect(c, &a);
    CHECK(rc == AAR_E_INPROGRESS || rc == AAR_E_CONNREFUSED);
    if (rc == AAR_E_INPROGRESS) {
        pf.id = c;
        pf.events = AAR_POLL_OUT;
        pf.revents = 0;
        CHECK_RC(api.net_poll(&pf, 1, 5000000, &ready), AAR_OK);
        CHECK(ready == 1 && (pf.revents & AAR_POLL_OUT) && (pf.revents & AAR_POLL_ERR));
        CHECK((int32_t)option(c, AAR_SO_ERROR) == AAR_E_CONNREFUSED);
        CHECK(option(c, AAR_SO_ERROR) == 0);   /* reading cleared it */
    }
    CHECK_RC(api.net_close(c), AAR_OK);
    CHECK_RC(api.net_close(dead), AAR_OK);
}

static void test_udp(void)
{
    uint16_t pa, pb;
    int a = bound_socket(AAR_SOCK_DGRAM, 0, &pa);
    int b = bound_socket(AAR_SOCK_DGRAM, AAR_SOCKF_NONBLOCK, &pb);
    aar_sockaddr to, from;
    char buf[32];
    uint32_t n = 0;
    aar_pollfd pf;
    uint32_t ready = 0;

    make_addr4(&to, pb);
    CHECK_RC(api.net_recv(b, buf, sizeof buf, 0, &from, &n), AAR_E_AGAIN);
    CHECK_RC(api.net_send(a, "0123456789", 10, 0, &to, &n), AAR_OK);
    CHECK(n == 10);
    pf.id = b;
    pf.events = AAR_POLL_IN;
    pf.revents = 0;
    CHECK_RC(api.net_poll(&pf, 1, 2000000, &ready), AAR_OK);
    CHECK(ready == 1 && pf.revents == AAR_POLL_IN);
    CHECK(option(b, AAR_SO_NREAD) == 10);
    /* Truncated to 4: the rest is discarded. */
    memset(&from, 0, sizeof from);
    CHECK_RC(api.net_recv(b, buf, 4, AAR_NETF_PEEK, &from, &n), AAR_OK);
    CHECK(n == 4 && memcmp(buf, "0123", 4) == 0 && from.port == pa);
    CHECK_RC(api.net_recv(b, buf, 4, 0, &from, &n), AAR_OK);
    CHECK(n == 4 && memcmp(buf, "0123", 4) == 0);
    CHECK(from.family == AAR_AF_INET && from.port == pa && from.addr[0] == 127);
    CHECK_RC(api.net_recv(b, buf, sizeof buf, 0, NULL, &n), AAR_E_AGAIN);

    /* A zero-length datagram is delivered and read as 0 bytes. */
    CHECK_RC(api.net_send(a, "", 0, 0, &to, &n), AAR_OK);
    pf.revents = 0;
    CHECK_RC(api.net_poll(&pf, 1, 2000000, &ready), AAR_OK);
    CHECK(ready == 1);
    CHECK_RC(api.net_recv(b, buf, sizeof buf, 0, &from, &n), AAR_OK);
    CHECK(n == 0 && from.port == pa);

    /* Unconnected send needs an address; connect sets the default peer. */
    CHECK_RC(api.net_send(a, "x", 1, 0, NULL, &n), AAR_E_NOTCONN);
    CHECK_RC(api.net_name(a, AAR_NAME_PEER, &from), AAR_E_NOTCONN);
    CHECK_RC(api.net_connect(a, &to), AAR_OK);
    CHECK_RC(api.net_name(a, AAR_NAME_PEER, &from), AAR_OK);
    CHECK(from.port == pb);
    CHECK_RC(api.net_send(a, "abc", 3, 0, NULL, &n), AAR_OK);
    CHECK(n == 3);
    pf.revents = 0;
    CHECK_RC(api.net_poll(&pf, 1, 2000000, &ready), AAR_OK);
    CHECK_RC(api.net_recv(b, buf, sizeof buf, 0, &from, &n), AAR_OK);
    CHECK(n == 3 && memcmp(buf, "abc", 3) == 0);

    /* A datagram that no stack takes. */
    {
        static char big[70000];

        CHECK_RC(api.net_send(a, big, sizeof big, 0, NULL, &n), AAR_E_NOSPC);
        CHECK(n == 0);
    }
    /* A family that does not match the socket. */
    {
        aar_sockaddr v6 = to;

        v6.family = AAR_AF_INET6;
        CHECK_RC(api.net_send(b, "x", 1, 0, &v6, &n), AAR_E_INVAL);
        CHECK_RC(api.net_bind(b, &v6), AAR_E_INVAL);
        CHECK_RC(api.net_connect(b, &v6), AAR_E_INVAL);
    }
    CHECK_RC(api.net_set_option(a, AAR_TCP_NODELAY, 1), AAR_E_INVAL);
    CHECK_RC(api.net_close(a), AAR_OK);
    CHECK_RC(api.net_close(b), AAR_OK);
}

static void test_poll(void)
{
    int l, c, s;
    uint16_t port;
    aar_pollfd pf[4];
    uint32_t ready = 0;
    uint64_t t0;
    uint32_t n = 0;
    char buf[8];

    tcp_pair(&l, &c, &s, &port);
    /* Records: a negative id, a file id, a closed id, and a socket. */
    pf[0].id = -1; pf[0].events = AAR_POLL_IN; pf[0].revents = 0x55;
    pf[1].id = AAR_FD_BASE; pf[1].events = 0; pf[1].revents = 0;
    pf[2].id = HOST_SOCK_BASE + HOST_SOCK_COUNT - 1; pf[2].events = AAR_POLL_OUT;
    pf[2].revents = 0;
    pf[3].id = c; pf[3].events = AAR_POLL_IN | AAR_POLL_OUT; pf[3].revents = 0;
    CHECK_RC(api.net_poll(pf, 4, 0, &ready), AAR_OK);
    CHECK(pf[0].revents == 0);
    CHECK(pf[1].revents == AAR_POLL_NVAL);
    CHECK(pf[2].revents == AAR_POLL_NVAL);
    CHECK(pf[3].revents == AAR_POLL_OUT);
    CHECK(ready == 3);

    /* Bits other than IN and OUT are refused; so are too many records. */
    pf[3].events = AAR_POLL_HUP;
    CHECK_RC(api.net_poll(pf, 4, 0, &ready), AAR_E_INVAL);
    pf[3].events = 0x0002;
    CHECK_RC(api.net_poll(pf, 4, 0, &ready), AAR_E_INVAL);
    {
        static aar_pollfd many[AAR_NET_POLL_MAX + 1];

        CHECK_RC(api.net_poll(many, AAR_NET_POLL_MAX + 1, 0, &ready), AAR_E_INVAL);
    }
    CHECK_RC(api.net_poll(NULL, 1, 0, &ready), AAR_E_INVAL);
    CHECK_RC(api.net_poll(pf, 0, 0, NULL), AAR_E_INVAL);

    /* Nothing to read: a short timeout expires with 0 ready. */
    pf[0].id = s; pf[0].events = AAR_POLL_IN; pf[0].revents = 0;
    t0 = now_us();
    CHECK_RC(api.net_poll(pf, 1, 40000, &ready), AAR_OK);
    CHECK(ready == 0 && pf[0].revents == 0);
    CHECK(now_us() - t0 >= 30000u && now_us() - t0 < 2000000u);
    /* n 0 just waits. */
    t0 = now_us();
    CHECK_RC(api.net_poll(NULL, 0, 20000, &ready), AAR_OK);
    CHECK(ready == 0 && now_us() - t0 >= 15000u);

    /* Data wakes a poll that waits without limit. */
    CHECK_RC(api.net_send(c, "ping", 4, 0, NULL, &n), AAR_OK);
    CHECK_RC(api.net_poll(pf, 1, AAR_NET_WAIT_FOREVER, &ready), AAR_OK);
    CHECK(ready == 1 && pf[0].revents == AAR_POLL_IN);
    CHECK_RC(api.net_recv(s, buf, sizeof buf, 0, NULL, &n), AAR_OK);
    CHECK(n == 4);

    /* Asking for OUT only while data waits does not report IN. */
    CHECK_RC(api.net_send(c, "x", 1, 0, NULL, &n), AAR_OK);
    pf[0].events = AAR_POLL_OUT; pf[0].revents = 0;
    CHECK_RC(api.net_poll(pf, 1, 0, &ready), AAR_OK);
    CHECK(pf[0].revents == AAR_POLL_OUT);

    /* The peer closing is reported without being asked for. */
    CHECK_RC(api.net_recv(s, buf, sizeof buf, 0, NULL, &n), AAR_OK);
    CHECK_RC(api.net_close(c), AAR_OK);
    pf[0].events = 0; pf[0].revents = 0;
    CHECK_RC(api.net_poll(pf, 1, 500000, &ready), AAR_OK);
    CHECK(ready == 1 && (pf[0].revents & AAR_POLL_HUP) &&
          !(pf[0].revents & (AAR_POLL_IN | AAR_POLL_OUT)));

    /* A closed id is NVAL. */
    pf[0].id = c; pf[0].events = AAR_POLL_IN; pf[0].revents = 0;
    CHECK_RC(api.net_poll(pf, 1, 0, &ready), AAR_OK);
    CHECK(ready == 1 && pf[0].revents == AAR_POLL_NVAL);
    CHECK_RC(api.net_close(s), AAR_OK);
    CHECK_RC(api.net_close(l), AAR_OK);
}

static void test_stop(void)
{
    int l, c, s;
    uint16_t port;
    char buf[8];
    uint32_t n = 0;
    aar_pollfd pf;
    uint32_t ready = 7;
    int rc;
    uint64_t t0;

    tcp_pair(&l, &c, &s, &port);
    /* A parked recv ends with IO on stop. */
    pumps = 0;
    stop_at_pump = 4;
    t0 = now_us();
    rc = api.net_recv(s, buf, sizeof buf, 0, NULL, &n);
    CHECK(rc == AAR_E_IO);
    CHECK(now_us() - t0 < 2000000u);
    CHECK(n == 0);
    /* A parked poll too, and a parked accept. */
    pumps = 0;
    pf.id = s; pf.events = AAR_POLL_IN; pf.revents = 0;
    CHECK_RC(api.net_poll(&pf, 1, AAR_NET_WAIT_FOREVER, &ready), AAR_E_IO);
    pumps = 0;
    CHECK_RC(api.net_accept(l, NULL), AAR_E_IO);
    /* Data that is already there wins over a stop; so does a non-parking call. */
    stop_at_pump = 0;
    stop_flag = 1;
    CHECK_RC(api.net_send(c, "ok", 2, 0, NULL, &n), AAR_OK);
    CHECK_RC(api.net_poll(&pf, 1, AAR_NET_WAIT_FOREVER, &ready), AAR_OK);
    CHECK(ready == 1);
    CHECK_RC(api.net_recv(s, buf, sizeof buf, 0, NULL, &n), AAR_OK);
    CHECK(n == 2);
    CHECK_RC(api.net_recv(s, buf, sizeof buf, AAR_NETF_DONTWAIT, NULL, &n), AAR_E_AGAIN);
    CHECK_RC(api.net_poll(&pf, 1, 0, &ready), AAR_OK);
    stop_flag = 0;
    CHECK_RC(api.net_close(c), AAR_OK);
    CHECK_RC(api.net_close(s), AAR_OK);
    CHECK_RC(api.net_close(l), AAR_OK);
}

static void test_resolve(void)
{
    aar_sockaddr out[AAR_NET_RESOLVE_MAX];
    uint32_t n = 0;
    uint32_t i;
    int saw4 = 0;
    char longname[AAR_NET_HOST_MAX + 2];

    /* A stopped app can still parse numeric addresses without parking. */
    stop_flag = 1;
    CHECK_RC(api.net_resolve("localhost", 0, out, 1, &n), AAR_E_IO);
    CHECK_RC(api.net_resolve("127.0.0.1", 0, out, 1, &n), AAR_OK);
    stop_flag = 0;

    CHECK_RC(api.net_resolve("127.0.0.1", 0, out, 4, &n), AAR_OK);
    CHECK(n == 1 && out[0].family == AAR_AF_INET && out[0].port == 0 &&
          out[0].addr[0] == 127 && out[0].addr[3] == 1 && out[0].scope_id == 0);
    for (i = 4; i < 16; i++)
        CHECK(out[0].addr[i] == 0);
    CHECK_RC(api.net_resolve("127.0.0.1", AAR_AF_INET, out, 1, &n), AAR_OK);
    CHECK(n == 1);
    CHECK_RC(api.net_resolve("127.0.0.1", AAR_AF_INET6, out, 4, &n), AAR_E_NOHOST);
    CHECK_RC(api.net_resolve("::1", 0, out, 4, &n), AAR_OK);
    CHECK(n == 1 && out[0].family == AAR_AF_INET6 && out[0].addr[15] == 1 &&
          out[0].addr[0] == 0);
    CHECK_RC(api.net_resolve("::1", AAR_AF_INET, out, 4, &n), AAR_E_NOHOST);

    CHECK_RC(api.net_resolve("localhost", AAR_AF_INET, out, AAR_NET_RESOLVE_MAX, &n), AAR_OK);
    CHECK(n >= 1);
    for (i = 0; i < n; i++) {
        CHECK(out[i].family == AAR_AF_INET && out[i].port == 0);
        if (out[i].addr[0] == 127 && out[i].addr[3] == 1)
            saw4 = 1;
    }
    CHECK(saw4);
    CHECK_RC(api.net_resolve("localhost", 0, out, AAR_NET_RESOLVE_MAX, &n), AAR_OK);
    CHECK(n >= 1);

    CHECK_RC(api.net_resolve("", 0, out, 4, &n), AAR_E_INVAL);
    CHECK_RC(api.net_resolve(NULL, 0, out, 4, &n), AAR_E_INVAL);
    CHECK_RC(api.net_resolve("127.0.0.1", 0, out, 0, &n), AAR_E_INVAL);
    CHECK_RC(api.net_resolve("127.0.0.1", 0, out, AAR_NET_RESOLVE_MAX + 1, &n), AAR_E_INVAL);
    CHECK_RC(api.net_resolve("127.0.0.1", 3, out, 4, &n), AAR_E_INVAL);
    memset(longname, 'a', sizeof longname - 1);
    longname[sizeof longname - 1] = 0;
    CHECK_RC(api.net_resolve(longname, 0, out, 4, &n), AAR_E_INVAL);
}

static void test_options_and_names(void)
{
    uint16_t port;
    int s = bound_socket(AAR_SOCK_STREAM, 0, &port);
    aar_sockaddr a;
    uint32_t v = 0;
    uint32_t n = 0;
    char buf[4];

    CHECK_RC(api.net_set_option(s, AAR_SO_REUSEADDR, 1), AAR_OK);
    CHECK(option(s, AAR_SO_REUSEADDR) == 1);
    CHECK_RC(api.net_set_option(s, AAR_SO_REUSEADDR, 0), AAR_OK);
    CHECK(option(s, AAR_SO_REUSEADDR) == 0);
    CHECK_RC(api.net_set_option(s, AAR_SO_KEEPALIVE, 1), AAR_OK);
    CHECK(option(s, AAR_SO_KEEPALIVE) == 1);
    CHECK_RC(api.net_set_option(s, AAR_TCP_NODELAY, 1), AAR_OK);
    CHECK(option(s, AAR_TCP_NODELAY) == 1);
    CHECK_RC(api.net_set_option(s, AAR_SO_RCVBUF, 32768), AAR_OK);
    CHECK(option(s, AAR_SO_RCVBUF) >= 32768u);
    CHECK_RC(api.net_set_option(s, AAR_SO_SNDBUF, 32768), AAR_OK);
    CHECK(option(s, AAR_SO_SNDBUF) >= 32768u);
    CHECK_RC(api.net_set_option(s, AAR_SO_SNDTIMEO_MS, 123), AAR_OK);
    CHECK(option(s, AAR_SO_SNDTIMEO_MS) == 123);
    CHECK_RC(api.net_set_option(s, AAR_SO_NONBLOCK, 1), AAR_OK);
    CHECK(option(s, AAR_SO_NONBLOCK) == 1);
    CHECK_RC(api.net_set_option(s, AAR_SO_NONBLOCK, 2), AAR_E_INVAL);
    CHECK_RC(api.net_set_option(s, AAR_SO_REUSEADDR, 2), AAR_E_INVAL);
    CHECK_RC(api.net_set_option(s, AAR_SO_RCVBUF, 0), AAR_E_INVAL);
    CHECK_RC(api.net_set_option(s, AAR_SO_ERROR, 0), AAR_E_INVAL);
    CHECK_RC(api.net_set_option(s, AAR_SO_NREAD, 0), AAR_E_INVAL);
    CHECK_RC(api.net_set_option(s, 0, 0), AAR_E_INVAL);
    CHECK_RC(api.net_set_option(s, 99, 0), AAR_E_INVAL);
    CHECK_RC(api.net_get_option(s, 99, &v), AAR_E_INVAL);
    CHECK_RC(api.net_get_option(s, AAR_SO_NONBLOCK, NULL), AAR_E_INVAL);
    CHECK(option(s, AAR_SO_ERROR) == 0);
    CHECK(option(s, AAR_SO_NREAD) == 0);

    /* Not connected, not listening: recv, send and the peer. */
    CHECK_RC(api.net_recv(s, buf, 4, 0, NULL, &n), AAR_E_NOTCONN);
    CHECK_RC(api.net_send(s, "x", 1, 0, NULL, &n), AAR_E_NOTCONN);
    CHECK_RC(api.net_name(s, AAR_NAME_PEER, &a), AAR_E_NOTCONN);
    CHECK_RC(api.net_shutdown(s, AAR_SHUT_RDWR), AAR_E_NOTCONN);
    CHECK_RC(api.net_shutdown(s, 3), AAR_E_INVAL);
    CHECK_RC(api.net_name(s, 2, &a), AAR_E_INVAL);
    CHECK_RC(api.net_name(s, AAR_NAME_LOCAL, NULL), AAR_E_INVAL);
    CHECK_RC(api.net_accept(s, NULL), AAR_E_INVAL);
    CHECK_RC(api.net_send(s, NULL, 1, 0, NULL, &n), AAR_E_INVAL);
    CHECK_RC(api.net_send(s, "x", 1, AAR_NETF_PEEK, NULL, &n), AAR_E_INVAL);
    CHECK_RC(api.net_recv(s, buf, 4, 4, NULL, &n), AAR_E_INVAL);
    CHECK_RC(api.net_connect(s, NULL), AAR_E_INVAL);
    CHECK_RC(api.net_bind(s, NULL), AAR_E_INVAL);

    /* The port is taken; a second bind to it fails. */
    {
        int t = api.net_socket(AAR_AF_INET, AAR_SOCK_STREAM, 0);

        make_addr4(&a, port);
        CHECK_RC(api.net_listen(s, 1), AAR_OK);
        CHECK_RC(api.net_bind(t, &a), AAR_E_ADDRINUSE);
        CHECK_RC(api.net_close(t), AAR_OK);
    }
    CHECK_RC(api.net_close(s), AAR_OK);
}

static void test_shutdown(void)
{
    int l, c, s;
    uint16_t port;
    char buf[8];
    uint32_t n = 0;

    tcp_pair(&l, &c, &s, &port);
    CHECK_RC(api.net_shutdown(c, AAR_SHUT_WR), AAR_OK);
    CHECK_RC(api.net_recv(s, buf, sizeof buf, 0, NULL, &n), AAR_OK);
    CHECK(n == 0);
    CHECK_RC(api.net_send(s, "back", 4, 0, NULL, &n), AAR_OK);
    CHECK_RC(api.net_recv(c, buf, sizeof buf, 0, NULL, &n), AAR_OK);
    CHECK(n == 4 && memcmp(buf, "back", 4) == 0);
    CHECK_RC(api.net_close(c), AAR_OK);
    CHECK_RC(api.net_close(s), AAR_OK);
    CHECK_RC(api.net_close(l), AAR_OK);
}

static void test_ipv6(void)
{
    aar_sockaddr a;
    uint32_t n = 0;
    char buf[8];
    int s = api.net_socket(AAR_AF_INET6, AAR_SOCK_DGRAM, 0);
    int t;

    if (s == AAR_E_NOSYS) {
        puts("net_unit: IPv6 sockets not served, skipped");
        return;
    }
    CHECK(s >= HOST_SOCK_BASE);
    memset(&a, 0, sizeof a);
    a.family = AAR_AF_INET6;
    a.addr[15] = 1;
    if (api.net_bind(s, &a) != AAR_OK) {
        puts("net_unit: no IPv6 loopback, skipped");
        CHECK_RC(api.net_close(s), AAR_OK);
        return;
    }
    CHECK_RC(api.net_name(s, AAR_NAME_LOCAL, &a), AAR_OK);
    CHECK(a.family == AAR_AF_INET6 && a.port != 0 && a.addr[15] == 1);
    t = api.net_socket(AAR_AF_INET6, AAR_SOCK_DGRAM, 0);
    CHECK_RC(api.net_send(t, "v6", 2, 0, &a, &n), AAR_OK);
    {
        aar_pollfd pf = { s, AAR_POLL_IN, 0 };
        uint32_t ready = 0;
        aar_sockaddr from;

        CHECK_RC(api.net_poll(&pf, 1, 2000000, &ready), AAR_OK);
        CHECK(ready == 1);
        CHECK_RC(api.net_recv(s, buf, sizeof buf, 0, &from, &n), AAR_OK);
        CHECK(n == 2 && from.family == AAR_AF_INET6 && from.addr[15] == 1);
    }
    CHECK_RC(api.net_close(t), AAR_OK);
    CHECK_RC(api.net_close(s), AAR_OK);
}

/* Sockets that the app left open are closed when the runner ends. */
static void test_shutdown_closes(void)
{
    uint16_t port;
    int a = bound_socket(AAR_SOCK_STREAM, 0, &port);
    int b = api.net_socket(AAR_AF_INET, AAR_SOCK_DGRAM, 0);
    net_sock fa = sock_get(a)->fd;
    net_sock fb = sock_get(b)->fd;
    int v;
    socklen_t l = sizeof v;
#ifdef _WIN32
    WSADATA wsa;

    /* A last WSACleanup would mask an unclosed socket. */
    CHECK(WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
#endif

    CHECK(getsockopt(fa, SOL_SOCKET, SO_TYPE, (char *)&v, &l) == 0);
    host_net_shutdown();
    l = sizeof v;
    CHECK(getsockopt(fa, SOL_SOCKET, SO_TYPE, (char *)&v, &l) != 0);
    l = sizeof v;
    CHECK(getsockopt(fb, SOL_SOCKET, SO_TYPE, (char *)&v, &l) != 0);
    CHECK(sock_get(a) == NULL && sock_get(b) == NULL);
#ifdef _WIN32
    WSACleanup();
#endif
}

int main(void)
{
    clock_origin = SDL_GetPerformanceCounter();
    host_net_bind(&api);
    test_policy_off();
    host_net_init();
    test_socket_args_and_ids();
    test_badf();
    test_tcp_blocking();
    test_tcp_nonblocking_connect();
    test_connect_refused();
    test_udp();
    test_poll();
    test_stop();
    test_resolve();
    test_options_and_names();
    test_shutdown();
    test_ipv6();
    test_shutdown_closes();
    puts("net_unit: ok");
    return 0;
}
