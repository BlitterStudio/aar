/*
 * Network group (AAR_GROUP_NET) of the host runner: the 14 net_* slots over
 * host BSD sockets, or Winsock on Windows.
 *
 * Socket ids start at HOST_SOCK_BASE, above the HOST_FD_COUNT ids of the file
 * table, so an id never names a file and a socket at once: the file calls
 * refuse a socket id with AAR_E_BADF because it is outside their table, and
 * these calls refuse a file id for the same reason.
 *
 * Every native socket is non-blocking. A call that would wait parks the app in
 * short slices of a native poll or select. Each slice pumps the runner and
 * looks at the stop request, so a stop ends a parked call with AAR_E_IO. The
 * runner is off unless it was started with --net: every call is then
 * AAR_E_ACCES.
 *
 * A name lookup runs getaddrinfo in a worker thread, because it cannot be
 * interrupted; a stop abandons the thread and the thread frees its own job.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _WIN32
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#endif

#include "host_internal.h"

#include <SDL_atomic.h>
#include <SDL_thread.h>

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef FD_SETSIZE
#define FD_SETSIZE 128
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET net_sock;
#define NET_BAD INVALID_SOCKET
#define NET_SEND_FLAGS 0
#else
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
typedef int net_sock;
#define NET_BAD (-1)
#ifdef MSG_NOSIGNAL
#define NET_SEND_FLAGS MSG_NOSIGNAL
#else
#define NET_SEND_FLAGS 0
#endif
#endif

/* One wait slice. A stop request and the runner's pump are looked at once per
 * slice, so this is also the latency of a stop. */
#define NET_SLICE_MS 5

struct host_sock {
    int used;
    net_sock fd;
    uint32_t family;    /* AAR_AF_* */
    uint32_t type;      /* AAR_SOCK_* */
    int nonblock;       /* AAR_SO_NONBLOCK */
    int listening;
    int connecting;     /* a non-blocking connect has started and not been seen to finish */
    int connected;      /* a stream is connected, or a datagram socket has a default peer */
    int pending;        /* a stored AAR_E_* error that AAR_SO_ERROR returns once */
    uint32_t rcvtimeo_ms;
    uint32_t sndtimeo_ms;
};

static struct host_sock socks[HOST_SOCK_COUNT];
static int net_ready;

/* ---- Platform layer ----------------------------------------------------- */

static int last_err(void)
{
#ifdef _WIN32
    return WSAGetLastError();
#else
    return errno;
#endif
}

static int close_native(net_sock fd)
{
#ifdef _WIN32
    return closesocket(fd) == 0 ? AAR_OK : AAR_E_IO;
#else
    return close(fd) == 0 ? AAR_OK : AAR_E_IO;
#endif
}

static int is_again(int e)
{
#ifdef _WIN32
    return e == WSAEWOULDBLOCK;
#else
    if (e == EINTR)
        return 1;
#if defined(EWOULDBLOCK) && EWOULDBLOCK != EAGAIN
    if (e == EWOULDBLOCK)
        return 1;
#endif
    return e == EAGAIN;
#endif
}

/* A connect that has started and will finish later. */
static int is_in_progress(int e)
{
#ifdef _WIN32
    return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS || e == WSAEALREADY;
#else
    return e == EINPROGRESS || e == EINTR;
#endif
}

static int map_err(int e)
{
#ifdef _WIN32
    switch (e) {
    case WSAEWOULDBLOCK: return AAR_E_AGAIN;
    case WSAEINPROGRESS: return AAR_E_INPROGRESS;
    case WSAEALREADY: return AAR_E_ALREADY;
    case WSAEISCONN: return AAR_E_ISCONN;
    case WSAENOTCONN:
    case WSAEDESTADDRREQ: return AAR_E_NOTCONN;
    case WSAECONNREFUSED: return AAR_E_CONNREFUSED;
    case WSAECONNRESET:
    case WSAECONNABORTED:
    case WSAENETRESET:
    case WSAESHUTDOWN: return AAR_E_CONNRESET;
    case WSAEADDRINUSE: return AAR_E_ADDRINUSE;
    case WSAEADDRNOTAVAIL: return AAR_E_ADDRNOTAVAIL;
    case WSAENETUNREACH:
    case WSAEHOSTUNREACH:
    case WSAENETDOWN:
    case WSAEHOSTDOWN: return AAR_E_UNREACH;
    case WSAETIMEDOUT: return AAR_E_TIMEDOUT;
    case WSAEACCES: return AAR_E_ACCES;
    case WSAEMSGSIZE: return AAR_E_NOSPC;
    case WSAENOBUFS:
    case WSAEMFILE: return AAR_E_NOMEM;
    case WSAEAFNOSUPPORT:
    case WSAEPROTONOSUPPORT:
    case WSAESOCKTNOSUPPORT:
    case WSAEPROTOTYPE:
    case WSAEOPNOTSUPP: return AAR_E_NOSYS;
    case WSAENOTSOCK:
    case WSAEBADF: return AAR_E_BADF;
    case WSAEINVAL:
    case WSAEFAULT: return AAR_E_INVAL;
    default: return AAR_E_IO;
    }
#else
    switch (e) {
    case EAGAIN:
#if defined(EWOULDBLOCK) && EWOULDBLOCK != EAGAIN
    case EWOULDBLOCK:
#endif
    case EINTR: return AAR_E_AGAIN;
    case EINPROGRESS: return AAR_E_INPROGRESS;
    case EALREADY: return AAR_E_ALREADY;
    case EISCONN: return AAR_E_ISCONN;
    case ENOTCONN:
    case EDESTADDRREQ: return AAR_E_NOTCONN;
    case ECONNREFUSED: return AAR_E_CONNREFUSED;
    case ECONNRESET:
    case ECONNABORTED:
    case ENETRESET:
    case EPIPE: return AAR_E_CONNRESET;
    case EADDRINUSE: return AAR_E_ADDRINUSE;
    case EADDRNOTAVAIL: return AAR_E_ADDRNOTAVAIL;
    case ENETUNREACH:
    case EHOSTUNREACH:
    case ENETDOWN:
    case EHOSTDOWN: return AAR_E_UNREACH;
    case ETIMEDOUT: return AAR_E_TIMEDOUT;
    case EACCES:
    case EPERM: return AAR_E_ACCES;
    case EMSGSIZE: return AAR_E_NOSPC;
    case ENOBUFS:
    case ENOMEM:
    case EMFILE:
    case ENFILE: return AAR_E_NOMEM;
    case EAFNOSUPPORT:
    case EPROTONOSUPPORT:
    case ESOCKTNOSUPPORT:
    case EPROTOTYPE:
    case EOPNOTSUPP: return AAR_E_NOSYS;
    case ENOTSOCK:
    case EBADF: return AAR_E_BADF;
    case EINVAL:
    case EFAULT: return AAR_E_INVAL;
    default: return AAR_E_IO;
    }
#endif
}

