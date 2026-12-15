/*
 * Runner side of C-BLOCK (conformance/TESTS.md). The payload conf_block judges the
 * block stores from inside (C-BLOCK.1 to C-BLOCK.14) in the variant main, with the
 * stores the operator names: aar-conf BLOCK=<rw store>,<ro store> becomes the
 * argument conf:block=<rw>,<ro>. Without BLOCK the payload skips the rows that need
 * a store and says how to name one.
 *
 *   C-BLOCK.15  persist-write writes a pattern to the rw store and returns without
 *               flushing or closing it; persist-read then finds the store not in
 *               use, opens it for writing and reads the pattern back: the exit
 *               flushed and closed it
 *
 * Copyright (C) 2024-2026, Dimitris Panokostas / BlitterStudio
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <string.h>

#include "aar-conf.h"
#include "../payloads/conf_block.h"

static char block_arg[96];
static char seed_arg[24];

/* conf:block=<BLOCK> for a run, when the operator named stores. */
static void add_stores(struct conf_run *run)
{
    if (!conf_g.block)
        return;
    snprintf(block_arg, sizeof block_arg, "conf:block=%s", conf_g.block);
    run->extra_args[run->extra_count++] = block_arg;
}

static void prepare_main(struct conf_run *run)
{
    add_stores(run);
    run->timeout_s = 240;
}

static const struct conf_variant variants[] = {
    { CONF_BLOCK_VARIANT_MAIN, prepare_main },
};

static const char *exit_text(LONG code)
{
    switch (code) {
    case CONF_BLOCK_NO_GROUP: return "the runtime does not declare AAR_GROUP_BLOCK";
    case CONF_BLOCK_NO_STORE: return "the app got no store or seed";
    case CONF_BLOCK_OPEN: return "block_open of the rw store for writing failed";
    case CONF_BLOCK_IO: return "a read or write failed";
    case CONF_BLOCK_IN_USE: return "block_list still shows the store open for writing";
    case CONF_BLOCK_DIFFERS: return "the data read back is not the pattern the first app wrote";
    case CONF_BLOCK_BAD_VARIANT: return "the payload does not know the variant";
    case CONF_BLOCK_NOMEM: return "no memory for a sector";
    default: return "unexpected exit code";
    }
}

/* One persist run. Returns 1 when it exited with CONF_BLOCK_OK, else fills d. */
static int persist_run(const char *variant, ULONG seed, char *d)
{
    struct conf_run run;
    struct conf_outcome out;
    int ok;

    conf_run_init(&run, "C-BLOCK");
    run.variant = variant;
    run.norelay = 1;
    run.timeout_s = 60;
    add_stores(&run);
    snprintf(seed_arg, sizeof seed_arg, "conf:seed=%lu", (unsigned long)seed);
    run.extra_args[run.extra_count++] = seed_arg;
    conf_run_payload(&run, &out);
    conf_run_free(&run);
    ok = out.ran && out.end_reason == AAR_END_EXIT && out.exit_code == CONF_BLOCK_OK;
    if (!out.ran)
        conf_detailf(d, "%s did not run: %.80s", variant, out.why);
    else if (out.end_reason != AAR_END_EXIT)
        conf_detailf(d, "%s ended with reason %lu", variant, (unsigned long)out.end_reason);
    else if (!ok)
        conf_detailf(d, "%s exited with %ld: %s", variant, (long)out.exit_code,
                     exit_text(out.exit_code));
    return ok;
}

static void t_persist(int idx)
{
    char d[CONF_DETAIL_MAX];
    ULONG seed = (conf_ticks() & 0xFFFFUL) | 1UL;

    if (!conf_g.block || !conf_g.block[0] || conf_g.block[0] == ',') {
        conf_set_result(idx, CONF_R_SKIP, "no store: run aar-conf with BLOCK=<rw store>,<ro store>");
        return;
    }
    if (!persist_run(CONF_BLOCK_VARIANT_PERSIST_WRITE, seed, d) ||
        !persist_run(CONF_BLOCK_VARIANT_PERSIST_READ, seed, d)) {
        conf_set_result(idx, CONF_R_FAIL, d);
        return;
    }
    conf_detailf(d, "an app that exited without flush or close left its data and released the store");
    conf_set_result(idx, CONF_R_PASS, d);
}

static const struct conf_r_test tests[] = {
    { "C-BLOCK.15", t_persist },
};

const struct conf_area conf_area_block = {
    .name = "C-BLOCK",
    .tests = tests,
    .test_count = CONF_COUNT(tests),
    .variants = variants,
    .variant_count = CONF_COUNT(variants),
};
