/*
 * ioctl for AAR apps (see sys/socket.h). Only sockets, and only FIONBIO
 * (int *: nonzero sets O_NONBLOCK) and FIONREAD (int *: bytes a recv returns
 * without waiting).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef AAR_POSIX_SYS_IOCTL_H
#define AAR_POSIX_SYS_IOCTL_H

#ifdef __cplusplus
extern "C" {
#endif

#define FIONREAD 0x541B
#define FIONBIO  0x5421

int ioctl(int fd, unsigned long request, ...);

#ifdef __cplusplus
}
#endif

#endif
