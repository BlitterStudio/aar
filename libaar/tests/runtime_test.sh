#!/bin/sh
# Runs libaar on a real instruction stream: builds tests/runtime_test.c and
# tests/thread_test.c (libc flavour) and tests/freestanding_test.c for a
# profile, builds tests/loader.c for Linux user mode, and runs the apps under
# qemu with a few table shapes. thread_test also runs with a stop requested
# while its threads sleep (once with the scheduler idle, once with a thread
# that keeps yielding), and in its two failure modes, a deadlock and a stack
# overflow, which must end the app with status 1 and the scheduler's message.
# On A32 thread_test has thread-local variables: its PT_TLS must not hold the
# loader back, and aar-check must pass it; and tests/tls_bss_test.c has only
# zero-initialised ones, one of them over-aligned, so its TLS segment is .tbss
# alone. tests/atexit_test.c registers 300 atexit handlers and
# tests/cxx_atexit_test.cpp has 40 objects with static storage duration, more
# than newlib's static block of 32 exit handlers: every handler and destructor
# must run at exit, in reverse order. runtime_test and cxx_atexit_test also run
# packed by tools/aar-pack-relocs (AAR_PACK_RELOCS=1): their relocations come
# from a RELR table, applied by the reference loader.
#
#   libaar/tests/runtime_test.sh <SDK directory> <a32|a64>
#
# Needs the profile's bare-metal toolchain and sysroot (the SDK image has
# both), plus qemu-arm or qemu-aarch64 and arm-linux-gnueabihf-gcc or
# aarch64-linux-gnu-gcc with their libc. The SDK image has neither, so the
# script prints "skipped" and exits 0 when they are missing. To run it, build
# an image FROM the SDK image and add
#   apt-get install qemu-user gcc-arm-linux-gnueabihf libc6-dev-armhf-cross \
#       gcc-aarch64-linux-gnu libc6-dev-arm64-cross
# (make check-runtime runs it for every profile).
#
# SPDX-License-Identifier: MIT
set -eu

SDK=$(CDPATH= cd -- "${1:?usage: runtime_test.sh <SDK directory> <a32|a64>}" && pwd)
PROFILE=${2:?usage: runtime_test.sh <SDK directory> <a32|a64>}
case "$PROFILE" in
  a32) CROSS=${CROSS:-arm-none-eabi-}; HOSTCC=${LOADER_CC:-arm-linux-gnueabihf-gcc}; QEMU=${QEMU:-qemu-arm}; LOADER_FLAGS="-marm" ;;
  a64) CROSS=${CROSS:-aarch64-none-elf-}; HOSTCC=${LOADER_CC:-aarch64-linux-gnu-gcc}; QEMU=${QEMU:-qemu-aarch64}; LOADER_FLAGS="" ;;
  *) echo "runtime test: profile must be a32 or a64" >&2; exit 2 ;;
esac
for tool in "$QEMU" "$HOSTCC"; do
  if ! command -v "$tool" >/dev/null 2>&1; then
    echo "runtime test ($PROFILE): skipped, $tool not found"
    exit 0
  fi
done

WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
mkdir "$WORK/root"
cd "$SDK"

build() { # app source freestanding [pack]
  make -s -f "$SDK/mk/aar.mk" AAR_SDK="$SDK" AAR_PROFILE="$PROFILE" \
    CROSS="$CROSS" APP="$1" SRCS="$2" BUILD="$WORK/build" \
    AAR_FREESTANDING="$3" AAR_PACK_RELOCS="${4:-0}" all
}

build runtime_test libaar/tests/runtime_test.c 0
build thread_test libaar/tests/thread_test.c 0
if [ "$PROFILE" = a32 ]; then
  build tls_bss_test libaar/tests/tls_bss_test.c 0
fi
build freestanding_test libaar/tests/freestanding_test.c 1
build atexit_test libaar/tests/atexit_test.c 0
build cxx_atexit_test libaar/tests/cxx_atexit_test.cpp 0
build runtime_test_relr libaar/tests/runtime_test.c 0 1
build cxx_atexit_test_relr libaar/tests/cxx_atexit_test.cpp 0 1
for app in runtime_test_relr cxx_atexit_test_relr; do
  python3 "$SDK/tools/aar-check" --profile "$PROFILE" "$WORK/build/$app.elf" >/dev/null
  "${CROSS}readelf" -dW "$WORK/build/$app.elf" | grep -q '(RELR)' || {
    "${CROSS}readelf" -dW "$WORK/build/$app.elf"; echo "runtime test ($PROFILE): $app has no DT_RELR"; exit 1; }
