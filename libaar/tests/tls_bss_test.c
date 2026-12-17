/*
 * Thread-local variables that are all zero at the start, one of them
 * over-aligned, run by runtime_test.sh under tests/loader.c on A32. The image
 * has a .tbss and no .tdata, so its TLS segment starts at .tbss; each thread
 * must still find its own zeroed, aligned copy. Prints "tls_bss_test PASS".
 *
 * SPDX-License-Identifier: MIT
 */
#define _DEFAULT_SOURCE 1
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>

#include "aar/app.h"
#include "aar/note.h"

AAR_NOTE(0, 0, 0, 0)

static int failures;

#define CHECK(cond)                                             \
    do {                                                        \
        if (!(cond)) {                                          \
            printf("FAIL line %d: %s\n", __LINE__, #cond);      \
            failures++;                                         \
        }                                                       \
    } while (0)

static _Thread_local int counter;
static _Alignas(64) _Thread_local unsigned char block[100];

static void *use(void *arg)
{
    int mine = (int)(intptr_t)arg;
    int i;

    CHECK(counter == 0);
    CHECK((uintptr_t)block % 64 == 0);
    for (i = 0; i < (int)sizeof block; i++)
        CHECK(block[i] == 0);
    for (i = 0; i < 3; i++) {
        counter += mine;
        block[99] = (unsigned char)mine;
        sched_yield();
        CHECK(counter == mine * (i + 1));
        CHECK(block[99] == (unsigned char)mine);
    }
    return block;
}

int aar_main(int argc, char **argv)
{
    pthread_t t[2];
    void *a;
    void *b;

    (void)argc;
    (void)argv;
    counter = 1000;
    pthread_create(&t[0], NULL, use, (void *)1);
    pthread_create(&t[1], NULL, use, (void *)2);
    pthread_join(t[0], &a);
    pthread_join(t[1], &b);
    CHECK(a != b && a != (void *)block);
    CHECK(counter == 1000);
    CHECK((uintptr_t)block % 64 == 0 && block[99] == 0);
    if (failures)
        return 1;
    puts("tls_bss_test PASS");
    return 0;
}
