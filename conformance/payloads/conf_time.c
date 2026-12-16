/*
 * Conformance payload for C-TIME (spec 7.3, 3.7): monotonic time and sleep.
 * See conformance/TESTS.md for the ids and conformance/payloads/conf.h for the
 * protocol.
 *
 * SPDX-License-Identifier: MIT
 */
#include "aar/app.h"
#include "aar/note.h"

#include "conf.h"

AAR_NOTE(0, 0, 0, 0)

#define READS 200000u

/* C-TIME.1: time never goes backwards, over many calls and over a sleep. */
static void test_monotonic(void)
{
    struct conf_test t;
    uint64_t prev = aar_time_us();
    uint64_t first = prev;
    uint64_t now;
    uint32_t i;

    conf_begin(&t, "C-TIME.1");
    for (i = 0; i < READS; i++) {
        now = aar_time_us();
        if (now < prev && conf_fail_first(&t)) {
            conf_buf_str(&t.why, "went back at read ");
            conf_buf_u64(&t.why, i);
            conf_buf_str(&t.why, ": ");
            conf_buf_u64(&t.why, prev);
            conf_buf_str(&t.why, " then ");
            conf_buf_u64(&t.why, now);
            break;
        }
        prev = now;
    }
    aar_sleep_us(20000);
    now = aar_time_us();
    if (now < prev && conf_fail_first(&t)) {
        conf_buf_str(&t.why, "went back over a 20 ms sleep: ");
        conf_buf_u64(&t.why, prev);
        conf_buf_str(&t.why, " then ");
        conf_buf_u64(&t.why, now);
    }
    conf_buf_u64(&t.note, READS);
    conf_buf_str(&t.note, " reads and a sleep, ");
    conf_buf_u64(&t.note, now - first);
    conf_buf_str(&t.note, " us in all");
    conf_end(&t);
}

/* C-TIME.2: resolution of 1 ms or finer: the smallest step between two
 * different readings over 50 ms. */
static void test_resolution(void)
{
    struct conf_test t;
    uint64_t start = aar_time_us();
    uint64_t prev = start;
    uint64_t now = start;
    uint64_t min_step = 0;
    uint32_t steps = 0;

    conf_begin(&t, "C-TIME.2");
    while (now - start < 50000u) {
        now = aar_time_us();
        if (now > prev) {
            uint64_t step = now - prev;

            if (steps == 0 || step < min_step)
                min_step = step;
            steps++;
            prev = now;
        }
    }
    if (steps == 0) {
        conf_check(&t, 0, "the clock did not change in 50 ms");
    } else if (min_step > 1000u && conf_fail_first(&t)) {
        conf_buf_str(&t.why, "smallest step ");
        conf_buf_u64(&t.why, min_step);
        conf_buf_str(&t.why, " us is coarser than 1 ms");
    }
    conf_buf_str(&t.note, "smallest step ");
    conf_buf_u64(&t.note, min_step);
    conf_buf_str(&t.note, " us in ");
    conf_buf_u64(&t.note, steps);
    conf_buf_str(&t.note, " steps");
    conf_end(&t);
}

/* C-TIME.14: the timing words of aar_info (minor 7), each when it is not 0 (unknown). The
 * smallest step of aar_time_us is not finer than time_resolution_ns allows, and
 * time_call_ns is within a factor of 10 of the cost the app measures over 100000 calls. */
#define COST_CALLS 100000u

