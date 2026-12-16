/*
 * Layer 2 of libaar, libc flavour: cooperative threads. Not linked into a
 * freestanding image.
 *
 * The runtime gives an app one CPU thread (spec 3.7). This file runs any
 * number of POSIX threads on it, M:1 and cooperatively: the running thread
 * keeps the CPU until it blocks in a mutex, condition variable, read-write
 * lock, semaphore, once or join, sleeps (nanosleep, usleep, sleep,
 * clock_nanosleep, aar_sleep_us), yields (sched_yield, aar_yield) or ends.
 * Then the oldest ready thread runs. Nothing preempts a thread, and no two
 * run at the same time. A blocking runtime call (file I/O, aar_msg_wait, a
 * display flip) blocks every thread.
 *
 * When no thread is ready, the scheduler sleeps through the runtime's sleep_us
 * until the earliest deadline of a timed wait or a sleep. When every thread
 * is blocked and none has a deadline, nothing can wake them: the scheduler
 * prints a deadlock message and calls abort.
 *
 * A thread's stack comes from the heap: 1 MiB unless pthread_attr_setstacksize
 * says otherwise, 16-byte aligned, with a 64-byte canary at its lower end and
 * 256 bytes below that. The canary of the thread that leaves the CPU is
 * checked at every switch; a damaged one prints a message and calls abort.
 * The report runs on the main thread's stack, below the frame it left there,
 * because the overflowed stack has no room left; the 256 bytes keep a small
 * overflow inside the stack's own allocation, so the heap is intact while the
 * report runs. The main thread runs on the runtime's stack and has no canary.
 *
 * newlib keeps errno and its other per-thread state in a struct _reent, and
 * _impure_ptr points to the running thread's one. Each thread has its own,
 * and the switch moves _impure_ptr. newlib takes its locks (malloc, stdio,
 * atexit, the time zone) through the __retarget_lock_* functions here, which
 * are the mutexes of this file.
 *
 * Thread-local storage (A32): code built with -mtp=soft reads the thread
 * pointer through __aeabi_read_tp (thread_switch.S), which returns
 * aar_thread_tp. The layout is ARM variant 1: the thread pointer points to an
 * 8-byte TCB, and the TLS block follows at 8 rounded up to the alignment of
 * the TLS segment; aar.ld gives its bounds. The main thread's block is set up
 * from .preinit_array, before every constructor; each new thread gets its own
 * copy of .tdata and a zeroed .tbss, and the block is freed when the thread
 * ends. A64 has no soft thread pointer, so an A64 app has no thread-local
 * storage (aar-check refuses it); per-thread data uses pthread keys there.
 *
 * Cancellation is not supported: pthread_cancel fails with ENOSYS. libstdc++
 * reads the presence of pthread_cancel as "threads are linked in".
 *
 * SPDX-License-Identifier: MIT
 */
#define _DEFAULT_SOURCE 1
#include "aar_internal.h"

#include <errno.h>
#include <limits.h>
#include <malloc.h>
#include <pthread.h>
#include <reent.h>
#include <sched.h>
#include <semaphore.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/lock.h>
#include <time.h>
#include <unistd.h>

#define STACK_DEFAULT (1024u * 1024u)
#define STACK_GAP 256u
#define CANARY_WORDS 16u
#define CANARY_BYTES (CANARY_WORDS * 4u)

enum {
    T_RUNNING,
    T_READY,
    T_BLOCKED,
    T_SLEEPING,
    T_DONE
};

struct __aar_thread {
    void *sp;                       /* saved while switched out */
    struct __aar_thread *next;      /* in the ready queue or one wait queue */
    struct __aar_thread *all_next;  /* every thread not yet freed */
    struct __aar_waitq *waitq;      /* where it is blocked, or NULL */
    uint64_t deadline;              /* aar_time_us at which a timed wait ends */
    unsigned char state;
    unsigned char timed;            /* the deadline applies */
    unsigned char timed_out;
    unsigned char stopped;          /* a stop ended its sleep */
    unsigned char detached;
    unsigned int id;
    void *(*start)(void *);
    void *arg;
    void *result;
    struct __aar_waitq joiners;
    unsigned char *stack;           /* malloc block; NULL for the main thread */
    uint32_t *canary;
    size_t stack_bytes;
    struct _reent *reent;
    void *tls_block;                /* malloc block of the TLS block (A32) */
    void *tp;                       /* thread pointer (A32) */
    void *keys[PTHREAD_KEYS_MAX];
};

/* A thread other than the main one: its control block and newlib state. */
struct thread_block {
    struct __aar_thread t;
    struct _reent reent;
};

/* libaar/<profile>/thread_switch.S */
void aar_thread_switch(void **save_sp, void *next_sp);
void *aar_thread_frame(void *top, void (*entry)(void));

static struct __aar_thread main_thread = { .state = T_RUNNING };
static struct __aar_thread *current = &main_thread;
static struct __aar_thread *all_threads = &main_thread;
static struct __aar_waitq ready;
static unsigned int live = 1;       /* threads that have not ended */
static unsigned int timed_count;    /* threads waiting with a deadline */
static unsigned int sleeping_count; /* threads in T_SLEEPING */
static unsigned int next_id = 1;
static struct __aar_thread *reap_pending;
static struct __aar_waitq once_waiters;

