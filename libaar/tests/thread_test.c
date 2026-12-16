/*
 * libaar's cooperative threads (libaar/src/threads.c), run by runtime_test.sh
 * under tests/loader.c. Checks create and join, mutexes (contention,
 * recursive, error checking, timed), condition variables (signal, broadcast,
 * timed waits on both clocks), once, keys with destructors, read-write locks,
 * semaphores, per-thread errno, sleeps that interleave, aar_yield and
 * aar_sleep_us running the other threads, thread-local variables (A32), stack
 * sizes and detached threads. It ends with pthread_exit in the main thread:
 * the last thread to end exits with status 0, and the atexit handler prints
 * "thread_test PASS" when everything held.
 *
 * AAR_THREAD_MODE=deadlock blocks every thread with no timeout, and
 * AAR_THREAD_MODE=overflow overruns a thread's stack; both must end the app
 * with status 1 and the scheduler's message. AAR_THREAD_MODE=stop sleeps in
 * three threads for ten seconds while the loader requests a stop after 0.1 s
 * (STOP_AFTER_US): every sleep must end soon after the stop, and a sleep that
 * repeats for the time left must still reach its end; it prints
 * "thread_test stop PASS".
 *
 * SPDX-License-Identifier: MIT
 */
#define _DEFAULT_SOURCE 1
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "aar/app.h"
#include "aar/note.h"

AAR_NOTE(0, 0, 0, 0)

static int failures;

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            printf("FAIL line %d: %s (errno %d)\n", __LINE__, #cond, errno); \
            failures++;                                                      \
        }                                                                    \
    } while (0)

/* Bounds for a timed wait under qemu: never early, at most this late. */
#define LATE_US 500000u

static void abs_in(clockid_t clock, uint32_t us, struct timespec *ts)
{
    clock_gettime(clock, ts);
    ts->tv_nsec += (long)(us % 1000000u) * 1000L;
    ts->tv_sec += us / 1000000u + ts->tv_nsec / 1000000000L;
    ts->tv_nsec %= 1000000000L;
}

/* ---- Create and join ----------------------------------------------------- */

static void *times_ten(void *arg)
{
    sched_yield();
    return (void *)((uintptr_t)arg * 10u);
}

static void test_join(void)
{
    pthread_t t[4];
    uintptr_t i;
    void *result;

    for (i = 0; i < 4; i++)
        CHECK(pthread_create(&t[i], NULL, times_ten, (void *)i) == 0);
    for (i = 0; i < 4; i++) {
        CHECK(pthread_join(t[i], &result) == 0);
        CHECK((uintptr_t)result == i * 10u);
    }
    CHECK(pthread_equal(pthread_self(), pthread_self()));
    CHECK(!pthread_equal(pthread_self(), t[0]));
    CHECK(pthread_join(pthread_self(), NULL) == EDEADLK);
}

/* ---- Mutexes ------------------------------------------------------------- */

static pthread_mutex_t counter_lock = PTHREAD_MUTEX_INITIALIZER;
static int counter;
static int inside;
static int max_inside;

static void *contend(void *arg)
{
    int i;

    (void)arg;
    for (i = 0; i < 50; i++) {
        CHECK(pthread_mutex_lock(&counter_lock) == 0);
        inside++;
        if (inside > max_inside)
            max_inside = inside;
        counter++;
        sched_yield();
        inside--;
        CHECK(pthread_mutex_unlock(&counter_lock) == 0);
    }
    return NULL;
}

static pthread_mutex_t recursive_lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;
static pthread_mutex_t check_lock;

static void *try_recursive(void *arg)
{
    (void)arg;
    return (void *)(intptr_t)pthread_mutex_trylock(&recursive_lock);
}

static void *unlock_other(void *arg)
{
    (void)arg;
    return (void *)(intptr_t)pthread_mutex_unlock(&check_lock);
}

static void *hold_for_a_while(void *arg)
{
    pthread_mutex_lock(arg);
    usleep(50000);
    pthread_mutex_unlock(arg);
    return NULL;
}

