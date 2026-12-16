#!/bin/sh
# Build the PIE-safe C++ runtime for one AAR profile from the GCC source of Arm
# GNU Toolchain 15.3.rel2 (GCC 15.3.1, the source snapshot of that release):
# libstdc++.a and libsupc++.a, libgcc_eh.a, the unwinder, and the C++ headers
# of that build. The archives that ship with the toolchain are not usable in an
# app. Stock A32 libraries are Thumb code with absolute relocations, and both
# profiles carry data relocations in read-only sections, which the app image
# rules (spec 2.2) and `ld -z text` refuse. These are built -fPIC, in the
# profile's instruction set.
#
#   AAR_PROFILE=a32   arm-none-eabi, Cortex-A9, hard-float, NEON, ARM state,
#                     -mtp=soft (a thread-local access calls __aeabi_read_tp)
#   AAR_PROFILE=a64   aarch64-none-elf, ARMv8-A, FP and ASIMD
#
# The configuration is the toolchain's own, with one change: the thread model
# is posix, over the cooperative threads of libaar (libaar/src/threads.c) and
# the headers in libaar/posix, so std::thread, std::mutex,
# std::condition_variable and the rest of the thread support library are
# there, and std::chrono::steady_clock reads clock_gettime(CLOCK_MONOTONIC).
# The toolchain's driver reports "Thread model: single", which libgcc's and
# libstdc++'s configure read, so they run through wrappers that report posix.
# The generated bits/c++config.h may differ from the toolchain's only in the
# macros of CXXCONFIG_THREAD_MACROS below, bits/gthr-default.h must be the
# toolchain's bits/gthr-posix.h, and every other header must be the
# toolchain's; the script stops otherwise. libstdc++ is still built without
# thread-local storage (_GLIBCXX_HAVE_TLS stays undefined, as in the
# toolchain), so its per-thread state lives in pthread keys.
#
# The libraries land in the same directory as the PIC newlib of
# build_pic_newlib.sh, <prefix>/<target>/lib, and the headers in
# <prefix>/<target>/include/c++/<gcc version>, where mk/aar.mk and
# cmake/aar.cmake look. Apps compile against these headers, not the
# toolchain's. Run it once per profile. Suggested Docker cache volumes:
#   -v aar-sysroot-a32:/opt/aar-sysroot-a32
#   -v aar-gcc-cache:/opt/aar-gcc-cache
# The target compiler (arm-none-eabi-g++ or aarch64-none-elf-g++) must be on
# PATH, or set CROSS_COMPILE. The host needs a C++ compiler, make, tar, xz,
# curl or wget, and the GMP, MPFR and MPC development packages, because libgcc
# is configured from a GCC tree that has to build its generator programs (the
# target libraries themselves are compiled with the toolchain's compiler).
# The script reads the thread headers from libaar/posix next to it; set
# AAR_POSIX_DIR when it runs from elsewhere.
#
# SPDX-License-Identifier: MIT
set -e
set -u

ARM_TOOLCHAIN_VERSION=15.3.rel2
GCC_SRC_SHA256=59bf354b14755172eb238511542c599a6ec3540a19164b8dfe1accbe084c8089
GCC_SRC_URL=https://gitlab.arm.com/api/v4/projects/tooling%2Fgnu-toolchains-for-arm/packages/generic/gnu-toolchain/${ARM_TOOLCHAIN_VERSION}/arm-gnu-toolchain-src-snapshot-${ARM_TOOLCHAIN_VERSION}.tar.xz

AAR_PROFILE=${AAR_PROFILE:-a32}
case "$AAR_PROFILE" in
a32)
    TARGET=arm-none-eabi
    PROFILE_FLAGS='-mcpu=cortex-a9 -marm -mfpu=neon -mfloat-abi=hard -mtp=soft'
    DEFAULT_PREFIX=${AAR_SYSROOT_A32:-}
    ;;
a64)
    TARGET=aarch64-none-elf
    PROFILE_FLAGS='-march=armv8-a'
    DEFAULT_PREFIX=${AAR_SYSROOT_A64:-}
    ;;
