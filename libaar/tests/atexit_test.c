/*
 * libaar libc-flavour test app, run by runtime_test.sh under tests/loader.c:
 * registers 300 atexit handlers, many more than the 32 of newlib's static
 * block, and checks at exit that every one ran, in reverse order of
 * registration. Three handler functions are registered in turn, so a handler
 * that runs out of order, or a block of 32 that is skipped or walked in the
 * wrong order, changes the sequence. The handler registered first runs last
 * and prints "atexit_test PASS"; a wrong sequence prints a failure and ends
 * with status 1.
 *
 * Handler 70 sits in the third block. It calls __cxa_finalize(NULL), which
 * runs the handlers still registered (69 down to 0) inside exit's own walk of
 * the list; exit's walk then goes on and must find nothing left to run.
 * newlib as shipped would free the emptied blocks in the inner walk while the
 * outer one still reads the block of handler 70; build_pic_newlib.sh keeps
 * every block, and this run checks that the nested walk still runs every
 * handler once, in order.
 *
 * SPDX-License-Identifier: MIT
 */
#define _DEFAULT_SOURCE 1
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "aar/app.h"
#include "aar/note.h"

AAR_NOTE(0, 0, 0, 0)

#define HANDLERS 300

/* Handlers still to run. The next one must be handler (left - 1) % 3. */
static int left;

static void say(const char *text)
{
    /* stdio is flushed after the handlers; write goes out at once. */
    (void)write(1, text, strlen(text));
}

static void ran(int which)
{
    char line[96];

    if (left <= 0 || (left - 1) % 3 != which) {
        snprintf(line, sizeof line, "atexit_test FAIL: handler %d ran with %d left\n",
                 which, left);
        say(line);
        _exit(1);
    }
    left--;
    if (left == 0)
        say("atexit_test PASS\n");
}

static void handler0(void) { ran(0); }
static void handler1(void) { ran(1); }
static void handler2(void) { ran(2); }

/* newlib's, with no prototype in its headers. */
extern void __cxa_finalize(void *dso);

#define NESTED 70

static void handler_nested(void)
{
    ran(NESTED % 3);
    __cxa_finalize(NULL);
    if (left != 0) {
        say("atexit_test FAIL: __cxa_finalize left handlers to run\n");
        _exit(1);
    }
}

int aar_main(int argc, char **argv)
{
    static void (*const handlers[3])(void) = { handler0, handler1, handler2 };
    int i;

    (void)argc;
    (void)argv;
    for (i = 0; i < HANDLERS; i++) {
        if (atexit(i == NESTED ? handler_nested : handlers[i % 3]) != 0) {
            char line[96];

            /* _exit, so the handlers registered so far do not run. */
            snprintf(line, sizeof line, "atexit_test FAIL: atexit failed for handler %d\n", i);
            say(line);
            _exit(1);
        }
        left++;
    }
    return 0;
}
