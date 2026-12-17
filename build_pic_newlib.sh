#!/bin/sh
# Build the PIE-safe app libc/libm sysroot for one AAR profile from newlib
# 4.6.0.20260123, the release used by Arm GNU Toolchain 15.3.rel2. Stock
# archives are non-PIC.
#
# newlib is built for threads with retargetable locking: malloc, stdio, atexit
# and the environment take the __retarget_lock_* locks, which libaar's
# cooperative threads (libaar/src/threads.c) define, and errno and the other
# per-thread state live in the struct _reent that _impure_ptr points to, which
# libaar switches with the thread.
#
# One patch is applied after unpacking. newlib keeps the first 32 atexit
# handlers in a static block, and libc/stdlib/__atexit.c allocates further
# blocks with malloc only when both _ATEXIT_DYNAMIC_ALLOC and MALLOC_PROVIDED
# are defined. This build defines only _ATEXIT_DYNAMIC_ALLOC, so atexit and
# __cxa_atexit, which registers the destructors of C++ objects with static
# storage duration, would fail from the 33rd handler. The patch makes the
# condition in __atexit.c and the matching one in __call_atexit.c test
# _ATEXIT_DYNAMIC_ALLOC alone. malloc stays a weak reference: registering a
# 33rd handler in an app that does not link malloc returns -1.
# __call_exitprocs, which now walks every block, would also unlink and free
# each block it emptied. A handler that runs __cxa_finalize, or exit's walk
# again, can then free the block that the outer walk still reads, so the
# patch keeps every block: an empty one stays in the list until the app
# ends. An app has no shared objects to unload, so nothing is lost but a few
# hundred bytes per block at exit. The script stops when a line it
# patches is not there exactly once, so a newer newlib cannot skip the patch.
#
#   AAR_PROFILE=a32   arm-none-eabi, Cortex-A9, hard-float, NEON, -mtp=soft
#                     (the default)
#   AAR_PROFILE=a64   aarch64-none-elf, ARMv8-A, FP and ASIMD
#
# The output prefix is AAR_SYSROOT, or AAR_SYSROOT_A32 / AAR_SYSROOT_A64 for the
# chosen profile. The libraries land in <prefix>/<target>/lib. Run it once per
# profile. Suggested Docker cache volumes:
#   -v aar-sysroot-a32:/opt/aar-sysroot-a32
#   -v aar-newlib-cache:/opt/aar-newlib-cache
# The target compiler (arm-none-eabi-gcc or aarch64-none-elf-gcc) must be on
# PATH, or set CROSS_COMPILE.
#
# SPDX-License-Identifier: MIT
set -e
set -u

NEWLIB_VERSION=4.6.0.20260123
NEWLIB_SHA256=6ff27e3bf022666f43f7802255be680eeff722ac181b1725d21e2e8318604ee3
NEWLIB_URL=https://sourceware.org/pub/newlib/newlib-${NEWLIB_VERSION}.tar.gz

AAR_PROFILE=${AAR_PROFILE:-a32}
case "$AAR_PROFILE" in
a32)
    TARGET=arm-none-eabi
    TARGET_CFLAGS='-mcpu=cortex-a9 -marm -mfpu=neon -mfloat-abi=hard -mtp=soft -fPIC -O2 -fno-strict-aliasing -ffunction-sections -fdata-sections'
    DEFAULT_PREFIX=${AAR_SYSROOT_A32:-}
    ;;
a64)
    TARGET=aarch64-none-elf
    TARGET_CFLAGS='-march=armv8-a -fPIC -O2 -fno-strict-aliasing -ffunction-sections -fdata-sections'
    DEFAULT_PREFIX=${AAR_SYSROOT_A64:-}
    ;;
*)
    echo "AAR_PROFILE must be a32 or a64, got '$AAR_PROFILE'" >&2
    exit 2
    ;;
esac

PREFIX=${AAR_SYSROOT:-$DEFAULT_PREFIX}
if [ -z "$PREFIX" ]; then
    echo "set AAR_SYSROOT (or AAR_SYSROOT_A32 / AAR_SYSROOT_A64) to the PIC sysroot to build" >&2
    exit 2
fi
CACHE=${AAR_NEWLIB_CACHE:-"$(dirname "$PREFIX")/aar-newlib-cache"}
BUILD_ROOT=${AAR_NEWLIB_BUILD:-"$(pwd)/.build-pic-newlib-$AAR_PROFILE"}
JOBS=${JOBS:-2}