*)
    echo "AAR_PROFILE must be a32 or a64, got '$AAR_PROFILE'" >&2
    exit 2
    ;;
esac
# Same flags as build_pic_newlib.sh.
PIC_FLAGS='-fPIC -O2 -fno-strict-aliasing -ffunction-sections -fdata-sections'

PREFIX=${AAR_SYSROOT:-$DEFAULT_PREFIX}
if [ -z "$PREFIX" ]; then
    echo "set AAR_SYSROOT (or AAR_SYSROOT_A32 / AAR_SYSROOT_A64) to the PIC sysroot to build into" >&2
    exit 2
fi
CACHE=${AAR_GCC_CACHE:-"$(dirname "$PREFIX")/aar-gcc-cache"}
POSIX_DIR=${AAR_POSIX_DIR:-"$(cd "$(dirname "$0")" && pwd)/libaar/posix"}
if [ ! -f "$POSIX_DIR/pthread.h" ]; then
    echo "no pthread.h in $POSIX_DIR: set AAR_POSIX_DIR to the SDK's libaar/posix" >&2
    exit 2
fi
BUILD_ROOT=${AAR_GCC_BUILD:-"$(pwd)/.build-pic-libstdcxx-$AAR_PROFILE"}
JOBS=${JOBS:-2}

: "${CROSS_COMPILE:=$TARGET-}"
for tool in gcc g++ ar ranlib; do
    command -v "${CROSS_COMPILE}$tool" >/dev/null
done
command -v g++ >/dev/null
command -v make >/dev/null
command -v tar >/dev/null
command -v xz >/dev/null
command -v sha256sum >/dev/null
TARGET_CC=$(command -v "${CROSS_COMPILE}gcc")
TARGET_CXX=$(command -v "${CROSS_COMPILE}g++")
TOOLCHAIN_ROOT=$(cd "$(dirname "$(command -v "$TARGET_CC")")/.." && pwd)
TOOLCHAIN_HEADERS="$TOOLCHAIN_ROOT/$TARGET/include"
if [ ! -d "$TOOLCHAIN_HEADERS/c++" ]; then
    echo "no libstdc++ headers in $TOOLCHAIN_HEADERS: is $TARGET_CC the Arm GNU Toolchain?" >&2
    exit 1
fi
# Where the toolchain keeps the profile's bits/c++config.h.
GXX_VERSION=$("$TARGET_CXX" -dumpfullversion)
MULTI_DIR=$($TARGET_CXX $PROFILE_FLAGS -print-multi-directory)
TOOLCHAIN_CXXCONFIG="$TOOLCHAIN_HEADERS/c++/$GXX_VERSION/$TARGET/$MULTI_DIR/bits/c++config.h"
if [ ! -f "$TOOLCHAIN_CXXCONFIG" ]; then
    TOOLCHAIN_CXXCONFIG="$TOOLCHAIN_HEADERS/c++/$GXX_VERSION/$TARGET/bits/c++config.h"
fi
[ -f "$TOOLCHAIN_CXXCONFIG" ]

mkdir -p "$CACHE"
ARCHIVE="$CACHE/arm-gnu-toolchain-src-snapshot-${ARM_TOOLCHAIN_VERSION}.tar.xz"
if [ ! -f "$ARCHIVE" ]; then
    if command -v curl >/dev/null; then
        curl -fsSL "$GCC_SRC_URL" -o "$ARCHIVE"
    else
        wget -q "$GCC_SRC_URL" -O "$ARCHIVE"
    fi
fi
echo "$GCC_SRC_SHA256  $ARCHIVE" | sha256sum -c -

rm -rf "$BUILD_ROOT"
mkdir -p "$BUILD_ROOT/src" "$BUILD_ROOT/gcc" "$BUILD_ROOT/libstdc++" "$BUILD_ROOT/bin" \
    "$BUILD_ROOT/posix/sys" "$BUILD_ROOT/configure-libs"
# The snapshot holds the whole toolchain; the GCC tree is the one directory
# these libraries come from.
tar -xJf "$ARCHIVE" -C "$BUILD_ROOT/src" --strip-components=2 ./gcc
SRC="$BUILD_ROOT/src"

