/*
 * Address text conversion for AAR apps (see sys/socket.h). htons, htonl,
 * ntohs and ntohl come with netinet/in.h.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef AAR_POSIX_ARPA_INET_H
#define AAR_POSIX_ARPA_INET_H

#include <netinet/in.h>

#ifdef __cplusplus
extern "C" {
#endif

in_addr_t   inet_addr(const char *text);
int         inet_aton(const char *text, struct in_addr *out);
char       *inet_ntoa(struct in_addr addr);
int         inet_pton(int af, const char *text, void *dst);
const char *inet_ntop(int af, const void *src, char *dst, socklen_t size);

#ifdef __cplusplus
}
#endif

#endif