static struct {
    unsigned char used;
    void (*destructor)(void *);
} keys[PTHREAD_KEYS_MAX];

/* ---- Messages ------------------------------------------------------------ */

/* Straight to the console: stdio could be locked by a blocked thread. */
static void say(const char *text)
{
    (void)write(2, text, strlen(text));
}

static void say_number(unsigned long v)
{
    char buf[24];
    char *p = buf + sizeof buf;

    *--p = '\0';
    do {
        *--p = (char)('0' + v % 10u);
        v /= 10u;
    } while (v);
    say(p);
}

static void fatal(const char *text)
{
    say("aar threads: ");
    say(text);
    say("\n");
    abort();
}

/* ---- Queues -------------------------------------------------------------- */

static void q_push(struct __aar_waitq *q, struct __aar_thread *t)
{
    t->next = NULL;
    if (q->__last)
        q->__last->next = t;
    else
        q->__first = t;
    q->__last = t;
}

static struct __aar_thread *q_pop(struct __aar_waitq *q)
{
    struct __aar_thread *t = q->__first;

    if (t) {
        q->__first = t->next;
        if (!q->__first)
            q->__last = NULL;
        t->next = NULL;
    }
    return t;
}

static void q_remove(struct __aar_waitq *q, struct __aar_thread *t)
{
    struct __aar_thread *prev = NULL;
    struct __aar_thread *p;

    for (p = q->__first; p; prev = p, p = p->next) {
        if (p != t)
            continue;
        if (prev)
            prev->next = p->next;
        else
            q->__first = p->next;
        if (q->__last == p)
            q->__last = prev;
        p->next = NULL;
        return;
    }
}

/* ---- Thread-local storage (A32) ------------------------------------------ */

#if defined(__arm__)
/* Read by __aeabi_read_tp. */
__attribute__((visibility("hidden"))) void *aar_thread_tp;

/* aar.ld */
extern const char __aar_tdata_start[] __attribute__((visibility("hidden")));
extern const char __aar_tdata_end[] __attribute__((visibility("hidden")));
extern const char __aar_tbss_start[] __attribute__((visibility("hidden")));
extern const char __aar_tbss_end[] __attribute__((visibility("hidden")));
extern const uint32_t __aar_tls_align __attribute__((visibility("hidden")));

#define TLS_TCB_BYTES 8u

/* Gives t a TLS block: the TCB (zero), .tdata copied, .tbss zeroed. Returns 0,
 * or -1 when the heap is out of memory. */
static int tls_alloc(struct __aar_thread *t)
{
    size_t tdata = (size_t)(__aar_tdata_end - __aar_tdata_start);
    size_t tbss = (size_t)(__aar_tbss_end - __aar_tbss_start);
    const char *start = tdata ? __aar_tdata_start : __aar_tbss_start;
    size_t tbss_at = tbss ? (size_t)(__aar_tbss_start - start) : tdata;
    size_t bytes = tbss ? tbss_at + tbss : tdata;
    size_t align = __aar_tls_align > TLS_TCB_BYTES ? __aar_tls_align : TLS_TCB_BYTES;
    size_t offset = (TLS_TCB_BYTES + align - 1u) & ~(align - 1u);
    unsigned char *block;

    if (!bytes)
        return 0;
    block = memalign(align, offset + bytes);
    if (!block)
        return -1;
    memset(block, 0, offset);
    memcpy(block + offset, start, tdata);
    memset(block + offset + tdata, 0, bytes - tdata);
    t->tls_block = block;
    t->tp = block;
    return 0;
}

/* Before every constructor, which may use a thread-local variable. */
static void tls_main_init(void)
{
    if (tls_alloc(&main_thread) != 0)
        fatal("out of memory for the main thread's thread-local storage");
    aar_thread_tp = main_thread.tp;
}

__attribute__((section(".preinit_array"), used))
static void (*tls_main_init_entry)(void) = tls_main_init;

static void set_tp(const struct __aar_thread *t)
{
    aar_thread_tp = t->tp;
}
#else
static int tls_alloc(struct __aar_thread *t)
{
    (void)t;
    return 0;
}

static void set_tp(const struct __aar_thread *t)
{
    (void)t;
}
#endif

/* ---- Scheduler ----------------------------------------------------------- */

static void make_ready(struct __aar_thread *t)
{
    if (t->state == T_SLEEPING)
        sleeping_count--;
    if (t->timed) {
        t->timed = 0;
        timed_count--;
    }
    t->waitq = NULL;
    t->state = T_READY;
    q_push(&ready, t);
}

static void wake_all(struct __aar_waitq *q)
{
    struct __aar_thread *t;

    while ((t = q_pop(q)))
        make_ready(t);
}

static const struct __aar_thread *overflowed;

__attribute__((noreturn)) static void report_overflow(void)
{
    say("aar threads: thread ");
    say_number(overflowed->id);
    say(" overflowed its stack of ");
    say_number(overflowed->stack_bytes);
    say(" bytes\n");
    abort();
}

