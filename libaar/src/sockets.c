/*
 * Layer 2 of libaar, network part: POSIX sockets over the aar_net_* wrappers.
 * Not linked into a freestanding image. The headers are in libaar/posix
 * (sys/socket.h, netinet/in.h, netinet/tcp.h, arpa/inet.h, netdb.h, poll.h,
 * sys/ioctl.h); newlib has none of them.
 *
 * Descriptors. A socket id from the runtime is a file descriptor (the runtime
 * takes it from the id space of its files). syscalls.c keeps which
 * descriptors are sockets and what type each is (aar_sock_kind); socket and
 * accept fill that table, and `_read`, `_write`, `_close`, `_fstat`, `_lseek`
 * and `_isatty` dispatch on it. A call here on a descriptor that is not a
 * socket fails with ENOTSOCK without asking the runtime.
 *
 * Addresses. struct sockaddr_in and sockaddr_in6 convert to and from
 * aar_sockaddr: the port is in network byte order in the structure and in
 * host byte order in aar_sockaddr, the address bytes are in network order in
 * both. A result that does not fit the caller's buffer is cut and *len says
 * how long it would have been.
 *
 * Waiting. Sockets are blocking by default. With O_NONBLOCK (socket type
 * SOCK_NONBLOCK, fcntl F_SETFL, ioctl FIONBIO), a call that would wait
 * fails with EAGAIN or, for a pending connect, EINPROGRESS. A connect
 * that succeeds immediately can return 0. MSG_DONTWAIT disables waiting
 * for one send or receive. SO_RCVTIMEO and SO_SNDTIMEO limit wait times.
 *
 * poll and select. A socket is waited on with aar_net_poll, at most
 * AAR_NET_POLL_MAX of them in one call (more: EINVAL). A descriptor that is
 * not a socket (a file or the console) is always ready for what was asked, so
 * a call that has one never waits. select takes descriptors below FD_SETSIZE
 * and reports an error or a hangup as readable (and writable, when asked);
 * its exceptfds is cleared, there is no out-of-band data.
 *
 * Names. getaddrinfo, getnameinfo and gethostbyname parse numeric addresses
 * in the app and ask aar_net_resolve only for a name; a service must be a
 * number, and getnameinfo always writes numeric text (the runtime has no
 * reverse lookup).
 *
 * errno follows the contract: AAR_E_AGAIN is EAGAIN, AAR_E_UNREACH is
 * EHOSTUNREACH, AAR_E_NOSPC is EMSGSIZE and so on (aar_net_errno in
 * syscalls.c); socket reports AAR_E_NOSYS as EAFNOSUPPORT and AAR_E_NOMEM as
 * ENOBUFS; a name that does not exist is EAI_NONAME.
 *
 * SPDX-License-Identifier: MIT
 */
#define _DEFAULT_SOURCE 1
#include "aar_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/time.h>
#include <sys/types.h>

#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>

const struct in6_addr in6addr_any = IN6ADDR_ANY_INIT;
const struct in6_addr in6addr_loopback = IN6ADDR_LOOPBACK_INIT;
int h_errno;

static int fail(int rc)
{
    errno = aar_net_errno(rc);
    return -1;
}

/* Seek reports BUSY while an open file has a retained async ticket. */
static int file_or_console(int fd)
{
    int64_t pos;
    int rc;

    if (fd < AAR_FD_BASE)
        return fd >= 0;
    rc = aar_file_seek(fd, 0, AAR_SEEK_CUR, &pos);
    return rc == AAR_OK || rc == AAR_E_BUSY;
}

static int sock_check(int fd)
{
    int kind = aar_sock_kind(fd);

    if (!kind)
        errno = file_or_console(fd) ? ENOTSOCK : EBADF;
    return kind;
}

/* ---- Addresses ---------------------------------------------------------- */

/* Converts a socket address of the caller. Returns 0 or an errno value. */
static int to_aar(const struct sockaddr *sa, socklen_t len, aar_sockaddr *out)
{
    sa_family_t family;

    memset(out, 0, sizeof *out);
    if (!sa)
        return EFAULT;
    if (len < sizeof family)
        return EINVAL;
    memcpy(&family, sa, sizeof family);
    if (family == AF_INET) {
        struct sockaddr_in in;

        if (len < sizeof in)
            return EINVAL;
        memcpy(&in, sa, sizeof in);
        out->family = AAR_AF_INET;
        out->port = ntohs(in.sin_port);
        memcpy(out->addr, &in.sin_addr, 4);
        return 0;
    }
    if (family == AF_INET6) {
        struct sockaddr_in6 in6;

        if (len < sizeof in6)
            return EINVAL;
        memcpy(&in6, sa, sizeof in6);
        out->family = AAR_AF_INET6;
        out->port = ntohs(in6.sin6_port);
        out->scope_id = in6.sin6_scope_id;
        memcpy(out->addr, &in6.sin6_addr, 16);
        return 0;
    }
    return EAFNOSUPPORT;
}

/* Writes a into the caller's buffer of *len bytes and puts the full length in
 * *len. Returns 0, or EAFNOSUPPORT for a family this header does not know. */
static int from_aar(const aar_sockaddr *a, struct sockaddr *sa, socklen_t *len)
{
    union {
        struct sockaddr_in in;
        struct sockaddr_in6 in6;
    } u;
    socklen_t full;

    memset(&u, 0, sizeof u);
    if (a->family == AAR_AF_INET) {
        u.in.sin_family = AF_INET;
        u.in.sin_port = htons(a->port);
        memcpy(&u.in.sin_addr, a->addr, 4);
        full = sizeof u.in;
    } else if (a->family == AAR_AF_INET6) {
        u.in6.sin6_family = AF_INET6;
        u.in6.sin6_port = htons(a->port);
        u.in6.sin6_scope_id = a->scope_id;
        memcpy(&u.in6.sin6_addr, a->addr, 16);
        full = sizeof u.in6;
    } else {
        return EAFNOSUPPORT;
    }
    memcpy(sa, &u, *len < full ? *len : full);
    *len = full;
    return 0;
}