static int prepare_socket(net_sock fd)
{
#ifdef _WIN32
    u_long on = 1;

    if (ioctlsocket(fd, FIONBIO, &on) != 0)
        return map_err(last_err());
#else
    int fl = fcntl(fd, F_GETFL, 0);

    if (fl < 0 || fcntl(fd, F_SETFL, fl | O_NONBLOCK) < 0 ||
        fcntl(fd, F_SETFD, FD_CLOEXEC) < 0)
        return map_err(last_err());
#ifdef SO_NOSIGPIPE
    {
        int one = 1;

        if (setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one) < 0)
            return map_err(last_err());
    }
#endif
#endif
    return AAR_OK;
}

static int native_error(net_sock fd)
{
    int v = 0;
    socklen_t l = sizeof v;

    if (getsockopt(fd, SOL_SOCKET, SO_ERROR, (char *)&v, &l) != 0)
        return last_err();
    return v;
}

static void nap_ms(int ms)
{
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    poll(NULL, 0, ms);
#endif
}

/* ---- Native readiness --------------------------------------------------- */

#define NW_IN 1u
#define NW_OUT 2u
#define NW_ERR 4u
#define NW_HUP 8u

struct nwait {
    net_sock fd;
    unsigned want;   /* NW_IN, NW_OUT */
    int exc;         /* Windows: a failed connect shows in the exception set */
    unsigned got;
};

/* Waits at most ms milliseconds on n sockets (0..AAR_NET_POLL_MAX), and
 * returns when one is ready. With none it only sleeps. */
static void native_wait(struct nwait *w, int n, int ms)
{
    int i;

    for (i = 0; i < n; i++)
        w[i].got = 0;
    if (n == 0) {
        if (ms > 0)
            nap_ms(ms);
        return;
    }
#ifdef _WIN32
    {
        fd_set r, wr, ex;
        struct timeval tv;

        FD_ZERO(&r);
        FD_ZERO(&wr);
        FD_ZERO(&ex);
        for (i = 0; i < n; i++) {
            if (w[i].want & NW_IN)
                FD_SET(w[i].fd, &r);
            if (w[i].want & NW_OUT)
                FD_SET(w[i].fd, &wr);
            if (w[i].exc)
                FD_SET(w[i].fd, &ex);
        }
        tv.tv_sec = ms / 1000;
        tv.tv_usec = (ms % 1000) * 1000;
        if (select(0, &r, &wr, &ex, &tv) == SOCKET_ERROR)
            return;
        for (i = 0; i < n; i++) {
            if (FD_ISSET(w[i].fd, &r))
                w[i].got |= NW_IN;
            if (FD_ISSET(w[i].fd, &wr))
                w[i].got |= NW_OUT;
            if (FD_ISSET(w[i].fd, &ex))
                w[i].got |= NW_ERR;
        }
    }
#else
    {
        struct pollfd pf[AAR_NET_POLL_MAX];

        for (i = 0; i < n; i++) {
            pf[i].fd = w[i].fd;
            pf[i].events = (short)(((w[i].want & NW_IN) ? POLLIN : 0) |
                                   ((w[i].want & NW_OUT) ? POLLOUT : 0));
#ifdef POLLRDHUP
            if (w[i].want & NW_HUP)
                pf[i].events |= POLLRDHUP;
#endif
            pf[i].revents = 0;
        }
        if (poll(pf, (nfds_t)n, ms) <= 0)
            return;
        for (i = 0; i < n; i++) {
            if (pf[i].revents & POLLIN)
                w[i].got |= NW_IN;
            if (pf[i].revents & POLLOUT)
                w[i].got |= NW_OUT;
            if (pf[i].revents & (POLLERR | POLLNVAL))
                w[i].got |= NW_ERR;
            if (pf[i].revents & POLLHUP)
                w[i].got |= NW_HUP;
#ifdef POLLRDHUP
            if (pf[i].revents & POLLRDHUP)
                w[i].got |= NW_HUP;
#endif
        }
    }
#endif
}

/* ---- Sockets ------------------------------------------------------------ */

static int policy(void)
{
    if (!host_options()->net)
        return AAR_E_ACCES;
    return net_ready ? AAR_OK : AAR_E_NOSYS;
}

static struct host_sock *sock_get(int id)
{
    int ix;

    if (id < HOST_SOCK_BASE || id >= HOST_SOCK_BASE + HOST_SOCK_COUNT)
        return NULL;
    ix = id - HOST_SOCK_BASE;
    return socks[ix].used ? &socks[ix] : NULL;
}

