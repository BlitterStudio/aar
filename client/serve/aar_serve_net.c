/* Sockets for aar_serve.c (AAR_GROUP_NET).
 *
 * The app's socket ids (AAR_FD_BASE up) map to bsdsocket.library sockets in a
 * table of the instance. Every native socket is non-blocking. A request that
 * must wait (a connect, an accept, a send without room, a recv without data, a
 * poll with a timeout, a resolve) is kept in a small table and completed by
 * net_service, which the loop runs on every step:
 *
 *   - socket readiness is checked with zero-timeout WaitSelect, and ready
 *     sockets continue the parked call;
 *   - a resolve waits for the reply of its worker process, which runs
 *     gethostbyname with a bsdsocket.library base of its own, so that the
 *     serving task never blocks in DNS (a numeric address needs no worker).
 *
 * While a request other than a resolve waits, the loop wakes every
 * AAR_SERVE_NET_POLL_US (2 ms), or at its own heartbeat when that is faster
 * (the default 1 ms). A request that waits ends when its socket is ready, when
 * its timeout passes, or with AAR_E_IO when the app is stopped.
 *
 * The native layer is net_sys_* below (the host test's fake system answers the
 * X_NET_* names instead). A result below 0 is the BSD errno, negated.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef AAR_SERVE_HOST
#include <netinet/tcp.h>
#include <proto/bsdsocket.h>
#include <sys/filio.h>

#define NET_BASE(s) struct Library *SocketBase = (s)->net.base

static LONG net_errno(struct aar_serve *s)
{
    LONG e = s->net.err_no;

    s->net.err_no = 0;
    return e > 0 ? -e : -AAR_SERVE_BSD_EIO;
}

/* bsdsocket.library 3 has what Roadshow, AmiTCP and Miami share. The stack
 * writes errno where this instance says, and a Ctrl-C of the program must not
 * interrupt a call of this base (the loop owns the program's signals). */
static struct Library *net_sys_open(struct aar_serve *s)
{
    struct Library *SocketBase = X_OPEN_LIB((CONST_STRPTR)"bsdsocket.library", 3);
    struct TagItem tags[3];

    if (!SocketBase)
        return NULL;
    s->net.err_no = 0;
    tags[0].ti_Tag = SBTM_SETVAL(SBTC_ERRNOPTR(sizeof(s->net.err_no)));
    tags[0].ti_Data = (ULONG)&s->net.err_no;
    tags[1].ti_Tag = SBTM_SETVAL(SBTC_BREAKMASK);
    tags[1].ti_Data = 0;
    tags[2].ti_Tag = TAG_DONE;
    tags[2].ti_Data = 0;
    if (SocketBaseTagList(tags) != 0) {
        X_CLOSE_LIB(SocketBase);
        return NULL;
    }
    return SocketBase;
}

static void net_sys_close_lib(struct aar_serve *s)
{
    X_CLOSE_LIB(s->net.base);
    s->net.base = NULL;
}

static void net_to_sin(const struct aar_serve_net_addr *a, struct sockaddr_in *sin)
{
    memset(sin, 0, sizeof(*sin));
    sin->sin_len = sizeof(*sin);
    sin->sin_family = AF_INET;
    sin->sin_port = htons(a->port);
    memcpy(&sin->sin_addr, a->ip, 4);
}

static void net_from_sin(struct aar_serve_net_addr *a, const struct sockaddr_in *sin)
{
    a->port = ntohs(sin->sin_port);
    memcpy(a->ip, &sin->sin_addr, 4);
}

static LONG net_sys_socket(struct aar_serve *s, int stream)
{
    NET_BASE(s);
    LONG r = socket(AF_INET, stream ? SOCK_STREAM : SOCK_DGRAM, 0);

    return r < 0 ? net_errno(s) : r;
}

static LONG net_sys_closesocket(struct aar_serve *s, LONG n)
{
    NET_BASE(s);
    LONG r = CloseSocket(n);

    return r < 0 ? net_errno(s) : 0;
}

static LONG net_sys_nonblock(struct aar_serve *s, LONG n)
{
    NET_BASE(s);
    LONG on = 1;
    LONG r = IoctlSocket(n, FIONBIO, (APTR)&on);

    return r < 0 ? net_errno(s) : 0;
}

static LONG net_sys_connect(struct aar_serve *s, LONG n, const struct aar_serve_net_addr *a)
{
    NET_BASE(s);
    struct sockaddr_in sin;
    LONG r;

    net_to_sin(a, &sin);
    r = connect(n, (struct sockaddr *)&sin, sizeof(sin));
    return r < 0 ? net_errno(s) : 0;
}

static LONG net_sys_bind(struct aar_serve *s, LONG n, const struct aar_serve_net_addr *a)
{
    NET_BASE(s);
    struct sockaddr_in sin;
    LONG r;

    net_to_sin(a, &sin);
    r = bind(n, (struct sockaddr *)&sin, sizeof(sin));
    return r < 0 ? net_errno(s) : 0;
}

static LONG net_sys_listen(struct aar_serve *s, LONG n, LONG backlog)
{
    NET_BASE(s);
    LONG r = listen(n, backlog);

    return r < 0 ? net_errno(s) : 0;
}

static LONG net_sys_accept(struct aar_serve *s, LONG n, struct aar_serve_net_addr *peer)
{
    NET_BASE(s);
    struct sockaddr_in sin;
    socklen_t len = sizeof(sin);
    LONG r;

    memset(&sin, 0, sizeof(sin));
    r = accept(n, (struct sockaddr *)&sin, &len);
    if (r < 0)
        return net_errno(s);
    net_from_sin(peer, &sin);
    return r;
}

static LONG net_sys_send(struct aar_serve *s, LONG n, const void *buf, LONG len,
                         const struct aar_serve_net_addr *to)
{
    NET_BASE(s);
    LONG r;

    if (to) {
        struct sockaddr_in sin;

        net_to_sin(to, &sin);
        r = sendto(n, (APTR)buf, len, 0, (struct sockaddr *)&sin, sizeof(sin));
    } else {
        r = send(n, (APTR)buf, len, 0);
    }
    return r < 0 ? net_errno(s) : r;
}

static LONG net_sys_recv(struct aar_serve *s, LONG n, void *buf, LONG len, int peek,
                         struct aar_serve_net_addr *from)
{
    NET_BASE(s);
    LONG r;

    if (from) {
        struct sockaddr_in sin;
        socklen_t sl = sizeof(sin);

        memset(&sin, 0, sizeof(sin));
        r = recvfrom(n, buf, len, peek ? MSG_PEEK : 0, (struct sockaddr *)&sin, &sl);
        if (r >= 0)
            net_from_sin(from, &sin);
    } else {
        r = recv(n, buf, len, peek ? MSG_PEEK : 0);
    }
    return r < 0 ? net_errno(s) : r;
}

static LONG net_sys_shutdown(struct aar_serve *s, LONG n, LONG how)
{
    NET_BASE(s);
    LONG r = shutdown(n, how);

    return r < 0 ? net_errno(s) : 0;
}

static LONG net_sys_name(struct aar_serve *s, LONG n, int peer, struct aar_serve_net_addr *a)
{
    NET_BASE(s);
    struct sockaddr_in sin;
    socklen_t len = sizeof(sin);
    LONG r;

    memset(&sin, 0, sizeof(sin));
    r = peer ? getpeername(n, (struct sockaddr *)&sin, &len)
             : getsockname(n, (struct sockaddr *)&sin, &len);
    if (r < 0)
        return net_errno(s);
    net_from_sin(a, &sin);
    return 0;
}

