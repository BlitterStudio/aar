/*
 * Runner side of C-NET (conformance/TESTS.md): the client of the payload conf_net.
 * The main variant is served with AAR_SERVEF_NET, the flag that lets aar_serve
 * hand the app's sockets to bsdsocket.library (the payload judges C-NET.1 to
 * C-NET.35 from inside). The three rows judged here need a client that behaves
 * differently from the main run:
 *
 *   C-NET.36  the variant policy runs without AAR_SERVEF_NET: every network call is
 *             refused with AAR_E_ACCES
 *   C-NET.37  the variants stop-recv, stop-accept and stop-poll park the app in a
 *             call that nothing can end; the runner stops the app and the call
 *             must end with AAR_E_IO
 *   C-NET.38  the variants leak and leak2: an app that ends with a listening TCP
 *             socket and a bound UDP socket open must not keep their ports
 *
 * Uses only aar.library and libaarserve.a; the loopback sockets are the payload's.
 *
 * Copyright (C) 2024-2026, Dimitris Panokostas / BlitterStudio
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <string.h>

#include "aar-conf.h"
#include "../payloads/conf_net.h"

struct net_state {
    int parked;           /* the app sent CONF_NET_PARKED */
    ULONG parked_tick;
    int stopped;
    int have_ports;
    ULONG tcp, udp;
};

static ULONG get32(const AARMessage *msg, ULONG at)
{
    return (ULONG)msg->bytes[at] | ((ULONG)msg->bytes[at + 1] << 8) |
           ((ULONG)msg->bytes[at + 2] << 16) | ((ULONG)msg->bytes[at + 3] << 24);
}

static void h_parked(struct conf_run *run, const AARMessage *msg)
{
    struct net_state *st = run->user;

    (void)msg;
    if (st && !st->parked) {
        st->parked = 1;
        st->parked_tick = conf_ticks();
    }
}

static void h_port(struct conf_run *run, const AARMessage *msg)
{
    struct net_state *st = run->user;

    if (st) {
        st->tcp = get32(msg, 16);
        st->udp = get32(msg, 20);
        st->have_ports = 1;
    }
}

static const struct conf_peer peers[] = {
    { CONF_NET_PARKED, h_parked },
    { CONF_NET_PORT, h_port },
};

/* The runner stops the app a fixed time after it said it was about to park. */
static void stop_poll(struct conf_run *run, ULONG now_ticks)
{
    struct net_state *st = run->user;

    if (st && st->parked && !st->stopped &&
        now_ticks - st->parked_tick >= (CONF_NET_STOP_MS * CONF_TICKS_PER_SECOND) / 1000UL) {
        st->stopped = 1;
        conf_run_stop(run);
    }
}

static void prepare_main(struct conf_run *run)
{
    run->serve_flags |= AAR_SERVEF_NET;
    run->timeout_s = 240;
}

static const struct conf_variant variants[] = {
    { CONF_NET_VARIANT_MAIN, prepare_main },
};

/* Runs one variant of the payload with its own state, outside the area's main run. */
static void run_variant(struct conf_run *run, struct conf_outcome *out, const char *variant,
                        struct net_state *st, ULONG serve_flags)
{
    conf_run_init(run, "C-NET");
    run->variant = variant;
    run->norelay = 1;
    run->timeout_s = 60;
    run->serve_flags |= serve_flags;
    run->user = st;
    run->poll = stop_poll;
    conf_run_payload(run, out);
    conf_run_free(run);
}

static const char *exit_text(LONG code)
{
    switch (code) {
    case CONF_NET_POLICY_SERVED: return "a network call was served";
    case CONF_NET_POLICY_CODE: return "a network call failed with a code other than AAR_E_ACCES";
    case CONF_NET_SETUP: return "the app could not make its loopback sockets";
    case CONF_NET_STOP_RETURNED: return "the parked call returned before the stop";
    case CONF_NET_STOP_CODE: return "the parked call returned a code other than AAR_E_IO after the stop";
    case CONF_NET_STOP_LATE: return "AAR_E_IO came more than 20 s after the app parked";
    case CONF_NET_STOP_PEER: return "the app could not send its message to the runner";
    case CONF_NET_LEAK_INUSE: return "a port of the first run is still bound";
    case CONF_NET_LEAK_BIND: return "a bind of the second run failed for another reason";
    case CONF_NET_NO_GROUP: return "the runtime does not declare AAR_GROUP_NET";
    case CONF_NET_BAD_VARIANT: return "the payload does not know the variant";
    default: return "unexpected exit code";
    }
}