static int sock_free_slot(void)
{
    int i;

    for (i = 0; i < HOST_SOCK_COUNT; i++)
        if (!socks[i].used)
            return i;
    return -1;
}

static void sock_init(struct host_sock *sk, net_sock fd, uint32_t family,
                      uint32_t type)
{
    memset(sk, 0, sizeof *sk);
    sk->used = 1;
    sk->fd = fd;
    sk->family = family;
    sk->type = type;
}

/* Sees whether a started connect has finished and, if so, stores its result:
 * connected, or a pending error for AAR_SO_ERROR. */
static void connect_complete(struct host_sock *sk, unsigned got)
{
    int e = native_error(sk->fd);

    sk->connecting = 0;
    sk->connected = e == 0 && !(got & NW_ERR);
    sk->pending = e ? map_err(e) : sk->connected ? AAR_OK : AAR_E_IO;
}

static void settle(struct host_sock *sk)
{
    struct nwait w = { sk->fd, NW_OUT, 1, 0 };

    if (sk->connecting) {
        native_wait(&w, 1, 0);
        if (w.got)
            connect_complete(sk, w.got);
    }
}

/* One slice of a parked call: the stop request, the deadline, the runner's
 * pump, then a native wait on the one socket. AAR_OK means look again,
 * AAR_E_IO is a stop and AAR_E_AGAIN is the expiry of the deadline. */
static int park(struct host_sock *sk, int want_out, uint64_t deadline,
                int watch_exc)
{
    struct nwait w;
    int ms = NET_SLICE_MS;

    if (host_stop_requested())
        return AAR_E_IO;
    if (deadline) {
        uint64_t now = host_time_us();

        if (now >= deadline)
            return AAR_E_AGAIN;
        if (deadline - now < (uint64_t)NET_SLICE_MS * 1000u)
            ms = (int)((deadline - now + 999u) / 1000u);
    }
    host_pump();
    w.fd = sk->fd;
    w.want = want_out ? NW_OUT : NW_IN;
    w.exc = watch_exc;
    native_wait(&w, 1, ms);
    return AAR_OK;
}

static uint64_t deadline_after(uint32_t ms)
{
    return ms ? host_time_us() + (uint64_t)ms * 1000u : 0u;
}

/* ---- Addresses ---------------------------------------------------------- */

static int family_native(uint32_t family)
{
    return family == AAR_AF_INET6 ? AF_INET6 : AF_INET;
}

static int addr_to_native(const aar_sockaddr *a, uint32_t family,
                          struct sockaddr_storage *ss, socklen_t *len)
{
    memset(ss, 0, sizeof *ss);
    if (a->family != family)
        return AAR_E_INVAL;
    if (family == AAR_AF_INET) {
        struct sockaddr_in *in = (struct sockaddr_in *)ss;

        in->sin_family = AF_INET;
#ifdef __APPLE__
        in->sin_len = sizeof *in;
#endif
        in->sin_port = htons(a->port);
        memcpy(&in->sin_addr, a->addr, 4);
        *len = (socklen_t)sizeof *in;
    } else {
        struct sockaddr_in6 *in6 = (struct sockaddr_in6 *)ss;

        in6->sin6_family = AF_INET6;
#ifdef __APPLE__
        in6->sin6_len = sizeof *in6;
#endif
        in6->sin6_port = htons(a->port);
        memcpy(&in6->sin6_addr, a->addr, 16);
        in6->sin6_scope_id = a->scope_id;
        *len = (socklen_t)sizeof *in6;
    }
    return AAR_OK;
}

static int addr_from_native(const struct sockaddr *sa, aar_sockaddr *out)
{
    memset(out, 0, sizeof *out);
    if (sa->sa_family == AF_INET) {
        const struct sockaddr_in *in = (const struct sockaddr_in *)sa;

        out->family = (uint16_t)AAR_AF_INET;
        out->port = ntohs(in->sin_port);
        memcpy(out->addr, &in->sin_addr, 4);
        return 1;
    }
    if (sa->sa_family == AF_INET6) {
        const struct sockaddr_in6 *in6 = (const struct sockaddr_in6 *)sa;

        out->family = (uint16_t)AAR_AF_INET6;
        out->port = ntohs(in6->sin6_port);
        memcpy(out->addr, &in6->sin6_addr, 16);
        out->scope_id = in6->sin6_scope_id;
        return 1;
    }
    return 0;
}

/* The peer of a connected socket into *out. */
static int peer_into(struct host_sock *sk, aar_sockaddr *out)
{
    struct sockaddr_storage ss;
    socklen_t l = sizeof ss;

    if (getpeername(sk->fd, (struct sockaddr *)&ss, &l) != 0)
        return map_err(last_err());
    if (!addr_from_native((struct sockaddr *)&ss, out))
        return AAR_E_IO;
    return AAR_OK;
}

/* ---- Calls -------------------------------------------------------------- */

static int api_net_socket(uint32_t family, uint32_t type, uint32_t flags)
{
    struct host_sock *sk;
    net_sock fd;
    int slot;
    int rc = policy();

    if (rc != AAR_OK)
        return rc;
    if ((family != AAR_AF_INET && family != AAR_AF_INET6) ||
        (type != AAR_SOCK_STREAM && type != AAR_SOCK_DGRAM) ||
        (flags & ~AAR_SOCKF_NONBLOCK) != 0u)
        return AAR_E_INVAL;
    slot = sock_free_slot();
    if (slot < 0)
        return AAR_E_NOMEM;
    fd = socket(family_native(family),
                type == AAR_SOCK_STREAM ? SOCK_STREAM : SOCK_DGRAM, 0);
    if (fd == NET_BAD)
        return map_err(last_err());
    rc = prepare_socket(fd);
    if (rc != AAR_OK) {
        close_native(fd);
        return rc;
    }
    if (family == AAR_AF_INET6) {
        int on = 1;

        setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, (const char *)&on, sizeof on);
    }
    sk = &socks[slot];
    sock_init(sk, fd, family, type);
    sk->nonblock = (flags & AAR_SOCKF_NONBLOCK) != 0u;
    return HOST_SOCK_BASE + slot;
}