/* The address a socket call returned, into the caller's addr and *len; a
 * family the header does not know leaves *len 0. */
static void give_address(const aar_sockaddr *a, struct sockaddr *addr,
                         socklen_t *len)
{
    if (!addr || !len)
        return;
    if (from_aar(a, addr, len) != 0)
        *len = 0;
}

/* ---- Sockets ------------------------------------------------------------ */

static int register_socket(int id, int kind)
{
    if (aar_sock_set_kind(id, kind) == 0)
        return id;
    (void)aar_net_close(id);
    errno = ENOBUFS;
    return -1;
}

int socket(int domain, int type, int protocol)
{
    int base = type & ~(SOCK_NONBLOCK | SOCK_CLOEXEC);
    uint32_t family;
    int id;

    if (domain == AF_INET) {
        family = AAR_AF_INET;
    } else if (domain == AF_INET6) {
        family = AAR_AF_INET6;
    } else {
        errno = EAFNOSUPPORT;
        return -1;
    }
    if (base != SOCK_STREAM && base != SOCK_DGRAM) {
        errno = EPROTOTYPE;
        return -1;
    }
    if (protocol != 0 &&
        !((protocol == IPPROTO_TCP && base == SOCK_STREAM) ||
          (protocol == IPPROTO_UDP && base == SOCK_DGRAM))) {
        errno = EPROTONOSUPPORT;
        return -1;
    }
    id = aar_net_socket(family, (uint32_t)base,
                        (type & SOCK_NONBLOCK) ? AAR_SOCKF_NONBLOCK : 0u);
    if (id < 0) {
        if (id == AAR_E_NOSYS)
            errno = EAFNOSUPPORT;
        else if (id == AAR_E_NOMEM)
            errno = ENOBUFS;
        else
            errno = aar_net_errno(id);
        return -1;
    }
    return register_socket(id, base);
}

int connect(int fd, const struct sockaddr *addr, socklen_t len)
{
    aar_sockaddr a;
    int e, rc;

    if (!sock_check(fd))
        return -1;
    e = to_aar(addr, len, &a);
    if (e) {
        errno = e;
        return -1;
    }
    rc = aar_net_connect(fd, &a);
    return rc == AAR_OK ? 0 : fail(rc);
}

int bind(int fd, const struct sockaddr *addr, socklen_t len)
{
    aar_sockaddr a;
    int e, rc;

    if (!sock_check(fd))
        return -1;
    e = to_aar(addr, len, &a);
    if (e) {
        errno = e;
        return -1;
    }
    rc = aar_net_bind(fd, &a);
    return rc == AAR_OK ? 0 : fail(rc);
}

int listen(int fd, int backlog)
{
    int rc;

    if (!sock_check(fd))
        return -1;
    rc = aar_net_listen(fd, backlog < 0 ? 0u : (uint32_t)backlog);
    return rc == AAR_OK ? 0 : fail(rc);
}

int accept(int fd, struct sockaddr *addr, socklen_t *len)
{
    aar_sockaddr peer;
    int kind = sock_check(fd);
    int id;

    if (!kind)
        return -1;
    if (addr && !len) {
        errno = EFAULT;
        return -1;
    }
    memset(&peer, 0, sizeof peer);
    id = aar_net_accept(fd, addr ? &peer : NULL);
    if (id < 0)
        return fail(id);
    id = register_socket(id, kind);
    if (id < 0)
        return -1;
    give_address(&peer, addr, len);
    return id;
}

/* MSG_* to AAR_NETF_*. MSG_PEEK is for recv only; MSG_NOSIGNAL has no effect. */
static int net_flags(int flags, int recv_call, uint32_t *out)
{
    uint32_t f = 0;

    if ((flags & ~(MSG_PEEK | MSG_DONTWAIT | MSG_NOSIGNAL)) != 0 ||
        ((flags & MSG_PEEK) != 0 && !recv_call)) {
        errno = EOPNOTSUPP;
        return -1;
    }
    if (flags & MSG_PEEK)
        f |= AAR_NETF_PEEK;
    if (flags & MSG_DONTWAIT)
        f |= AAR_NETF_DONTWAIT;
    *out = f;
    return 0;
}

ssize_t sendto(int fd, const void *buf, size_t len, int flags,
               const struct sockaddr *to, socklen_t tolen)
{
    static const char empty;
    aar_sockaddr a = {0};
    uint32_t f, chunk, sent = 0;
    int e, rc;

    if (!sock_check(fd))
        return -1;
    if (len != 0 && !buf) {
        errno = EFAULT;
        return -1;
    }
    if (net_flags(flags, 0, &f) != 0)
        return -1;
    if (to) {
        e = to_aar(to, tolen, &a);
        if (e) {
            errno = e;
            return -1;
        }
    }
    chunk = aar_socket_chunk(len);
    rc = aar_net_send(fd, buf ? buf : &empty, chunk, f, to ? &a : NULL, &sent);
    if (rc != AAR_OK)
        return fail(rc);
    if (sent > chunk) {
        errno = EIO;
        return -1;
    }
    return (ssize_t)sent;
}

ssize_t send(int fd, const void *buf, size_t len, int flags)
{
    return sendto(fd, buf, len, flags, NULL, 0);
}

ssize_t recvfrom(int fd, void *buf, size_t len, int flags,
                 struct sockaddr *from, socklen_t *fromlen)
{
    char empty;
    aar_sockaddr a;
    uint32_t f, chunk, got = 0;
    int rc;

    if (!sock_check(fd))
        return -1;
    if (len != 0 && !buf) {
        errno = EFAULT;
        return -1;
    }
    if (from && !fromlen) {
        errno = EFAULT;
        return -1;
    }
    if (net_flags(flags, 1, &f) != 0)
        return -1;
    memset(&a, 0, sizeof a);
    chunk = aar_socket_chunk(len);
    rc = aar_net_recv(fd, buf ? buf : &empty, chunk, f, from ? &a : NULL, &got);
    if (rc != AAR_OK)
        return fail(rc);
    if (got > chunk) {
        errno = EIO;
        return -1;
    }
    give_address(&a, from, fromlen);
    return (ssize_t)got;
}

