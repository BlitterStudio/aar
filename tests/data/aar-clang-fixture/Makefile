# Original build recipe copyright (c) 2026 bubbob42
# SPDX-License-Identifier: MIT

AAR    ?= ../../..
CC     := clang
PYTHON ?= python3

CFLAGS := --target=armv7a-none-eabihf -mcpu=cortex-a9 -marm -mfpu=neon \
	-mfloat-abi=hard -fPIE -O2 -fno-strict-aliasing -ffunction-sections \
	-fdata-sections -fno-exceptions -fno-unwind-tables \
	-fno-asynchronous-unwind-tables -ffp-contract=off -ffreestanding \
	-fno-builtin -fvisibility=hidden -fno-common -std=c11 -Wall -Wextra \
	-Werror -DAAR_FREESTANDING -I$(AAR)/include

all: build/aar-clang-fixture.elf

build:
	mkdir -p $@

build/fixture.o: fixture.c $(AAR)/include/aar/app.h $(AAR)/include/aar/note.h | build
	$(CC) $(CFLAGS) -c -o $@ $<

build/aar-clang-fixture.elf: build/fixture.o pielink.py
	cd build && $(PYTHON) ../pielink.py -o aar-clang-fixture.elf --map aar-clang-fixture.map fixture.o

clean:
	rm -f build/fixture.o build/aar-clang-fixture.elf build/aar-clang-fixture.map

.PHONY: all clean