static void check_stack(const struct __aar_thread *t)
{
    unsigned int i;
    void *left;

    if (!t->canary)
        return;
    for (i = 0; i < CANARY_WORDS; i++) {
        if (t->canary[i] != (0x5aa5c33cu ^ (uint32_t)(uintptr_t)&t->canary[i])) {
            /* t is not the main thread, so the main thread is switched out
             * and its stack is free below its saved frame. */
            overflowed = t;
            _impure_ptr = main_thread.reent;
            aar_thread_switch(&left, aar_thread_frame(
                (void *)(((uintptr_t)main_thread.sp - 256u) & ~(uintptr_t)15u),
                report_overflow));
        }
    }
}

/* Readies the timed waiters whose deadline has passed, earliest first. */
static void expire(uint64_t now)
{
    for (;;) {
        struct __aar_thread *first = NULL;
        struct __aar_thread *t;

        for (t = all_threads; t; t = t->all_next)
            if (t->timed && t->deadline <= now && (!first || t->deadline < first->deadline))
                first = t;
        if (!first)
            return;
        if (first->waitq)
            q_remove(first->waitq, first);
        first->timed_out = 1;
        make_ready(first);
    }
}

static uint64_t earliest_deadline(void)
{
    uint64_t d = UINT64_MAX;
    struct __aar_thread *t;

    for (t = all_threads; t; t = t->all_next)
        if (t->timed && t->deadline < d)
            d = t->deadline;
    return d;
}

/* No thread is ready: sleep in the runtime until the earliest deadline. A stop
 * ends the runtime's sleep early (spec 7.3), and schedule then ends the sleeps
 * of the threads. */
static void idle(void)
{
    uint64_t now = aar_time_us();
    uint64_t until = earliest_deadline();

    if (until > now)
        aar_runtime_sleep_us(until - now > UINT32_MAX ? UINT32_MAX : (uint32_t)(until - now));
}

/* A stop ends the sleeps of the threads, as it ends aar_sleep_us. */
static void stop_sleepers(void)
{
    struct __aar_thread *t;

    for (t = all_threads; t; t = t->all_next) {
        if (t->state == T_SLEEPING) {
            t->stopped = 1;
            make_ready(t);
        }
    }
}

static void free_thread(struct __aar_thread *t)
{
    struct __aar_thread **link;

    for (link = &all_threads; *link; link = &(*link)->all_next) {
        if (*link == t) {
            *link = t->all_next;
            break;
        }
    }
    free(t);
}

/* Frees the stack of a thread that ended, and its control block when it was
 * detached. Runs on the next thread, once the ended one is off its stack.
 * Everything else the thread held it freed itself before it ended
 * (pthread_exit). t is not read after the first statements, so a joiner that
 * frees it later finds nothing in use. */
static void reap(void)
{
    struct __aar_thread *t = reap_pending;
    unsigned char *stack;

    if (!t)
        return;
    reap_pending = NULL;
    stack = t->stack;
    t->stack = NULL;
    t->canary = NULL;
    if (t->detached)
        free_thread(t);
    free(stack);
}

/* Runs the next ready thread. The caller has put the running thread in a
 * queue, marked it blocked or sleeping, or ended it. Returns when the caller's
 * thread runs again. */
static void schedule(void)
{
    struct __aar_thread *self = current;
    struct __aar_thread *next;

    check_stack(self);
    for (;;) {
        /* Before any ready thread runs, so a thread that keeps yielding does
         * not hold off a stop or a due deadline. */
        if (sleeping_count && aar_should_stop() == 1)
            stop_sleepers();
        if (timed_count)
            expire(aar_time_us());
        next = q_pop(&ready);
        if (next)
            break;
        if (!timed_count)
            fatal("deadlock: every thread is blocked and none waits with a timeout");
        idle();
    }
    next->state = T_RUNNING;
    if (next == self)
        return;
    current = next;
    self->reent = _impure_ptr;
    _impure_ptr = next->reent;
    set_tp(next);
    aar_thread_switch(&self->sp, next->sp);
    reap();
}

/* Blocks the running thread in q (NULL: in no queue) until another thread
 * readies it or, with a deadline, until aar_time_us reaches it. Returns
 * ETIMEDOUT when the deadline ended the wait, else 0. */
static int block(struct __aar_waitq *q, const uint64_t *deadline, unsigned char state)
{
    struct __aar_thread *self = current;

    self->state = state;
    if (state == T_SLEEPING)
        sleeping_count++;
    self->timed_out = 0;
    self->waitq = q;
    if (q)
        q_push(q, self);
    if (deadline) {
        self->timed = 1;
        self->deadline = *deadline;
        timed_count++;
    }
    schedule();
    return self->timed_out ? ETIMEDOUT : 0;
}

static void thread_yield(void)
{
    current->state = T_READY;
    q_push(&ready, current);
    schedule();
}

/* Sleeps the running thread until aar_time_us reaches deadline while the
 * others run. Returns EINTR when a stop ended the sleep early, else 0. With a
 * stop pending the call only lets the others run once; it still returns 0
 * once the deadline has passed, so a caller that sleeps again for the time
 * left (libstdc++'s sleep_for does) gets to the end. */
static int sleep_until(uint64_t deadline)
{
    struct __aar_thread *self = current;

    if (aar_should_stop() == 1) {
        thread_yield();
        return aar_time_us() < deadline ? EINTR : 0;
    }
    self->stopped = 0;
    block(NULL, &deadline, T_SLEEPING);
    return self->stopped && aar_time_us() < deadline ? EINTR : 0;
}

