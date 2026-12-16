/*
 * Runner side of C-CODEGEN (conformance/TESTS.md). The payload conf_codegen judges
 * the code regions from inside (C-CODEGEN.1 to C-CODEGEN.12). The rows here run
 * its variants (payloads/conf_codegen.h) and observe the end of the app:
 *
 *   C-CODEGEN.13  fault-write-rx: a store to the rx view ends the app with a data
 *                 fault at that address
 *   C-CODEGEN.14  fault-exec-rw: a call into the rw view ends the app with a fetch
 *                 fault there (where the platform sets AAR_INFOF_ISOLATED)
 *   C-CODEGEN.15  fill, then fault-write-rx, then fill again: every run gets the
 *                 same number of regions, so exit and fault freed them
 *
 * Copyright (C) 2024-2026, Dimitris Panokostas / BlitterStudio
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <string.h>

#include "aar-conf.h"
#include "../payloads/conf_codegen.h"
#include "../payloads/conf_msg.h"

static struct cg_report {
    int have_addr;
    ULONG addr_lo, addr_hi;
    int have_fill;
    ULONG filled;
    LONG fill_rc;
} rep;

static void h_addr(struct conf_run *run, const AARMessage *msg)
{
    (void)run;
    rep.addr_lo = cm_get32(msg->bytes, 20);
    rep.addr_hi = cm_get32(msg->bytes, 24);
    rep.have_addr = 1;
}

static void h_fill(struct conf_run *run, const AARMessage *msg)
{
    (void)run;
    rep.filled = cm_get32(msg->bytes, 20);
    rep.fill_rc = (LONG)cm_get32(msg->bytes, 28);
    rep.have_fill = 1;
}

static const struct conf_peer peers[] = {
    { CONF_CODEGEN_ADDR, h_addr },
    { CONF_CODEGEN_FILLED, h_fill },
};

static const char *exit_text(LONG code)
{
    switch (code) {
    case CONF_CODEGEN_NO_GROUP: return "the runtime does not declare AAR_GROUP_CODEGEN";
    case CONF_CODEGEN_ALLOC: return "code_alloc of a DUAL region failed";
    case CONF_CODEGEN_NO_FAULT: return "the access returned instead of faulting";
    case CONF_CODEGEN_PEER: return "the app could not send its report";
    case CONF_CODEGEN_BAD_VARIANT: return "the payload does not know the variant";
    case CONF_CODEGEN_NO_CODE: return "the payload has no instructions for this CPU";
    default: return "unexpected exit code";
    }
}

static void cg_run(const char *variant, struct conf_outcome *out)
{
    struct conf_run run;

    memset(&rep, 0, sizeof rep);
    conf_run_init(&run, "C-CODEGEN");
    run.variant = variant;
    run.norelay = 1;
    run.timeout_s = 60;
    conf_run_payload(&run, out);
    conf_run_free(&run);
}

static unsigned long long u64(AARU64 v)
{
    return ((unsigned long long)v.hi << 32) | (unsigned long long)v.lo;
}

/* Runs a fault variant: the app must end with a user fault of class want at the address
 * it reported (fault_addr for a data fault, fault_pc for a fetch fault). */
static void fault_test(int idx, const char *variant, ULONG want, int at_pc)
{
    struct conf_outcome out;
    char d[CONF_DETAIL_MAX];
    unsigned long long addr;
    unsigned long long got;

    cg_run(variant, &out);
    addr = ((unsigned long long)rep.addr_hi << 32) | rep.addr_lo;
    if (!out.ran) {
        conf_detailf(d, "%s did not run: %.80s", variant, out.why);
        conf_set_result(idx, CONF_R_FAIL, d);
        return;
    }
    if (out.end_reason == AAR_END_EXIT) {
        conf_detailf(d, "%s exited with %ld: %s", variant, (long)out.exit_code,
                     exit_text(out.exit_code));
        conf_set_result(idx, CONF_R_FAIL, d);
        return;
    }
    if (out.end_reason != AAR_END_USER_FAULT ||
        (out.state != AAR_STATE_IDLE && out.state != AAR_STATE_FAULTED)) {
        conf_detailf(d, "%s: end reason %lu, state %lu (want USER_FAULT, IDLE or FAULTED)", variant,
                     (unsigned long)out.end_reason, (unsigned long)out.state);
        conf_set_result(idx, CONF_R_FAIL, d);
        return;
    }
    if (out.fault_class != want) {
        conf_detailf(d, "%s: fault class %lu, want %lu", variant, (unsigned long)out.fault_class,
                     (unsigned long)want);
        conf_set_result(idx, CONF_R_FAIL, d);
        return;
    }
    if (!rep.have_addr) {
        conf_set_result(idx, CONF_R_FAIL, "the app's address report did not arrive");
        return;
    }
    got = at_pc ? u64(out.status.fault_pc) : u64(out.status.fault_addr);
    if (out.status_rc != AAR_OK || got != addr) {
        conf_detailf(d, "%s: %s %lx:%08lx, the app reported %lx:%08lx", variant,
                     at_pc ? "fault_pc" : "fault_addr", (unsigned long)(got >> 32),
                     (unsigned long)got, (unsigned long)rep.addr_hi, (unsigned long)rep.addr_lo);
        conf_set_result(idx, CONF_R_FAIL, d);
        return;
    }
    conf_detailf(d, "%s: user fault class %lu at %lx:%08lx", variant, (unsigned long)want,
                 (unsigned long)rep.addr_hi, (unsigned long)rep.addr_lo);
    conf_set_result(idx, CONF_R_PASS, d);
}