static void test_mutexes(void)
{
    pthread_t t[3];
    pthread_mutexattr_t attr;
    pthread_mutex_t timed = PTHREAD_MUTEX_INITIALIZER;
    struct timespec ts;
    void *result;
    uint64_t start;
    int i;
    int type;

    for (i = 0; i < 3; i++)
        CHECK(pthread_create(&t[i], NULL, contend, NULL) == 0);
    for (i = 0; i < 3; i++)
        CHECK(pthread_join(t[i], NULL) == 0);
    CHECK(counter == 150);
    CHECK(max_inside == 1);

    CHECK(pthread_mutex_lock(&recursive_lock) == 0);
    CHECK(pthread_mutex_lock(&recursive_lock) == 0);
    CHECK(pthread_mutex_trylock(&recursive_lock) == 0);
    pthread_create(&t[0], NULL, try_recursive, NULL);
    pthread_join(t[0], &result);
    CHECK((intptr_t)result == EBUSY);
    for (i = 0; i < 3; i++)
        CHECK(pthread_mutex_unlock(&recursive_lock) == 0);
    CHECK(pthread_mutex_unlock(&recursive_lock) == EPERM);
    pthread_create(&t[0], NULL, try_recursive, NULL);
    pthread_join(t[0], &result);
    CHECK((intptr_t)result == 0);   /* the thread ended holding it */

    CHECK(pthread_mutexattr_init(&attr) == 0);
    CHECK(pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_ERRORCHECK) == 0);
    CHECK(pthread_mutexattr_gettype(&attr, &type) == 0 && type == PTHREAD_MUTEX_ERRORCHECK);
    CHECK(pthread_mutex_init(&check_lock, &attr) == 0);
    CHECK(pthread_mutex_lock(&check_lock) == 0);
    CHECK(pthread_mutex_lock(&check_lock) == EDEADLK);
    pthread_create(&t[0], NULL, unlock_other, NULL);
    pthread_join(t[0], &result);
    CHECK((intptr_t)result == EPERM);
    CHECK(pthread_mutex_unlock(&check_lock) == 0);
    CHECK(pthread_mutex_unlock(&check_lock) == EPERM);
    CHECK(pthread_mutex_destroy(&check_lock) == 0);
    pthread_mutexattr_destroy(&attr);

    /* A timed lock that times out, then one that gets the mutex. */
    pthread_create(&t[0], NULL, hold_for_a_while, &timed);
    sched_yield();
    start = aar_time_us();
    abs_in(CLOCK_REALTIME, 10000, &ts);
    CHECK(pthread_mutex_timedlock(&timed, &ts) == ETIMEDOUT);
    CHECK(aar_time_us() - start >= 10000);
    abs_in(CLOCK_REALTIME, 2000000, &ts);
    CHECK(pthread_mutex_timedlock(&timed, &ts) == 0);
    CHECK(pthread_mutex_unlock(&timed) == 0);
    pthread_join(t[0], NULL);
}

/* ---- Condition variables ------------------------------------------------- */

static pthread_mutex_t cond_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
static int ready_flag;
static int go;
static int woken;

static void *wait_ready(void *arg)
{
    (void)arg;
    pthread_mutex_lock(&cond_lock);
    while (!ready_flag)
        pthread_cond_wait(&cond, &cond_lock);
    pthread_mutex_unlock(&cond_lock);
    return (void *)1;
}

static void *wait_go(void *arg)
{
    (void)arg;
    pthread_mutex_lock(&cond_lock);
    while (!go)
        pthread_cond_wait(&cond, &cond_lock);
    woken++;
    pthread_mutex_unlock(&cond_lock);
    return NULL;
}