static int api_net_close(int s)
{
    struct host_sock *sk;
    int rc = policy();

    if (rc != AAR_OK)
        return rc;
    sk = sock_get(s);
    if (!sk)
        return AAR_E_BADF;
    rc = close_native(sk->fd);
    memset(sk, 0, sizeof *sk);
    return rc;
}

static int api_net_connect(int s, const aar_sockaddr *to)
{
    struct sockaddr_storage ss;
    socklen_t sl;
    struct host_sock *sk;
    uint64_t deadline;
    int rc = policy();

    if (rc != AAR_OK)
        return rc;
    sk = sock_get(s);
    if (!sk)
        return AAR_E_BADF;
    if (!to)
        return AAR_E_INVAL;
    settle(sk);
    if (sk->type == AAR_SOCK_STREAM) {
        if (sk->connected)
            return AAR_E_ISCONN;
        if (sk->connecting)
            return AAR_E_ALREADY;
        if (sk->listening)
            return AAR_E_INVAL;
    }
    rc = addr_to_native(to, sk->family, &ss, &sl);
    if (rc != AAR_OK)
        return rc;
    if (sk->type == AAR_SOCK_DGRAM) {
        if (connect(sk->fd, (struct sockaddr *)&ss, sl) != 0)
            return map_err(last_err());
        sk->connected = 1;
        return AAR_OK;
    }
    sk->pending = 0;
    if (connect(sk->fd, (struct sockaddr *)&ss, sl) != 0) {
        int e = last_err();

        if (!is_in_progress(e))
            return map_err(e);
    }
    /* Even a connect that the host completed at once is reported through
     * AAR_POLL_OUT and AAR_SO_ERROR when the call does not park. */
    sk->connecting = 1;
    if (sk->nonblock)
        return AAR_E_INPROGRESS;
    deadline = deadline_after(sk->sndtimeo_ms);
    for (;;) {
        settle(sk);
        if (!sk->connecting)
            break;
        rc = park(sk, 1, deadline, 1);
        if (rc == AAR_E_AGAIN)
            return AAR_E_TIMEDOUT;
        if (rc != AAR_OK)
            return rc;
    }
    if (sk->connected)
        return AAR_OK;
    rc = sk->pending ? sk->pending : AAR_E_IO;
    sk->pending = 0;
    return rc;
}

static int api_net_bind(int s, const aar_sockaddr *addr)
{
    struct sockaddr_storage ss;
    socklen_t sl;
    struct host_sock *sk;
    int rc = policy();

    if (rc != AAR_OK)
        return rc;
    sk = sock_get(s);
    if (!sk)
        return AAR_E_BADF;
    if (!addr)
        return AAR_E_INVAL;
    rc = addr_to_native(addr, sk->family, &ss, &sl);
    if (rc != AAR_OK)
        return rc;
    if (bind(sk->fd, (struct sockaddr *)&ss, sl) != 0)
        return map_err(last_err());
    return AAR_OK;
}

static int api_net_listen(int s, uint32_t backlog)
{
    struct host_sock *sk;
    int rc = policy();

    if (rc != AAR_OK)
        return rc;
    sk = sock_get(s);
    if (!sk)
        return AAR_E_BADF;
    if (sk->type != AAR_SOCK_STREAM || sk->connected || sk->connecting)
        return AAR_E_INVAL;
    if (backlog > 1024u)
        backlog = 1024u;
    if (listen(sk->fd, (int)backlog) != 0)
        return map_err(last_err());
    sk->listening = 1;
    return AAR_OK;
}

static int api_net_accept(int s, aar_sockaddr *peer)
{
    struct sockaddr_storage ss;
    socklen_t sl;
    struct host_sock *sk;
    struct host_sock *ns;
    uint64_t deadline;
    net_sock nfd;
    int slot;
    int rc = policy();

    if (rc != AAR_OK)
        return rc;
    sk = sock_get(s);
    if (!sk)
        return AAR_E_BADF;
    if (sk->type != AAR_SOCK_STREAM || !sk->listening)
        return AAR_E_INVAL;
    /* The id first: with no free one the connection stays queued. */
    slot = sock_free_slot();
    if (slot < 0)
        return AAR_E_NOMEM;
    deadline = deadline_after(sk->rcvtimeo_ms);
    for (;;) {
        int e;

        sl = (socklen_t)sizeof ss;
        nfd = accept(sk->fd, (struct sockaddr *)&ss, &sl);
        if (nfd != NET_BAD)
            break;
        e = last_err();
#ifdef _WIN32
        if (!is_again(e) && e != WSAECONNRESET)
            return map_err(e);
#else
        if (!is_again(e) && e != ECONNABORTED)
            return map_err(e);
#endif
        if (sk->nonblock)
            return AAR_E_AGAIN;
        rc = park(sk, 0, deadline, 0);
        if (rc != AAR_OK)
            return rc;
    }
    rc = prepare_socket(nfd);
    if (rc != AAR_OK) {
        close_native(nfd);
        return rc;
    }
    ns = &socks[slot];
    sock_init(ns, nfd, sk->family, AAR_SOCK_STREAM);
    ns->connected = 1;
    if (peer && !addr_from_native((struct sockaddr *)&ss, peer))
        memset(peer, 0, sizeof *peer);
    return HOST_SOCK_BASE + slot;
}