static void thread_sleep_us(uint32_t us)
{
    (void)sleep_until(aar_time_us() + us);
}

/* ---- Time ---------------------------------------------------------------- */

static int timespec_ok(const struct timespec *ts)
{
    return ts && ts->tv_nsec >= 0 && ts->tv_nsec < 1000000000L;
}

/* Microseconds in ts, rounded down: a clock reading. */
static uint64_t timespec_floor_us(const struct timespec *ts)
{
    if (ts->tv_sec < 0)
        return 0;
    return (uint64_t)ts->tv_sec * 1000000u + (uint64_t)ts->tv_nsec / 1000u;
}

/* Microseconds in ts, rounded up, saturated: a wait never ends early. */
static uint64_t timespec_us(const struct timespec *ts)
{
    uint64_t sec;

    if (ts->tv_sec < 0)
        return 0;
    sec = (uint64_t)ts->tv_sec;
    if (sec > UINT64_MAX / 2000000u)
        return UINT64_MAX / 2u;
    return sec * 1000000u + ((uint64_t)ts->tv_nsec + 999u) / 1000u;
}

static uint64_t add_us(uint64_t a, uint64_t b)
{
    return a > UINT64_MAX - b ? UINT64_MAX : a + b;
}

/* The aar_time_us value at which clock reads abstime. CLOCK_MONOTONIC is
 * aar_time_us itself. For CLOCK_REALTIME the wall clock is read first and
 * aar_time_us after it, so the time between the two readings can only
 * lengthen the wait. */
static int deadline_of(clockid_t clock, const struct timespec *abstime, uint64_t *out)
{
    uint64_t target;
    uint64_t real_now;
    uint64_t now;
    struct timespec ts;

    if (!timespec_ok(abstime))
        return EINVAL;
    target = timespec_us(abstime);
    if (clock == CLOCK_MONOTONIC) {
        *out = target;
        return 0;
    }
    if (clock != CLOCK_REALTIME || clock_gettime(CLOCK_REALTIME, &ts) != 0)
        return EINVAL;
    real_now = timespec_floor_us(&ts);
    now = aar_time_us();
    *out = target <= real_now ? now : add_us(now, target - real_now);
    return 0;
}

static void us_to_timespec(uint64_t us, struct timespec *ts)
{
    ts->tv_sec = (time_t)(us / 1000000u);
    ts->tv_nsec = (long)(us % 1000000u) * 1000L;
}

/* A relative sleep of req; rem gets what is left when a stop ends it. */
static int sleep_for(const struct timespec *req, struct timespec *rem)
{
    uint64_t deadline;

    if (!timespec_ok(req) || req->tv_sec < 0)
        return EINVAL;
    deadline = add_us(aar_time_us(), timespec_us(req));
    if (sleep_until(deadline) == EINTR) {
        if (rem) {
            uint64_t now = aar_time_us();

            us_to_timespec(deadline > now ? deadline - now : 0, rem);
        }
        return EINTR;
    }
    return 0;
}

int nanosleep(const struct timespec *req, struct timespec *rem)
{
    int rc = sleep_for(req, rem);

    if (rc) {
        errno = rc;
        return -1;
    }
    return 0;
}

int clock_nanosleep(clockid_t clock, int flags, const struct timespec *req,
                    struct timespec *rem)
{
    uint64_t deadline;
    int rc;

    if (clock != CLOCK_REALTIME && clock != CLOCK_MONOTONIC)
        return EINVAL;
    if (!(flags & TIMER_ABSTIME))
        return sleep_for(req, rem);
    rc = deadline_of(clock, req, &deadline);
    if (rc)
        return rc;
    return sleep_until(deadline);
}

int usleep(useconds_t us)
{
    if (sleep_until(add_us(aar_time_us(), us)) == EINTR) {
        errno = EINTR;
        return -1;
    }
    return 0;
}

unsigned sleep(unsigned seconds)
{
    uint64_t deadline = add_us(aar_time_us(), (uint64_t)seconds * 1000000u);

    if (sleep_until(deadline) == EINTR) {
        uint64_t now = aar_time_us();

        return deadline > now ? (unsigned)((deadline - now + 999999u) / 1000000u) : 0;
    }
    return 0;
}

int sched_yield(void)
{
    thread_yield();
    return 0;
}

/* ---- Threads ------------------------------------------------------------- */

static void run_key_destructors(struct __aar_thread *t)
{
    int round;

    for (round = 0; round < PTHREAD_DESTRUCTOR_ITERATIONS; round++) {
        int ran = 0;
        unsigned int k;

        for (k = 0; k < PTHREAD_KEYS_MAX; k++) {
            void *value = t->keys[k];

            if (!value || !keys[k].used || !keys[k].destructor)
                continue;
            t->keys[k] = NULL;
            keys[k].destructor(value);
            ran = 1;
        }
        if (!ran)
            return;
    }
}