static void t_write_rx(int idx)
{
    fault_test(idx, CONF_CODEGEN_VARIANT_WRITE_RX, AAR_FAULT_DATA, 0);
}

static void t_exec_rw(int idx)
{
    if (!(conf_g.info.flags & AAR_INFOF_ISOLATED)) {
        conf_set_result(idx, CONF_R_PASS,
                        "AAR_INFOF_ISOLATED is clear: whether rw executes is not judged");
        return;
    }
    fault_test(idx, CONF_CODEGEN_VARIANT_EXEC_RW, AAR_FAULT_FETCH, 1);
}

/* One fill run: the number of regions, or -1 with the reason in d. */
static long fill_once(char *d)
{
    struct conf_outcome out;

    cg_run(CONF_CODEGEN_VARIANT_FILL, &out);
    if (!out.ran) {
        conf_detailf(d, "fill did not run: %.80s", out.why);
        return -1;
    }
    if (out.end_reason != AAR_END_EXIT || out.exit_code != CONF_CODEGEN_OK) {
        conf_detailf(d, "fill ended with reason %lu, exit %ld: %s", (unsigned long)out.end_reason,
                     (long)out.exit_code, exit_text(out.exit_code));
        return -1;
    }
    if (!rep.have_fill) {
        conf_detailf(d, "fill sent no count");
        return -1;
    }
    if (rep.filled < AAR_MIN_CODE_REGIONS) {
        conf_detailf(d, "fill got %lu regions (failing code %ld), fewer than 4",
                     (unsigned long)rep.filled, (long)rep.fill_rc);
        return -1;
    }
    return (long)rep.filled;
}

static void t_release(int idx)
{
    char d[CONF_DETAIL_MAX];
    struct conf_outcome out;
    long first;
    long n;
    int round;

    first = fill_once(d);
    if (first < 0) {
        conf_set_result(idx, CONF_R_FAIL, d);
        return;
    }
    for (round = 1; round < 4; round++) {
        if (round == 2) {
            /* A fault with a region held: the fault frees it as well. */
            cg_run(CONF_CODEGEN_VARIANT_WRITE_RX, &out);
            if (!out.ran || out.end_reason != AAR_END_USER_FAULT) {
                conf_detailf(d, "fault-write-rx did not end in a user fault (reason %lu)",
                             (unsigned long)out.end_reason);
                conf_set_result(idx, CONF_R_FAIL, d);
                return;
            }
        }
        n = fill_once(d);
        if (n < 0) {
            conf_set_result(idx, CONF_R_FAIL, d);
            return;
        }
        if (n != first) {
            conf_detailf(d, "run %d got %ld regions, the first got %ld (left allocated at %s)",
                         round + 1, n, first, round >= 2 ? "a fault or exit" : "exit");
            conf_set_result(idx, CONF_R_FAIL, d);
            return;
        }
    }
    conf_detailf(d, "four runs got %ld regions each, across exits and a fault", first);
    conf_set_result(idx, CONF_R_PASS, d);
}

static const struct conf_r_test tests[] = {
    { "C-CODEGEN.13", t_write_rx },
    { "C-CODEGEN.14", t_exec_rw },
    { "C-CODEGEN.15", t_release },
};

const struct conf_area conf_area_codegen = {
    .name = "C-CODEGEN",
    .tests = tests,
    .test_count = CONF_COUNT(tests),
    .peers = peers,
    .peer_count = CONF_COUNT(peers),
};