# The thread headers of libaar/posix, and only those: the socket headers there
# would change configure results that have nothing to do with threads.
cp "$POSIX_DIR/pthread.h" "$POSIX_DIR/semaphore.h" "$BUILD_ROOT/posix/"
cp "$POSIX_DIR/sys/features.h" "$POSIX_DIR/sys/_pthreadtypes.h" "$BUILD_ROOT/posix/sys/"
POSIX_INC="-I$BUILD_ROOT/posix"

# The toolchain's driver with "Thread model: posix" in its -v output; libgcc's
# and libstdc++'s configure read the thread model from that line.
for tool in gcc g++; do
    if [ "$tool" = gcc ]; then real=$TARGET_CC; else real=$TARGET_CXX; fi
    cat > "$BUILD_ROOT/bin/$TARGET-$tool" <<WRAPPER
#!/bin/sh
for arg; do
    if [ "\$arg" = -v ]; then
        out=\$("$real" "\$@" 2>&1); rc=\$?
        printf '%s\n' "\$out" | sed 's/^Thread model: single\$/Thread model: posix/' >&2
        exit \$rc
    fi
done
exec "$real" "\$@"
WRAPPER
    chmod 755 "$BUILD_ROOT/bin/$TARGET-$tool"
done
POSIX_CC="$BUILD_ROOT/bin/$TARGET-gcc"
POSIX_CXX="$BUILD_ROOT/bin/$TARGET-g++"
"$POSIX_CC" -v 2>&1 | grep -q '^Thread model: posix$'

# ---- libgcc_eh. libgcc configures from a built GCC tree (tm.h, libgcc.mvars),
# so build the driver once, then libgcc with the toolchain's compiler.
cd "$BUILD_ROOT/gcc"
"$SRC/configure" \
    --target="$TARGET" \
    --enable-languages=c \
    --disable-bootstrap \
    --disable-nls \
    --disable-multilib \
    --enable-threads=posix \
    --disable-shared \
    --disable-libssp --disable-libquadmath --disable-libgomp --disable-libatomic \
    --with-newlib \
    --with-headers="$TOOLCHAIN_HEADERS" \
    --with-gnu-as --with-gnu-ld
make -j"$JOBS" all-gcc
make -j"$JOBS" all-target-libgcc \
    CC_FOR_TARGET="$POSIX_CC" \
    CFLAGS_FOR_TARGET="$PROFILE_FLAGS $PIC_FLAGS $POSIX_INC"

# A static libgcc.a holds the unwinder members (LIB2ADDEH). Collect them in
# libgcc_eh.a, which the link names before libgcc.a. libgcc.a itself stays the
# toolchain's.
LIBGCC_DIR="$BUILD_ROOT/gcc/$TARGET/libgcc"
grep -q '^thread_header = gthr-posix.h' "$LIBGCC_DIR/Makefile"
cat > "$BUILD_ROOT/print-var.mk" <<'MK'
print-%: ; @echo $($*)
MK
EH_OBJS=$(make -s -C "$LIBGCC_DIR" -f Makefile -f "$BUILD_ROOT/print-var.mk" print-LIB2ADDEH \
    | tr ' ' '\n' | sed 's#.*/##; s#\.[cS]$#.o#')
[ -n "$EH_OBJS" ]
rm -f "$LIBGCC_DIR/libgcc_eh.a"
# shellcheck disable=SC2086
(cd "$LIBGCC_DIR" && "${CROSS_COMPILE}ar" rc libgcc_eh.a $EH_OBJS && "${CROSS_COMPILE}ranlib" libgcc_eh.a)
# libstdc++'s configure looks for gthr-default.h in <build root>/libgcc.
ln -s "$LIBGCC_DIR" "$BUILD_ROOT/libgcc"