void pthread_exit(void *result)
{
    struct __aar_thread *self = current;

    run_key_destructors(self);
    if (self != &main_thread) {
        /* The thread frees its own state while it is still alive, so no one
         * can join or free it meanwhile: newlib's cleanup may close a stream
         * the thread made its own (stdout = ...), which runs the stream's
         * callbacks, and they may switch threads. _reclaim_reent leaves the
         * reent that _impure_ptr points to alone, so the thread uses newlib's
         * global one from here on. The thread-local block goes last, as the
         * callbacks may read it. */
        _impure_ptr = _GLOBAL_REENT;
        _reclaim_reent(&((struct thread_block *)self)->reent);
        free(self->tls_block);
        self->tls_block = NULL;
        self->tp = NULL;
        set_tp(self);
    }
    self->result = result;
    self->state = T_DONE;
    live--;
    wake_all(&self->joiners);
    /* The main thread ended earlier, or ends now with no other thread. */
    if (live == 0)
        exit(0);
    if (self != &main_thread)
        reap_pending = self;
    schedule();
    __builtin_unreachable();
}

__attribute__((noreturn)) static void thread_entry(void)
{
    struct __aar_thread *self;

    reap();
    self = current;
    pthread_exit(self->start(self->arg));
}

static void install_hooks(void)
{
    aar_thread_yield_hook = thread_yield;
    aar_thread_sleep_hook = thread_sleep_us;
}

int pthread_create(pthread_t *thread, const pthread_attr_t *attr,
                   void *(*start)(void *), void *arg)
{
    size_t bytes = attr ? attr->__stacksize : STACK_DEFAULT;
    struct thread_block *b;
    struct __aar_thread *t;
    unsigned char *raw;
    unsigned char *low;
    unsigned int i;

    /* Checked before the rounding, which would wrap around. */
    if (bytes > SIZE_MAX - STACK_GAP - CANARY_BYTES - 32u)
        return EAGAIN;
    bytes = (bytes + 15u) & ~(size_t)15u;
    b = calloc(1, sizeof *b);
    raw = malloc(STACK_GAP + CANARY_BYTES + bytes + 15u);
    if (!b || !raw) {
        free(b);
        free(raw);
        return EAGAIN;
    }
    t = &b->t;
    if (tls_alloc(t) != 0) {
        free(b);
        free(raw);
        return EAGAIN;
    }
    low = (unsigned char *)(((uintptr_t)raw + STACK_GAP + 15u) & ~(uintptr_t)15u);
    t->stack = raw;
    t->stack_bytes = bytes;
    t->canary = (uint32_t *)(void *)low;
    for (i = 0; i < CANARY_WORDS; i++)
        t->canary[i] = 0x5aa5c33cu ^ (uint32_t)(uintptr_t)&t->canary[i];
    _REENT_INIT_PTR(&b->reent);
    t->reent = &b->reent;
    t->start = start;
    t->arg = arg;
    t->detached = attr && attr->__detachstate == PTHREAD_CREATE_DETACHED;
    t->id = ++next_id;
    t->sp = aar_thread_frame(low + CANARY_BYTES + bytes, thread_entry);
    t->all_next = all_threads;
    all_threads = t;
    live++;
    install_hooks();
    make_ready(t);
    *thread = (pthread_t)t;
    return 0;
}

int pthread_join(pthread_t thread, void **result)
{
    struct __aar_thread *t = (struct __aar_thread *)thread;

    if (t == current)
        return EDEADLK;
    if (t->detached || t->joiners.__first)
        return EINVAL;
    if (t->state != T_DONE)
        block(&t->joiners, NULL, T_BLOCKED);
    if (result)
        *result = t->result;
    if (t != &main_thread) {
        t->detached = 1;
        free_thread(t);
    }
    return 0;
}

int pthread_detach(pthread_t thread)
{
    struct __aar_thread *t = (struct __aar_thread *)thread;

    if (t->detached)
        return EINVAL;
    t->detached = 1;
    if (t->state == T_DONE && t != &main_thread)
        free_thread(t);
    return 0;
}

pthread_t pthread_self(void)
{
    return (pthread_t)current;
}

int pthread_equal(pthread_t a, pthread_t b)
{
    return a == b;
}

int pthread_cancel(pthread_t thread)
{
    (void)thread;
    return ENOSYS;
}

int pthread_attr_init(pthread_attr_t *attr)
{
    attr->__stacksize = STACK_DEFAULT;
    attr->__detachstate = PTHREAD_CREATE_JOINABLE;
    return 0;
}

int pthread_attr_destroy(pthread_attr_t *attr)
{
    (void)attr;
    return 0;
}

int pthread_attr_setstacksize(pthread_attr_t *attr, size_t bytes)
{
    if (bytes < PTHREAD_STACK_MIN)
        return EINVAL;
    attr->__stacksize = bytes;
    return 0;
}

int pthread_attr_getstacksize(const pthread_attr_t *attr, size_t *bytes)
{
    *bytes = attr->__stacksize;
    return 0;
}

int pthread_attr_setdetachstate(pthread_attr_t *attr, int state)
{
    if (state != PTHREAD_CREATE_JOINABLE && state != PTHREAD_CREATE_DETACHED)
        return EINVAL;
    attr->__detachstate = state;
    return 0;
}

int pthread_attr_getdetachstate(const pthread_attr_t *attr, int *state)
{
    *state = attr->__detachstate;
    return 0;
}

/* ---- Mutexes ------------------------------------------------------------- */