static int api_net_send(int s, const void *buf, uint32_t len, uint32_t flags,
                        const aar_sockaddr *to, uint32_t *out_n)
{
    struct sockaddr_storage ss;
    socklen_t sl = 0;
    struct host_sock *sk;
    uint64_t deadline;
    int can_park;
    int rc = policy();

    if (rc != AAR_OK)
        return rc;
    sk = sock_get(s);
    if (!sk)
        return AAR_E_BADF;
    if (!out_n || (len != 0u && !buf) || (flags & ~AAR_NETF_DONTWAIT) != 0u)
        return AAR_E_INVAL;
    *out_n = 0;
    settle(sk);
    if (sk->type == AAR_SOCK_STREAM) {
        if (!sk->connected)
            return AAR_E_NOTCONN;
        if (to)
            return AAR_E_ISCONN;
    } else if (to) {
        rc = addr_to_native(to, sk->family, &ss, &sl);
        if (rc != AAR_OK)
            return rc;
    } else if (!sk->connected) {
        return AAR_E_NOTCONN;
    }
    if (len > (uint32_t)INT_MAX)
        len = (uint32_t)INT_MAX;
    can_park = !sk->nonblock && !(flags & AAR_NETF_DONTWAIT);
    deadline = deadline_after(sk->sndtimeo_ms);
    for (;;) {
        long n;
        int e;

        if (to)
            n = (long)sendto(sk->fd, (const char *)(buf ? buf : ""), (int)len,
                             NET_SEND_FLAGS, (struct sockaddr *)&ss, sl);
        else
            n = (long)send(sk->fd, (const char *)(buf ? buf : ""), (int)len,
                           NET_SEND_FLAGS);
        if (n >= 0) {
            *out_n = (uint32_t)n;
            return AAR_OK;
        }
        e = last_err();
        if (!is_again(e)) {
            rc = map_err(e);
            return sk->type == AAR_SOCK_STREAM && rc == AAR_E_NOTCONN
                ? AAR_E_CONNRESET : rc;
        }
        if (!can_park)
            return AAR_E_AGAIN;
        rc = park(sk, 1, deadline, 0);
        if (rc != AAR_OK)
            return rc;
    }
}

static int api_net_recv(int s, void *buf, uint32_t len, uint32_t flags,
                        aar_sockaddr *from, uint32_t *out_n)
{
    struct sockaddr_storage ss;
    socklen_t sl;
    struct host_sock *sk;
    uint64_t deadline;
    char scratch[1];
    void *dst = buf;
    uint32_t want = len;
    int can_park;
    int nflags = 0;
    int rc = policy();

    if (rc != AAR_OK)
        return rc;
    sk = sock_get(s);
    if (!sk)
        return AAR_E_BADF;
    if (!out_n || (len != 0u && !buf) ||
        (flags & ~(AAR_NETF_PEEK | AAR_NETF_DONTWAIT)) != 0u)
        return AAR_E_INVAL;
    *out_n = 0;
    settle(sk);
    if (sk->type == AAR_SOCK_STREAM) {
        if (sk->listening)
            return AAR_E_INVAL;
        if (!sk->connected)
            return AAR_E_NOTCONN;
        if (len == 0u) {
            if (from)
                return peer_into(sk, from);
            return AAR_OK;
        }
        if (sk->pending) {
            rc = sk->pending;
            sk->pending = 0;
            return rc;
        }
    }
    if (len == 0u) {
        /* A datagram socket takes the datagram and keeps none of it. */
        dst = scratch;
        want = 1u;
    }
    if (want > (uint32_t)INT_MAX)
        want = (uint32_t)INT_MAX;
    if (flags & AAR_NETF_PEEK)
        nflags |= MSG_PEEK;
    can_park = !sk->nonblock && !(flags & AAR_NETF_DONTWAIT);
    deadline = deadline_after(sk->rcvtimeo_ms);
    for (;;) {
        long n;
        int e = 0;

        if (sk->type == AAR_SOCK_DGRAM && from) {
            memset(&ss, 0, sizeof ss);
            sl = (socklen_t)sizeof ss;
            n = (long)recvfrom(sk->fd, (char *)dst, (int)want, nflags,
                               (struct sockaddr *)&ss, &sl);
        } else {
            n = (long)recv(sk->fd, (char *)dst, (int)want, nflags);
        }
        if (n < 0) {
            e = last_err();
#ifdef _WIN32
            /* A datagram that did not fit: the buffer holds its start. */
            if (e == WSAEMSGSIZE && sk->type == AAR_SOCK_DGRAM)
                n = (long)want;
#endif
        }
        if (n >= 0) {
            if ((uint32_t)n > len)
                n = (long)len;
            *out_n = (uint32_t)n;
            if (from) {
                if (sk->type == AAR_SOCK_STREAM) {
                    if (peer_into(sk, from) != AAR_OK)
                        memset(from, 0, sizeof *from);
                } else if (!addr_from_native((struct sockaddr *)&ss, from)) {
                    memset(from, 0, sizeof *from);
                }
            }
            return AAR_OK;
        }
        if (!is_again(e))
            return map_err(e);
        if (!can_park)
            return AAR_E_AGAIN;
        rc = park(sk, 0, deadline, 0);
        if (rc != AAR_OK)
            return rc;
    }
}