ssize_t recv(int fd, void *buf, size_t len, int flags)
{
    return recvfrom(fd, buf, len, flags, NULL, NULL);
}

int shutdown(int fd, int how)
{
    int rc;

    if (!sock_check(fd))
        return -1;
    if (how != SHUT_RD && how != SHUT_WR && how != SHUT_RDWR) {
        errno = EINVAL;
        return -1;
    }
    rc = aar_net_shutdown(fd, (uint32_t)how);
    return rc == AAR_OK ? 0 : fail(rc);
}

static int name_of(int fd, uint32_t which, struct sockaddr *addr,
                   socklen_t *len)
{
    aar_sockaddr a;
    int rc;

    if (!sock_check(fd))
        return -1;
    if (!addr || !len) {
        errno = EFAULT;
        return -1;
    }
    memset(&a, 0, sizeof a);
    rc = aar_net_name(fd, which, &a);
    if (rc != AAR_OK)
        return fail(rc);
    if (from_aar(&a, addr, len) != 0) {
        errno = EIO;
        return -1;
    }
    return 0;
}

int getsockname(int fd, struct sockaddr *addr, socklen_t *len)
{
    return name_of(fd, AAR_NAME_LOCAL, addr, len);
}

int getpeername(int fd, struct sockaddr *addr, socklen_t *len)
{
    return name_of(fd, AAR_NAME_PEER, addr, len);
}

/* ---- Options ------------------------------------------------------------ */

enum { OPT_BOOL, OPT_SIZE, OPT_TIME };

/* The runtime option for a (level, name) the runtime has, and how its value
 * looks in POSIX. SO_ERROR and SO_TYPE are handled apart. */
static int option_of(int level, int name, uint32_t *aar, int *form)
{
    if (level == SOL_SOCKET) {
        switch (name) {
        case SO_REUSEADDR: *aar = AAR_SO_REUSEADDR;   *form = OPT_BOOL; return 0;
        case SO_KEEPALIVE: *aar = AAR_SO_KEEPALIVE;   *form = OPT_BOOL; return 0;
        case SO_BROADCAST: *aar = AAR_SO_BROADCAST;   *form = OPT_BOOL; return 0;
        case SO_RCVBUF:    *aar = AAR_SO_RCVBUF;      *form = OPT_SIZE; return 0;
        case SO_SNDBUF:    *aar = AAR_SO_SNDBUF;      *form = OPT_SIZE; return 0;
        case SO_RCVTIMEO:  *aar = AAR_SO_RCVTIMEO_MS; *form = OPT_TIME; return 0;
        case SO_SNDTIMEO:  *aar = AAR_SO_SNDTIMEO_MS; *form = OPT_TIME; return 0;
        default: break;
        }
    } else if (level == IPPROTO_TCP && name == TCP_NODELAY) {
        *aar = AAR_TCP_NODELAY;
        *form = OPT_BOOL;
        return 0;
    }
    return -1;
}

int setsockopt(int fd, int level, int name, const void *value, socklen_t len)
{
    uint32_t aar, v;
    int form, rc;

    if (!sock_check(fd))
        return -1;
    if (option_of(level, name, &aar, &form) != 0) {
        errno = ENOPROTOOPT;
        return -1;
    }
    if (!value) {
        errno = EFAULT;
        return -1;
    }
    if (form == OPT_TIME) {
        struct timeval tv;
        uint64_t ms;

        if (len < sizeof tv) {
            errno = EINVAL;
            return -1;
        }
        memcpy(&tv, value, sizeof tv);
        if (tv.tv_sec < 0 || tv.tv_usec < 0 || tv.tv_usec >= 1000000) {
            errno = EINVAL;
            return -1;
        }
        /* A timeout that is not 0 must not become 0, which means no limit. */
        if ((uint64_t)tv.tv_sec > UINT32_MAX / 1000u) {
            v = UINT32_MAX;
        } else {
            ms = (uint64_t)tv.tv_sec * 1000u +
                 ((uint64_t)tv.tv_usec + 999u) / 1000u;
            v = ms > UINT32_MAX ? UINT32_MAX : (uint32_t)ms;
        }
    } else {
        int x;

        if (len < sizeof x) {
            errno = EINVAL;
            return -1;
        }
        memcpy(&x, value, sizeof x);
        if (form == OPT_BOOL) {
            v = x != 0;
        } else if (x < 0) {
            errno = EINVAL;
            return -1;
        } else {
            v = (uint32_t)x;
        }
    }
    rc = aar_net_set_option(fd, aar, v);
    return rc == AAR_OK ? 0 : fail(rc);
}

int getsockopt(int fd, int level, int name, void *value, socklen_t *len)
{
    uint32_t aar = 0, v = 0;
    int form = OPT_SIZE;
    int kind, rc, x;

    kind = sock_check(fd);
    if (!kind)
        return -1;
    if (!value || !len) {
        errno = EFAULT;
        return -1;
    }
    if (level == SOL_SOCKET && (name == SO_TYPE || name == SO_ERROR)) {
        if (*len < sizeof x) {
            errno = EINVAL;
            return -1;
        }
        if (name == SO_TYPE) {
            x = kind;
        } else {
            rc = aar_net_get_option(fd, AAR_SO_ERROR, &v);
            if (rc != AAR_OK)
                return fail(rc);
            x = (int32_t)v != 0 ? aar_net_errno((int32_t)v) : 0;
        }
        memcpy(value, &x, sizeof x);
        *len = sizeof x;
        return 0;
    }
    if (option_of(level, name, &aar, &form) != 0) {
        errno = ENOPROTOOPT;
        return -1;
    }
    if (*len < (form == OPT_TIME ? sizeof(struct timeval) : sizeof x)) {
        errno = EINVAL;
        return -1;
    }
    rc = aar_net_get_option(fd, aar, &v);
    if (rc != AAR_OK)
        return fail(rc);
    if (form == OPT_TIME) {
        struct timeval tv;

        memset(&tv, 0, sizeof tv);
        tv.tv_sec = (time_t)(v / 1000u);
        tv.tv_usec = (suseconds_t)(v % 1000u) * 1000;
        memcpy(value, &tv, sizeof tv);
        *len = sizeof tv;
        return 0;
    }
    x = form == OPT_BOOL ? v != 0 : (v > (uint32_t)INT_MAX ? INT_MAX : (int)v);
    memcpy(value, &x, sizeof x);
    *len = sizeof x;
    return 0;
}