static void test_conds(void)
{
    pthread_t t[3];
    pthread_condattr_t attr;
    pthread_cond_t mono;
    clockid_t clock;
    struct timespec ts;
    void *result;
    uint64_t start;
    uint64_t took;
    int i;

    pthread_create(&t[0], NULL, wait_ready, NULL);
    sched_yield();
    pthread_mutex_lock(&cond_lock);
    ready_flag = 1;
    pthread_cond_signal(&cond);
    pthread_mutex_unlock(&cond_lock);
    pthread_join(t[0], &result);
    CHECK(result == (void *)1);

    for (i = 0; i < 3; i++)
        pthread_create(&t[i], NULL, wait_go, NULL);
    sched_yield();
    pthread_mutex_lock(&cond_lock);
    CHECK(woken == 0);
    go = 1;
    pthread_cond_broadcast(&cond);
    pthread_mutex_unlock(&cond_lock);
    for (i = 0; i < 3; i++)
        pthread_join(t[i], NULL);
    CHECK(woken == 3);

    CHECK(pthread_condattr_init(&attr) == 0);
    CHECK(pthread_condattr_setclock(&attr, CLOCK_MONOTONIC) == 0);
    CHECK(pthread_condattr_getclock(&attr, &clock) == 0 && clock == CLOCK_MONOTONIC);
    CHECK(pthread_cond_init(&mono, &attr) == 0);
    pthread_mutex_lock(&cond_lock);
    start = aar_time_us();
    abs_in(CLOCK_MONOTONIC, 30000, &ts);
    CHECK(pthread_cond_timedwait(&mono, &cond_lock, &ts) == ETIMEDOUT);
    took = aar_time_us() - start;
    CHECK(took >= 30000 && took < 30000 + LATE_US);
    CHECK(pthread_mutex_trylock(&cond_lock) == EBUSY);   /* the wait took it back */

    start = aar_time_us();
    abs_in(CLOCK_REALTIME, 20000, &ts);
    CHECK(pthread_cond_timedwait(&cond, &cond_lock, &ts) == ETIMEDOUT);
    took = aar_time_us() - start;
    CHECK(took >= 19000 && took < 20000 + LATE_US);

    abs_in(CLOCK_MONOTONIC, 10000, &ts);
    CHECK(pthread_cond_clockwait(&cond, &cond_lock, CLOCK_MONOTONIC, &ts) == ETIMEDOUT);
    pthread_mutex_unlock(&cond_lock);
    CHECK(pthread_cond_destroy(&mono) == 0);
    pthread_condattr_destroy(&attr);
}

/* ---- Once and keys ------------------------------------------------------- */

static pthread_once_t once = PTHREAD_ONCE_INIT;
static int once_runs;

static void once_init(void)
{
    sched_yield();      /* the other callers must wait for this */
    once_runs++;
}

static void *call_once(void *arg)
{
    (void)arg;
    pthread_once(&once, once_init);
    return (void *)(intptr_t)once_runs;
}

static pthread_key_t key;
static int destructed;

static void key_destructor(void *value)
{
    destructed += *(int *)value;
    free(value);
}

static void *set_key(void *arg)
{
    int *value = malloc(sizeof *value);

    *value = (int)(intptr_t)arg;
    CHECK(pthread_getspecific(key) == NULL);
    CHECK(pthread_setspecific(key, value) == 0);
    sched_yield();
    CHECK(pthread_getspecific(key) == value);
    return NULL;
}

static void test_once_and_keys(void)
{
    static int main_value = 1000;
    pthread_t t[3];
    void *result;
    int i;

    for (i = 0; i < 3; i++)
        pthread_create(&t[i], NULL, call_once, NULL);
    for (i = 0; i < 3; i++) {
        pthread_join(t[i], &result);
        CHECK((intptr_t)result == 1);
    }
    CHECK(once_runs == 1);

    CHECK(pthread_key_create(&key, key_destructor) == 0);
    CHECK(pthread_setspecific(key, &main_value) == 0);
    for (i = 0; i < 3; i++)
        pthread_create(&t[i], NULL, set_key, (void *)(intptr_t)(i + 1));
    for (i = 0; i < 3; i++)
        pthread_join(t[i], NULL);
    CHECK(destructed == 6);
    CHECK(pthread_getspecific(key) == &main_value);
    CHECK(pthread_key_delete(key) == 0);
    CHECK(pthread_setspecific(key, &main_value) == EINVAL);
}