done
# AAR_NOTE() declares AAR_API_MINOR_APP (7), so an unpacked app loads on a
# runtime of minor 7; the packer raises the note to 8, the minor of RELR.
note_minor() { # elf
  python3 - "$SDK/tools/aar-check" "$1" <<'EOF'
import importlib.machinery, importlib.util, struct, sys
loader = importlib.machinery.SourceFileLoader("aar_check_tool", sys.argv[1])
spec = importlib.util.spec_from_loader("aar_check_tool", loader)
tool = importlib.util.module_from_spec(spec)
loader.exec_module(tool)
img = tool.Image(open(sys.argv[2], "rb").read())
img.parse_tables()
print(struct.unpack_from("<I", tool.find_aar_notes(img)[0][5], 16)[0])
EOF
}
for pair in runtime_test:7 cxx_atexit_test:7 runtime_test_relr:8 cxx_atexit_test_relr:8; do
  got=$(note_minor "$WORK/build/${pair%%:*}.elf")
  if [ "$got" != "${pair#*:}" ]; then
    echo "runtime test ($PROFILE): ${pair%%:*} declares api minor $got, want ${pair#*:}"; exit 1
  fi
done
echo "runtime test ($PROFILE): unpacked apps declare api minor 7, packed ones 8"
# shellcheck disable=SC2086
"$HOSTCC" -static $LOADER_FLAGS -O1 -Wall -Wextra -Werror -I"$SDK/include" \
  "$SDK/libaar/tests/loader.c" "$SDK/loader/aar_load.c" "$SDK/loader/aar_image.c" -o "$WORK/loader"

run() { # label expected-text env... -- app
  label=$1; want=$2; shift 2
  # Every run starts with an empty root: the tests create files and expect
  # to be the ones that create them.
  rm -rf "$WORK/root"
  mkdir "$WORK/root"
  out=$(env AAR_ROOT="$WORK/root" "$@" 2>&1) || { echo "$out"; echo "runtime test ($PROFILE): $label failed"; exit 1; }
  case "$out" in
    *"$want"*) ;;
    *) echo "$out"; echo "runtime test ($PROFILE): $label did not report '$want'"; exit 1 ;;
  esac
  echo "runtime test ($PROFILE): $label ok"
}

APP="$WORK/build/runtime_test.elf"
# The libc test reads the host environment and the clock through the loader:
# UNIX_US_BASE fixes the wall clock, AAR_TEST_VAR and AAR_TEST_LONG are what
# getenv finds (AAR_TEST_LONG is 299 'y' and a 'z'). CLOSE_SETS_DATE dates a
# written file at its close, as AmigaDOS does, so a date the app sets while
# the file is open has to survive the close; ABS_PATHS serves VOL:rest from
# the directory VOL, for the working directory on a volume.
LONG=$(printf '%0299d' 0 | tr 0 y)z
TENV="UNIX_US_BASE=1700000000123456 AAR_TEST_VAR=hello AAR_TEST_LONG=$LONG CLOSE_SETS_DATE=1 ABS_PATHS=1"
# shellcheck disable=SC2086
run "libc flavour" "runtime_test PASS" $TENV "$QEMU" "$WORK/loader" "$APP"
# shellcheck disable=SC2086
run "libc flavour, heap committed at start, table ends before ext" \
  "runtime_test PASS" $TENV HEAP_INIT_MIB=2 CORE_ONLY=1 "$QEMU" "$WORK/loader" "$APP"
# With a coherent runtime publish and acquire never reach the table.
# shellcheck disable=SC2086
run "libc flavour, coherent runtime" "publish=0" $TENV COHERENT=1 "$QEMU" "$WORK/loader" "$APP"
run "freestanding flavour" "freestanding_test PASS" "$QEMU" "$WORK/loader" \
  "$WORK/build/freestanding_test.elf"