: "${CC:=gcc}"
: "${CROSS_COMPILE:=$TARGET-}"
command -v "${CROSS_COMPILE}gcc" >/dev/null
command -v "$CC" >/dev/null
command -v make >/dev/null
command -v tar >/dev/null
command -v sha256sum >/dev/null

mkdir -p "$CACHE"
ARCHIVE="$CACHE/newlib-${NEWLIB_VERSION}.tar.gz"
if [ ! -f "$ARCHIVE" ]; then
    if command -v curl >/dev/null; then
        curl -fsSL "$NEWLIB_URL" -o "$ARCHIVE"
    else
        wget -q "$NEWLIB_URL" -O "$ARCHIVE"
    fi
fi
echo "$NEWLIB_SHA256  $ARCHIVE" | sha256sum -c -

rm -rf "$BUILD_ROOT"
mkdir -p "$BUILD_ROOT/src" "$BUILD_ROOT/build"
tar -xzf "$ARCHIVE" -C "$BUILD_ROOT/src" --strip-components=1

# patch_line <file under libc/stdlib> <old line> <new line>: replaces the one
# line that is exactly <old line>, or stops the build.
patch_line() {
    file="$BUILD_ROOT/src/newlib/libc/stdlib/$1"
    count=$(grep -cxF -- "$2" "$file" || true)
    if [ "$count" != 1 ]; then
        echo "build_pic_newlib.sh: expected the line '$2' once in libc/stdlib/$1, found it $count times; update the atexit patch for this newlib" >&2
        exit 1
    fi
    awk -v old="$2" -v new="$3" '$0 == old { print new; next } { print }' \
        "$file" > "$file.aar"
    mv "$file.aar" "$file"
}
TAB=$(printf '\t')
patch_line __atexit.c \
    '#if !defined (_ATEXIT_DYNAMIC_ALLOC) || !defined (MALLOC_PROVIDED)' \
    '#if !defined (_ATEXIT_DYNAMIC_ALLOC)'
patch_line __atexit.c \
    '      p = (struct _atexit *) malloc (sizeof *p);' \
    '      p = malloc ? (struct _atexit *) malloc (sizeof *p) : NULL;'
patch_line __call_atexit.c \
    '#if !defined (_ATEXIT_DYNAMIC_ALLOC) || !defined (MALLOC_PROVIDED)' \
    '#if !defined (_ATEXIT_DYNAMIC_ALLOC)'
patch_line __call_atexit.c \
    '      if (p->_ind == 0 && p->_next)' \
    '      if (0) /* AAR: keep every block, see build_pic_newlib.sh */'

cd "$BUILD_ROOT/build"

"$BUILD_ROOT/src/configure" \
    --target="$TARGET" \
    --prefix="$PREFIX" \
    --disable-shared \
    --disable-multilib \
    --disable-nls \
    --disable-newlib-supplied-syscalls \
    --enable-newlib-io-long-long \
    --enable-newlib-io-c99-formats \
    --enable-newlib-retargetable-locking
make -j"$JOBS" \
    CC_FOR_TARGET="${CROSS_COMPILE}gcc" \
    AR_FOR_TARGET="${CROSS_COMPILE}ar" \
    RANLIB_FOR_TARGET="${CROSS_COMPILE}ranlib" \
    CFLAGS_FOR_TARGET="$TARGET_CFLAGS" \
    CXXFLAGS_FOR_TARGET="$TARGET_CFLAGS"
make install

# The patched code must be the code in the archive: a register function that
# still fails at 33 handlers holds no reference to malloc.
if ! "${CROSS_COMPILE}nm" "$PREFIX/$TARGET/lib/libc.a" 2>/dev/null |
    awk '/^libc_a-__atexit\.o:$/ { f = 1; next } /:$/ { f = 0 } f && / [wU] malloc$/ { found = 1 } END { exit !found }'; then
    echo "build_pic_newlib.sh: __atexit.o in libc.a has no reference to malloc; the atexit patch did not take" >&2
    exit 1
fi

LIBDIR="$PREFIX/$TARGET/lib"
if [ ! -f "$LIBDIR/libc.a" ] || [ ! -f "$LIBDIR/libm.a" ]; then
    echo "PIC newlib install incomplete: expected libc.a and libm.a in $LIBDIR" >&2
    exit 1
fi
printf '%s\n' "$TARGET_CFLAGS" > "$PREFIX/.aar-pic-newlib-cflags"
printf '%s\n' "$NEWLIB_VERSION" > "$PREFIX/.aar-pic-newlib-version"
printf '%s\n' "$AAR_PROFILE" > "$PREFIX/.aar-pic-newlib-profile"