/* ---- Read-write locks and semaphores ------------------------------------- */

static pthread_rwlock_t rwlock = PTHREAD_RWLOCK_INITIALIZER;
static int readers_in;
static int max_readers;
static int writer_saw_readers = -1;

static void *reader(void *arg)
{
    (void)arg;
    CHECK(pthread_rwlock_rdlock(&rwlock) == 0);
    readers_in++;
    if (readers_in > max_readers)
        max_readers = readers_in;
    sched_yield();
    sched_yield();
    readers_in--;
    CHECK(pthread_rwlock_unlock(&rwlock) == 0);
    return NULL;
}

static void *writer(void *arg)
{
    (void)arg;
    CHECK(pthread_rwlock_wrlock(&rwlock) == 0);
    writer_saw_readers = readers_in;
    CHECK(pthread_rwlock_tryrdlock(&rwlock) == EBUSY);
    CHECK(pthread_rwlock_unlock(&rwlock) == 0);
    return NULL;
}

static sem_t sem;

static void *poster(void *arg)
{
    int i;

    (void)arg;
    for (i = 0; i < 3; i++) {
        sched_yield();
        sem_post(&sem);
    }
    return NULL;
}

static void test_rwlock_and_sem(void)
{
    pthread_t t[4];
    struct timespec ts;
    uint64_t start;
    int value;
    int i;

    for (i = 0; i < 3; i++)
        pthread_create(&t[i], NULL, reader, NULL);
    pthread_create(&t[3], NULL, writer, NULL);
    for (i = 0; i < 4; i++)
        pthread_join(t[i], NULL);
    CHECK(max_readers == 3);
    CHECK(writer_saw_readers == 0);
    CHECK(pthread_rwlock_wrlock(&rwlock) == 0);
    pthread_create(&t[0], NULL, reader, NULL);
    sched_yield();
    CHECK(readers_in == 0);         /* blocked behind the writer */
    abs_in(CLOCK_REALTIME, 5000, &ts);
    CHECK(pthread_rwlock_timedwrlock(&rwlock, &ts) == EDEADLK);
    CHECK(pthread_rwlock_unlock(&rwlock) == 0);
    pthread_join(t[0], NULL);
    CHECK(pthread_rwlock_destroy(&rwlock) == 0);

    CHECK(sem_init(&sem, 0, 0) == 0);
    pthread_create(&t[0], NULL, poster, NULL);
    for (i = 0; i < 3; i++)
        CHECK(sem_wait(&sem) == 0);
    pthread_join(t[0], NULL);
    CHECK(sem_trywait(&sem) == -1 && errno == EAGAIN);
    start = aar_time_us();
    abs_in(CLOCK_REALTIME, 10000, &ts);
    CHECK(sem_timedwait(&sem, &ts) == -1 && errno == ETIMEDOUT);
    CHECK(aar_time_us() - start >= 9000);
    CHECK(sem_post(&sem) == 0);
    CHECK(sem_getvalue(&sem, &value) == 0 && value == 1);
    CHECK(sem_trywait(&sem) == 0);
    CHECK(sem_destroy(&sem) == 0);
}

/* ---- errno, sleeps and the runtime calls --------------------------------- */

static void *keep_errno(void *arg)
{
    int mine = (int)(intptr_t)arg;
    int i;

    errno = mine;
    for (i = 0; i < 3; i++) {
        sched_yield();
        CHECK(errno == mine);
        errno = mine;
    }
    return NULL;
}

static char wake_order[4];
static int wakes;

static void *sleeper(void *arg)
{
    const char *what = arg;

    usleep(what[0] == 'A' ? 60000 : 10000);
    wake_order[wakes++] = what[0];
    return NULL;
}

static int ran;