run "300 atexit handlers" "atexit_test PASS" "$QEMU" "$WORK/loader" \
  "$WORK/build/atexit_test.elf"
run "40 C++ static destructors" "cxx_atexit_test PASS" "$QEMU" "$WORK/loader" \
  "$WORK/build/cxx_atexit_test.elf"
# shellcheck disable=SC2086
run "libc flavour, relocations in a RELR table" "runtime_test PASS" $TENV "$QEMU" \
  "$WORK/loader" "$WORK/build/runtime_test_relr.elf"
run "40 C++ static destructors, relocations in a RELR table" "cxx_atexit_test PASS" \
  "$QEMU" "$WORK/loader" "$WORK/build/cxx_atexit_test_relr.elf"

run_fails() { # label status expected-text env... -- app
  label=$1; status=$2; want=$3; shift 3
  rm -rf "$WORK/root"
  mkdir "$WORK/root"
  rc=0
  out=$(env AAR_ROOT="$WORK/root" "$@" 2>&1) || rc=$?
  if [ "$rc" -ne "$status" ]; then
    echo "$out"; echo "runtime test ($PROFILE): $label ended with status $rc, not $status"; exit 1
  fi
  case "$out" in
    *"$want"*) ;;
    *) echo "$out"; echo "runtime test ($PROFILE): $label did not report '$want'"; exit 1 ;;
  esac
  echo "runtime test ($PROFILE): $label ok"
}

run_fails "arc4random without a source of random bytes" 137 "aar: SIGKILL raised" \
  AAR_RANDOM_MISSING=1 "$QEMU" "$WORK/loader" "$APP"

THREADS="$WORK/build/thread_test.elf"
python3 "$SDK/tools/aar-check" --profile "$PROFILE" "$THREADS" >/dev/null
# libaar's threads.o defines newlib's lock functions; libc.a's no-op lock.o
# must stay out.
if grep -q 'libc_a-lock\.o' "$WORK/build/thread_test.map"; then
  echo "runtime test ($PROFILE): the link took newlib's lock.o"; exit 1
fi
if [ "$PROFILE" = a32 ]; then
  # The thread-local variables of the test are in PT_TLS, and the link
  # resolved their accesses: aar-check above saw only R_ARM_RELATIVE.
  "${CROSS}readelf" -lW "$THREADS" | grep -Eq '^ +TLS +0x[0-9a-f]+ 0x[0-9a-f]+ 0x[0-9a-f]+ 0x[0-9a-f]+ 0x0*[1-9a-f]' || {
    "${CROSS}readelf" -lW "$THREADS"; echo "runtime test ($PROFILE): thread_test has no PT_TLS"; exit 1; }
fi
run "threads" "thread_test PASS" "$QEMU" "$WORK/loader" "$THREADS"
run "threads, a stop ends the sleeps" "thread_test stop PASS" \
  AAR_THREAD_MODE=stop STOP_AFTER_US=100000 "$QEMU" "$WORK/loader" "$THREADS"
run "threads, a stop ends a sleep while a thread keeps yielding" \
  "thread_test stop-yield PASS" \
  AAR_THREAD_MODE=stop-yield STOP_AFTER_US=100000 "$QEMU" "$WORK/loader" "$THREADS"
run_fails "threads, deadlock" 1 "aar threads: deadlock" \
  AAR_THREAD_MODE=deadlock "$QEMU" "$WORK/loader" "$THREADS"
run_fails "threads, stack overflow" 1 "overflowed its stack of 16384 bytes" \
  AAR_THREAD_MODE=overflow "$QEMU" "$WORK/loader" "$THREADS"
if [ "$PROFILE" = a32 ]; then
  TBSS="$WORK/build/tls_bss_test.elf"
  python3 "$SDK/tools/aar-check" --profile a32 "$TBSS" >/dev/null
  if "${CROSS}readelf" -SW "$TBSS" | grep -q ' \.tdata '; then
    echo "runtime test (a32): tls_bss_test has a .tdata"; exit 1
  fi
  run "thread-local .tbss only, over-aligned" "tls_bss_test PASS" \
    "$QEMU" "$WORK/loader" "$TBSS"
fi