static LONG net_opt_name(int opt, LONG *level, LONG *name)
{
    *level = SOL_SOCKET;
    switch (opt) {
    case AAR_SERVE_NET_OPT_REUSEADDR: *name = SO_REUSEADDR; break;
    case AAR_SERVE_NET_OPT_KEEPALIVE: *name = SO_KEEPALIVE; break;
    case AAR_SERVE_NET_OPT_BROADCAST: *name = SO_BROADCAST; break;
    case AAR_SERVE_NET_OPT_RCVBUF: *name = SO_RCVBUF; break;
    case AAR_SERVE_NET_OPT_SNDBUF: *name = SO_SNDBUF; break;
    case AAR_SERVE_NET_OPT_NODELAY:
        *level = IPPROTO_TCP;
        *name = TCP_NODELAY;
        break;
    default:
        return -AAR_SERVE_BSD_EINVAL;
    }
    return 0;
}

static LONG net_sys_setopt(struct aar_serve *s, LONG n, int opt, LONG value)
{
    NET_BASE(s);
    LONG level, name, r;

    r = net_opt_name(opt, &level, &name);
    if (r < 0)
        return r;
    r = setsockopt(n, level, name, (APTR)&value, sizeof(value));
    return r < 0 ? net_errno(s) : 0;
}

static LONG net_sys_getopt(struct aar_serve *s, LONG n, int opt, LONG *value)
{
    NET_BASE(s);
    LONG level, name, r;
    socklen_t len = sizeof(*value);

    r = net_opt_name(opt, &level, &name);
    if (r < 0)
        return r;
    *value = 0;
    r = getsockopt(n, level, name, (APTR)value, &len);
    return r < 0 ? net_errno(s) : 0;
}

static LONG net_sys_soerror(struct aar_serve *s, LONG n, LONG *err)
{
    NET_BASE(s);
    socklen_t len = sizeof(*err);
    LONG r;

    *err = 0;
    r = getsockopt(n, SOL_SOCKET, SO_ERROR, (APTR)err, &len);
    return r < 0 ? net_errno(s) : 0;
}

static LONG net_sys_nread(struct aar_serve *s, LONG n, LONG *bytes)
{
    NET_BASE(s);
    LONG r;

    *bytes = 0;
    r = IoctlSocket(n, FIONREAD, (APTR)bytes);
    return r < 0 ? net_errno(s) : 0;
}

/* One look, no waiting: the sockets that can be read and written now. */
static LONG net_sys_select(struct aar_serve *s, struct aar_serve_net_sel *sel)
{
    NET_BASE(s);
    fd_set rd, wr;
    struct timeval zero;
    LONG top = -1, r;
    unsigned i;

    FD_ZERO(&rd);
    FD_ZERO(&wr);
    memset(&zero, 0, sizeof(zero));
    for (i = 0; i < sel->n; i++) {
        LONG fd = sel->sock[i];

        sel->got[i] = 0;
        if (fd < 0 || fd >= FD_SETSIZE)
            continue;
        if (sel->want[i] & AAR_SERVE_NET_WANT_READ)
            FD_SET(fd, &rd);
        if (sel->want[i] & AAR_SERVE_NET_WANT_WRITE)
            FD_SET(fd, &wr);
        if (fd > top)
            top = fd;
    }
    if (top < 0)
        return 0;
    r = WaitSelect(top + 1, &rd, &wr, NULL, &zero, NULL);
    if (r < 0)
        return net_errno(s);
    for (i = 0; i < sel->n; i++) {
        LONG fd = sel->sock[i];

        if (fd < 0 || fd >= FD_SETSIZE)
            continue;
        if (FD_ISSET(fd, &rd))
            sel->got[i] |= AAR_SERVE_NET_WANT_READ;
        if (FD_ISSET(fd, &wr))
            sel->got[i] |= AAR_SERVE_NET_WANT_WRITE;
    }
    return r;
}

/* The worker process of one resolve: its own bsdsocket.library base, one
 * gethostbyname, one reply. The reply is sent under Forbid and the process
 * returns still in it, so nothing of this code or of the job is in use when the
 * serving task runs again (the pattern of the file requester). */
static void net_resolver_entry(void)
{
    struct aar_serve_net_job *job = FindTask(NULL)->tc_UserData;
    struct aar_serve_net_resolve *r = &job->r;
    struct Library *SocketBase = X_OPEN_LIB((CONST_STRPTR)"bsdsocket.library", 3);

    r->result = AAR_E_NOSYS;
    if (SocketBase) {
        struct TagItem tags[2];
        struct hostent *he;
        LONG herr = 0;
        unsigned i;

        tags[0].ti_Tag = SBTM_SETVAL(SBTC_HERRNOLONGPTR);
        tags[0].ti_Data = (ULONG)&herr;
        tags[1].ti_Tag = TAG_DONE;
        tags[1].ti_Data = 0;
        SocketBaseTagList(tags);
        he = gethostbyname((STRPTR)r->host);
        if (he && he->h_addrtype == AF_INET && he->h_length == 4 && he->h_addr_list) {
            for (i = 0; i < AAR_NET_RESOLVE_MAX && he->h_addr_list[i]; i++)
                memcpy(r->ip[i], he->h_addr_list[i], 4);
            r->count = i;
            r->result = i ? AAR_OK : AAR_E_NOHOST;
        } else {
            r->result = herr == TRY_AGAIN ? AAR_E_TIMEDOUT : AAR_E_NOHOST;
        }
        X_CLOSE_LIB(SocketBase);
    }
    Forbid();
    job->task = NULL;
    PutMsg(job->port, &job->done);
}

static LONG net_sys_resolve_start(struct aar_serve_net_job *job)
{
    const struct TagItem tags[] = {
        { NP_Entry, (ULONG)net_resolver_entry },
        { NP_Name, (ULONG)"AAR resolver" },
        { NP_Input, 0 }, { NP_Output, 0 },
        { NP_CurrentDir, 0 }, { NP_HomeDir, 0 }, { NP_CopyVars, FALSE },
        { NP_WindowPtr, (ULONG)-1 }, { NP_StackSize, 16384 },
        { TAG_DONE, 0 }
    };
    struct Process *worker;

    job->done.mn_Node.ln_Type = NT_MESSAGE;
    job->done.mn_Length = sizeof(job->done);
    /* The worker cannot run before the job names it, and it clears the name
     * under Forbid before it replies. */
    Forbid();
    worker = CreateNewProc(tags);
    if (worker) {
        worker->pr_Task.tc_UserData = job;
        job->task = worker;
    }
    Permit();
    return worker ? AAR_OK : AAR_E_NOMEM;
}

/* A break makes the worker's gethostbyname return, so that a destroy does not
 * wait for a DNS timeout. */
static void net_sys_resolve_break(struct aar_serve_net_job *job)
{
    Forbid();
    if (job->task)
        Signal((struct Task *)job->task, SIGBREAKF_CTRL_C);
    Permit();
}
#endif /* AAR_SERVE_HOST */

/* ---- The requests ------------------------------------------------------------------ */

#define NET_BLOCK 2 /* the call would wait (the result of a try, not a completion) */

static int net_is_op(uint16_t op)
{
    return op >= AAR_OP_NET_SOCKET && op <= AAR_OP_NET_RESOLVE;
}

/* A stop was asked, or the loop is going away: nothing waits any more. */
static int net_stopping(const struct aar_serve *s)
{
    return s->stop_asked || s->closing || s->ownership_lost;
}

static struct aar_serve_net_sock *net_slot(struct aar_serve *s, uint32_t id)
{
    struct aar_serve_net_sock *k;