/* ---- fcntl and ioctl ---------------------------------------------------- */

static int set_nonblock(int fd, int on)
{
    int rc = aar_net_set_option(fd, AAR_SO_NONBLOCK, on ? 1u : 0u);

    return rc == AAR_OK ? 0 : fail(rc);
}

/* newlib's public fcntl is an ENOSYS stub. It does not call _fcntl. */
int fcntl(int fd, int cmd, ...)
{
    va_list ap;
    uint32_t v = 0;
    int arg, rc;

    if (!aar_sock_kind(fd)) {
        errno = file_or_console(fd) ? ENOSYS : EBADF;
        return -1;
    }
    switch (cmd) {
    case F_GETFL:
        rc = aar_net_get_option(fd, AAR_SO_NONBLOCK, &v);
        if (rc != AAR_OK)
            return fail(rc);
        return O_RDWR | (v ? O_NONBLOCK : 0);
    case F_SETFL:
        va_start(ap, cmd);
        arg = va_arg(ap, int);
        va_end(ap);
        /* Only the runtime's nonblocking flag can change on a socket. */
        return set_nonblock(fd, (arg & O_NONBLOCK) != 0);
    default:
        errno = ENOSYS;
        return -1;
    }
}

int ioctl(int fd, unsigned long request, ...)
{
    va_list ap;
    int *p;
    uint32_t v = 0;
    int rc;

    if (!aar_sock_kind(fd) || (request != FIONBIO && request != FIONREAD)) {
        errno = aar_sock_kind(fd) || file_or_console(fd) ? ENOTTY : EBADF;
        return -1;
    }
    va_start(ap, request);
    p = va_arg(ap, int *);
    va_end(ap);
    if (!p) {
        errno = EFAULT;
        return -1;
    }
    if (request == FIONBIO)
        return set_nonblock(fd, *p != 0);
    rc = aar_net_get_option(fd, AAR_SO_NREAD, &v);
    if (rc != AAR_OK)
        return fail(rc);
    *p = v > (uint32_t)INT_MAX ? INT_MAX : (int)v;
    return 0;
}

/* ---- poll and select ---------------------------------------------------- */

/* Split finite waits that do not fit in one runtime request. UINT64_MAX
 * represents an infinite POSIX wait, not a long finite timeout. */
static int wait_poll(aar_pollfd *fds, uint32_t n, uint64_t us)
{
    const uint32_t cap = AAR_NET_WAIT_FOREVER - 1u;

    if (n == 0) {
        while (us) {
            uint32_t part = us > cap ? cap : (uint32_t)us;

            if (aar_should_stop())
                return fail(AAR_E_IO);
            aar_sleep_us(part);
            if (aar_should_stop())
                return fail(AAR_E_IO);
            if (us != UINT64_MAX)
                us -= part;
        }
        return 0;
    }
    for (;;) {
        uint32_t part = us == UINT64_MAX ? AAR_NET_WAIT_FOREVER :
                        us > cap ? cap : (uint32_t)us;
        uint32_t ready = 0;
        int rc = aar_net_poll(fds, n, part, &ready);

        if (rc != AAR_OK)
            return fail(rc);
        if (ready || us <= part || part == AAR_NET_WAIT_FOREVER)
            return 0;
        us -= part;
    }
}

int poll(struct pollfd *fds, nfds_t nfds, int timeout)
{
    aar_pollfd ap[AAR_NET_POLL_MAX];
    nfds_t index[AAR_NET_POLL_MAX];
    uint32_t n = 0;
    uint64_t us;
    int ready = 0;
    nfds_t i;
    uint32_t k;

    if (nfds != 0 && !fds) {
        errno = EFAULT;
        return -1;
    }
    for (i = 0; i < nfds; i++) {
        struct pollfd *p = &fds[i];
        uint16_t ev = 0;

        p->revents = 0;
        if (p->fd < 0)
            continue;
        if (p->events & (POLLIN | POLLRDNORM))
            ev |= AAR_POLL_IN;
        if (p->events & (POLLOUT | POLLWRNORM))
            ev |= AAR_POLL_OUT;
        if (aar_sock_kind(p->fd)) {
            if (n == AAR_NET_POLL_MAX) {
                errno = EINVAL;
                return -1;
            }
            ap[n].id = p->fd;
            ap[n].events = ev;
            ap[n].revents = 0;
            index[n++] = i;
        } else {
            if (file_or_console(p->fd))
                p->revents = p->events & (POLLIN | POLLRDNORM | POLLOUT | POLLWRNORM);
            else
                p->revents = POLLNVAL;
            ready += p->revents != 0;
        }
    }
    us = ready ? 0u : timeout < 0 ? UINT64_MAX : (uint64_t)timeout * 1000u;
    if (wait_poll(ap, n, us) < 0)
        return -1;
    for (k = 0; k < n; k++) {
        uint16_t rv = ap[k].revents;
        short r = 0;

        if (rv & AAR_POLL_IN)
            r |= fds[index[k]].events & (POLLIN | POLLRDNORM);
        if (rv & AAR_POLL_OUT)
            r |= fds[index[k]].events & (POLLOUT | POLLWRNORM);
        if (rv & AAR_POLL_ERR)
            r |= POLLERR;
        if (rv & AAR_POLL_HUP)
            r |= POLLHUP;
        if (rv & AAR_POLL_NVAL)
            r |= POLLNVAL;
        fds[index[k]].revents = r;
        if (r)
            ready++;
    }
    return ready;
}