static int mutex_lock(pthread_mutex_t *m, int type, const uint64_t *deadline)
{
    struct __aar_thread *self = current;

    if (!m->__owner) {
        m->__owner = self;
        m->__count = 1;
        return 0;
    }
    if (m->__owner == self) {
        if (type == PTHREAD_MUTEX_RECURSIVE) {
            if (m->__count == UINT_MAX)
                return EAGAIN;
            m->__count++;
            return 0;
        }
        if (type == PTHREAD_MUTEX_ERRORCHECK)
            return EDEADLK;
        /* A normal mutex locked twice by its owner never unlocks: the thread
         * blocks for good, as POSIX says, and the deadlock check sees it. */
    }
    /* The unlocking thread hands the mutex over (mutex_unlock). */
    return block(&m->__waiters, deadline, T_BLOCKED);
}

static int mutex_unlock(pthread_mutex_t *m)
{
    struct __aar_thread *next;

    if (m->__owner != current)
        return EPERM;
    if (m->__count > 1) {
        m->__count--;
        return 0;
    }
    next = q_pop(&m->__waiters);
    m->__owner = next;
    m->__count = next ? 1u : 0u;
    if (next)
        make_ready(next);
    return 0;
}

int pthread_mutexattr_init(pthread_mutexattr_t *attr)
{
    attr->__type = PTHREAD_MUTEX_DEFAULT;
    return 0;
}

int pthread_mutexattr_destroy(pthread_mutexattr_t *attr)
{
    (void)attr;
    return 0;
}

int pthread_mutexattr_settype(pthread_mutexattr_t *attr, int type)
{
    if (type != PTHREAD_MUTEX_NORMAL && type != PTHREAD_MUTEX_RECURSIVE &&
        type != PTHREAD_MUTEX_ERRORCHECK)
        return EINVAL;
    attr->__type = type;
    return 0;
}

int pthread_mutexattr_gettype(const pthread_mutexattr_t *attr, int *type)
{
    *type = attr->__type;
    return 0;
}

int pthread_mutex_init(pthread_mutex_t *mutex, const pthread_mutexattr_t *attr)
{
    memset(mutex, 0, sizeof *mutex);
    mutex->__type = attr ? attr->__type : PTHREAD_MUTEX_DEFAULT;
    return 0;
}

int pthread_mutex_destroy(pthread_mutex_t *mutex)
{
    return mutex->__owner ? EBUSY : 0;
}

int pthread_mutex_lock(pthread_mutex_t *mutex)
{
    return mutex_lock(mutex, mutex->__type, NULL);
}

int pthread_mutex_trylock(pthread_mutex_t *mutex)
{
    if (mutex->__owner && !(mutex->__owner == current &&
                            mutex->__type == PTHREAD_MUTEX_RECURSIVE))
        return EBUSY;
    return mutex_lock(mutex, mutex->__type, NULL);
}

int pthread_mutex_clocklock(pthread_mutex_t *mutex, clockid_t clock,
                            const struct timespec *abstime)
{
    uint64_t deadline;
    int rc;

    if (!mutex->__owner)
        return mutex_lock(mutex, mutex->__type, NULL);
    rc = deadline_of(clock, abstime, &deadline);
    if (rc)
        return rc;
    return mutex_lock(mutex, mutex->__type, &deadline);
}

int pthread_mutex_timedlock(pthread_mutex_t *mutex, const struct timespec *abstime)
{
    return pthread_mutex_clocklock(mutex, CLOCK_REALTIME, abstime);
}

int pthread_mutex_unlock(pthread_mutex_t *mutex)
{
    return mutex_unlock(mutex);
}

/* ---- newlib's locks ------------------------------------------------------ */

struct __lock {
    pthread_mutex_t mutex;
};

struct __lock __lock___sfp_recursive_mutex;
struct __lock __lock___atexit_recursive_mutex;
struct __lock __lock___at_quick_exit_mutex;
struct __lock __lock___malloc_recursive_mutex;
struct __lock __lock___env_recursive_mutex;
struct __lock __lock___tz_mutex;
struct __lock __lock___dd_hash_mutex;
struct __lock __lock___arc4random_mutex;

/* A lock the heap could not hold stays NULL and locks nothing. */
void __retarget_lock_init(_LOCK_T *lock)
{
    *lock = calloc(1, sizeof **lock);
}

void __retarget_lock_init_recursive(_LOCK_T *lock)
{
    *lock = calloc(1, sizeof **lock);
}

void __retarget_lock_close(_LOCK_T lock)
{
    free(lock);
}

void __retarget_lock_close_recursive(_LOCK_T lock)
{
    free(lock);
}

void __retarget_lock_acquire(_LOCK_T lock)
{
    if (lock)
        mutex_lock(&lock->mutex, PTHREAD_MUTEX_NORMAL, NULL);
}

void __retarget_lock_acquire_recursive(_LOCK_T lock)
{
    if (lock)
        mutex_lock(&lock->mutex, PTHREAD_MUTEX_RECURSIVE, NULL);
}

/* 0 when the lock was taken, as newlib's ftrylockfile expects. */
int __retarget_lock_try_acquire(_LOCK_T lock)
{
    if (!lock)
        return 0;
    if (lock->mutex.__owner)
        return EBUSY;
    return mutex_lock(&lock->mutex, PTHREAD_MUTEX_NORMAL, NULL);
}

int __retarget_lock_try_acquire_recursive(_LOCK_T lock)
{
    if (!lock)
        return 0;
    if (lock->mutex.__owner && lock->mutex.__owner != current)
        return EBUSY;
    return mutex_lock(&lock->mutex, PTHREAD_MUTEX_RECURSIVE, NULL);
}