static int api_net_shutdown(int s, uint32_t how)
{
    struct host_sock *sk;
    int rc = policy();

    if (rc != AAR_OK)
        return rc;
    sk = sock_get(s);
    if (!sk)
        return AAR_E_BADF;
    if (how > AAR_SHUT_RDWR)
        return AAR_E_INVAL;
    settle(sk);
    if (sk->type == AAR_SOCK_STREAM && !sk->connected)
        return AAR_E_NOTCONN;
#ifdef _WIN32
    how = how == AAR_SHUT_RD ? SD_RECEIVE : how == AAR_SHUT_WR ? SD_SEND : SD_BOTH;
#else
    how = how == AAR_SHUT_RD ? SHUT_RD : how == AAR_SHUT_WR ? SHUT_WR : SHUT_RDWR;
#endif
    if (shutdown(sk->fd, (int)how) != 0)
        return map_err(last_err());
    return AAR_OK;
}

static int api_net_name(int s, uint32_t which, aar_sockaddr *out)
{
    struct sockaddr_storage ss;
    socklen_t sl = sizeof ss;
    struct host_sock *sk;
    int rc = policy();

    if (rc != AAR_OK)
        return rc;
    sk = sock_get(s);
    if (!sk)
        return AAR_E_BADF;
    if (!out || (which != AAR_NAME_LOCAL && which != AAR_NAME_PEER))
        return AAR_E_INVAL;
    settle(sk);
    if (which == AAR_NAME_PEER) {
        if (!sk->connected)
            return AAR_E_NOTCONN;
        return peer_into(sk, out);
    }
    if (getsockname(sk->fd, (struct sockaddr *)&ss, &sl) != 0)
        return map_err(last_err());
    if (!addr_from_native((struct sockaddr *)&ss, out))
        return AAR_E_IO;
    return AAR_OK;
}

/* The native option of an AAR_SO_* code that maps one to one. */
static int option_native(uint32_t option, int *level, int *name)
{
    *level = SOL_SOCKET;
    switch (option) {
    case AAR_SO_REUSEADDR: *name = SO_REUSEADDR; return 1;
    case AAR_SO_KEEPALIVE: *name = SO_KEEPALIVE; return 1;
    case AAR_SO_BROADCAST: *name = SO_BROADCAST; return 1;
    case AAR_SO_RCVBUF: *name = SO_RCVBUF; return 2;
    case AAR_SO_SNDBUF: *name = SO_SNDBUF; return 2;
    case AAR_TCP_NODELAY:
        *level = IPPROTO_TCP;
        *name = TCP_NODELAY;
        return 1;
    default: return 0;
    }
}

static int api_net_set_option(int s, uint32_t option, uint32_t value)
{
    struct host_sock *sk;
    int level;
    int name;
    int kind;
    int v;
    int rc = policy();

    if (rc != AAR_OK)
        return rc;
    sk = sock_get(s);
    if (!sk)
        return AAR_E_BADF;
    switch (option) {
    case AAR_SO_NONBLOCK:
        if (value > 1u)
            return AAR_E_INVAL;
        sk->nonblock = (int)value;
        return AAR_OK;
    case AAR_SO_RCVTIMEO_MS:
        sk->rcvtimeo_ms = value;
        return AAR_OK;
    case AAR_SO_SNDTIMEO_MS:
        sk->sndtimeo_ms = value;
        return AAR_OK;
    default:
        break;
    }
    kind = option_native(option, &level, &name);
    if (!kind)
        return AAR_E_INVAL;
    if (kind == 1 ? value > 1u : (value == 0u || value > (uint32_t)INT_MAX))
        return AAR_E_INVAL;
    if (option == AAR_TCP_NODELAY && sk->type != AAR_SOCK_STREAM)
        return AAR_E_INVAL;
    v = (int)value;
    if (setsockopt(sk->fd, level, name, (const char *)&v, sizeof v) != 0)
        return map_err(last_err());
    return AAR_OK;
}

static int api_net_get_option(int s, uint32_t option, uint32_t *value)
{
    struct host_sock *sk;
    int level;
    int name;
    int kind;
    int rc = policy();

    if (rc != AAR_OK)
        return rc;
    sk = sock_get(s);
    if (!sk)
        return AAR_E_BADF;
    if (!value)
        return AAR_E_INVAL;
    switch (option) {
    case AAR_SO_NONBLOCK:
        *value = (uint32_t)sk->nonblock;
        return AAR_OK;
    case AAR_SO_RCVTIMEO_MS:
        *value = sk->rcvtimeo_ms;
        return AAR_OK;
    case AAR_SO_SNDTIMEO_MS:
        *value = sk->sndtimeo_ms;
        return AAR_OK;
    case AAR_SO_ERROR:
        settle(sk);
        if (sk->pending) {
            rc = sk->pending;
            sk->pending = 0;
        } else if (sk->connecting) {
            /* Don't clear a native error that appeared after settle's
             * readiness check. The next check will record that result. */
            rc = 0;
        } else {
            int e = native_error(sk->fd);

            rc = e ? map_err(e) : 0;
        }
        *value = (uint32_t)(int32_t)rc;
        return AAR_OK;
    case AAR_SO_NREAD: {
        settle(sk);
        if (sk->type == AAR_SOCK_STREAM && !sk->connected) {
            *value = 0;
            return AAR_OK;
        }
#ifdef _WIN32
        u_long n = 0;

        if (ioctlsocket(sk->fd, FIONREAD, &n) != 0)
            return map_err(last_err());
#else
        int n = 0;

        if (ioctl(sk->fd, FIONREAD, &n) != 0)
            return map_err(last_err());
#endif
        *value = (uint32_t)n;
        return AAR_OK;
    }
    default:
        break;
    }
    kind = option_native(option, &level, &name);
    if (!kind)
        return AAR_E_INVAL;
    {
        int v = 0;
        socklen_t l = sizeof v;

        if (getsockopt(sk->fd, level, name, (char *)&v, &l) != 0)
            return map_err(last_err());
        *value = kind == 1 ? (v != 0) : (uint32_t)v;
    }
    return AAR_OK;
}

