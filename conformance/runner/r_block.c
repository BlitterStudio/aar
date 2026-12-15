/*
 * Runner side of C-BLOCK (conformance/TESTS.md). The payload conf_block judges the
 * block stores from inside (C-BLOCK.1 to C-BLOCK.14) in the variant main, with the
 * stores the operator names: aar-conf BLOCK=<rw store>,<ro store> becomes the
 * arguments conf:block=<rw> and conf:block-ro=<ro>. Without BLOCK the payload skips the rows that need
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

/* One argument each: "conf:block=" or "conf:block-ro=", a name of at most
 * AAR_BLOCK_NAME_MAX bytes (aar-conf.c refuses a longer BLOCK at the start) and the NUL.
 * Both stay within AAR_MIN_ARG_BYTES, the least a platform takes for one argument. */
static char rw_arg[sizeof "conf:block=" + AAR_BLOCK_NAME_MAX];
static char ro_arg[sizeof "conf:block-ro=" + AAR_BLOCK_NAME_MAX];
/* "conf:seed=" and a 32-bit decimal number. */
static char seed_arg[sizeof "conf:seed=" + 10u];

AAR_STATIC_ASSERT(sizeof ro_arg <= AAR_MIN_ARG_BYTES, "a store argument fits every platform");

/* Adds prefix and text as one argument. A text that does not fit is a suite error, never a
 * cut name. */
static void add_arg(struct conf_run *run, char *buf, size_t size, const char *prefix,
                    const char *text, size_t text_len)
{
    size_t plen = strlen(prefix);

    if (plen + text_len >= size) {
        conf_g.suite_notes++;
        conf_emitf("# suite error: the C-BLOCK argument %s%.*s does not fit in %lu bytes", prefix,
                   (int)(text_len < 40u ? text_len : 40u), text, (unsigned long)size);
        return;
    }
    memcpy(buf, prefix, plen);
    memcpy(buf + plen, text, text_len);
    buf[plen + text_len] = '\0';
    run->extra_args[run->extra_count++] = buf;
}

/* conf:block=<rw> and, with a second name in BLOCK, conf:block-ro=<ro>. */
static void add_stores(struct conf_run *run)
{
    const char *comma;
    size_t rw_len;

    if (!conf_g.block)
        return;
    comma = strchr(conf_g.block, ',');
    rw_len = comma ? (size_t)(comma - conf_g.block) : strlen(conf_g.block);
    add_arg(run, rw_arg, sizeof rw_arg, "conf:block=", conf_g.block, rw_len);
    if (comma)
        add_arg(run, ro_arg, sizeof ro_arg, "conf:block-ro=", comma + 1, strlen(comma + 1));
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
    char digits[12];
    int ok;

    conf_run_init(&run, "C-BLOCK");
    run.variant = variant;
    run.norelay = 1;
    run.timeout_s = 60;
    add_stores(&run);
    snprintf(digits, sizeof digits, "%lu", (unsigned long)seed);
    add_arg(&run, seed_arg, sizeof seed_arg, "conf:seed=", digits, strlen(digits));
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

    if (!conf_g.block) {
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