int select(int nfds, fd_set *rd, fd_set *wr, fd_set *ex, struct timeval *timeout)
{
    aar_pollfd ap[AAR_NET_POLL_MAX];
    fd_set r_out, w_out;
    uint32_t n = 0;
    uint64_t us;
    int fd, files = 0, count = 0;
    uint32_t k;

    if (nfds < 0 || nfds > FD_SETSIZE) {
        errno = EINVAL;
        return -1;
    }
    if (timeout && (timeout->tv_sec < 0 || timeout->tv_usec < 0 ||
                    timeout->tv_usec >= 1000000)) {
        errno = EINVAL;
        return -1;
    }
    FD_ZERO(&r_out);
    FD_ZERO(&w_out);
    for (fd = 0; fd < nfds; fd++) {
        int want_r = rd && FD_ISSET(fd, rd);
        int want_w = wr && FD_ISSET(fd, wr);

        if (!want_r && !want_w && !(ex && FD_ISSET(fd, ex)))
            continue;
        if (aar_sock_kind(fd)) {
            if (!want_r && !want_w)
                continue; /* no out-of-band data to watch */
            if (n == AAR_NET_POLL_MAX) {
                errno = EINVAL;
                return -1;
            }
            ap[n].id = fd;
            ap[n].events = (uint16_t)((want_r ? AAR_POLL_IN : 0u) |
                                      (want_w ? AAR_POLL_OUT : 0u));
            ap[n].revents = 0;
            n++;
        } else {
            if (!file_or_console(fd)) {
                errno = EBADF;
                return -1;
            }
            /* A file or the console: always ready. */
            if (want_r)
                FD_SET(fd, &r_out);
            if (want_w)
                FD_SET(fd, &w_out);
            files += want_r || want_w;
        }
    }
    if (files) {
        us = 0;
    } else if (!timeout) {
        us = UINT64_MAX;
    } else if ((uint64_t)timeout->tv_sec > (UINT64_MAX - 1000000u) / 1000000u) {
        us = UINT64_MAX - 1u;
    } else {
        us = (uint64_t)timeout->tv_sec * 1000000u + (uint32_t)timeout->tv_usec;
    }
    if (wait_poll(ap, n, us) < 0)
        return -1;
    for (k = 0; k < n; k++) {
        uint16_t rv = ap[k].revents;
        int id = ap[k].id;

        if (rv & AAR_POLL_NVAL) {
            errno = EBADF;
            return -1;
        }
        if ((rv & (AAR_POLL_IN | AAR_POLL_HUP | AAR_POLL_ERR)) && rd &&
            FD_ISSET(id, rd))
            FD_SET(id, &r_out);
        if ((rv & (AAR_POLL_OUT | AAR_POLL_HUP | AAR_POLL_ERR)) && wr &&
            FD_ISSET(id, wr))
            FD_SET(id, &w_out);
    }
    for (fd = 0; fd < nfds; fd++)
        count += (FD_ISSET(fd, &r_out) != 0) + (FD_ISSET(fd, &w_out) != 0);
    if (rd)
        *rd = r_out;
    if (wr)
        *wr = w_out;
    if (ex)
        FD_ZERO(ex);
    return count;
}

/* ---- Address text ------------------------------------------------------- */

