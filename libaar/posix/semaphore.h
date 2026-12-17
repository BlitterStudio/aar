/*
 * Unnamed POSIX semaphores for AAR apps, libc flavour, on libaar's cooperative
 * threads (see pthread.h). sem_wait and sem_timedwait block the calling
 * thread and run the others. Named semaphores (sem_open) are not provided.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef AAR_POSIX_SEMAPHORE_H
#define AAR_POSIX_SEMAPHORE_H

#include <sys/types.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SEM_VALUE_MAX 0x7fffffff

typedef struct {
    struct __aar_waitq __waiters;
    unsigned int __value;
} sem_t;

int sem_init(sem_t *sem, int pshared, unsigned int value);
int sem_destroy(sem_t *sem);
int sem_wait(sem_t *sem);
int sem_trywait(sem_t *sem);
int sem_timedwait(sem_t *sem, const struct timespec *abstime);
int sem_post(sem_t *sem);
int sem_getvalue(sem_t *sem, int *value);

#ifdef __cplusplus
}
#endif

#endif
