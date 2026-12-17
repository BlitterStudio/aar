/*
 * C++ test app for the exit list, run by runtime_test.sh under tests/loader.c:
 * 40 objects with static storage duration, more than the 32 handlers of
 * newlib's static atexit block, register their destructors through
 * __cxa_atexit as they are constructed. aar_main checks that all 40 were
 * constructed in order; at exit every destructor must run, in reverse order of
 * construction. The last one prints "cxx_atexit_test PASS"; a destructor that
 * runs out of order prints a failure and ends with status 1.
 *
 * SPDX-License-Identifier: MIT
 */
#include <cstdio>
#include <cstring>
#include <unistd.h>

#include "aar/app.h"
#include "aar/note.h"

AAR_NOTE(0, 0, 0, 0)

namespace {

constexpr int kObjects = 40;
int constructed;
int destroyed;

void say(const char *text)
{
    // stdio is flushed after the destructors; write goes out at once.
    (void)write(1, text, std::strlen(text));
}

struct Tracker {
    int id;

    explicit Tracker(int n) : id(n)
    {
        if (constructed == n)
            constructed++;
    }

    ~Tracker()
    {
        char line[96];

        if (id != kObjects - 1 - destroyed) {
            std::snprintf(line, sizeof line,
                          "cxx_atexit_test FAIL: object %d destroyed after %d others\n",
                          id, destroyed);
            say(line);
            _exit(1);
        }
        if (++destroyed == kObjects)
            say("cxx_atexit_test PASS\n");
    }
};

// Objects in one translation unit are constructed in the order of their
// definitions.
#define T4(n) Tracker t##n##0(n * 4 + 0), t##n##1(n * 4 + 1), t##n##2(n * 4 + 2), \
              t##n##3(n * 4 + 3);
T4(0) T4(1) T4(2) T4(3) T4(4) T4(5) T4(6) T4(7) T4(8) T4(9)
#undef T4

} // namespace

extern "C" int aar_main(int, char **)
{
    if (constructed != kObjects) {
        std::printf("cxx_atexit_test FAIL: %d of %d objects constructed in order\n",
                    constructed, kObjects);
        return 1;
    }
    return 0;
}