static int hexval(int c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

/* Dotted decimal with four parts, no leading zeros (inet_pton's IPv4). */
static int pton4(const char *s, uint8_t out[4])
{
    uint8_t tmp[4];
    unsigned val = 0;
    int octets = 0, digits = 0;

    for (;; s++) {
        char c = *s;

        if (c >= '0' && c <= '9') {
            if (digits != 0 && val == 0)
                return 0;
            val = val * 10u + (unsigned)(c - '0');
            digits++;
            if (val > 255u)
                return 0;
        } else if (c == '.' || c == '\0') {
            if (digits == 0 || octets == 4)
                return 0;
            tmp[octets++] = (uint8_t)val;
            val = 0;
            digits = 0;
            if (c == '\0')
                break;
        } else {
            return 0;
        }
    }
    if (octets != 4)
        return 0;
    memcpy(out, tmp, 4);
    return 1;
}

static int pton6(const char *src, uint8_t out[16])
{
    uint8_t tmp[16];
    uint8_t *tp = tmp, *endp = tmp + 16, *colonp = NULL;
    const char *curtok;
    unsigned val = 0;
    int ch, seen = 0;

    memset(tmp, 0, sizeof tmp);
    if (*src == ':' && *++src != ':')
        return 0;
    curtok = src;
    while ((ch = (unsigned char)*src++) != '\0') {
        int d = hexval(ch);

        if (d >= 0) {
            if (seen >= 4)
                return 0;
            val = (val << 4) | (unsigned)d;
            seen++;
            continue;
        }
        if (ch == ':') {
            curtok = src;
            if (!seen) {
                if (colonp)
                    return 0;
                colonp = tp;
                continue;
            }
            if (*src == '\0' || endp - tp < 2)
                return 0;
            *tp++ = (uint8_t)(val >> 8);
            *tp++ = (uint8_t)val;
            seen = 0;
            val = 0;
            continue;
        }
        if (ch == '.' && endp - tp >= 4 && pton4(curtok, tp)) {
            tp += 4;
            seen = 0;
            break;
        }
        return 0;
    }
    if (seen) {
        if (endp - tp < 2)
            return 0;
        *tp++ = (uint8_t)(val >> 8);
        *tp++ = (uint8_t)val;
    }
    if (colonp) {
        ptrdiff_t n = tp - colonp;
        ptrdiff_t i;

        if (tp == endp)
            return 0;
        for (i = 1; i <= n; i++) {
            endp[-i] = colonp[n - i];
            colonp[n - i] = 0;
        }
        tp = endp;
    }
    if (tp != endp)
        return 0;
    memcpy(out, tmp, 16);
    return 1;
}

int inet_pton(int af, const char *text, void *dst)
{
    if (af == AF_INET)
        return pton4(text, (uint8_t *)dst);
    if (af == AF_INET6)
        return pton6(text, (uint8_t *)dst);
    errno = EAFNOSUPPORT;
    return -1;
}

/* Writes the decimal text of v at p; returns the length. */
static size_t put_dec(char *p, unsigned v)
{
    char rev[10];
    size_t n = 0, i;

    do {
        rev[n++] = (char)('0' + v % 10u);
        v /= 10u;
    } while (v != 0);
    for (i = 0; i < n; i++)
        p[i] = rev[n - 1 - i];
    return n;
}

static size_t put_hex(char *p, unsigned v)
{
    static const char digits[] = "0123456789abcdef";
    char rev[4];
    size_t n = 0, i;

    do {
        rev[n++] = digits[v & 15u];
        v >>= 4;
    } while (v != 0);
    for (i = 0; i < n; i++)
        p[i] = rev[n - 1 - i];
    return n;
}

/* a.b.c.d with its NUL; returns the length without it. */
static size_t ntop4(const uint8_t *src, char *dst)
{
    size_t n = 0;
    int i;

    for (i = 0; i < 4; i++) {
        if (i)
            dst[n++] = '.';
        n += put_dec(dst + n, src[i]);
    }
    dst[n] = '\0';
    return n;
}

/* RFC 5952 text: the longest run of zero groups (the first, on a tie) of at
 * least two becomes "::", an IPv4-mapped address ends in dotted decimal. */
static size_t ntop6(const uint8_t *src, char *dst)
{
    uint16_t w[8];
    int best_base = -1, best_len = 0, cur_base = -1, cur_len = 0;
    char *tp = dst;
    int i;

    for (i = 0; i < 8; i++)
        w[i] = (uint16_t)((src[2 * i] << 8) | src[2 * i + 1]);
    for (i = 0; i < 8; i++) {
        if (w[i] == 0) {
            if (cur_base == -1) {
                cur_base = i;
                cur_len = 1;
            } else {
                cur_len++;
            }
        } else if (cur_base != -1) {
            if (best_base == -1 || cur_len > best_len) {
                best_base = cur_base;
                best_len = cur_len;
            }
            cur_base = -1;
        }
    }
    if (cur_base != -1 && (best_base == -1 || cur_len > best_len)) {
        best_base = cur_base;
        best_len = cur_len;
    }
    if (best_len < 2)
        best_base = -1;
    for (i = 0; i < 8; i++) {
        if (best_base != -1 && i >= best_base && i < best_base + best_len) {
            if (i == best_base)
                *tp++ = ':';
            continue;
        }
        if (i != 0)
            *tp++ = ':';
        if (i == 6 && best_base == 0 && (best_len == 6 ||
                                         (best_len == 5 && w[5] == 0xffff))) {
            tp += ntop4(src + 12, tp);
            return (size_t)(tp - dst);
        }
        tp += put_hex(tp, w[i]);
    }
    if (best_base != -1 && best_base + best_len == 8)
        *tp++ = ':';
    *tp = '\0';
    return (size_t)(tp - dst);
}

const char *inet_ntop(int af, const void *src, char *dst, socklen_t size)
{
    char tmp[INET6_ADDRSTRLEN];
    size_t n;

    if (af == AF_INET) {
        n = ntop4((const uint8_t *)src, tmp);
    } else if (af == AF_INET6) {
        n = ntop6((const uint8_t *)src, tmp);
    } else {
        errno = EAFNOSUPPORT;
        return NULL;
    }
    if (n + 1 > size) {
        errno = ENOSPC;
        return NULL;
    }
    memcpy(dst, tmp, n + 1);
    return dst;
}

/* One number of inet_aton: decimal, 0x hexadecimal or 0 octal. */
static int aton_part(const char **pp, uint32_t *out)
{
    const char *p = *pp;
    uint64_t v = 0;
    int base = 10, digits = 0;

    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        base = 16;
        p += 2;
    } else if (p[0] == '0') {
        base = 8;
    }
    for (;; p++) {
        int d = hexval((unsigned char)*p);

        if (d < 0 || d >= base)
            break;
        v = v * (unsigned)base + (unsigned)d;
        digits++;
        if (v > 0xffffffffu)
            return 0;
    }
    if (digits == 0)
        return 0;
    *pp = p;
    *out = (uint32_t)v;
    return 1;
}

int inet_aton(const char *text, struct in_addr *out)
{
    uint32_t part[4];
    uint32_t val;
    int n = 0;

    for (;;) {
        if (!aton_part(&text, &part[n]))
            return 0;
        n++;
        if (*text != '.')
            break;
        if (n == 4)
            return 0;
        text++;
    }
    if (*text != '\0' && *text != ' ' && *text != '\t' && *text != '\n' &&
        *text != '\r')
        return 0;
    switch (n) {
    case 1:
        val = part[0];
        break;
    case 2:
        if (part[0] > 255u || part[1] > 0xffffffu)
            return 0;
        val = (part[0] << 24) | part[1];
        break;
    case 3:
        if (part[0] > 255u || part[1] > 255u || part[2] > 0xffffu)
            return 0;
        val = (part[0] << 24) | (part[1] << 16) | part[2];
        break;
    default:
        if (part[0] > 255u || part[1] > 255u || part[2] > 255u || part[3] > 255u)
            return 0;
        val = (part[0] << 24) | (part[1] << 16) | (part[2] << 8) | part[3];
        break;
    }
    if (out)
        out->s_addr = htonl(val);
    return 1;
}

in_addr_t inet_addr(const char *text)
{
    struct in_addr a;

    return inet_aton(text, &a) ? a.s_addr : INADDR_NONE;
}

char *inet_ntoa(struct in_addr addr)
{
    static char text[INET_ADDRSTRLEN];

    (void)ntop4((const uint8_t *)&addr.s_addr, text);
    return text;
}

/* ---- Names -------------------------------------------------------------- */

/* A numeric host in `host`, with an optional %<number> scope id on IPv6.
 * 1: parsed into *a (port 0). 0: not numeric text. -1: numeric, but not of
 * the family asked for (AAR_AF_INET, AAR_AF_INET6, or 0 for any). */