/* ---- Poll ---------------------------------------------------------------- */

static uint16_t revents_of(struct host_sock *sk, unsigned got,
                           uint16_t asked, int *spin)
{
    uint16_t r = 0;

    if (sk->connecting)
        return 0;
    if ((got & NW_OUT) || sk->pending)
        r |= AAR_POLL_OUT;
    if ((got & NW_IN) || (sk->connected && (got & NW_HUP)))
        r |= AAR_POLL_IN;
    if (sk->type == AAR_SOCK_STREAM && sk->connected) {
        if (got & NW_HUP)
            r |= AAR_POLL_HUP;
        if ((got & NW_IN) && !(got & (NW_HUP | NW_ERR))) {
            char byte;
            int n = (int)recv(sk->fd, &byte, 1, MSG_PEEK);

            if (n == 0) {
                r |= AAR_POLL_HUP;
            } else if (n < 0 && !sk->pending) {
                /* The peek can consume a native error. Keep it until the
                 * app reads SO_ERROR or tries to receive. */
                int e = last_err();

                if (!is_again(e))
                    sk->pending = map_err(e);
            }
        }
    }
    if ((got & NW_ERR) || sk->pending)
        r |= AAR_POLL_ERR;
    if (sk->listening)
        r &= ~AAR_POLL_OUT;
    r &= (uint16_t)(asked | AAR_POLL_ERR | AAR_POLL_HUP);
    /* A read event the app didn't ask for can wake the native wait. */
    if (!r && got)
        *spin = 1;
    return r;
}

/* Fills the revents of fds, waiting at most ms milliseconds for the first
 * ready socket, and returns the number of records with a nonzero revents. */
static uint32_t poll_eval(aar_pollfd *fds, uint32_t n, int ms, int *spin)
{
    struct nwait w[AAR_NET_POLL_MAX];
    struct host_sock *sks[AAR_NET_POLL_MAX];
    uint32_t at[AAR_NET_POLL_MAX];
    uint32_t i;
    uint32_t nw = 0;
    uint32_t ready = 0;

    *spin = 0;
    for (i = 0; i < n; i++) {
        struct host_sock *sk;

        fds[i].revents = 0;
        if (fds[i].id < 0)
            continue;
        sk = sock_get(fds[i].id);
        if (!sk) {
            fds[i].revents = AAR_POLL_NVAL;
            ready++;
            continue;
        }
        sks[nw] = sk;
        at[nw] = i;
        w[nw].fd = sk->fd;
        w[nw].want = sk->connecting ? NW_OUT :
                     ((fds[i].events & AAR_POLL_IN) ? NW_IN : 0u) |
                     ((fds[i].events & AAR_POLL_OUT) ? NW_OUT : 0u);
#ifdef POLLRDHUP
        if (sk->type == AAR_SOCK_STREAM && sk->connected)
            w[nw].want |= NW_HUP;
#else
        /* Watch read readiness for EOF even when IN was not requested. */
        if (!sk->connecting)
            w[nw].want |= NW_IN;
#endif
        w[nw].exc = sk->connecting;
        nw++;
    }
    native_wait(w, (int)nw, ready ? 0 : ms);
    for (i = 0; i < nw; i++) {
        aar_pollfd *app = &fds[at[i]];
        struct host_sock *sk = sks[i];

        if (sk->connecting && w[i].got)
            connect_complete(sk, w[i].got);
        app->revents = revents_of(sk, w[i].got, app->events, spin);
        if (app->revents)
            ready++;
    }
    return ready;
}

static int api_net_poll(aar_pollfd *fds, uint32_t n, uint32_t timeout_us,
                        uint32_t *out_n)
{
    uint64_t deadline = 0;
    uint32_t i;
    int rc = policy();

    if (rc != AAR_OK)
        return rc;
    if (!out_n || n > AAR_NET_POLL_MAX || (n != 0u && !fds))
        return AAR_E_INVAL;
    for (i = 0; i < n; i++)
        if ((fds[i].events & ~(AAR_POLL_IN | AAR_POLL_OUT)) != 0u)
            return AAR_E_INVAL;
    if (timeout_us != 0u && timeout_us != AAR_NET_WAIT_FOREVER)
        deadline = host_time_us() + timeout_us;
    for (;;) {
        uint32_t ready;
        int ms = NET_SLICE_MS;
        int spin = 0;

        if (timeout_us == 0u) {
            ms = 0;
        } else if (deadline) {
            uint64_t now = host_time_us();

            if (now >= deadline)
                ms = 0;
            else if (deadline - now < (uint64_t)NET_SLICE_MS * 1000u)
                ms = (int)((deadline - now + 999u) / 1000u);
        }
        ready = poll_eval(fds, n, ms, &spin);
        if (ready || timeout_us == 0u) {
            *out_n = ready;
            return AAR_OK;
        }
        if (host_stop_requested())
            return AAR_E_IO;
        if (deadline && host_time_us() >= deadline) {
            *out_n = 0;
            return AAR_OK;
        }
        host_pump();
        if (spin)
            nap_ms(1);
    }
}

/* ---- Resolve -------------------------------------------------------------- */

enum { RJ_RUN, RJ_DONE, RJ_ABANDONED };

struct resolve_job {
    SDL_atomic_t state;
    char host[AAR_NET_HOST_MAX + 1u];
    int family;             /* native, AF_UNSPEC for any */
    struct addrinfo *res;
    int err;
};

