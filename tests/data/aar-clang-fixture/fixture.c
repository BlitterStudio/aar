/*
 * fixture.c -- aar-clang-fixture: a freestanding AAR app, profile A32,
 * compiled with clang and linked with pielink.py (no GNU ld, no libaar,
 * no crt0).
 *
 * The app checks the loader's work on itself. Three pointers can only be
 * right after the loader applied their R_ARM_RELATIVE relocations: two in
 * .data.rel.ro (a string table and a function table) and one in .data.
 * The app compares each with the same address formed PC-relative at run
 * time, calls the function through the table, logs the outcome through
 * the table's log slot, and exits with
 *
 *    0       every pointer matches and the call returned 42
 *   21..24   the first check that failed (see the codes below)
 *
 * Entry (spec 3.2): r0 the table, r1 argc, r2 argv, sp the stack top
 * (8-byte aligned), lr 0. aar_start is the ELF entry; it never returns.
 *
 * Copyright (c) 2026 bubbob42
 * SPDX-License-Identifier: MIT
 */

#include "aar/app.h"
#include "aar/note.h"

/* Default stack, no minimum heap, no groups: API 0.6 core only. */
AAR_NOTE(0, 0, 0, 0)

#define FAIL_RO_STRING   21     /* fixture_ro_table[0] */
#define FAIL_RO_STRING2  22     /* fixture_ro_table[1] */
#define FAIL_RW_POINTER  23     /* fixture_rw_pointer */
#define FAIL_FUNCTION    24     /* fixture_fn_table[0], or its result */

static const char name_text[] = "aar-clang-fixture";
static const char ok_text[] = "aar-clang-fixture: relocations ok";
static const char bad_text[] = "aar-clang-fixture: relocation wrong";

__attribute__((noinline)) static int add_one(int x)
{
    return x + 1;
}

/*
 * The relocation targets. Non-static, so the compiler keeps them as
 * objects in memory; -fvisibility=hidden keeps every reference to them
 * PC-relative. The image's map file names their offsets.
 */
const char *const fixture_ro_table[2] = { name_text, ok_text };
int (*const fixture_fn_table[1])(int) = { add_one };
const char *fixture_rw_pointer = bad_text;

/* Hides a value from the optimiser, so a load from memory stays a load. */
static uintptr_t opaque(uintptr_t v)
{
    __asm__ __volatile__("" : "+r"(v));
    return v;
}

static uint32_t length(const char *s)
{
    uint32_t n;

    n = 0;
    while (s[n] != '\0')
        n++;
    return n;
}

static int check(void)
{
    const char *const *ro;
    const char *const *rw;
    int (*const *fn)(int);

    ro = (const char *const *)opaque((uintptr_t)fixture_ro_table);
    rw = (const char *const *)opaque((uintptr_t)&fixture_rw_pointer);
    fn = (int (*const *)(int))opaque((uintptr_t)fixture_fn_table);

    if ((uintptr_t)ro[0] != opaque((uintptr_t)name_text))
        return FAIL_RO_STRING;
    if ((uintptr_t)ro[1] != opaque((uintptr_t)ok_text))
        return FAIL_RO_STRING2;
    if ((uintptr_t)rw[0] != opaque((uintptr_t)bad_text))
        return FAIL_RW_POINTER;
    if ((uintptr_t)fn[0] != opaque((uintptr_t)add_one))
        return FAIL_FUNCTION;
    if (fn[0](41) != 42)
        return FAIL_FUNCTION;
    return 0;
}

__attribute__((section(".text.aar_start"), noreturn))
void aar_start(const aar_api *api, int argc, char **argv)
{
    const char *msg;
    int rc;

    (void)argc;
    (void)argv;
    rc = check();
    /* After a failed check the pointers cannot be trusted: log through
     * PC-relative addresses only. */
    msg = rc == 0 ? fixture_ro_table[1] : bad_text;
    api->log(msg, length(msg));
    api->exit(rc);
    for (;;)
        ;                       /* exit does not return */
}