static int numeric_host(const char *host, uint32_t family, aar_sockaddr *a)
{
    char text[INET6_ADDRSTRLEN];
    const char *pct;
    size_t n;

    memset(a, 0, sizeof *a);
    if (strchr(host, ':') == NULL) {
        if (!pton4(host, a->addr))
            return 0;
        a->family = AAR_AF_INET;
        return family == 0 || family == AAR_AF_INET ? 1 : -1;
    }
    pct = strchr(host, '%');
    n = pct ? (size_t)(pct - host) : strlen(host);
    if (n == 0 || n >= sizeof text)
        return 0;
    memcpy(text, host, n);
    text[n] = '\0';
    if (!pton6(text, a->addr))
        return 0;
    if (pct) {
        uint32_t scope = 0;
        const char *s = pct + 1;

        if (*s == '\0')
            return 0;
        for (; *s; s++) {
            uint32_t digit = (uint32_t)(*s - '0');

            if (digit > 9 || scope > (UINT32_MAX - digit) / 10u)
                return 0;
            scope = scope * 10u + digit;
        }
        a->scope_id = scope;
    }
    a->family = AAR_AF_INET6;
    return family == 0 || family == AAR_AF_INET6 ? 1 : -1;
}

const char *gai_strerror(int code)
{
    switch (code) {
    case 0:            return "Success";
    case EAI_BADFLAGS: return "Bad value for ai_flags";
    case EAI_NONAME:   return "Name or service not known";
    case EAI_AGAIN:    return "Temporary failure in name resolution";
    case EAI_FAIL:     return "Non-recoverable failure in name resolution";
    case EAI_FAMILY:   return "ai_family not supported";
    case EAI_SOCKTYPE: return "ai_socktype not supported";
    case EAI_SERVICE:  return "Servname not supported for ai_socktype";
    case EAI_MEMORY:   return "Memory allocation failure";
    case EAI_SYSTEM:   return "System error";
    case EAI_OVERFLOW: return "Result too large for supplied buffer";
    default:           return "Unknown error";
    }
}

/* One result: the addrinfo and its address in one allocation. */
struct ai_node {
    struct addrinfo ai;
    union {
        struct sockaddr_in in;
        struct sockaddr_in6 in6;
    } sa;
};

void freeaddrinfo(struct addrinfo *res)
{
    while (res) {
        struct addrinfo *next = res->ai_next;

        free(res->ai_canonname);
        free((struct ai_node *)(void *)res);
        res = next;
    }
}

/* The result of resolving `host`: 0 with the addresses in out[0..*n), or
 * an EAI_* code (EAI_SYSTEM with errno set). */
static int resolve_name(const char *host, uint32_t family, aar_sockaddr *out,
                        uint32_t *n)
{
    size_t len = strlen(host);
    int rc;

    *n = 0;
    if (len == 0 || len > AAR_NET_HOST_MAX)
        return EAI_NONAME;
    rc = aar_net_resolve(host, family, out, AAR_NET_RESOLVE_MAX, n);
    if (rc == AAR_OK) {
        if (*n > AAR_NET_RESOLVE_MAX)
            *n = AAR_NET_RESOLVE_MAX;
        return *n == 0 ? EAI_NONAME : 0;
    }
    if (rc == AAR_E_NOHOST || rc == AAR_E_INVAL)
        return EAI_NONAME;
    if (rc == AAR_E_TIMEDOUT)
        return EAI_AGAIN;
    errno = aar_net_errno(rc);
    return EAI_SYSTEM;
}

/* A service given as a number. */
static int parse_service(const char *s, int flags, uint16_t *port)
{
    unsigned long v = 0;
    const char *p = s;

    if (*p == '\0')
        return EAI_NONAME;
    for (; *p; p++) {
        if (*p < '0' || *p > '9')
            return (flags & AI_NUMERICSERV) ? EAI_NONAME : EAI_SERVICE;
        v = v * 10u + (unsigned long)(*p - '0');
        if (v > 65535u)
            return EAI_SERVICE;
    }
    *port = (uint16_t)v;
    return 0;
}

int getaddrinfo(const char *node, const char *service,
                const struct addrinfo *hints, struct addrinfo **res)
{
    static const int all_flags = AI_PASSIVE | AI_CANONNAME | AI_NUMERICHOST |
                                 AI_NUMERICSERV;
    aar_sockaddr addrs[AAR_NET_RESOLVE_MAX];
    int types[2];
    int flags = 0, family = AF_UNSPEC, socktype = 0, protocol = 0;
    uint32_t afam = 0, n = 0, i;
    uint16_t port = 0;
    int ntypes = 0, t, code;
    struct addrinfo *head = NULL, **tail = &head;

    if (!res)
        return EAI_FAIL;
    *res = NULL;
    if (hints) {
        flags = hints->ai_flags;
        family = hints->ai_family;
        socktype = hints->ai_socktype;
        protocol = hints->ai_protocol;
    }
    if ((flags & ~all_flags) != 0)
        return EAI_BADFLAGS;
    if (family == AF_INET)
        afam = AAR_AF_INET;
    else if (family == AF_INET6)
        afam = AAR_AF_INET6;
    else if (family != AF_UNSPEC)
        return EAI_FAMILY;
    if (socktype != 0 && socktype != SOCK_STREAM && socktype != SOCK_DGRAM)
        return EAI_SOCKTYPE;
    if (protocol != 0 && protocol != IPPROTO_TCP && protocol != IPPROTO_UDP)
        return EAI_SOCKTYPE;
    if ((protocol == IPPROTO_TCP && socktype == SOCK_DGRAM) ||
        (protocol == IPPROTO_UDP && socktype == SOCK_STREAM))
        return EAI_SOCKTYPE;
    if (!node && !service)
        return EAI_NONAME;
    if ((flags & AI_CANONNAME) && !node)
        return EAI_BADFLAGS;
    if (service) {
        code = parse_service(service, flags, &port);
        if (code)
            return code;
    }

    if (socktype != 0) {
        types[ntypes++] = socktype;
    } else if (protocol == IPPROTO_TCP) {
        types[ntypes++] = SOCK_STREAM;
    } else if (protocol == IPPROTO_UDP) {
        types[ntypes++] = SOCK_DGRAM;
    } else {
        types[ntypes++] = SOCK_STREAM;
        types[ntypes++] = SOCK_DGRAM;
    }

    if (!node) {
        /* No host: the wildcard to bind, the loopback to connect. */
        int passive = (flags & AI_PASSIVE) != 0;

        if (afam != AAR_AF_INET6) {
            memset(&addrs[n], 0, sizeof addrs[n]);
            addrs[n].family = AAR_AF_INET;
            if (!passive) {
                addrs[n].addr[0] = 127;
                addrs[n].addr[3] = 1;
            }
            n++;
        }
        if (afam != AAR_AF_INET) {
            memset(&addrs[n], 0, sizeof addrs[n]);
            addrs[n].family = AAR_AF_INET6;
            if (!passive)
                addrs[n].addr[15] = 1;
            n++;
        }
    } else {
        int num = numeric_host(node, afam, &addrs[0]);

        if (num > 0) {
            n = 1;
        } else if (num < 0 || (flags & AI_NUMERICHOST)) {
            return EAI_NONAME;
        } else {
            code = resolve_name(node, afam, addrs, &n);
            if (code)
                return code;
        }
    }

    for (i = 0; i < n; i++) {
        addrs[i].port = port;
        for (t = 0; t < ntypes; t++) {
            struct ai_node *nd = (struct ai_node *)calloc(1, sizeof *nd);
            socklen_t cap = sizeof nd->sa;

            if (!nd) {
                freeaddrinfo(head);
                return EAI_MEMORY;
            }
            if (from_aar(&addrs[i], (struct sockaddr *)&nd->sa, &cap) != 0) {
                free(nd);
                continue;
            }
            nd->ai.ai_family = addrs[i].family == AAR_AF_INET ? AF_INET : AF_INET6;
            nd->ai.ai_socktype = types[t];
            nd->ai.ai_protocol = types[t] == SOCK_STREAM ? IPPROTO_TCP : IPPROTO_UDP;
            nd->ai.ai_addrlen = cap;
            nd->ai.ai_addr = (struct sockaddr *)&nd->sa;
            if ((flags & AI_CANONNAME) && head == NULL) {
                nd->ai.ai_canonname = strdup(node);
                if (!nd->ai.ai_canonname) {
                    free(nd);
                    freeaddrinfo(head);
                    return EAI_MEMORY;
                }
            }
            *tail = &nd->ai;
            tail = &nd->ai.ai_next;
        }
    }
    if (!head)
        return EAI_NONAME;
    *res = head;
    return 0;
}