    if (id < (uint32_t)AAR_FD_BASE || id >= (uint32_t)AAR_FD_BASE + AAR_SERVE_NET_SLOTS)
        return NULL;
    k = &s->net.sock[id - (uint32_t)AAR_FD_BASE];
    return k->used ? k : NULL;
}

static struct aar_serve_net_sock *net_unused_slot(struct aar_serve *s, uint32_t id)
{
    uint32_t index = id - AAR_FD_BASE;

    if (index >= AAR_SERVE_NET_SLOTS || s->net.sock[index].used || s->core.files.fh[index])
        return NULL;
    return &s->net.sock[index];
}

static int net_lib(struct aar_serve *s)
{
    if (!s->net.base)
        s->net.base = X_NET_OPEN(s);
    return s->net.base ? AAR_OK : AAR_E_NOSYS;
}

static int net_would_block(LONG r)
{
    return r == -AAR_SERVE_BSD_EWOULDBLOCK || r == -AAR_SERVE_BSD_EINTR;
}

static int net_allowed(struct aar_serve *s, ULONG op, const aar_sockaddr *sa, const char *host)
{
    if (!AAR_SERVE_HOOK(s, net_policy))
        return 1;
    return s->cfg.hooks->net_policy(s->cfg.user, op, sa, host) == AAR_OK;
}

/* The address record of a request: an IPv4 address, the only family served. */
static int32_t net_rec_in(const struct aar_serve_req *q, aar_sockaddr *sa,
                          struct aar_serve_net_addr *a)
{
    static const uint8_t zero[12] = {0};

    if (!q->buf || q->buf_len < AAR_NET_ADDR_REC_BYTES)
        return AAR_E_INVAL;
    aar_serve_net_addr_get(q->buf, sa);
    if (sa->family != AAR_AF_INET || sa->scope_id || memcmp(sa->addr + 4, zero, sizeof(zero)))
        return AAR_E_INVAL;
    a->port = sa->port;
    memcpy(a->ip, sa->addr, 4);
    return AAR_OK;
}

static void net_rec_out(uint8_t *rec, const struct aar_serve_net_addr *a)
{
    aar_sockaddr sa;

    memset(&sa, 0, sizeof(sa));
    sa.family = AAR_AF_INET;
    sa.port = a->port;
    memcpy(sa.addr, a->ip, 4);
    aar_serve_net_addr_put(rec, &sa);
}

/* ---- The waiting requests ------------------------------------------------------------- */

static uint64_t net_now_us(struct aar_serve *s)
{
    struct timeval tv;

    X_GET_SYS_TIME(s, &tv);
    return (uint64_t)(uint32_t)tv.tv_secs * 1000000u + (uint32_t)tv.tv_micro;
}

static void net_wait_reply(struct aar_serve *s, struct aar_serve_net_wait *w,
                           const struct aar_serve_done *d)
{
    struct aar_serve_req req = w->req;

    w->used = 0;
    s->net.waits--;
    reply_request(s, &req, d);
}

/* Keep the request until net_service completes it. timeout_us 0: no limit. */
static int net_park(struct aar_serve *s, const struct aar_serve_req *q,
                    struct aar_serve_done *d, uint64_t timeout_us,
                    const struct aar_serve_net_addr *to)
{
    unsigned i;

    for (i = 0; i < AAR_SERVE_NET_WAITS; i++) {
        struct aar_serve_net_wait *w = &s->net.wait[i];

        if (w->used)
            continue;
        w->used = 1;
        w->req = *q;
        w->deadline_us = timeout_us ? net_now_us(s) + timeout_us : 0;
        if (to)
            w->to = *to;
        if (q->op != AAR_OP_NET_RESOLVE)
            timer_reap(s);
        s->net.waits++;
        return AAR_SERVE_REQ_DEFERRED;
    }
    d->result = AAR_E_BUSY;
    return AAR_SERVE_REQ_DONE;
}

/* A try found that the call would wait. Park the request when it may, else it
 * ends with no_park. A stop leaves no time to wait. */
static int net_block(struct aar_serve *s, const struct aar_serve_req *q,
                     struct aar_serve_done *d, int may_park, uint64_t timeout_us,
                     int32_t no_park, const struct aar_serve_net_addr *to)
{
    if (!may_park) {
        d->result = no_park;
        return AAR_SERVE_REQ_DONE;
    }
    if (net_stopping(s)) {
        d->result = AAR_E_IO;
        return AAR_SERVE_REQ_DONE;
    }
    return net_park(s, q, d, timeout_us, to);
}

/* ---- socket, close ----------------------------------------------------------------------- */

static int32_t net_close_slot(struct aar_serve *s, struct aar_serve_net_sock *k)
{
    LONG r = X_NET_CLOSESOCKET(s, k->native);

    memset(k, 0, sizeof(*k));
    return r < 0 ? aar_serve_net_errno(-r) : AAR_OK;
}

static void net_socket(struct aar_serve *s, const struct aar_serve_req *q,
                       struct aar_serve_done *d)
{
    uint32_t id = q->arg[AAR_A_NET_ID], family = q->arg[AAR_A_NET_FAMILY];
    uint32_t type = q->arg[AAR_A_NET_TYPE], flags = q->arg[AAR_A_NET_SOCK_FLAGS];
    struct aar_serve_net_sock *k;
    LONG n;

    if ((family != AAR_AF_INET && family != AAR_AF_INET6) ||
        (type != AAR_SOCK_STREAM && type != AAR_SOCK_DGRAM) ||
        (flags & ~AAR_SOCKF_NONBLOCK)) {
        d->result = AAR_E_INVAL;
        return;
    }
    k = net_unused_slot(s, id);
    if (!k) {
        d->result = AAR_E_BADF;
        return;
    }
    /* bsdsocket.library has no IPv6 (Roadshow, AmiTCP and Miami are IPv4). */
    if (family == AAR_AF_INET6) {
        d->result = AAR_E_NOSYS;
        return;
    }
    d->result = net_lib(s);
    if (d->result != AAR_OK)
        return;
    n = X_NET_SOCKET(s, type == AAR_SOCK_STREAM);
    if (n < 0) {
        d->result = aar_serve_net_errno(-n);
        return;
    }
    if (X_NET_NONBLOCK(s, n) < 0) {
        X_NET_CLOSESOCKET(s, n);
        d->result = AAR_E_IO;
        return;
    }
    k->native = (int32_t)n;
    k->used = 1;
    k->stream = type == AAR_SOCK_STREAM;
    k->nonblock = (flags & AAR_SOCKF_NONBLOCK) != 0;
    d->result = AAR_OK;
}

/* A request that waits on this id ends: the socket is gone. */
static void net_waits_end_id(struct aar_serve *s, uint32_t id, int32_t result)
{
    unsigned i;

    for (i = 0; i < AAR_SERVE_NET_WAITS; i++) {
        struct aar_serve_net_wait *w = &s->net.wait[i];
        struct aar_serve_done d;

        if (!w->used || w->req.op == AAR_OP_NET_POLL || w->req.op == AAR_OP_NET_RESOLVE ||
            w->req.arg[AAR_A_NET_ID] != id)
            continue;
        memset(&d, 0, sizeof(d));
        d.result = result;
        net_wait_reply(s, w, &d);
    }
}

static void net_close(struct aar_serve *s, const struct aar_serve_req *q,
                      struct aar_serve_done *d)
{
    struct aar_serve_net_sock *k = net_slot(s, q->arg[AAR_A_NET_ID]);

    if (!k) {
        d->result = AAR_E_BADF;
        return;
    }
    net_waits_end_id(s, q->arg[AAR_A_NET_ID], AAR_E_BADF);
    d->result = net_close_slot(s, k);
}

/* ---- connect ---------------------------------------------------------------------------- */