# ---- Link-test stand-ins for configure. libaar defines these functions in
# every app, but configure links its tests without libaar; with an empty
# definition of each name the tests find them. The library is named
# libpthread.a because some tests link with -lpthread. It is used by configure
# only: the build creates archives and links nothing.
cat > "$BUILD_ROOT/configure-libs/aar-posix.c" <<'C'
#define AAR_STAND_IN(name) void name(void); void name(void) {}
AAR_STAND_IN(clock_gettime)
AAR_STAND_IN(nanosleep)
AAR_STAND_IN(sched_yield)
AAR_STAND_IN(sysconf)
AAR_STAND_IN(pthread_cond_clockwait)
AAR_STAND_IN(pthread_mutex_clocklock)
AAR_STAND_IN(pthread_rwlock_clockrdlock)
AAR_STAND_IN(pthread_rwlock_clockwrlock)
C
"$TARGET_CC" $PROFILE_FLAGS -c "$BUILD_ROOT/configure-libs/aar-posix.c" \
    -o "$BUILD_ROOT/configure-libs/aar-posix.o"
"${CROSS_COMPILE}ar" rc "$BUILD_ROOT/configure-libs/libpthread.a" "$BUILD_ROOT/configure-libs/aar-posix.o"

# ---- libstdc++ and libsupc++. The profile flags go in CXX, not CXXFLAGS: the
# configure tests replace CXXFLAGS and must still compile for the profile. The
# toolchain's configure ran without the C++ headers on the path and with its
# own newlib; the three cache settings below are what that run found.
# -U__STRICT_ANSI__ lets the <complex.h> probes see the C library header.
# --enable-libstdcxx-time=yes makes configure test for clock_gettime,
# nanosleep and sched_yield; on a newlib target it assumes none otherwise.
cd "$BUILD_ROOT/libstdc++"
CC="$POSIX_CC $PROFILE_FLAGS $POSIX_INC" \
CXX="$POSIX_CXX $PROFILE_FLAGS $POSIX_INC -U__STRICT_ANSI__" \
AR="${CROSS_COMPILE}ar" RANLIB="${CROSS_COMPILE}ranlib" \
CFLAGS="$PIC_FLAGS" CXXFLAGS="$PIC_FLAGS" \
LDFLAGS="--specs=nosys.specs -L$BUILD_ROOT/configure-libs" \
LIBS="-lpthread" \
glibcxx_cv_getentropy=no glibcxx_cv_arc4random=no glibcxx_cv_truncate=yes \
    "$SRC/libstdc++-v3/configure" \
    --build="$("$SRC/config.guess")" \
    --host="$TARGET" \
    --target="$TARGET" \
    --prefix="$BUILD_ROOT/stage" \
    --disable-shared \
    --disable-nls \
    --disable-multilib \
    --disable-libstdcxx-pch \
    --enable-libstdcxx-threads \
    --enable-libstdcxx-time=yes \
    --with-newlib