int getnameinfo(const struct sockaddr *sa, socklen_t salen, char *host,
                socklen_t hostlen, char *serv, socklen_t servlen, int flags)
{
    char htext[INET6_ADDRSTRLEN + 12];
    char stext[8];
    aar_sockaddr a;
    size_t hn = 0, sn;

    if ((flags & ~(NI_NUMERICHOST | NI_NUMERICSERV | NI_NOFQDN | NI_NAMEREQD |
                   NI_DGRAM)) != 0)
        return EAI_BADFLAGS;
    if (to_aar(sa, salen, &a) != 0)
        return EAI_FAMILY;
    if ((!host || hostlen == 0) && (!serv || servlen == 0))
        return EAI_NONAME;
    if (host && hostlen != 0) {
        if ((flags & (NI_NUMERICHOST | NI_NAMEREQD)) == NI_NAMEREQD)
            return EAI_NONAME; /* the runtime has no reverse lookup */
        if (a.family == AAR_AF_INET) {
            hn = ntop4(a.addr, htext);
        } else {
            hn = ntop6(a.addr, htext);
            if (a.scope_id != 0) {
                htext[hn++] = '%';
                hn += put_dec(htext + hn, a.scope_id);
                htext[hn] = '\0';
            }
        }
        if (hn + 1 > hostlen)
            return EAI_OVERFLOW;
    }
    sn = put_dec(stext, a.port);
    stext[sn] = '\0';
    if (serv && servlen != 0 && sn + 1 > servlen)
        return EAI_OVERFLOW;
    if (host && hostlen != 0)
        memcpy(host, htext, hn + 1);
    if (serv && servlen != 0)
        memcpy(serv, stext, sn + 1);
    return 0;
}

struct hostent *gethostbyname(const char *name)
{
    static struct hostent he;
    static char canon[AAR_NET_HOST_MAX + 1];
    static char addr_store[AAR_NET_RESOLVE_MAX][4];
    static char *addr_list[AAR_NET_RESOLVE_MAX + 1];
    static char *no_aliases[1];
    aar_sockaddr addrs[AAR_NET_RESOLVE_MAX];
    uint32_t n = 0, i, kept = 0;
    size_t len;
    int num;

    if (!name || (len = strlen(name)) == 0 || len > AAR_NET_HOST_MAX) {
        h_errno = HOST_NOT_FOUND;
        return NULL;
    }
    num = numeric_host(name, AAR_AF_INET, &addrs[0]);
    if (num > 0) {
        n = 1;
    } else if (num < 0 || strchr(name, ':') != NULL) {
        h_errno = HOST_NOT_FOUND;
        return NULL;
    } else {
        int rc = aar_net_resolve(name, AAR_AF_INET, addrs, AAR_NET_RESOLVE_MAX, &n);

        if (rc != AAR_OK) {
            h_errno = (rc == AAR_E_NOHOST || rc == AAR_E_INVAL) ? HOST_NOT_FOUND :
                      rc == AAR_E_TIMEDOUT ? TRY_AGAIN : NO_RECOVERY;
            return NULL;
        }
        if (n > AAR_NET_RESOLVE_MAX)
            n = AAR_NET_RESOLVE_MAX;
    }
    for (i = 0; i < n; i++) {
        if (addrs[i].family != AAR_AF_INET)
            continue;
        memcpy(addr_store[kept], addrs[i].addr, 4);
        addr_list[kept] = addr_store[kept];
        kept++;
    }
    if (kept == 0) {
        h_errno = NO_DATA;
        return NULL;
    }
    addr_list[kept] = NULL;
    memcpy(canon, name, len + 1);
    he.h_name = canon;
    he.h_aliases = no_aliases;
    he.h_addrtype = AF_INET;
    he.h_length = 4;
    he.h_addr_list = addr_list;
    return &he;
}
