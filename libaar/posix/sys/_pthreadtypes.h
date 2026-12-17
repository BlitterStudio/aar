/*
 * The pthread types of libaar's cooperative threads (libaar/src/threads.c).
 * This file replaces newlib's sys/_pthreadtypes.h, which sys/types.h
 * includes: newlib's types are handles of the RTEMS thread layer, and these
 * are plain structures that a static initializer can fill. The layouts are
 * private to libaar; use the functions of pthread.h.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _SYS__PTHREADTYPES_H_
#define _SYS__PTHREADTYPES_H_

/* A thread control block of libaar/src/threads.c. */
struct __aar_thread;

/* Blocked threads in the order they blocked. */
struct __aar_waitq {
    struct __aar_thread *__first;
    struct __aar_thread *__last;
};

typedef unsigned long pthread_t;

#define PTHREAD_CREATE_JOINABLE 0
#define PTHREAD_CREATE_DETACHED 1

#define PTHREAD_SCOPE_SYSTEM 0
#define PTHREAD_SCOPE_PROCESS 1

#define PTHREAD_PROCESS_PRIVATE 0
#define PTHREAD_PROCESS_SHARED 1

typedef struct {
    __SIZE_TYPE__ __stacksize;
    int __detachstate;
} pthread_attr_t;

#define PTHREAD_MUTEX_NORMAL 0
#define PTHREAD_MUTEX_RECURSIVE 1
#define PTHREAD_MUTEX_ERRORCHECK 2
#define PTHREAD_MUTEX_DEFAULT PTHREAD_MUTEX_NORMAL

typedef struct {
    struct __aar_thread *__owner;
    struct __aar_waitq __waiters;
    unsigned int __count;       /* lock depth of a recursive mutex */
    int __type;                 /* PTHREAD_MUTEX_* */
} pthread_mutex_t;

typedef struct {
    int __type;
} pthread_mutexattr_t;

typedef struct {
    struct __aar_waitq __waiters;
    int __monotonic;            /* the clock of timed waits: 0 CLOCK_REALTIME, 1 CLOCK_MONOTONIC */
} pthread_cond_t;

typedef struct {
    int __monotonic;
} pthread_condattr_t;

typedef unsigned int pthread_key_t;

typedef struct {
    int __state;                /* 0 not run, 1 running, 2 done */
} pthread_once_t;

typedef struct {
    struct __aar_thread *__writer;
    unsigned int __readers;     /* read locks held */
    struct __aar_waitq __blocked_readers;
    struct __aar_waitq __blocked_writers;
} pthread_rwlock_t;

typedef struct {
    int __flags;
} pthread_rwlockattr_t;

#endif
