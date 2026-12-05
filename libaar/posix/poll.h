/*
 * poll for AAR apps (see sys/socket.h). A socket is waited on with the
 * runtime's net_poll. A file or console descriptor is always ready for what
 * was asked.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef AAR_POSIX_POLL_H
#define AAR_POSIX_POLL_H

#ifdef __cplusplus
extern "C" {
#endif

typedef unsigned long nfds_t;

struct pollfd {
    int   fd;
    short events;
    short revents;
};

#define POLLIN     0x0001
#define POLLPRI    0x0002 /* never reported */
#define POLLOUT    0x0004
#define POLLERR    0x0008
#define POLLHUP    0x0010
#define POLLNVAL   0x0020
#define POLLRDNORM 0x0040
#define POLLWRNORM 0x0100

int poll(struct pollfd *fds, nfds_t nfds, int timeout_ms);

#ifdef __cplusplus
}
#endif

#endif