static void net_connect_result(struct aar_serve *s, struct aar_serve_net_sock *k)
{
    LONG err = 0;
    LONG r = X_NET_SOERROR(s, k->native, &err);

    if (r < 0)
        err = -r;
    k->connecting = 0;
    if (err == 0) {
        k->connected = 1;
    } else {
        k->err = aar_serve_net_errno((int32_t)err);
        k->connect_report = 1;
    }
}

static unsigned net_fd_ready(struct aar_serve *s, const struct aar_serve_net_sock *k, uint8_t want)
{
    struct aar_serve_net_sel sel;

    sel.n = 1;
    sel.sock[0] = k->native;
    sel.want[0] = want;
    sel.got[0] = 0;
    return X_NET_SELECT(s, &sel) > 0 ? sel.got[0] : 0u;
}

/* A connect in progress has an answer when the socket can be written. */
static int net_connect_look(struct aar_serve *s, struct aar_serve_net_sock *k)
{
    if (!(net_fd_ready(s, k, AAR_SERVE_NET_WANT_WRITE) & AAR_SERVE_NET_WANT_WRITE))
        return 0;
    net_connect_result(s, k);
    return 1;
}

/* The result of a parked connect once it has an answer. */
static int net_connect_done(struct aar_serve *s, struct aar_serve_net_sock *k,
                            struct aar_serve_done *d)
{
    if (k->connecting && !net_connect_look(s, k))
        return 0;
    if (k->err) {
        d->result = k->err;
        k->err = 0;
        k->connect_report = 0;
    } else {
        d->result = k->connected ? AAR_OK : AAR_E_IO;
    }
    return 1;
}

static int net_connect(struct aar_serve *s, const struct aar_serve_req *q,
                       struct aar_serve_done *d)
{
    struct aar_serve_net_sock *k = net_slot(s, q->arg[AAR_A_NET_ID]);
    struct aar_serve_net_addr a;
    aar_sockaddr sa;
    LONG r;

    if (!k) {
        d->result = AAR_E_BADF;
        return AAR_SERVE_REQ_DONE;
    }
    d->result = net_rec_in(q, &sa, &a);
    if (d->result != AAR_OK)
        return AAR_SERVE_REQ_DONE;
    if (!net_allowed(s, AAR_OP_NET_CONNECT, &sa, NULL)) {
        d->result = AAR_E_ACCES;
        return AAR_SERVE_REQ_DONE;
    }
    if (k->connecting)
        net_connect_look(s, k);
    if (k->connecting) {
        d->result = AAR_E_ALREADY;
        return AAR_SERVE_REQ_DONE;
    }
    if (k->connected) {
        d->result = AAR_E_ISCONN;
        return AAR_SERVE_REQ_DONE;
    }
    k->err = 0;
    k->connect_report = 0;
    k->peer = a;
    r = X_NET_CONNECT(s, k->native, &a);
    if (r == 0) {
        k->connected = 1;
        d->result = AAR_OK;
        return AAR_SERVE_REQ_DONE;
    }
    if (r == -AAR_SERVE_BSD_EISCONN)
        k->connected = 1;
    if (r != -AAR_SERVE_BSD_EINPROGRESS && r != -AAR_SERVE_BSD_EWOULDBLOCK) {
        d->result = aar_serve_net_errno(-r);
        return AAR_SERVE_REQ_DONE;
    }
    k->connecting = 1;
    return net_block(s, q, d, k->stream && !k->nonblock,
                     (uint64_t)k->snd_ms * 1000u, AAR_E_INPROGRESS, NULL);
}

/* ---- bind, listen, accept, shutdown, name ------------------------------------------------- */

static void net_bind(struct aar_serve *s, const struct aar_serve_req *q, struct aar_serve_done *d)
{
    struct aar_serve_net_sock *k = net_slot(s, q->arg[AAR_A_NET_ID]);
    struct aar_serve_net_addr a;
    aar_sockaddr sa;
    LONG r;

    if (!k) {
        d->result = AAR_E_BADF;
        return;
    }
    d->result = net_rec_in(q, &sa, &a);
    if (d->result != AAR_OK)
        return;
    if (!net_allowed(s, AAR_OP_NET_BIND, &sa, NULL)) {
        d->result = AAR_E_ACCES;
        return;
    }
    r = X_NET_BIND(s, k->native, &a);
    d->result = r < 0 ? aar_serve_net_errno(-r) : AAR_OK;
}

static void net_listen(struct aar_serve *s, const struct aar_serve_req *q, struct aar_serve_done *d)
{
    struct aar_serve_net_sock *k = net_slot(s, q->arg[AAR_A_NET_ID]);
    uint32_t backlog = q->arg[AAR_A_NET_BACKLOG];
    LONG r;

    if (!k) {
        d->result = AAR_E_BADF;
        return;
    }
    if (!k->stream) {
        d->result = AAR_E_INVAL;
        return;
    }
    r = X_NET_LISTEN(s, k->native, backlog < 1u ? 1 : backlog > 128u ? 128 : (LONG)backlog);
    if (r < 0) {
        d->result = aar_serve_net_errno(-r);
        return;
    }
    k->listening = 1;
    d->result = AAR_OK;
}

static int net_accept_try(struct aar_serve *s, const struct aar_serve_req *q,
                          struct aar_serve_net_sock *k, struct aar_serve_done *d)
{
    uint32_t new_id = q->arg[AAR_A_NET_NEW_ID];
    struct aar_serve_net_sock *nk;
    struct aar_serve_net_addr peer;
    LONG r;

    nk = net_unused_slot(s, new_id);
    if (!nk) {
        d->result = AAR_E_BADF;
        return AAR_SERVE_REQ_DONE;
    }
    memset(&peer, 0, sizeof(peer));
    r = X_NET_ACCEPT(s, k->native, &peer);
    if (net_would_block(r))
        return NET_BLOCK;
    if (r < 0) {
        d->result = aar_serve_net_errno(-r);
        return AAR_SERVE_REQ_DONE;
    }
    if (X_NET_NONBLOCK(s, r) < 0) {
        X_NET_CLOSESOCKET(s, r);
        d->result = AAR_E_IO;
        return AAR_SERVE_REQ_DONE;
    }
    memset(nk, 0, sizeof(*nk));
    nk->native = (int32_t)r;
    nk->used = 1;
    nk->stream = 1;
    nk->connected = 1;
    nk->peer = peer;
    net_rec_out(q->buf, &peer);
    d->result = AAR_OK;
    return AAR_SERVE_REQ_DONE;
}

static int net_accept(struct aar_serve *s, const struct aar_serve_req *q,
                      struct aar_serve_done *d)
{
    struct aar_serve_net_sock *k = net_slot(s, q->arg[AAR_A_NET_ID]);
    int r;

    if (!k) {
        d->result = AAR_E_BADF;
        return AAR_SERVE_REQ_DONE;
    }
    if (!k->listening || !q->buf || q->buf_len < AAR_NET_ADDR_REC_BYTES) {
        d->result = AAR_E_INVAL;
        return AAR_SERVE_REQ_DONE;
    }
    r = net_accept_try(s, q, k, d);
    if (r != NET_BLOCK)
        return AAR_SERVE_REQ_DONE;
    return net_block(s, q, d, !k->nonblock, (uint64_t)k->rcv_ms * 1000u, AAR_E_AGAIN, NULL);
}

static void net_shutdown(struct aar_serve *s, const struct aar_serve_req *q,
                         struct aar_serve_done *d)
{
    struct aar_serve_net_sock *k = net_slot(s, q->arg[AAR_A_NET_ID]);
    uint32_t how = q->arg[AAR_A_NET_HOW];
    LONG r;