static int resolve_err(int e)
{
    switch (e) {
    case EAI_NONAME:
#if defined(EAI_NODATA) && EAI_NODATA != EAI_NONAME
    case EAI_NODATA:
#endif
#ifdef EAI_ADDRFAMILY
    case EAI_ADDRFAMILY:
#endif
    case EAI_FAMILY:
    case EAI_SERVICE:
    case EAI_FAIL:
        return AAR_E_NOHOST;
    case EAI_AGAIN:
        return AAR_E_TIMEDOUT;
    case EAI_MEMORY:
        return AAR_E_NOMEM;
    default:
        return AAR_E_IO;
    }
}

static int SDLCALL resolve_thread(void *p)
{
    struct resolve_job *job = (struct resolve_job *)p;
    struct addrinfo hints;

    memset(&hints, 0, sizeof hints);
    hints.ai_family = job->family;
    hints.ai_socktype = SOCK_STREAM;
    job->err = getaddrinfo(job->host, NULL, &hints, &job->res);
    if (!SDL_AtomicCAS(&job->state, RJ_RUN, RJ_DONE)) {
        /* The caller stopped waiting: the job is ours to free. */
        if (job->res)
            freeaddrinfo(job->res);
        free(job);
    }
#ifdef _WIN32
    WSACleanup();
#endif
    return 0;
}

/* Copies the usable results of ai into out, without repeats. */
static uint32_t collect(const struct addrinfo *ai, uint32_t family,
                        aar_sockaddr *out, uint32_t max)
{
    uint32_t n = 0;
    uint32_t i;

    for (; ai && n < max; ai = ai->ai_next) {
        aar_sockaddr a;

        if (!ai->ai_addr || !addr_from_native(ai->ai_addr, &a))
            continue;
        if (family && a.family != family)
            continue;
        a.port = 0;
        for (i = 0; i < n; i++)
            if (memcmp(&out[i], &a, sizeof a) == 0)
                break;
        if (i == n)
            out[n++] = a;
    }
    return n;
}

static int api_net_resolve(const char *host, uint32_t family, aar_sockaddr *out,
                           uint32_t max, uint32_t *out_n)
{
    struct addrinfo hints;
    struct addrinfo *res = NULL;
    struct resolve_job *job;
    SDL_Thread *th;
    uint32_t n;
    int e;
    int rc = policy();

    if (rc != AAR_OK)
        return rc;
    if (!host || !out || !out_n || max < 1u || max > AAR_NET_RESOLVE_MAX ||
        (family != 0u && family != AAR_AF_INET && family != AAR_AF_INET6))
        return AAR_E_INVAL;
    {
        size_t len = strlen(host);

        if (len < 1u || len > AAR_NET_HOST_MAX)
            return AAR_E_INVAL;
    }
    /* Numeric text never asks DNS. */
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_NUMERICHOST;
    if (getaddrinfo(host, NULL, &hints, &res) == 0) {
        n = collect(res, family, out, max);
        freeaddrinfo(res);
        if (n == 0u)
            return AAR_E_NOHOST;
        *out_n = n;
        return AAR_OK;
    }
    if (host_stop_requested())
        return AAR_E_IO;
    job = (struct resolve_job *)calloc(1u, sizeof *job);
    if (!job)
        return AAR_E_NOMEM;
    memcpy(job->host, host, strlen(host) + 1u);
    job->family = family == 0u ? AF_UNSPEC : family_native(family);
    SDL_AtomicSet(&job->state, RJ_RUN);
#ifdef _WIN32
    {
        /* Retain Winsock until an abandoned lookup has returned. */
        WSADATA wsa;

        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
            free(job);
            return AAR_E_IO;
        }
    }
#endif
    th = SDL_CreateThread(resolve_thread, "aar-resolve", job);
    if (!th) {
#ifdef _WIN32
        WSACleanup();
#endif
        free(job);
        return AAR_E_NOMEM;
    }
    while (SDL_AtomicGet(&job->state) != RJ_DONE) {
        if (host_stop_requested() &&
            SDL_AtomicCAS(&job->state, RJ_RUN, RJ_ABANDONED)) {
            SDL_DetachThread(th);
            return AAR_E_IO;
        }
        host_pump();
        nap_ms(1);
    }
    SDL_WaitThread(th, NULL);
    e = job->err;
    if (e != 0) {
        rc = resolve_err(e);
    } else {
        n = collect(job->res, family, out, max);
        if (n == 0u) {
            rc = AAR_E_NOHOST;
        } else {
            *out_n = n;
            rc = AAR_OK;
        }
    }
    if (job->res)
        freeaddrinfo(job->res);
    free(job);
    return rc;
}

/* ---- Lifecycle ------------------------------------------------------------ */

void host_net_init(void)
{
    if (!host_options()->net)
        return;
    memset(socks, 0, sizeof socks);
#ifdef _WIN32
    {
        WSADATA wsa;

        net_ready = WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
    }
#else
    net_ready = 1;
#endif
}

/* The app has ended: every socket it left open is closed. */
void host_net_shutdown(void)
{
    int i;

    for (i = 0; i < HOST_SOCK_COUNT; i++) {
        if (socks[i].used)
            close_native(socks[i].fd);
        memset(&socks[i], 0, sizeof socks[i]);
    }
#ifdef _WIN32
    if (net_ready)
        WSACleanup();
#endif
    net_ready = 0;
}

void host_net_bind(aar_api *api)
{
    api->net_socket = api_net_socket;
    api->net_close = api_net_close;
    api->net_connect = api_net_connect;
    api->net_bind = api_net_bind;
    api->net_listen = api_net_listen;
    api->net_accept = api_net_accept;
    api->net_send = api_net_send;
    api->net_recv = api_net_recv;
    api->net_shutdown = api_net_shutdown;
    api->net_name = api_net_name;
    api->net_set_option = api_net_set_option;
    api->net_get_option = api_net_get_option;
    api->net_poll = api_net_poll;
    api->net_resolve = api_net_resolve;
}
