/*
 * newlib's sys/features.h plus the POSIX options that libaar provides in the
 * libc flavour: cooperative threads (libaar/src/threads.c, pthread.h), timed
 * waits, read-write locks, semaphores (semaphore.h), clock_gettime with
 * CLOCK_REALTIME and CLOCK_MONOTONIC, nanosleep and clock_nanosleep. newlib's
 * headers read these macros to declare the functions (time.h, sched.h), and
 * libstdc++'s configure and gthr-posix.h read them to enable std::thread and
 * the timed waits.
 *
 * _POSIX_TIMERS makes time.h declare timer_create and the other per-process
 * timers too. libaar does not provide those, and a program that calls them
 * fails to link.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef AAR_POSIX_SYS_FEATURES_H
#define AAR_POSIX_SYS_FEATURES_H

#include_next <sys/features.h>

#ifndef _POSIX_THREADS
#define _POSIX_THREADS 200809L
#endif
#ifndef _POSIX_THREAD_ATTR_STACKSIZE
#define _POSIX_THREAD_ATTR_STACKSIZE 200809L
#endif
#ifndef _POSIX_TIMEOUTS
#define _POSIX_TIMEOUTS 200809L
#endif
#ifndef _POSIX_TIMERS
#define _POSIX_TIMERS 200809L
#endif
#ifndef _POSIX_MONOTONIC_CLOCK
#define _POSIX_MONOTONIC_CLOCK 200809L
#endif
#ifndef _POSIX_CLOCK_SELECTION
#define _POSIX_CLOCK_SELECTION 200809L
#endif
#ifndef _POSIX_READER_WRITER_LOCKS
#define _POSIX_READER_WRITER_LOCKS 200809L
#endif
#ifndef _POSIX_SEMAPHORES
#define _POSIX_SEMAPHORES 200809L
#endif

#endif