void __retarget_lock_release(_LOCK_T lock)
{
    if (lock)
        mutex_unlock(&lock->mutex);
}

void __retarget_lock_release_recursive(_LOCK_T lock)
{
    if (lock)
        mutex_unlock(&lock->mutex);
}

/* ---- Condition variables ------------------------------------------------- */

int pthread_condattr_init(pthread_condattr_t *attr)
{
    attr->__monotonic = 0;
    return 0;
}

int pthread_condattr_destroy(pthread_condattr_t *attr)
{
    (void)attr;
    return 0;
}

int pthread_condattr_setclock(pthread_condattr_t *attr, clockid_t clock)
{
    if (clock != CLOCK_REALTIME && clock != CLOCK_MONOTONIC)
        return EINVAL;
    attr->__monotonic = clock == CLOCK_MONOTONIC;
    return 0;
}

int pthread_condattr_getclock(const pthread_condattr_t *attr, clockid_t *clock)
{
    *clock = attr->__monotonic ? CLOCK_MONOTONIC : CLOCK_REALTIME;
    return 0;
}

int pthread_cond_init(pthread_cond_t *cond, const pthread_condattr_t *attr)
{
    memset(cond, 0, sizeof *cond);
    cond->__monotonic = attr ? attr->__monotonic : 0;
    return 0;
}

int pthread_cond_destroy(pthread_cond_t *cond)
{
    return cond->__waiters.__first ? EBUSY : 0;
}

static int cond_wait(pthread_cond_t *cond, pthread_mutex_t *mutex, const uint64_t *deadline)
{
    unsigned int depth;
    int rc;

    if (mutex->__owner != current)
        return EPERM;
    depth = mutex->__count;
    mutex->__count = 1;
    mutex_unlock(mutex);
    rc = block(&cond->__waiters, deadline, T_BLOCKED);
    mutex_lock(mutex, PTHREAD_MUTEX_NORMAL, NULL);
    mutex->__count = depth;
    return rc;
}

int pthread_cond_wait(pthread_cond_t *cond, pthread_mutex_t *mutex)
{
    return cond_wait(cond, mutex, NULL);
}

int pthread_cond_clockwait(pthread_cond_t *cond, pthread_mutex_t *mutex,
                           clockid_t clock, const struct timespec *abstime)
{
    uint64_t deadline;
    int rc = deadline_of(clock, abstime, &deadline);

    if (rc)
        return rc;
    return cond_wait(cond, mutex, &deadline);
}

int pthread_cond_timedwait(pthread_cond_t *cond, pthread_mutex_t *mutex,
                           const struct timespec *abstime)
{
    return pthread_cond_clockwait(cond, mutex,
                                  cond->__monotonic ? CLOCK_MONOTONIC : CLOCK_REALTIME,
                                  abstime);
}

int pthread_cond_signal(pthread_cond_t *cond)
{
    struct __aar_thread *t = q_pop(&cond->__waiters);

    if (t)
        make_ready(t);
    return 0;
}

int pthread_cond_broadcast(pthread_cond_t *cond)
{
    wake_all(&cond->__waiters);
    return 0;
}

/* ---- Once and keys ------------------------------------------------------- */

int pthread_once(pthread_once_t *once, void (*init)(void))
{
    while (once->__state == 1)
        block(&once_waiters, NULL, T_BLOCKED);
    if (once->__state == 2)
        return 0;
    once->__state = 1;
    init();
    once->__state = 2;
    wake_all(&once_waiters);
    return 0;
}

int pthread_key_create(pthread_key_t *key, void (*destructor)(void *))
{
    unsigned int k;
    struct __aar_thread *t;

    for (k = 0; k < PTHREAD_KEYS_MAX; k++) {
        if (keys[k].used)
            continue;
        keys[k].used = 1;
        keys[k].destructor = destructor;
        for (t = all_threads; t; t = t->all_next)
            t->keys[k] = NULL;
        *key = k;
        return 0;
    }
    return EAGAIN;
}

int pthread_key_delete(pthread_key_t key)
{
    if (key >= PTHREAD_KEYS_MAX || !keys[key].used)
        return EINVAL;
    keys[key].used = 0;
    keys[key].destructor = NULL;
    return 0;
}

void *pthread_getspecific(pthread_key_t key)
{
    return key < PTHREAD_KEYS_MAX ? current->keys[key] : NULL;
}

int pthread_setspecific(pthread_key_t key, const void *value)
{
    if (key >= PTHREAD_KEYS_MAX || !keys[key].used)
        return EINVAL;
    current->keys[key] = (void *)(uintptr_t)value;
    return 0;
}

/* ---- Read-write locks ---------------------------------------------------- */

/* Readers take the lock whenever no writer holds it, also while writers
 * wait, so a thread can take a read lock it already holds. */
static int rwlock_rdlock(pthread_rwlock_t *lock, const uint64_t *deadline)
{
    if (lock->__writer == current)
        return EDEADLK;
    if (!lock->__writer) {
        if (lock->__readers == UINT_MAX)
            return EAGAIN;
        lock->__readers++;
        return 0;
    }
    /* The unlocking writer counts this reader in (pthread_rwlock_unlock). */
    return block(&lock->__blocked_readers, deadline, T_BLOCKED);
}

