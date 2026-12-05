/* Simulated bsdsocket.library for the serve-loop test. SPDX-License-Identifier: MIT */
#ifndef SERVE_NET_HOST_H
#define SERVE_NET_HOST_H

#define HX_NET_FD_BASE 7
struct hx_net_socket {
    int used, nonblock, stream, listening, connecting, connected;
    int error, eof, queued, incoming, send_blocked, send_closed;
    int error_after_select;
    LONG options[AAR_SERVE_NET_OPT_NODELAY + 1];
    struct aar_serve_net_addr local, peer, sender;
    uint8_t bytes[64];
    unsigned len;
};

static struct hx_net_socket hx_net_sockets[AAR_SERVE_NET_SLOTS];
static struct Library hx_net_base;
static int hx_net_opened, hx_net_present = 1, hx_net_live, hx_net_linger_connect;
static int hx_net_close_error;
static unsigned hx_net_dials, hx_net_binds, hx_net_sends, hx_net_queries;
static uint8_t hx_net_sent[64];
static struct aar_serve_net_addr hx_net_dest;
static struct aar_serve_net_job *hx_net_worker;
static uint32_t hx_net_dns_delay;

static void hx_net_reset(void)
{
    memset(hx_net_sockets, 0, sizeof(hx_net_sockets));
    hx_net_opened = hx_net_live = hx_net_linger_connect = hx_net_close_error = 0;
    hx_net_present = 1;
    hx_net_dials = hx_net_binds = hx_net_sends = hx_net_queries = 0;
    hx_net_worker = NULL;
    hx_net_dns_delay = 2500;
}

static struct hx_net_socket *hx_net_at(LONG n)
{
    if (!hx_net_opened || n < HX_NET_FD_BASE || n >= (LONG)AAR_SERVE_NET_SLOTS + HX_NET_FD_BASE ||
        !hx_net_sockets[n - HX_NET_FD_BASE].used)
        HX_FAIL("the stack received a descriptor it does not own");
    return &hx_net_sockets[n - HX_NET_FD_BASE];
}

static struct hx_net_socket *hx_net_io(LONG n)
{
    struct hx_net_socket *k = hx_net_at(n);

    if (!k->nonblock)
        HX_FAIL("a socket operation could block the serving task");
    return k;
}

static struct Library *net_sys_open(struct aar_serve *s)
{
    (void)s;
    if (!hx_net_present)
        return NULL;
    hx_net_opened++;
    return &hx_net_base;
}

static void net_sys_close_lib(struct aar_serve *s)
{
    if (s->net.base != &hx_net_base || !hx_net_opened || hx_net_live)
        HX_FAIL("socket base closed with native sockets outstanding");
    hx_net_opened--;
    s->net.base = NULL;
}

static LONG net_sys_socket(struct aar_serve *s, int stream)
{
    unsigned i;

    if (s->net.base != &hx_net_base || !hx_net_opened)
        HX_FAIL("socket without an open base");
    for (i = 0; i < AAR_SERVE_NET_SLOTS; i++) {
        struct hx_net_socket *k = &hx_net_sockets[i];

        if (k->used)
            continue;
        memset(k, 0, sizeof(*k));
        k->used = 1;
        k->stream = stream;
        hx_net_live++;
        return (LONG)i + HX_NET_FD_BASE;
    }
    return -AAR_SERVE_BSD_EMFILE;
}

static LONG net_sys_closesocket(struct aar_serve *s, LONG n)
{
    (void)s;
    hx_net_at(n)->used = 0;
    hx_net_live--;
    return hx_net_close_error;
}

static LONG net_sys_nonblock(struct aar_serve *s, LONG n)
{
    (void)s;
    hx_net_at(n)->nonblock = 1;
    return 0;
}

static LONG net_sys_connect(struct aar_serve *s, LONG n, const struct aar_serve_net_addr *a)
{
    struct hx_net_socket *k = hx_net_io(n);

    (void)s;
    hx_net_dials++;
    k->peer = *a;
    if (k->stream && hx_net_linger_connect) {
        k->connecting = 1;
        return -AAR_SERVE_BSD_EINPROGRESS;
    }
    k->connected = 1;
    return 0;
}

static LONG net_sys_bind(struct aar_serve *s, LONG n, const struct aar_serve_net_addr *a)
{
    (void)s;
    hx_net_binds++;
    hx_net_io(n)->local = *a;
    return 0;
}

static LONG net_sys_listen(struct aar_serve *s, LONG n, LONG backlog)
{
    (void)s;
    if (backlog < 0)
        return -AAR_SERVE_BSD_EINVAL;
    hx_net_io(n)->listening = 1;
    return 0;
}

static LONG net_sys_accept(struct aar_serve *s, LONG n, struct aar_serve_net_addr *peer)
{
    struct hx_net_socket *k = hx_net_io(n);
    LONG fd;

    if (!k->listening)
        return -AAR_SERVE_BSD_EINVAL;
    if (!k->incoming)
        return -AAR_SERVE_BSD_EWOULDBLOCK;
    fd = net_sys_socket(s, 1);
    if (fd >= 0) {
        struct hx_net_socket *accepted = hx_net_at(fd);

        k->incoming = 0;
        accepted->connected = 1;
        accepted->local = k->local;
        *peer = accepted->peer = k->peer;
    }
    return fd;
}