    if (!k) {
        d->result = AAR_E_BADF;
        return;
    }
    if (how > AAR_SHUT_RDWR) {
        d->result = AAR_E_INVAL;
        return;
    }
    r = X_NET_SHUTDOWN(s, k->native, (LONG)how);
    if (r == 0 && how != AAR_SHUT_WR)
        k->read_shutdown = 1;
    d->result = r < 0 ? aar_serve_net_errno(-r) : AAR_OK;
}

static void net_name(struct aar_serve *s, const struct aar_serve_req *q, struct aar_serve_done *d)
{
    struct aar_serve_net_sock *k = net_slot(s, q->arg[AAR_A_NET_ID]);
    uint32_t which = q->arg[AAR_A_NET_WHICH];
    struct aar_serve_net_addr a;
    LONG r;

    if (!k) {
        d->result = AAR_E_BADF;
        return;
    }
    if (which > AAR_NAME_PEER || !q->buf || q->buf_len < AAR_NET_ADDR_REC_BYTES) {
        d->result = AAR_E_INVAL;
        return;
    }
    memset(&a, 0, sizeof(a));
    /* A connect that is still in progress has no peer yet. */
    if (which == AAR_NAME_PEER && k->connecting)
        net_connect_look(s, k);
    if (which == AAR_NAME_PEER && !k->connected) {
        d->result = AAR_E_NOTCONN;
        return;
    }
    r = X_NET_NAME(s, k->native, which == AAR_NAME_PEER, &a);
    if (r < 0) {
        d->result = aar_serve_net_errno(-r);
        return;
    }
    net_rec_out(q->buf, &a);
    d->result = AAR_OK;
}

/* ---- options ------------------------------------------------------------------------------ */

/* The error AAR_SO_ERROR reads: the one kept from a finished connect or a poll,
 * else the stack's. Reading clears it. */
static int32_t net_so_error(struct aar_serve *s, struct aar_serve_net_sock *k)
{
    LONG err = 0, r;
    int32_t e;

    /* Only the readiness path may consume a pending connect's error. */
    if (k->connecting && !net_connect_look(s, k))
        return 0;
    if (k->err) {
        e = k->err;
        k->err = 0;
        k->connect_report = 0;
        return e;
    }
    r = X_NET_SOERROR(s, k->native, &err);
    if (r < 0)
        err = -r;
    return err ? aar_serve_net_errno((int32_t)err) : 0;
}

static int net_opt_native(uint32_t opt)
{
    switch (opt) {
    case AAR_SO_REUSEADDR: return AAR_SERVE_NET_OPT_REUSEADDR;
    case AAR_SO_KEEPALIVE: return AAR_SERVE_NET_OPT_KEEPALIVE;
    case AAR_SO_BROADCAST: return AAR_SERVE_NET_OPT_BROADCAST;
    case AAR_SO_RCVBUF: return AAR_SERVE_NET_OPT_RCVBUF;
    case AAR_SO_SNDBUF: return AAR_SERVE_NET_OPT_SNDBUF;
    case AAR_TCP_NODELAY: return AAR_SERVE_NET_OPT_NODELAY;
    default: return 0;
    }
}

static int net_opt_is_flag(uint32_t opt)
{
    return opt == AAR_SO_REUSEADDR || opt == AAR_SO_KEEPALIVE || opt == AAR_SO_BROADCAST ||
           opt == AAR_TCP_NODELAY;
}

static void net_set_option(struct aar_serve *s, const struct aar_serve_req *q,
                           struct aar_serve_done *d)
{
    struct aar_serve_net_sock *k = net_slot(s, q->arg[AAR_A_NET_ID]);
    uint32_t opt = q->arg[AAR_A_NET_OPTION], value = q->arg[AAR_A_NET_VALUE];
    int native = net_opt_native(opt);
    LONG r;

    if (!k) {
        d->result = AAR_E_BADF;
        return;
    }
    d->result = AAR_OK;
    if (native) {
        if (net_opt_is_flag(opt))
            value = value != 0;
        else if (value > 0x7FFFFFFFu)
            value = 0x7FFFFFFFu;
        r = X_NET_SETOPT(s, k->native, native, (LONG)value);
        /* Roadshow accepts TCP_NODELAY=1 but rejects clearing it with EINVAL. */
        if (opt == AAR_TCP_NODELAY && k->stream && value == 0 &&
            r == -AAR_SERVE_BSD_EINVAL)
            d->result = AAR_E_NOSYS;
        else if (r < 0)
            d->result = aar_serve_net_errno(-r);
    } else if (opt == AAR_SO_NONBLOCK) {
        k->nonblock = value != 0;
    } else if (opt == AAR_SO_RCVTIMEO_MS) {
        k->rcv_ms = value;
    } else if (opt == AAR_SO_SNDTIMEO_MS) {
        k->snd_ms = value;
    } else {
        d->result = AAR_E_INVAL; /* unknown, or AAR_SO_ERROR and AAR_SO_NREAD, which are get only */
    }
}

static void net_get_option(struct aar_serve *s, const struct aar_serve_req *q,
                           struct aar_serve_done *d)
{
    struct aar_serve_net_sock *k = net_slot(s, q->arg[AAR_A_NET_ID]);
    uint32_t opt = q->arg[AAR_A_NET_OPTION];
    int native = net_opt_native(opt);
    LONG v = 0, r;

    if (!k) {
        d->result = AAR_E_BADF;
        return;
    }
    d->result = AAR_OK;
    if (native) {
        r = X_NET_GETOPT(s, k->native, native, &v);
        if (r < 0)
            d->result = aar_serve_net_errno(-r);
        else
            d->out[AAR_R_NET_VALUE] = net_opt_is_flag(opt) ? v != 0 : (uint32_t)v;
    } else if (opt == AAR_SO_NONBLOCK) {
        d->out[AAR_R_NET_VALUE] = k->nonblock;
    } else if (opt == AAR_SO_RCVTIMEO_MS) {
        d->out[AAR_R_NET_VALUE] = k->rcv_ms;
    } else if (opt == AAR_SO_SNDTIMEO_MS) {
        d->out[AAR_R_NET_VALUE] = k->snd_ms;
    } else if (opt == AAR_SO_ERROR) {
        d->out[AAR_R_NET_VALUE] = (uint32_t)net_so_error(s, k);
    } else if (opt == AAR_SO_NREAD) {
        r = X_NET_NREAD(s, k->native, &v);
        if (r < 0)
            d->result = aar_serve_net_errno(-r);
        else
            d->out[AAR_R_NET_VALUE] = v > 0 ? (uint32_t)v : 0u;
    } else {
        d->result = AAR_E_INVAL;
    }
}

/* ---- send, recv --------------------------------------------------------------------------- */

/* The data of a send or a recv: after the address record when the entry says
 * there is one. AAR_E_INVAL when the buffer does not hold the record and LEN
 * bytes, or for flags this op does not have. */
static int net_xfer_args(const struct aar_serve_req *q, uint32_t allowed, uint32_t *len,
                         uint32_t *flags, uint8_t **data)
{
    uint32_t off = (q->flags & AAR_NET_ENTRY_ADDR) ? AAR_NET_ADDR_REC_BYTES : 0u;

    *len = q->arg[AAR_A_NET_LEN];
    *flags = q->arg[AAR_A_NET_FLAGS];
    if ((q->flags & ~AAR_NET_ENTRY_ADDR) || (*flags & ~allowed))
        return AAR_E_INVAL;
    if (*len > 0x7fffffffu || *len > q->buf_len || off > q->buf_len - *len ||
        (!q->buf && (off || *len)))
        return AAR_E_INVAL;
    *data = q->buf ? q->buf + off : NULL;
    return AAR_OK;
}