# The configuration differs from the toolchain's in these macros only: the
# thread support library, the clocks and sleeps it uses, and the number of
# processors (sysconf, through libaar). Any other difference stops the build,
# so the rest of the library ABI stays the toolchain's.
CXXCONFIG_THREAD_MACROS='
_GLIBCXX_HAS_GTHREADS
_GTHREAD_USE_MUTEX_TIMEDLOCK
_GLIBCXX_USE_PTHREAD_RWLOCK_T
_GLIBCXX_USE_PTHREAD_COND_CLOCKWAIT
_GLIBCXX_USE_PTHREAD_MUTEX_CLOCKLOCK
_GLIBCXX_USE_PTHREAD_RWLOCK_CLOCKLOCK
_GLIBCXX_HAVE_POSIX_SEMAPHORE
_GLIBCXX_USE_CLOCK_MONOTONIC
_GLIBCXX_USE_CLOCK_REALTIME
_GLIBCXX_USE_NANOSLEEP
_GLIBCXX_USE_SCHED_YIELD
_GLIBCXX_HAVE_SLEEP
_GLIBCXX_HAVE_USLEEP
_GLIBCXX_USE_SC_NPROCESSORS_ONLN
'
# These must be on in the new configuration.
CXXCONFIG_REQUIRED='
_GLIBCXX_HAS_GTHREADS
_GLIBCXX_USE_PTHREAD_RWLOCK_T
_GLIBCXX_USE_PTHREAD_COND_CLOCKWAIT
_GLIBCXX_USE_PTHREAD_MUTEX_CLOCKLOCK
_GLIBCXX_USE_CLOCK_MONOTONIC
_GLIBCXX_USE_CLOCK_REALTIME
_GLIBCXX_USE_NANOSLEEP
_GLIBCXX_USE_SCHED_YIELD
_GLIBCXX_USE_SC_NPROCESSORS_ONLN
'
CXXCONFIG="$BUILD_ROOT/libstdc++/include/$TARGET/bits/c++config.h"
if ! diff "$TOOLCHAIN_CXXCONFIG" "$CXXCONFIG" | awk -v allowed="$CXXCONFIG_THREAD_MACROS" '
    BEGIN { n = split(allowed, a); for (i = 1; i <= n; i++) ok[a[i]] = 1 }
    /^[<>] / {
        line = substr($0, 3)
        if (match(line, /^(\/\* )?#(define|undef) [A-Za-z0-9_]+/)) {
            name = substr(line, RSTART, RLENGTH)
            sub(/.* /, "", name)
            if (name in ok)
                next
        }
        print "unexpected difference: " $0
        bad = 1
    }
    END { exit bad }'; then
    echo "libstdc++ configuration differs from the toolchain's ($TOOLCHAIN_CXXCONFIG) beyond the thread macros" >&2
    exit 1
fi
for macro in $CXXCONFIG_REQUIRED; do
    if ! grep -q "^#define $macro 1\$" "$CXXCONFIG"; then
        echo "libstdc++ configuration lacks $macro" >&2
        exit 1
    fi
done
make -j"$JOBS"
make install

# The headers: the toolchain's, apart from the two generated thread headers.
GXX_INCLUDE="$BUILD_ROOT/stage/$TARGET/include/c++/$GXX_VERSION"
TOOLCHAIN_GXX_INCLUDE="$TOOLCHAIN_HEADERS/c++/$GXX_VERSION"
diff -r -x "$TARGET" "$TOOLCHAIN_GXX_INCLUDE" "$GXX_INCLUDE"
diff -r -x c++config.h -x gthr-default.h \
    "$TOOLCHAIN_GXX_INCLUDE/$TARGET/$MULTI_DIR/bits" "$GXX_INCLUDE/$TARGET/bits"
diff -r "$TOOLCHAIN_GXX_INCLUDE/$TARGET/$MULTI_DIR/ext" "$GXX_INCLUDE/$TARGET/ext"
cmp "$TOOLCHAIN_GXX_INCLUDE/$TARGET/$MULTI_DIR/bits/gthr-posix.h" "$GXX_INCLUDE/$TARGET/bits/gthr-default.h"

LIBDIR="$PREFIX/$TARGET/lib"
mkdir -p "$LIBDIR"
cp "$BUILD_ROOT/libstdc++/src/.libs/libstdc++.a" "$LIBDIR/libstdc++.a"
cp "$BUILD_ROOT/libstdc++/libsupc++/.libs/libsupc++.a" "$LIBDIR/libsupc++.a"
cp "$LIBGCC_DIR/libgcc_eh.a" "$LIBDIR/libgcc_eh.a"
for lib in libstdc++.a libsupc++.a libgcc_eh.a; do
    if [ ! -f "$LIBDIR/$lib" ]; then
        echo "PIC C++ runtime install incomplete: no $lib in $LIBDIR" >&2
        exit 1
    fi
done
rm -rf "$PREFIX/$TARGET/include/c++"
mkdir -p "$PREFIX/$TARGET/include/c++"
cp -R "$GXX_INCLUDE" "$PREFIX/$TARGET/include/c++/$GXX_VERSION"
printf '%s\n' "$PROFILE_FLAGS $PIC_FLAGS" > "$PREFIX/.aar-pic-libstdcxx-cflags"
printf '%s\n' "$ARM_TOOLCHAIN_VERSION" > "$PREFIX/.aar-pic-libstdcxx-version"
printf '%s\n' "$AAR_PROFILE" > "$PREFIX/.aar-pic-libstdcxx-profile"
