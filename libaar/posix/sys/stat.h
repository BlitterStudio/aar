/*
 * newlib's sys/stat.h plus what libaar provides in the libc flavour and
 * newlib declares only for some targets: UTIME_NOW and UTIME_OMIT for
 * futimens and utimensat, and lstat, which is stat because the table has no
 * links (libaar/src/syscalls.c).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef AAR_POSIX_SYS_STAT_H
#define AAR_POSIX_SYS_STAT_H

#include_next <sys/stat.h>

#ifdef __cplusplus
extern "C" {
#endif

#if __POSIX_VISIBLE >= 200809
#ifndef UTIME_NOW
#define UTIME_NOW  -2L
#define UTIME_OMIT -1L
#endif
#endif

#if __BSD_VISIBLE || __POSIX_VISIBLE >= 200112 || __XSI_VISIBLE >= 4
int lstat(const char *__restrict __path, struct stat *__restrict __buf);
#endif

#ifdef __cplusplus
}
#endif

#endif