static int net_recv_would_block(struct aar_serve *s, const struct aar_serve_net_sock *k,
                                LONG result)
{
    struct aar_serve_net_addr local;

    if (net_would_block(result))
        return 1;
    /* Roadshow returns EDESTADDRREQ before a UDP socket has a local port. */
    return result == -AAR_SERVE_BSD_EDESTADDRREQ && !k->stream &&
           X_NET_NAME(s, k->native, 0, &local) == 0 && !local.port;
}

static int net_recv_try(struct aar_serve *s, const struct aar_serve_req *q,
                        struct aar_serve_net_sock *k, struct aar_serve_done *d)
{
    uint32_t len, flags;
    uint8_t *data, spare = 0;
    int addr = (q->flags & AAR_NET_ENTRY_ADDR) != 0;
    struct aar_serve_net_addr from;
    LONG r;

    d->result = net_xfer_args(q, AAR_NETF_PEEK | AAR_NETF_DONTWAIT, &len, &flags, &data);
    if (d->result != AAR_OK)
        return AAR_SERVE_REQ_DONE;
    /* A readiness peek can consume a native receive error. Connect failures
     * instead belong to the separate SO_ERROR result of that attempt. */
    if (k->err && !k->connect_report) {
        d->result = k->err;
        k->err = 0;
        return AAR_SERVE_REQ_DONE;
    }
    r = X_NET_RECV(s, k->native, data ? data : &spare, (LONG)len, (flags & AAR_NETF_PEEK) != 0,
                   addr && !k->stream ? &from : NULL);
    if (net_recv_would_block(s, k, r))
        return NET_BLOCK;
    if (r < 0) {
        d->result = aar_serve_net_errno(-r);
        if (k->stream && d->result == AAR_E_CONNRESET)
            k->peer_eof = 1;
        return AAR_SERVE_REQ_DONE;
    }
    if (r == 0 && len && k->stream && !k->read_shutdown)
        k->peer_eof = 1;
    if (addr)
        net_rec_out(q->buf, k->stream ? &k->peer : &from);
    d->result = AAR_OK;
    d->out[AAR_R_NET_COUNT] = (uint32_t)r;
    return AAR_SERVE_REQ_DONE;
}

static int net_recv(struct aar_serve *s, const struct aar_serve_req *q, struct aar_serve_done *d)
{
    struct aar_serve_net_sock *k = net_slot(s, q->arg[AAR_A_NET_ID]);

    if (!k) {
        d->result = AAR_E_BADF;
        return AAR_SERVE_REQ_DONE;
    }
    if (net_recv_try(s, q, k, d) != NET_BLOCK)
        return AAR_SERVE_REQ_DONE;
    return net_block(s, q, d, !k->nonblock && !(q->arg[AAR_A_NET_FLAGS] & AAR_NETF_DONTWAIT),
                     (uint64_t)k->rcv_ms * 1000u, AAR_E_AGAIN, NULL);
}

static int net_send_try(struct aar_serve *s, const struct aar_serve_req *q,
                        struct aar_serve_net_sock *k, const struct aar_serve_net_addr *to,
                        struct aar_serve_done *d)
{
    uint32_t len, flags;
    uint8_t *data, spare = 0;
    LONG r;

    d->result = net_xfer_args(q, AAR_NETF_DONTWAIT, &len, &flags, &data);
    if (d->result != AAR_OK)
        return AAR_SERVE_REQ_DONE;
    r = X_NET_SEND(s, k->native, data ? data : &spare, (LONG)len, to);
    if (net_would_block(r) || r == -AAR_SERVE_BSD_ENOBUFS)
        return NET_BLOCK;
    if (r < 0) {
        d->result = aar_serve_net_errno(-r);
        return AAR_SERVE_REQ_DONE;
    }
    d->result = AAR_OK;
    d->out[AAR_R_NET_COUNT] = (uint32_t)r;
    return AAR_SERVE_REQ_DONE;
}

static int net_send(struct aar_serve *s, const struct aar_serve_req *q, struct aar_serve_done *d)
{
    struct aar_serve_net_sock *k = net_slot(s, q->arg[AAR_A_NET_ID]);
    struct aar_serve_net_addr to;
    const struct aar_serve_net_addr *dest = NULL;

    if (!k) {
        d->result = AAR_E_BADF;
        return AAR_SERVE_REQ_DONE;
    }
    if (q->flags & AAR_NET_ENTRY_ADDR) {
        aar_sockaddr sa;

        /* A stream has its peer. */
        if (k->stream) {
            d->result = k->connected ? AAR_E_ISCONN : AAR_E_NOTCONN;
            return AAR_SERVE_REQ_DONE;
        }
        d->result = net_rec_in(q, &sa, &to);
        if (d->result != AAR_OK)
            return AAR_SERVE_REQ_DONE;
        if (!net_allowed(s, AAR_OP_NET_SEND, &sa, NULL)) {
            d->result = AAR_E_ACCES;
            return AAR_SERVE_REQ_DONE;
        }
        dest = &to;
    }
    if (net_send_try(s, q, k, dest, d) != NET_BLOCK)
        return AAR_SERVE_REQ_DONE;
    return net_block(s, q, d, !k->nonblock && !(q->arg[AAR_A_NET_FLAGS] & AAR_NETF_DONTWAIT),
                     (uint64_t)k->snd_ms * 1000u, AAR_E_AGAIN, dest);
}

/* ---- poll --------------------------------------------------------------------------------- */

/* The revents of every record now, written back into the records. Returns the
 * number of records with a nonzero revents. */
static uint32_t net_poll_eval(struct aar_serve *s, uint8_t *recs, uint32_t n)
{
    struct aar_serve_net_sel sel;
    uint8_t at[AAR_NET_POLL_MAX], slots[AAR_NET_POLL_MAX];
    uint16_t rev[AAR_NET_POLL_MAX];
    uint32_t i, ready = 0;
    unsigned j;

    sel.n = 0;
    for (i = 0; i < n; i++) {
        int32_t id = (int32_t)aar_get_be32(recs + i * AAR_NET_POLL_REC_BYTES + AAR_NET_POLL_REC_ID);
        struct aar_serve_net_sock *k;

        rev[i] = 0;
        if (id < 0)
            continue;
        k = net_slot(s, (uint32_t)id);
        if (!k) {
            rev[i] = AAR_POLL_NVAL;
            continue;
        }
        sel.sock[sel.n] = k->native;
        sel.want[sel.n] = AAR_SERVE_NET_WANT_READ | AAR_SERVE_NET_WANT_WRITE;
        sel.got[sel.n] = 0;
        slots[sel.n] = (uint8_t)((uint32_t)id - AAR_FD_BASE);
        at[sel.n++] = (uint8_t)i;
    }
    if (sel.n)
        X_NET_SELECT(s, &sel);
    for (j = 0; j < sel.n; j++) {
        struct aar_serve_net_sock *k = &s->net.sock[slots[j]];
        int readable = (sel.got[j] & AAR_SERVE_NET_WANT_READ) != 0;
        int writable = (sel.got[j] & AAR_SERVE_NET_WANT_WRITE) != 0;
        uint16_t r = 0;

        if (k->connecting && writable) {
            net_connect_result(s, k);
            r |= AAR_POLL_OUT; /* the connect has finished, with a result or an error */
        } else if (k->listening) {
            if (readable)
                r |= AAR_POLL_IN;
        } else if (!k->connecting) {
            if (readable && !k->err) {
                uint8_t byte;
                LONG p = X_NET_RECV(s, k->native, &byte, 1, 1, NULL);

                if (p > 0) {
                    r |= AAR_POLL_IN;
                } else if (p == 0) {
                    if (k->stream && !k->read_shutdown)
                        k->peer_eof = 1;
                    r |= AAR_POLL_IN;
                } else if (p != -AAR_SERVE_BSD_ENOTCONN && !net_recv_would_block(s, k, p)) {
                    k->err = aar_serve_net_errno(-p);
                    if (k->stream && k->err == AAR_E_CONNRESET)
                        k->peer_eof = 1;
                }
            }
            if (writable)
                r |= AAR_POLL_OUT;
        }
        if (k->connect_report)
            r |= AAR_POLL_OUT;
        if (k->peer_eof)
            r |= AAR_POLL_HUP;
        if (k->err)
            r |= AAR_POLL_ERR;
        rev[at[j]] = r;
    }
    for (i = 0; i < n; i++) {
        uint8_t *rec = recs + i * AAR_NET_POLL_REC_BYTES;
        uint16_t events = aar_get_be16(rec + AAR_NET_POLL_REC_EVENTS);
        uint16_t r = (uint16_t)(rev[i] & (events | AAR_POLL_ERR | AAR_POLL_HUP | AAR_POLL_NVAL));

        aar_put_be16(rec + AAR_NET_POLL_REC_REVENTS, r);
        if (r)
            ready++;
    }
    return ready;
}