static int rwlock_wrlock(pthread_rwlock_t *lock, const uint64_t *deadline)
{
    if (lock->__writer == current)
        return EDEADLK;
    if (!lock->__writer && !lock->__readers) {
        lock->__writer = current;
        return 0;
    }
    return block(&lock->__blocked_writers, deadline, T_BLOCKED);
}

int pthread_rwlock_init(pthread_rwlock_t *lock, const pthread_rwlockattr_t *attr)
{
    (void)attr;
    memset(lock, 0, sizeof *lock);
    return 0;
}

int pthread_rwlock_destroy(pthread_rwlock_t *lock)
{
    return lock->__writer || lock->__readers ? EBUSY : 0;
}

int pthread_rwlock_rdlock(pthread_rwlock_t *lock)
{
    return rwlock_rdlock(lock, NULL);
}

int pthread_rwlock_wrlock(pthread_rwlock_t *lock)
{
    return rwlock_wrlock(lock, NULL);
}

int pthread_rwlock_tryrdlock(pthread_rwlock_t *lock)
{
    return lock->__writer ? EBUSY : rwlock_rdlock(lock, NULL);
}

int pthread_rwlock_trywrlock(pthread_rwlock_t *lock)
{
    return lock->__writer || lock->__readers ? EBUSY : rwlock_wrlock(lock, NULL);
}

int pthread_rwlock_clockrdlock(pthread_rwlock_t *lock, clockid_t clock,
                               const struct timespec *abstime)
{
    uint64_t deadline;
    int rc;

    if (!lock->__writer || lock->__writer == current)
        return rwlock_rdlock(lock, NULL);
    rc = deadline_of(clock, abstime, &deadline);
    return rc ? rc : rwlock_rdlock(lock, &deadline);
}

int pthread_rwlock_clockwrlock(pthread_rwlock_t *lock, clockid_t clock,
                               const struct timespec *abstime)
{
    uint64_t deadline;
    int rc;

    if ((!lock->__writer && !lock->__readers) || lock->__writer == current)
        return rwlock_wrlock(lock, NULL);
    rc = deadline_of(clock, abstime, &deadline);
    return rc ? rc : rwlock_wrlock(lock, &deadline);
}

int pthread_rwlock_timedrdlock(pthread_rwlock_t *lock, const struct timespec *abstime)
{
    return pthread_rwlock_clockrdlock(lock, CLOCK_REALTIME, abstime);
}

int pthread_rwlock_timedwrlock(pthread_rwlock_t *lock, const struct timespec *abstime)
{
    return pthread_rwlock_clockwrlock(lock, CLOCK_REALTIME, abstime);
}

int pthread_rwlock_unlock(pthread_rwlock_t *lock)
{
    struct __aar_thread *t;

    if (lock->__writer) {
        if (lock->__writer != current)
            return EPERM;
        lock->__writer = NULL;
    } else if (lock->__readers) {
        lock->__readers--;
    } else {
        return EPERM;
    }
    if (lock->__readers)
        return 0;
    if (lock->__blocked_readers.__first) {
        while ((t = q_pop(&lock->__blocked_readers))) {
            lock->__readers++;
            make_ready(t);
        }
    } else if ((t = q_pop(&lock->__blocked_writers))) {
        lock->__writer = t;
        make_ready(t);
    }
    return 0;
}

/* ---- Semaphores ---------------------------------------------------------- */

static int sem_fail(int rc)
{
    if (!rc)
        return 0;
    errno = rc;
    return -1;
}

int sem_init(sem_t *sem, int pshared, unsigned int value)
{
    (void)pshared;
    if (value > SEM_VALUE_MAX)
        return sem_fail(EINVAL);
    memset(sem, 0, sizeof *sem);
    sem->__value = value;
    return 0;
}

int sem_destroy(sem_t *sem)
{
    return sem_fail(sem->__waiters.__first ? EBUSY : 0);
}

/* A post hands its unit straight to the first waiter (sem_post). */
static int sem_take(sem_t *sem, const uint64_t *deadline)
{
    if (sem->__value) {
        sem->__value--;
        return 0;
    }
    return block(&sem->__waiters, deadline, T_BLOCKED);
}

int sem_wait(sem_t *sem)
{
    return sem_fail(sem_take(sem, NULL));
}

int sem_trywait(sem_t *sem)
{
    return sem_fail(sem->__value ? sem_take(sem, NULL) : EAGAIN);
}

int sem_timedwait(sem_t *sem, const struct timespec *abstime)
{
    uint64_t deadline;
    int rc;

    if (sem->__value)
        return sem_fail(sem_take(sem, NULL));
    rc = deadline_of(CLOCK_REALTIME, abstime, &deadline);
    return sem_fail(rc ? rc : sem_take(sem, &deadline));
}

int sem_post(sem_t *sem)
{
    struct __aar_thread *t = q_pop(&sem->__waiters);

    if (t) {
        make_ready(t);
        return 0;
    }
    if (sem->__value == SEM_VALUE_MAX)
        return sem_fail(EOVERFLOW);
    sem->__value++;
    return 0;
}

int sem_getvalue(sem_t *sem, int *value)
{
    *value = (int)sem->__value;
    return 0;
}