static void *mark_ran(void *arg)
{
    (void)arg;
    ran++;
    return NULL;
}

static void test_errno_and_sleeps(void)
{
    pthread_t t[2];
    struct timespec req = { 0, 30000000L };
    uint64_t start;

    pthread_create(&t[0], NULL, keep_errno, (void *)(intptr_t)EDOM);
    pthread_create(&t[1], NULL, keep_errno, (void *)(intptr_t)ERANGE);
    errno = EINTR;
    pthread_join(t[0], NULL);
    pthread_join(t[1], NULL);
    CHECK(errno == EINTR);

    pthread_create(&t[0], NULL, sleeper, "A");
    pthread_create(&t[1], NULL, sleeper, "B");
    start = aar_time_us();
    CHECK(nanosleep(&req, NULL) == 0);
    CHECK(aar_time_us() - start >= 30000);
    wake_order[wakes++] = 'M';
    pthread_join(t[0], NULL);
    pthread_join(t[1], NULL);
    CHECK(memcmp(wake_order, "BMA", 3) == 0);

    pthread_create(&t[0], NULL, mark_ran, NULL);
    aar_yield();
    CHECK(ran == 1);
    pthread_create(&t[1], NULL, mark_ran, NULL);
    aar_sleep_us(1000);
    CHECK(ran == 2);
    pthread_join(t[0], NULL);
    pthread_join(t[1], NULL);
    CHECK(sched_yield() == 0);
    CHECK(sleep(0) == 0);
    CHECK(sysconf(_SC_NPROCESSORS_ONLN) == 1);
}

/* ---- Thread-local variables (A32) ---------------------------------------- */

#if defined(__arm__)
static _Thread_local int tl_value = 7;
static _Thread_local int tl_zero;
static _Thread_local int *tl_pointer = &counter;

static void *use_tls(void *arg)
{
    int mine = (int)(intptr_t)arg;
    int i;

    CHECK(tl_value == 7);
    CHECK(tl_zero == 0);
    CHECK(tl_pointer == &counter);
    for (i = 0; i < 3; i++) {
        tl_value = mine + i;
        tl_zero = -mine;
        sched_yield();
        CHECK(tl_value == mine + i);
        CHECK(tl_zero == -mine);
    }
    return &tl_value;
}

static void test_tls(void)
{
    pthread_t t[2];
    void *a;
    void *b;

    tl_value = 70;
    pthread_create(&t[0], NULL, use_tls, (void *)100);
    pthread_create(&t[1], NULL, use_tls, (void *)200);
    pthread_join(t[0], &a);
    pthread_join(t[1], &b);
    CHECK(a != b && a != (void *)&tl_value);
    CHECK(tl_value == 70);
    CHECK(tl_zero == 0);
}
#else
static void test_tls(void)
{
}
#endif

/* ---- Stacks and detached threads ----------------------------------------- */

static void *deep(void *arg)
{
    volatile char buf[48 * 1024];

    buf[0] = 1;
    buf[sizeof buf - 1] = 2;
    sched_yield();
    return (void *)(intptr_t)(buf[0] + buf[sizeof buf - 1] + (arg != NULL));
}

static void test_stacks(void)
{
    pthread_attr_t attr;
    pthread_t t;
    size_t bytes;
    int state;
    void *result;

    CHECK(pthread_attr_init(&attr) == 0);
    CHECK(pthread_attr_getstacksize(&attr, &bytes) == 0 && bytes == 1024 * 1024);
    CHECK(pthread_attr_setstacksize(&attr, PTHREAD_STACK_MIN - 1) == EINVAL);
    CHECK(pthread_attr_setstacksize(&attr, 64 * 1024) == 0);
    CHECK(pthread_attr_getstacksize(&attr, &bytes) == 0 && bytes == 64 * 1024);
    CHECK(pthread_create(&t, &attr, deep, NULL) == 0);
    CHECK(pthread_join(t, &result) == 0 && (intptr_t)result == 3);

    ran = 0;
    CHECK(pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED) == 0);
    CHECK(pthread_attr_getdetachstate(&attr, &state) == 0 && state == PTHREAD_CREATE_DETACHED);
    CHECK(pthread_create(&t, &attr, mark_ran, NULL) == 0);
    CHECK(pthread_join(t, NULL) == EINVAL);
    sched_yield();
    CHECK(ran == 1);
    pthread_attr_destroy(&attr);
    CHECK(pthread_cancel(pthread_self()) == ENOSYS);
}