static int net_poll(struct aar_serve *s, const struct aar_serve_req *q, struct aar_serve_done *d)
{
    uint32_t n = q->arg[AAR_A_NET_POLL_COUNT], timeout_us = q->arg[AAR_A_NET_POLL_TIMEOUT_US];
    uint32_t i, ready;

    if (q->flags || n > AAR_NET_POLL_MAX ||
        (n && (!q->buf || q->buf_len < n * AAR_NET_POLL_REC_BYTES))) {
        d->result = AAR_E_INVAL;
        return AAR_SERVE_REQ_DONE;
    }
    for (i = 0; i < n; i++) {
        const uint8_t *rec = q->buf + i * AAR_NET_POLL_REC_BYTES;

        if (aar_get_be16(rec + AAR_NET_POLL_REC_EVENTS) & ~(AAR_POLL_IN | AAR_POLL_OUT)) {
            d->result = AAR_E_INVAL;
            return AAR_SERVE_REQ_DONE;
        }
    }
    ready = net_poll_eval(s, q->buf, n);
    d->result = AAR_OK;
    d->out[AAR_R_NET_COUNT] = ready;
    if (ready || timeout_us == 0)
        return AAR_SERVE_REQ_DONE;
    return net_block(s, q, d, 1, timeout_us == AAR_NET_WAIT_FOREVER ? 0 : timeout_us,
                     AAR_OK, NULL);
}

/* ---- resolve ------------------------------------------------------------------------------ */

static int net_resolve(struct aar_serve *s, const struct aar_serve_req *q,
                       struct aar_serve_done *d)
{
    uint32_t family = q->arg[AAR_A_NET_RESOLVE_FAMILY], max = q->arg[AAR_A_NET_RESOLVE_MAX];
    uint32_t room = q->buf ? q->buf_len / AAR_NET_ADDR_REC_BYTES : 0u;
    const uint8_t *nul;
    char host[AAR_NET_HOST_MAX + 1u];
    struct aar_serve_net_job *job;
    aar_sockaddr sa;
    uint32_t len;
    int numeric;

    if (q->flags || !q->buf || max < 1u || max > AAR_NET_RESOLVE_MAX ||
        (family && family != AAR_AF_INET && family != AAR_AF_INET6)) {
        d->result = AAR_E_INVAL;
        return AAR_SERVE_REQ_DONE;
    }
    nul = memchr(q->buf, 0, q->buf_len < sizeof(host) ? q->buf_len : sizeof(host));
    len = nul ? (uint32_t)(nul - q->buf) : 0u;
    if (!nul || len < 1u || len > AAR_NET_HOST_MAX) {
        d->result = AAR_E_INVAL;
        return AAR_SERVE_REQ_DONE;
    }
    memcpy(host, q->buf, len);
    host[len] = '\0';
    if (!net_allowed(s, AAR_OP_NET_RESOLVE, NULL, host)) {
        d->result = AAR_E_ACCES;
        return AAR_SERVE_REQ_DONE;
    }
    /* A numeric address is parsed here, and DNS is never asked about one. */
    numeric = aar_serve_net_numeric(host, &sa);
    if (numeric) {
        if (numeric < 0 || (family && family != sa.family))
            d->result = AAR_E_NOHOST;
        else if (room < 1u)
            d->result = AAR_E_NOSPC;
        else {
            aar_serve_net_addr_put(q->buf, &sa);
            d->result = AAR_OK;
            d->out[AAR_R_NET_COUNT] = 1;
        }
        return AAR_SERVE_REQ_DONE;
    }
    if (family == AAR_AF_INET6) { /* the stack has no IPv6 records to give */
        d->result = AAR_E_NOSYS;
        return AAR_SERVE_REQ_DONE;
    }
    if (room < 1u) {
        d->result = AAR_E_NOSPC;
        return AAR_SERVE_REQ_DONE;
    }
    if (net_stopping(s)) {
        d->result = AAR_E_IO;
        return AAR_SERVE_REQ_DONE;
    }
    if (s->net.job || s->net.waits == AAR_SERVE_NET_WAITS) {
        d->result = AAR_E_BUSY;
        return AAR_SERVE_REQ_DONE;
    }
    if (!s->net.port)
        s->net.port = X_CREATE_PORT();
    job = s->net.port ? X_ALLOC_VEC(sizeof(*job), MEMF_PUBLIC | MEMF_CLEAR) : NULL;
    if (!job) {
        d->result = AAR_E_NOMEM;
        return AAR_SERVE_REQ_DONE;
    }
    job->port = s->net.port;
    memcpy(job->r.host, host, len + 1u);
    d->result = X_NET_RESOLVE_START(job);
    if (d->result != AAR_OK) {
        X_FREE_VEC(job);
        return AAR_SERVE_REQ_DONE;
    }
    s->net.job = job;
    return net_park(s, q, d, 0, NULL);
}

/* The worker's reply: complete the resolve, unless a stop did already. */
static void net_job_reap(struct aar_serve *s)
{
    struct Message *m;

    if (!s->net.port)
        return;
    while ((m = X_GET_MSG(s->net.port)) != NULL) {
        struct aar_serve_net_job *job = (struct aar_serve_net_job *)m;
        unsigned i;

        s->net.job = NULL;
        for (i = 0; i < AAR_SERVE_NET_WAITS && !job->orphan; i++) {
            struct aar_serve_net_wait *w = &s->net.wait[i];
            struct aar_serve_done d;
            uint32_t k, n;

            if (!w->used || w->req.op != AAR_OP_NET_RESOLVE)
                continue;
            memset(&d, 0, sizeof(d));
            d.result = job->r.result;
            if (d.result == AAR_OK) {
                n = job->r.count;
                if (n > w->req.arg[AAR_A_NET_RESOLVE_MAX])
                    n = w->req.arg[AAR_A_NET_RESOLVE_MAX];
                if (n > w->req.buf_len / AAR_NET_ADDR_REC_BYTES)
                    n = w->req.buf_len / AAR_NET_ADDR_REC_BYTES;
                for (k = 0; k < n; k++) {
                    aar_sockaddr sa;

                    memset(&sa, 0, sizeof(sa));
                    sa.family = AAR_AF_INET;
                    memcpy(sa.addr, job->r.ip[k], 4);
                    aar_serve_net_addr_put(w->req.buf + k * AAR_NET_ADDR_REC_BYTES, &sa);
                }
                d.out[AAR_R_NET_COUNT] = n;
            }
            net_wait_reply(s, w, &d);
        }
        X_FREE_VEC(job);
    }
}

