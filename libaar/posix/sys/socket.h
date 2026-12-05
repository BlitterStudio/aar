/*
 * POSIX sockets for AAR apps that link the libc flavour of libaar. newlib has
 * no socket headers; this one, with netinet/in.h, netinet/tcp.h, arpa/inet.h,
 * netdb.h, poll.h and sys/ioctl.h, sits in libaar/posix, which mk/aar.mk and
 * cmake/aar.cmake add to the include path of a libc build (not a freestanding
 * one). The calls are in libaar's syscalls.c over the aar_net_* table slots
 * of AAR_GROUP_NET; a runtime without the group answers them with an error.
 *
 * AF_INET and AF_INET6, SOCK_STREAM and SOCK_DGRAM only. The values follow
 * Linux and do not clash with newlib's errno.h and fcntl.h. The socket
 * ids of the runtime are file descriptors: read, write and close work on
 * them, and a socket shares the descriptor space with files.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef AAR_POSIX_SYS_SOCKET_H
#define AAR_POSIX_SYS_SOCKET_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef _SOCKLEN_T_DECLARED
#define _SOCKLEN_T_DECLARED
typedef uint32_t socklen_t;
#endif

#ifndef _SA_FAMILY_T_DECLARED
#define _SA_FAMILY_T_DECLARED
typedef uint16_t sa_family_t;
#endif

#define AF_UNSPEC 0
#define AF_INET   2
#define AF_INET6  10
#define PF_UNSPEC AF_UNSPEC
#define PF_INET   AF_INET
#define PF_INET6  AF_INET6

#define SOCK_STREAM 1
#define SOCK_DGRAM  2
/* OR-ed into the type of socket(). SOCK_NONBLOCK is the value of newlib's
 * O_NONBLOCK; SOCK_CLOEXEC is accepted and has no effect (no exec). */
#define SOCK_NONBLOCK 0x4000
#define SOCK_CLOEXEC  0x40000

#define SOL_SOCKET   1
#define SO_REUSEADDR 2
#define SO_TYPE      3
#define SO_ERROR     4
#define SO_BROADCAST 6
#define SO_SNDBUF    7
#define SO_RCVBUF    8
#define SO_KEEPALIVE 9
#define SO_RCVTIMEO  20
#define SO_SNDTIMEO  21

#define SOMAXCONN 128

#define MSG_PEEK     0x02
#define MSG_DONTWAIT 0x40
#define MSG_NOSIGNAL 0x4000 /* accepted, no effect: there are no signals */

#define SHUT_RD   0
#define SHUT_WR   1
#define SHUT_RDWR 2

struct sockaddr {
    sa_family_t sa_family;
    char        sa_data[14];
};

/* Large enough, and aligned, for every address family of this header. */
struct sockaddr_storage {
    sa_family_t ss_family;
    char        __ss_pad[126];
} __attribute__((aligned(8)));

int socket(int domain, int type, int protocol);
int connect(int fd, const struct sockaddr *addr, socklen_t len);
int bind(int fd, const struct sockaddr *addr, socklen_t len);
int listen(int fd, int backlog);
int accept(int fd, struct sockaddr *addr, socklen_t *len);
ssize_t send(int fd, const void *buf, size_t len, int flags);
ssize_t recv(int fd, void *buf, size_t len, int flags);
ssize_t sendto(int fd, const void *buf, size_t len, int flags,
               const struct sockaddr *to, socklen_t tolen);
ssize_t recvfrom(int fd, void *buf, size_t len, int flags,
                 struct sockaddr *from, socklen_t *fromlen);
int shutdown(int fd, int how);
int getsockname(int fd, struct sockaddr *addr, socklen_t *len);
int getpeername(int fd, struct sockaddr *addr, socklen_t *len);
int setsockopt(int fd, int level, int name, const void *value, socklen_t len);
int getsockopt(int fd, int level, int name, void *value, socklen_t *len);

#ifdef __cplusplus
}
#endif

#endif
