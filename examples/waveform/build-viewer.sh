#!/bin/sh
# SPDX-License-Identifier: MIT
set -eu
cd "$(dirname "$0")/../.."

out=${1:-build/m68k/waveform-viewer}
mkdir -p "$(dirname "$out")"
"${CC:-m68k-amigaos-gcc}" -std=gnu11 -noixemul -m68030 -O2 -Wall -Wextra -Werror \
    -Iclient/include -Iinclude examples/waveform/viewer.c \
    client/serve/aar_serve.c client/serve/aar_serve_core.c -lamiga -o "$out"