/* ---- The failure modes --------------------------------------------------- */

static pthread_mutex_t dead_lock = PTHREAD_MUTEX_INITIALIZER;

static void *lock_dead(void *arg)
{
    (void)arg;
    pthread_mutex_lock(&dead_lock);
    return NULL;
}

static void *overflow(void *arg)
{
    volatile char buf[PTHREAD_STACK_MIN];

    (void)arg;
    memset((char *)buf, 0x55, sizeof buf);
    sched_yield();
    return (void *)(intptr_t)buf[0];
}

static void *sleep_long(void *arg)
{
    struct timespec req = { 10, 0 };
    struct timespec rem = { 0, 0 };

    (void)arg;
    CHECK(nanosleep(&req, &rem) == -1 && errno == EINTR);
    CHECK(rem.tv_sec >= 8);
    return NULL;
}

static void *sleep_again(void *arg)
{
    struct timespec ts = { 0, 300000000L };
    uint64_t start = aar_time_us();

    (void)arg;
    /* As std::this_thread::sleep_for does: sleep again for what is left. */
    while (nanosleep(&ts, &ts) == -1 && errno == EINTR)
        ;
    CHECK(aar_time_us() - start >= 300000);
    return NULL;
}

static int test_stop(void)
{
    pthread_t t[2];
    uint64_t start = aar_time_us();

    pthread_create(&t[0], NULL, sleep_long, NULL);
    pthread_create(&t[1], NULL, sleep_again, NULL);
    aar_sleep_us(10000000u);
    CHECK(aar_should_stop() == 1);
    CHECK(sleep(10) >= 9);
    pthread_join(t[0], NULL);
    pthread_join(t[1], NULL);
    CHECK(aar_time_us() - start < 3000000u);
    if (failures)
        return 1;
    puts("thread_test stop PASS");
    return 0;
}

/* ---- The end ------------------------------------------------------------- */

static int late;

static void *finish_late(void *arg)
{
    usleep((useconds_t)(uintptr_t)arg);
    late++;
    return NULL;
}

static void report(void)
{
    CHECK(late == 2);
    if (failures == 0)
        puts("thread_test PASS");
}

int aar_main(int argc, char **argv)
{
    const char *mode = getenv("AAR_THREAD_MODE");
    pthread_attr_t attr;
    pthread_t t;

    (void)argc;
    (void)argv;
    if (mode && strcmp(mode, "deadlock") == 0) {
        pthread_mutex_lock(&dead_lock);
        pthread_create(&t, NULL, lock_dead, NULL);
        pthread_join(t, NULL);
        puts("thread_test: the deadlock went unnoticed");
        return 0;
    }
    if (mode && strcmp(mode, "stop") == 0)
        return test_stop();
    if (mode && strcmp(mode, "overflow") == 0) {
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, PTHREAD_STACK_MIN);
        pthread_create(&t, &attr, overflow, NULL);
        pthread_join(t, NULL);
        puts("thread_test: the overflow went unnoticed");
        return 0;
    }

    test_join();
    test_mutexes();
    test_conds();
    test_once_and_keys();
    test_rwlock_and_sem();
    test_errno_and_sleeps();
    test_tls();
    test_stacks();

    /* The main thread ends first; the app ends when the last thread does. */
    atexit(report);
    pthread_create(&t, NULL, finish_late, (void *)20000);
    pthread_create(&t, NULL, finish_late, (void *)40000);
    pthread_exit(NULL);
}