static void test_info_timing(void)
{
    struct conf_test t;
    aar_info info;
    uint64_t start;
    uint64_t prev;
    uint64_t now;
    uint64_t min_step = 0;
    uint64_t cost_ns;
    uint32_t i;
    volatile uint64_t sink = 0;

    conf_begin(&t, "C-TIME.14");
    for (i = 0; i < (uint32_t)sizeof info; i++)
        ((uint8_t *)&info)[i] = 0;
    info.size = (uint32_t)sizeof info;
    if (aar_get_info(&info) != AAR_OK) {
        conf_check(&t, 0, "aar_get_info failed");
        conf_end(&t);
        return;
    }
    start = aar_time_us();
    for (i = 0; i < COST_CALLS; i++)
        sink += aar_time_us();
    now = aar_time_us();
    cost_ns = (now - start) * 1000u / COST_CALLS;
    (void)sink;
    start = prev = now = aar_time_us();
    while (now - start < 50000u) {
        now = aar_time_us();
        if (now > prev) {
            if (min_step == 0 || now - prev < min_step)
                min_step = now - prev;
            prev = now;
        }
    }
    if (info.time_resolution_ns && min_step && min_step * 1000u + 999u < info.time_resolution_ns &&
        conf_fail_first(&t)) {
        conf_buf_str(&t.why, "aar_time_us stepped by ");
        conf_buf_u64(&t.why, min_step);
        conf_buf_str(&t.why, " us, finer than time_resolution_ns ");
        conf_buf_u64(&t.why, info.time_resolution_ns);
    }
    if (info.time_call_ns && cost_ns &&
        ((uint64_t)info.time_call_ns * 10u < cost_ns || info.time_call_ns > cost_ns * 10u) &&
        conf_fail_first(&t)) {
        conf_buf_str(&t.why, "time_call_ns ");
        conf_buf_u64(&t.why, info.time_call_ns);
        conf_buf_str(&t.why, " is not within a factor of 10 of the measured ");
        conf_buf_u64(&t.why, cost_ns);
        conf_buf_str(&t.why, " ns");
    }
    conf_buf_str(&t.note, "time_resolution_ns ");
    conf_buf_u64(&t.note, info.time_resolution_ns);
    conf_buf_str(&t.note, ", time_call_ns ");
    conf_buf_u64(&t.note, info.time_call_ns);
    conf_buf_str(&t.note, " (measured ");
    conf_buf_u64(&t.note, cost_ns);
    conf_buf_str(&t.note, " ns), app_cores ");
    conf_buf_u64(&t.note, info.app_cores);
    conf_end(&t);
}

static const uint32_t sleeps_us[] = { 1000u, 10000u, 50000u };
#define SLEEP_COUNT (sizeof sleeps_us / sizeof sleeps_us[0])

/* C-TIME.3: a sleep lasts at least the time asked for. Both readings come from
 * aar_time_us, taken before and after the call, so the time spent entering and
 * leaving the call only adds to the measurement. The detail lists, for each
 * duration, the shortest and longest of the rounds and how many were short. */
#define SLEEP_ROUNDS 5u

static void test_sleep_floor(void)
{
    struct conf_test t;
    uint32_t i;
    uint32_t round;
    uint32_t total_short = 0;
    struct conf_buf stats;

    conf_begin(&t, "C-TIME.3");
    conf_buf_clear(&stats);
    for (i = 0; i < SLEEP_COUNT; i++) {
        uint64_t min = ~(uint64_t)0;
        uint64_t max = 0;
        uint32_t short_rounds = 0;

        for (round = 0; round < SLEEP_ROUNDS; round++) {
            uint64_t t0 = aar_time_us();
            uint64_t elapsed;

            aar_sleep_us(sleeps_us[i]);
            elapsed = aar_time_us() - t0;
            if (elapsed < min)
                min = elapsed;
            if (elapsed > max)
                max = elapsed;
            if (elapsed < sleeps_us[i])
                short_rounds++;
        }
        total_short += short_rounds;
        if (i)
            conf_buf_str(&stats, "; ");
        conf_buf_u64(&stats, sleeps_us[i]);
        conf_buf_str(&stats, " us: min ");
        conf_buf_u64(&stats, min);
        conf_buf_str(&stats, " max ");
        conf_buf_u64(&stats, max);
        conf_buf_str(&stats, " short ");
        conf_buf_u64(&stats, short_rounds);
        conf_buf_chr(&stats, '/');
        conf_buf_u64(&stats, SLEEP_ROUNDS);
    }
    if (total_short && conf_fail_first(&t)) {
        conf_buf_str(&t.why, "a sleep returned early: ");
        conf_buf_str(&t.why, stats.b);
    }
    conf_buf_str(&t.note, stats.b);
    conf_end(&t);
}

/* C-TIME.4: a sleep takes no more than the time asked for plus four sleep
 * granules (at least 1 ms each) plus 10 ms. The best of five rounds counts, so
 * a busy machine does not fail the test. */