/* 1 when the run ended by itself with the exit code 0; else a FAIL is set with the reason. */
static int run_ok(int idx, const char *what, const struct conf_outcome *out)
{
    char why[CONF_DETAIL_MAX];

    if (out->timed_out) {
        conf_detailf(why, "%s: the payload timed out", what);
    } else if (!out->ran) {
        conf_detailf(why, "%s: the payload did not run: %.120s", what, out->why);
    } else if (out->end_reason != AAR_END_EXIT) {
        conf_detailf(why, "%s: the payload did not exit normally (end reason %lu)", what,
                     (unsigned long)out->end_reason);
    } else if (out->exit_code != CONF_NET_OK) {
        conf_detailf(why, "%s: %s (exit code %ld)", what, exit_text(out->exit_code),
                     (long)out->exit_code);
    } else {
        return 1;
    }
    conf_set_result(idx, CONF_R_FAIL, why);
    return 0;
}

static void t_policy(int idx)
{
    struct conf_run run;
    struct conf_outcome out;
    struct net_state st;

    memset(&st, 0, sizeof st);
    run_variant(&run, &out, CONF_NET_VARIANT_POLICY, &st, 0);
    if (run_ok(idx, "without AAR_SERVEF_NET", &out))
        conf_set_result(idx, CONF_R_PASS,
                        "net_socket, net_resolve and net_poll returned AAR_E_ACCES; the app ended normally");
}

static void t_stop(int idx)
{
    static const char *const variants_stop[] = {
        CONF_NET_VARIANT_STOP_RECV, CONF_NET_VARIANT_STOP_ACCEPT, CONF_NET_VARIANT_STOP_POLL
    };
    unsigned i;

    for (i = 0; i < CONF_COUNT(variants_stop); i++) {
        struct conf_run run;
        struct conf_outcome out;
        struct net_state st;

        memset(&st, 0, sizeof st);
        run_variant(&run, &out, variants_stop[i], &st, AAR_SERVEF_NET);
        if (!run_ok(idx, variants_stop[i], &out))
            return;
        if (!st.stopped || !(out.serve_flags & AAR_SERVE_R_STOP_ASKED)) {
            conf_set_result(idx, CONF_R_FAIL, "the app ended without the runner's stop request");
            return;
        }
    }
    conf_set_result(idx, CONF_R_PASS,
                    "a parked recv, accept and poll each ended with AAR_E_IO after the stop");
}

static char tcp_arg[32];
static char udp_arg[32];

static void t_leak(int idx)
{
    struct conf_run run;
    struct conf_outcome out;
    struct net_state st;

    memset(&st, 0, sizeof st);
    run_variant(&run, &out, CONF_NET_VARIANT_LEAK, &st, AAR_SERVEF_NET);
    if (!run_ok(idx, "the first run", &out))
        return;
    if (!st.have_ports || st.tcp == 0 || st.udp == 0) {
        conf_set_result(idx, CONF_R_FAIL, "the first run did not report its ports");
        return;
    }
    snprintf(tcp_arg, sizeof tcp_arg, CONF_NET_ARG_TCP "=%lu", (unsigned long)st.tcp);
    snprintf(udp_arg, sizeof udp_arg, CONF_NET_ARG_UDP "=%lu", (unsigned long)st.udp);
    conf_run_init(&run, "C-NET");
    run.variant = CONF_NET_VARIANT_LEAK2;
    run.norelay = 1;
    run.timeout_s = 60;
    run.serve_flags |= AAR_SERVEF_NET;
    run.extra_args[run.extra_count++] = tcp_arg;
    run.extra_args[run.extra_count++] = udp_arg;
    conf_run_payload(&run, &out);
    conf_run_free(&run);
    if (run_ok(idx, "the second run", &out))
        conf_set_result(idx, CONF_R_PASS,
                        "the TCP and UDP ports an app left open were free for the next run");
}

static const struct conf_r_test tests[] = {
    { "C-NET.36", t_policy },
    { "C-NET.37", t_stop },
    { "C-NET.38", t_leak },
};

const struct conf_area conf_area_net = {
    .name = "C-NET",
    .tests = tests,
    .test_count = CONF_COUNT(tests),
    .peers = peers,
    .peer_count = CONF_COUNT(peers),
    .variants = variants,
    .variant_count = CONF_COUNT(variants),
};