/* ---- The loop's calls -------------------------------------------------------------------------- */

static int net_request(struct aar_serve *s, const struct aar_serve_req *q,
                       struct aar_serve_done *d)
{
    if (!(s->cfg.flags & AAR_SERVEF_NET)) {
        d->result = AAR_E_ACCES;
        return AAR_SERVE_REQ_DONE;
    }
    if (q->flags && q->op != AAR_OP_NET_SEND && q->op != AAR_OP_NET_RECV) {
        d->result = AAR_E_INVAL;
        return AAR_SERVE_REQ_DONE;
    }
    switch (q->op) {
    case AAR_OP_NET_SOCKET: net_socket(s, q, d); break;
    case AAR_OP_NET_CLOSE: net_close(s, q, d); break;
    case AAR_OP_NET_CONNECT: return net_connect(s, q, d);
    case AAR_OP_NET_BIND: net_bind(s, q, d); break;
    case AAR_OP_NET_LISTEN: net_listen(s, q, d); break;
    case AAR_OP_NET_ACCEPT: return net_accept(s, q, d);
    case AAR_OP_NET_SEND: return net_send(s, q, d);
    case AAR_OP_NET_RECV: return net_recv(s, q, d);
    case AAR_OP_NET_SHUTDOWN: net_shutdown(s, q, d); break;
    case AAR_OP_NET_NAME: net_name(s, q, d); break;
    case AAR_OP_NET_SET_OPTION: net_set_option(s, q, d); break;
    case AAR_OP_NET_GET_OPTION: net_get_option(s, q, d); break;
    case AAR_OP_NET_POLL: return net_poll(s, q, d);
    default: return net_resolve(s, q, d);
    }
    return AAR_SERVE_REQ_DONE;
}

/* Resolve is signalled by its reply port. For sockets, wake at least every
 * AAR_SERVE_NET_POLL_US and sooner when a deadline needs it. */
static uint32_t net_wake_us(struct aar_serve *s, uint32_t us)
{
    uint64_t now = 0;
    unsigned i;

    if (!s->net.waits)
        return us;
    for (i = 0; i < AAR_SERVE_NET_WAITS; i++) {
        const struct aar_serve_net_wait *w = &s->net.wait[i];
        uint64_t left;

        if (!w->used || w->req.op == AAR_OP_NET_RESOLVE)
            continue;
        if ((w->req.op != AAR_OP_NET_POLL || w->req.arg[AAR_A_NET_POLL_COUNT]) &&
            us > AAR_SERVE_NET_POLL_US)
            us = AAR_SERVE_NET_POLL_US;
        if (!w->deadline_us)
            continue;
        if (!now)
            now = net_now_us(s);
        left = w->deadline_us > now ? w->deadline_us - now : 1;
        if (left < us)
            us = (uint32_t)left;
    }
    return us;
}

/* Every waiting request ends with AAR_E_IO. A resolve's worker is told to give
 * up; its job is freed when its reply comes. */
static void net_abort_waits(struct aar_serve *s)
{
    unsigned i;

    if (!s->net.waits)
        return;

    for (i = 0; i < AAR_SERVE_NET_WAITS; i++) {
        struct aar_serve_net_wait *w = &s->net.wait[i];
        struct aar_serve_done d;

        if (!w->used)
            continue;
        if (w->req.op == AAR_OP_NET_RESOLVE && s->net.job) {
            s->net.job->orphan = 1;
            X_NET_RESOLVE_BREAK(s->net.job);
        }
        memset(&d, 0, sizeof(d));
        d.result = AAR_E_IO;
        net_wait_reply(s, w, &d);
    }
}

/* One waiting request: complete it if its socket is ready or its time is up. */
static void net_wait_try(struct aar_serve *s, struct aar_serve_net_wait *w)
{
    struct aar_serve_req q = w->req;
    struct aar_serve_done d;
    struct aar_serve_net_sock *k = NULL;
    int32_t timed_out = AAR_E_AGAIN;
    unsigned ready = 0;
    int r;

    memset(&d, 0, sizeof(d));
    if (q.op != AAR_OP_NET_POLL) {
        k = net_slot(s, q.arg[AAR_A_NET_ID]);
        if (!k) {
            d.result = AAR_E_BADF;
            net_wait_reply(s, w, &d);
            return;
        }
        if (q.op != AAR_OP_NET_CONNECT)
            ready = net_fd_ready(s, k, q.op == AAR_OP_NET_SEND
                                       ? AAR_SERVE_NET_WANT_WRITE : AAR_SERVE_NET_WANT_READ);
    }
    switch (q.op) {
    case AAR_OP_NET_CONNECT:
        timed_out = AAR_E_TIMEDOUT;
        r = net_connect_done(s, k, &d) ? AAR_SERVE_REQ_DONE : NET_BLOCK;
        break;
    case AAR_OP_NET_ACCEPT:
        r = (ready & AAR_SERVE_NET_WANT_READ) ? net_accept_try(s, &q, k, &d) : NET_BLOCK;
        break;
    case AAR_OP_NET_SEND:
        r = (ready & AAR_SERVE_NET_WANT_WRITE)
            ? net_send_try(s, &q, k, q.flags & AAR_NET_ENTRY_ADDR ? &w->to : NULL, &d)
            : NET_BLOCK;
        break;
    case AAR_OP_NET_RECV:
        r = (ready & AAR_SERVE_NET_WANT_READ) ? net_recv_try(s, &q, k, &d) : NET_BLOCK;
        break;
    default: /* AAR_OP_NET_POLL */
        timed_out = AAR_OK;
        d.out[AAR_R_NET_COUNT] = net_poll_eval(s, q.buf, q.arg[AAR_A_NET_POLL_COUNT]);
        r = d.out[AAR_R_NET_COUNT] ? AAR_SERVE_REQ_DONE : NET_BLOCK;
        d.result = AAR_OK;
        break;
    }
    if (r == NET_BLOCK) {
        if (!w->deadline_us || net_now_us(s) < w->deadline_us)
            return;
        d.result = timed_out;
    }
    net_wait_reply(s, w, &d);
}

/* The loop calls this on every step. */
static void net_service(struct aar_serve *s)
{
    unsigned i;

    if (net_stopping(s))
        net_abort_waits(s);
    net_job_reap(s);
    if (!s->net.waits)
        return;
    for (i = 0; i < AAR_SERVE_NET_WAITS; i++)
        if (s->net.wait[i].used && s->net.wait[i].req.op != AAR_OP_NET_RESOLVE)
            net_wait_try(s, &s->net.wait[i]);
}

static void net_close_all(struct aar_serve *s)
{
    unsigned i;

    for (i = 0; i < AAR_SERVE_NET_SLOTS; i++)
        if (s->net.sock[i].used)
            net_close_slot(s, &s->net.sock[i]);
}

/* The app has ended, or the claim is gone: nothing waits, and every native
 * socket of the app is closed. */
static void net_end(struct aar_serve *s)
{
    net_abort_waits(s);
    if (s->net.base)
        net_close_all(s);
}

/* Destroy: wait for a worker that is still out (its code and its job are ours
 * until it has replied), and give back the port and the library. */
static void net_destroy(struct aar_serve *s)
{
    while (s->net.job) {
        X_NET_RESOLVE_BREAK(s->net.job);
        X_WAIT_PORT(s->net.port);
        net_job_reap(s);
    }
    if (s->net.port)
        X_DELETE_PORT(s->net.port);
    s->net.port = NULL;
    if (s->net.base)
        X_NET_CLOSE_LIB(s);
}