static void test_sleep_ceiling(void)
{
    struct conf_test t;
    aar_info info;
    uint64_t granule = 1000u;
    uint32_t i;
    uint32_t round;

    conf_begin(&t, "C-TIME.4");
    info.size = sizeof info;
    if (aar_get_info(&info) == AAR_OK && info.sleep_granule_us > granule)
        granule = info.sleep_granule_us;
    for (i = 0; i < SLEEP_COUNT; i++) {
        uint64_t best = ~(uint64_t)0;
        uint64_t limit = (uint64_t)sleeps_us[i] + 4u * granule + 10000u;

        for (round = 0; round < 5u; round++) {
            uint64_t t0 = aar_time_us();
            uint64_t elapsed;

            aar_sleep_us(sleeps_us[i]);
            elapsed = aar_time_us() - t0;
            if (elapsed < best)
                best = elapsed;
        }
        if (best > limit && conf_fail_first(&t)) {
            conf_buf_str(&t.why, "best sleep of ");
            conf_buf_u64(&t.why, sleeps_us[i]);
            conf_buf_str(&t.why, " us lasted ");
            conf_buf_u64(&t.why, best);
            conf_buf_str(&t.why, " us, limit ");
            conf_buf_u64(&t.why, limit);
        }
    }
    conf_buf_str(&t.note, "granule ");
    conf_buf_u64(&t.note, granule);
    conf_buf_str(&t.note, " us");
    conf_end(&t);
}

/* The AmigaDOS epoch, 1978-01-01, in Unix microseconds: 2922 days after 1970-01-01. */
#define AMIGA_EPOCH_US (2922 * 86400 * (int64_t)1000000)

/* C-TIME.10: wall-clock time is not before the AmigaDOS epoch, because the client builds it from
 * DateStamp plus 2922 days (spec 7.3). A client that does not serve the call answers AAR_E_NOSYS,
 * which this row accepts. */
static void test_unix_epoch(void)
{
    struct conf_test t;
    int64_t us = 0;
    int rc;

    conf_begin(&t, "C-TIME.10");
    rc = aar_time_unix_us(&us);
    if (rc == AAR_E_NOSYS) {
        conf_buf_str(&t.note, "AAR_E_NOSYS, the client does not serve time_unix_us");
    } else if (rc != AAR_OK) {
        if (conf_fail_first(&t)) {
            conf_buf_str(&t.why, "aar_time_unix_us returned ");
            conf_buf_i64(&t.why, rc);
        }
    } else {
        if (us < AMIGA_EPOCH_US && conf_fail_first(&t)) {
            conf_buf_str(&t.why, "the time is before 1978-01-01: ");
            conf_buf_i64(&t.why, us);
            conf_buf_str(&t.why, " us");
        }
        conf_buf_str(&t.note, "unix time ");
        conf_buf_i64(&t.note, us / 1000000);
        conf_buf_str(&t.note, " s");
    }
    conf_end(&t);
}

/* C-TIME.11: wall-clock time moves at the rate of the monotonic clock: over a 200 ms sleep the two
 * differ by less than 150 ms (the client's DateStamp ticks are 20 ms; the clock may step, but not
 * inside the test). */
static void test_unix_advances(void)
{
    struct conf_test t;
    int64_t u0 = 0, u1 = 0;
    uint64_t m0, m1;
    int64_t du, dm, diff;
    int rc;

    conf_begin(&t, "C-TIME.11");
    m0 = aar_time_us();
    rc = aar_time_unix_us(&u0);
    if (rc == AAR_E_NOSYS) {
        conf_buf_str(&t.note, "AAR_E_NOSYS, the client does not serve time_unix_us");
        conf_end(&t);
        return;
    }
    aar_sleep_us(200000u);
    if (rc == AAR_OK)
        rc = aar_time_unix_us(&u1);
    m1 = aar_time_us();
    if (rc != AAR_OK) {
        if (conf_fail_first(&t)) {
            conf_buf_str(&t.why, "aar_time_unix_us returned ");
            conf_buf_i64(&t.why, rc);
        }
        conf_end(&t);
        return;
    }
    du = u1 - u0;
    dm = (int64_t)(m1 - m0);
    diff = du > dm ? du - dm : dm - du;
    if (diff >= 150000 && conf_fail_first(&t)) {
        conf_buf_str(&t.why, "the wall clock moved ");
        conf_buf_i64(&t.why, du);
        conf_buf_str(&t.why, " us while the monotonic clock moved ");
        conf_buf_i64(&t.why, dm);
        conf_buf_str(&t.why, " us");
    }
    conf_buf_str(&t.note, "wall clock ");
    conf_buf_i64(&t.note, du);
    conf_buf_str(&t.note, " us, monotonic ");
    conf_buf_i64(&t.note, dm);
    conf_buf_str(&t.note, " us");
    conf_end(&t);
}