static LONG net_sys_send(struct aar_serve *s, LONG n, const void *buf, LONG len,
                         const struct aar_serve_net_addr *to)
{
    struct hx_net_socket *k = hx_net_io(n);

    (void)s;
    if (!to && !k->connected)
        return -AAR_SERVE_BSD_ENOTCONN;
    if (k->send_closed)
        return -AAR_SERVE_BSD_EPIPE;
    if (k->send_blocked)
        return -AAR_SERVE_BSD_EWOULDBLOCK;
    if ((unsigned long)len > sizeof(hx_net_sent)) {
        if (!k->stream)
            return -AAR_SERVE_BSD_EMSGSIZE;
        len = sizeof(hx_net_sent);
    }
    memcpy(hx_net_sent, buf, (size_t)len);
    hx_net_dest = to ? *to : k->peer;
    hx_net_sends++;
    return len;
}

static LONG net_sys_recv(struct aar_serve *s, LONG n, void *buf, LONG len, int peek,
                         struct aar_serve_net_addr *from)
{
    struct hx_net_socket *k = hx_net_io(n);
    unsigned take = (unsigned)len;

    (void)s;
    if (k->error) {
        int e = k->error;

        k->error = 0;
        return -e;
    }
    if (k->stream && !k->connected)
        return -AAR_SERVE_BSD_ENOTCONN;
    if (!k->stream && !k->local.port && !k->connected && !k->queued)
        return -AAR_SERVE_BSD_EDESTADDRREQ;
    if (!k->queued)
        return k->eof ? 0 : -AAR_SERVE_BSD_EWOULDBLOCK;
    if (take > k->len)
        take = k->len;
    memcpy(buf, k->bytes, take);
    if (from)
        *from = k->sender;
    if (!peek) {
        if (k->stream) {
            k->len -= take;
            memmove(k->bytes, k->bytes + take, k->len);
        } else {
            k->len = 0;
        }
        k->queued = k->len != 0;
    }
    return take;
}

static LONG net_sys_shutdown(struct aar_serve *s, LONG n, LONG how)
{
    struct hx_net_socket *k = hx_net_io(n);

    (void)s;
    if (!k->connected)
        return -AAR_SERVE_BSD_ENOTCONN;
    if (how != AAR_SHUT_WR)
        k->eof = 1;
    if (how != AAR_SHUT_RD)
        k->send_closed = 1;
    return 0;
}

static LONG net_sys_name(struct aar_serve *s, LONG n, int peer, struct aar_serve_net_addr *a)
{
    struct hx_net_socket *k = hx_net_io(n);

    (void)s;
    if (peer && !k->connected)
        return -AAR_SERVE_BSD_ENOTCONN;
    *a = peer ? k->peer : k->local;
    return 0;
}

static LONG net_sys_setopt(struct aar_serve *s, LONG n, int opt, LONG value)
{
    (void)s;
    hx_net_io(n)->options[opt] = value;
    return 0;
}

static LONG net_sys_getopt(struct aar_serve *s, LONG n, int opt, LONG *value)
{
    (void)s;
    *value = hx_net_io(n)->options[opt];
    return 0;
}

static LONG net_sys_soerror(struct aar_serve *s, LONG n, LONG *err)
{
    struct hx_net_socket *k = hx_net_io(n);

    (void)s;
    *err = k->error;
    k->error = 0;
    return 0;
}

static LONG net_sys_nread(struct aar_serve *s, LONG n, LONG *bytes)
{
    (void)s;
    *bytes = hx_net_io(n)->len;
    return 0;
}

static LONG net_sys_select(struct aar_serve *s, struct aar_serve_net_sel *sel)
{
    unsigned i;
    LONG count = 0;

    (void)s;
    for (i = 0; i < sel->n; i++) {
        struct hx_net_socket *k = hx_net_io(sel->sock[i]);
        unsigned ready = 0;

        if (k->queued || k->incoming || k->eof || k->error)
            ready |= AAR_SERVE_NET_WANT_READ;
        if ((!k->send_blocked && (k->connected || !k->stream)) || k->error)
            ready |= AAR_SERVE_NET_WANT_WRITE;
        sel->got[i] = (uint8_t)(sel->want[i] & ready);
        count += sel->got[i] != 0;
        if (k->error_after_select) {
            k->error = k->error_after_select;
            k->error_after_select = 0;
        }
    }
    return count;
}

static void hx_net_dns_done(void *arg)
{
    struct aar_serve_net_job *job = arg;

    if (job != hx_net_worker || !hx_block_live(job))
        HX_FAIL("DNS finished without a live worker job");
    hx_net_worker = NULL;
    if (!hx_net_present) {
        job->r.result = AAR_E_NOSYS;
    } else if (strcmp(job->r.host, "aar.example") == 0) {
        static const uint8_t ips[][4] = {{192, 0, 2, 1}, {192, 0, 2, 2}};

        memcpy(job->r.ip, ips, sizeof(ips));
        job->r.result = AAR_OK;
        job->r.count = 2;
    } else {
        job->r.result = AAR_E_NOHOST;
    }
    hx_post(job->port, &job->done);
}

static LONG net_sys_resolve_start(struct aar_serve_net_job *job)
{
    if (hx_net_worker)
        HX_FAIL("overlapping resolver workers");
    hx_net_worker = job;
    hx_net_queries++;
    hx_sched(hx_net_dns_delay, hx_net_dns_done, job);
    return AAR_OK;
}

static void net_sys_resolve_break(struct aar_serve_net_job *job)
{
    if (hx_net_worker == job) {
        hx_cancel(hx_net_dns_done, job);
        hx_sched(1u, hx_net_dns_done, job);
    }
}

#endif
