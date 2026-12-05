/*
 * Name lookup for AAR apps (see sys/socket.h). Names are resolved by the
 * runtime's net_resolve, which asks the client's resolver, so the lookup
 * can wait; numeric addresses are parsed in the app without a call. There is
 * no service database (a service must be a number) and no reverse lookup:
 * getnameinfo always writes numeric text.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef AAR_POSIX_NETDB_H
#define AAR_POSIX_NETDB_H

#include <netinet/in.h>
#include <sys/socket.h>

#ifdef __cplusplus
extern "C" {
#endif

struct addrinfo {
    int              ai_flags;
    int              ai_family;
    int              ai_socktype;
    int              ai_protocol;
    socklen_t        ai_addrlen;
    struct sockaddr *ai_addr;
    char            *ai_canonname;
    struct addrinfo *ai_next;
};

#define AI_PASSIVE     0x0001
#define AI_CANONNAME   0x0002
#define AI_NUMERICHOST 0x0004
#define AI_NUMERICSERV 0x0400

#define NI_NUMERICHOST 0x01
#define NI_NUMERICSERV 0x02
#define NI_NOFQDN      0x04
#define NI_NAMEREQD    0x08
#define NI_DGRAM       0x10

#define NI_MAXHOST 1025
#define NI_MAXSERV 32

#define EAI_BADFLAGS  (-1)
#define EAI_NONAME    (-2)
#define EAI_AGAIN     (-3)
#define EAI_FAIL      (-4)
#define EAI_FAMILY    (-6)
#define EAI_SOCKTYPE  (-7)
#define EAI_SERVICE   (-8)
#define EAI_MEMORY    (-10)
#define EAI_SYSTEM    (-11) /* errno has the cause */
#define EAI_OVERFLOW  (-12)

struct hostent {
    char  *h_name;
    char **h_aliases;
    int    h_addrtype;
    int    h_length;
    char **h_addr_list;
};
#define h_addr h_addr_list[0]

#define HOST_NOT_FOUND 1
#define TRY_AGAIN      2
#define NO_RECOVERY    3
#define NO_DATA        4

extern int h_errno;

int         getaddrinfo(const char *node, const char *service,
                        const struct addrinfo *hints, struct addrinfo **res);
void        freeaddrinfo(struct addrinfo *res);
const char *gai_strerror(int code);
int         getnameinfo(const struct sockaddr *sa, socklen_t salen,
                        char *host, socklen_t hostlen,
                        char *serv, socklen_t servlen, int flags);
/* IPv4 only; the result is overwritten by the next call. */
struct hostent *gethostbyname(const char *name);

#ifdef __cplusplus
}
#endif

#endif