/* C-TIME.5: a stop request ends a long sleep early (spec 3.7). The runner is the
 * peer: it stops the app when it gets the keyword message. This test and C-TIME.9 come
 * last, because the app is on its way out afterwards. */
static void test_sleep_stop(int argc, char **argv)
{
    struct conf_test t;
    uint64_t t0;
    uint64_t elapsed;
    int rc;

    if (!conf_have_peer(argc, argv)) {
        conf_skip("C-TIME.5", "host: no runner to stop the app");
        return;
    }
    conf_begin(&t, "C-TIME.5");
    rc = conf_peer_send(CONF_MSG_STOP);
    if (rc != AAR_OK) {
        conf_check(&t, 0, "the stop request message was not accepted");
        conf_end(&t);
        return;
    }
    {
        struct conf_buf c;

        /* A forced end cannot report, so say where the app was. The runner shows
         * text that is not a result line as a comment. */
        conf_buf_clear(&c);
        conf_buf_str(&c, "C-TIME.5: stop requested, entering a 10 s sleep");
        conf_emit(&c);
    }
    t0 = aar_time_us();
    aar_sleep_us(10000000u);
    elapsed = aar_time_us() - t0;
    conf_check(&t, aar_should_stop() == 1, "should_stop is 0 after the sleep");
    if (elapsed >= 9000000u && conf_fail_first(&t)) {
        conf_buf_str(&t.why, "the sleep ran ");
        conf_buf_u64(&t.why, elapsed);
        conf_buf_str(&t.why, " us and was not ended by the stop");
    }
    conf_buf_str(&t.note, "a 10 s sleep ended after ");
    conf_buf_u64(&t.note, elapsed);
    conf_buf_str(&t.note, " us");
    conf_end(&t);
}

/* C-TIME.9: a sleep entered with a stop request already pending returns at once (spec 3.7, 7.3).
 * It runs right after C-TIME.5, whose stop is still pending: the app has stop_grace_ms to leave,
 * so the sleep must end well within it. */
static void test_sleep_pending(int argc, char **argv)
{
    struct conf_test t;
    uint64_t t0;
    uint64_t elapsed;

    if (!conf_have_peer(argc, argv)) {
        conf_skip("C-TIME.9", "host: no runner to stop the app");
        return;
    }
    conf_begin(&t, "C-TIME.9");
    if (aar_should_stop() != 1) {
        conf_check(&t, 0, "no stop request is pending after C-TIME.5");
        conf_end(&t);
        return;
    }
    t0 = aar_time_us();
    aar_sleep_us(10000000u);
    elapsed = aar_time_us() - t0;
    if (elapsed >= 1000000u && conf_fail_first(&t)) {
        conf_buf_str(&t.why, "a sleep entered with a stop pending ran ");
        conf_buf_u64(&t.why, elapsed);
        conf_buf_str(&t.why, " us");
    }
    conf_buf_str(&t.note, "a 10 s sleep entered with the stop pending ended after ");
    conf_buf_u64(&t.note, elapsed);
    conf_buf_str(&t.note, " us");
    conf_end(&t);
}

int aar_main(int argc, char **argv)
{
    test_monotonic();
    test_resolution();
    test_info_timing();
    test_sleep_floor();
    test_sleep_ceiling();
    test_unix_epoch();
    test_unix_advances();
    test_sleep_stop(argc, argv);
    test_sleep_pending(argc, argv);
    return conf_finish("C-TIME");
}
