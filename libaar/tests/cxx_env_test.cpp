/*
 * The host environment from a C++ app. libstdc++ references getenv, so its
 * archive pulls newlib's getenv.o out of libc unless the link wraps getenv and
 * _getenv_r to libaar's glue (see mk/aar.mk and cmake/aar.cmake). The app reads
 * what the host gave: AAR_TEST_VAR is "hello" and AAR_TEST_MISSING is not set
 * (tests/cxx_runtime_test.sh starts the loader that way). It calls std::getenv
 * and newlib's reentrant _getenv_r, and throws first so the libstdc++ members
 * that use getenv are in the image.
 *
 * It defines no feature macro: the SDK compiles C++ with -std=gnu++17, so
 * newlib shows its POSIX declarations (setenv, fileno, futimens, AT_FDCWD,
 * UTIME_OMIT) as it would to a port built on Linux. Under -std=c++17 newlib
 * hides them and this file does not compile.
 *
 * SPDX-License-Identifier: MIT
 */
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>

#include <fcntl.h>
#include <sys/stat.h>

#include "aar/app.h"
#include "aar/note.h"

#include <reent.h>

extern "C" char *_getenv_r(struct _reent *, const char *);

[[maybe_unused]] static int (*const futimens_call)(int, const struct timespec[2]) = futimens;
static_assert(AT_FDCWD != 0 && UTIME_OMIT != UTIME_NOW, "POSIX file constants");

AAR_NOTE(0, 0, 0, 0)

namespace {

int fail_count;

void say(const std::string &line)
{
    aar_log(line.data(), static_cast<uint32_t>(line.size()));
}

void expect(bool ok, const char *what)
{
    if (!ok) {
        ++fail_count;
        say(std::string("FAIL ") + what + "\n");
    }
}

bool equals(const char *value, const char *expected)
{
    return value && std::strcmp(value, expected) == 0;
}

} // namespace

extern "C" int aar_main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

#if defined(__cpp_exceptions)
    try {
        throw std::runtime_error("boom");
    } catch (const std::exception &) {
    }
#endif

    expect(equals(std::getenv("AAR_TEST_VAR"), "hello"), "std::getenv reads the host");
    expect(std::getenv("AAR_TEST_MISSING") == nullptr, "std::getenv of a missing name");

    expect(equals(_getenv_r(_REENT, "AAR_TEST_VAR"), "hello"), "_getenv_r reads the host");
    expect(_getenv_r(_REENT, "AAR_TEST_MISSING") == nullptr, "_getenv_r of a missing name");

    expect(setenv("AAR_TEST_VAR", "changed", 1) == 0 &&
               equals(std::getenv("AAR_TEST_VAR"), "changed") &&
               equals(_getenv_r(_REENT, "AAR_TEST_VAR"), "changed"),
           "setenv is seen by both");

    expect(fileno(stdout) == 1, "fileno of stdout");

    say(fail_count == 0 ? "cxx_env PASS\n" : "cxx_env FAIL\n");
    return fail_count == 0 ? 0 : 1;
}
