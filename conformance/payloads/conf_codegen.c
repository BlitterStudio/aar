/*
 * Conformance payload for C-CODEGEN (spec 8.10): code regions. See
 * conformance/TESTS.md for the ids, conf.h for the protocol and conf_codegen.h
 * for the variants the runner starts to observe faults and the release of
 * regions from outside.
 *
 * The payload writes a two-instruction function that returns a constant
 * through the rw view, makes it visible with aar_code_sync and calls it through
 * the rx view:
 *
 *   A32     e3a000NN e12fff1e    mov r0, #NN; bx lr
 *   A64     d28000NN<<5 d65f03c0 mov x0, #NN; ret
 *   x86-64  b8 NN 00 00 00 c3    mov eax, NN; ret (host runner)
 *
 * A patch rewrites the instruction that holds the constant and syncs only that
 * range, so a stale instruction cache or branch predictor returns the old value.
 *
 * SPDX-License-Identifier: MIT
 */
#include "aar/app.h"
#include "aar/note.h"

#include "conf.h"
#include "conf_codegen.h"
#include "conf_msg.h"
#include "conf_msgio.h"

AAR_NOTE(0, 0, 0, AAR_GROUP_CODEGEN)

#if defined(__aarch64__) || defined(__arm__) || defined(__x86_64__)
#define CG_HAVE_CODE 1
#else
#define CG_HAVE_CODE 0
#endif

/* Bytes one function takes in a region; functions are placed at multiples of it. */
#define CG_FN_BYTES 8u
/* Spacing of the functions of the patch test: each in its own cache line. */
#define CG_PATCH_STRIDE 256u
#define CG_PATCH_FUNCTIONS 16u
#define CG_PATCH_ROUNDS 2000u
/* Spacing of the functions of the sync_all test. */
#define CG_ALL_STRIDE 4096u
#define CG_SYNC_CALLS 1000u
#define CG_SYNC_US_EACH 20u

typedef uint32_t (*cg_fn)(void);

static uint64_t granule;

/* ---- Instructions ------------------------------------------------------------------ */

/* Writes, at rw + off, a function that returns value (0..255) and gives the range that
 * holds the constant: *patch_off from rw, *patch_len bytes. */
static void cg_emit(void *rw, uint64_t off, uint32_t value, uint64_t *patch_off,
                    uint32_t *patch_len)
{
    uint8_t *p = (uint8_t *)rw + off;

#if defined(__aarch64__)
    uint32_t *w = (uint32_t *)(void *)p;

    w[0] = 0xd2800000u | ((value & 0xFFFFu) << 5);
    w[1] = 0xd65f03c0u;
    *patch_off = off;
    *patch_len = 4u;
#elif defined(__arm__)
    uint32_t *w = (uint32_t *)(void *)p;

    w[0] = 0xe3a00000u | (value & 0xFFu);
    w[1] = 0xe12fff1eu;
    *patch_off = off;
    *patch_len = 4u;
#elif defined(__x86_64__)
    p[0] = 0xb8u;
    p[1] = (uint8_t)value;
    p[2] = (uint8_t)(value >> 8);
    p[3] = (uint8_t)(value >> 16);
    p[4] = (uint8_t)(value >> 24);
    p[5] = 0xc3u;
    p[6] = 0x90u;
    p[7] = 0x90u;
    *patch_off = off + 1u;
    *patch_len = 4u;
#else
    (void)p;
    (void)value;
    *patch_off = off;
    *patch_len = 0u;
#endif
}

/* Rewrites only the instruction (or immediate) that holds the constant of the function at
 * off. Returns the offset of the bytes it changed and sets *len to their number. */
static uint64_t cg_patch(void *rw, uint64_t off, uint32_t value, uint32_t *len)
{
    uint8_t *p = (uint8_t *)rw + off;

    *len = 4u;

#if defined(__aarch64__)
    *(volatile uint32_t *)(void *)p = 0xd2800000u | ((value & 0xFFFFu) << 5);
#elif defined(__arm__)
    *(volatile uint32_t *)(void *)p = 0xe3a00000u | (value & 0xFFu);
#elif defined(__x86_64__)
    p[1] = (uint8_t)value;
    p[2] = (uint8_t)(value >> 8);
    p[3] = (uint8_t)(value >> 16);
    p[4] = (uint8_t)(value >> 24);
    return off + 1u;
#else
    (void)p;
    (void)value;
    *len = 0u;
#endif
    return off;
}

static uint32_t cg_call(void *rx, uint64_t off)
{
    union {
        void *p;
        cg_fn f;
    } u;

    u.p = (uint8_t *)rx + off;
    return u.f();
}

/* ---- Helpers ------------------------------------------------------------------------ */

static void cg_clear(aar_code_region *r)
{
    uint32_t i;

    for (i = 0; i < (uint32_t)sizeof *r; i++)
        ((uint8_t *)r)[i] = 0;
}

static int cg_is_zero(const aar_code_region *r)
{
    uint32_t i;

    for (i = 0; i < (uint32_t)sizeof *r; i++) {
        if (((const uint8_t *)r)[i] != 0)
            return 0;
    }
    return 1;
}

static uint64_t cg_round(uint64_t bytes)
{
    return (bytes + granule - 1u) / granule * granule;
}

static void why_rc(struct conf_test *t, const char *what, int rc)
{
    if (conf_fail_first(t)) {
        conf_buf_str(&t->why, what);
        conf_buf_str(&t->why, " returned ");
        conf_buf_i64(&t->why, rc);
    }
}

static void why_code(struct conf_test *t, const char *what, int rc, int want)
{
    if (rc != want && conf_fail_first(t)) {
        conf_buf_str(&t->why, what);
        conf_buf_str(&t->why, " returned ");
        conf_buf_i64(&t->why, rc);
        conf_buf_str(&t->why, ", want ");
        conf_buf_i64(&t->why, want);
    }
}

/* A DUAL region of bytes, or a failure in t. Returns 1 on success. */
static int cg_alloc(struct conf_test *t, uint64_t bytes, aar_code_region *r)
{
    int rc;

    cg_clear(r);
    rc = aar_code_alloc(bytes, AAR_CODE_DUAL, r);
    if (rc != AAR_OK) {
        why_rc(t, "code_alloc DUAL", rc);
        return 0;
    }
    return 1;
}

static void cg_free(struct conf_test *t, aar_code_region *r)
{
    int rc = aar_code_free(r);

    if (rc != AAR_OK)
        why_rc(t, "code_free", rc);
}

static int cg_info(aar_info *info)
{
    uint32_t i;

    for (i = 0; i < (uint32_t)sizeof *info; i++)
        ((uint8_t *)info)[i] = 0;
    info->size = (uint32_t)sizeof *info;
    return aar_get_info(info);
}

/* Writes a function returning value at off, syncs its whole range and calls it. */
static uint32_t cg_run(aar_code_region *r, uint64_t off, uint32_t value, int *sync_rc)
{
    uint64_t patch_off;
    uint32_t patch_len;

    cg_emit(r->rw, off, value, &patch_off, &patch_len);
    *sync_rc = aar_code_sync((uint8_t *)r->rx + off, CG_FN_BYTES);
    if (*sync_rc != AAR_OK)
        return 0xFFFFFFFFu;
    return cg_call(r->rx, off);
}

static void why_value(struct conf_test *t, const char *what, uint32_t got, uint32_t want)
{
    if (got != want && conf_fail_first(t)) {
        conf_buf_str(&t->why, what);
        conf_buf_str(&t->why, " returned ");
        conf_buf_u64(&t->why, got);
        conf_buf_str(&t->why, ", want ");
        conf_buf_u64(&t->why, want);
    }
}

/* ---- C-CODEGEN.1: the info words ------------------------------------------------------------ */

static void test_info(void)
{
    struct conf_test t;
    aar_info info;
    aar_heap_info heap;

    conf_begin(&t, "C-CODEGEN.1");
    if (cg_info(&info) != AAR_OK) {
        conf_check(&t, 0, "aar_get_info failed");
        conf_end(&t);
        return;
    }
    conf_check(&t, info.code_limit > 0u, "code_limit is 0");
    conf_check(&t, info.code_limit % granule == 0u, "code_limit is not whole heap granules");
    conf_check(&t, info.code_used == 0u, "code_used is not 0 before the first code_alloc");
    if (aar_get_heap_info(&heap) == AAR_OK && info.code_limit > heap.limit && conf_fail_first(&t)) {
        conf_buf_str(&t.why, "code_limit ");
        conf_buf_u64(&t.why, info.code_limit);
        conf_buf_str(&t.why, " exceeds the private limit ");
        conf_buf_u64(&t.why, heap.limit);
    }
    conf_buf_str(&t.note, "code_limit ");
    conf_buf_u64(&t.note, info.code_limit);
    conf_buf_str(&t.note, ", heap_granule ");
    conf_buf_u64(&t.note, granule);
    conf_end(&t);
}

/* ---- C-CODEGEN.2: a DUAL region ------------------------------------------------------------- */

static int cg_zero_bytes(const aar_code_region *r)
{
    const volatile uint32_t *w = (const volatile uint32_t *)r->rw;
    uint64_t n = r->bytes / 4u;
    uint64_t i;

    for (i = 0; i < n; i++) {
        if (w[i] != 0u)
            return 0;
    }
    return 1;
}

static void test_alloc_dual(void)
{
    struct conf_test t;
    aar_code_region r;
    uint32_t k;

    conf_begin(&t, "C-CODEGEN.2");
    for (k = 0; k < 3u && !t.failed; k++) {
        /* 1 byte, one granule, one granule and a byte. */
        uint64_t ask = k == 0 ? 1u : (k == 1 ? granule : granule + 1u);

        if (!cg_alloc(&t, ask, &r))
            break;
        conf_check(&t, r.rw != 0 && r.rx != 0, "a view is NULL");
        conf_check(&t, r.rw != r.rx, "rw equals rx for a DUAL region");
        conf_check(&t, r.flags == AAR_CODE_DUAL, "flags is not AAR_CODE_DUAL");
        conf_check(&t, r.reserved == 0u, "reserved is not 0");
        if (r.bytes != cg_round(ask) && conf_fail_first(&t)) {
            conf_buf_str(&t.why, "asked for ");
            conf_buf_u64(&t.why, ask);
            conf_buf_str(&t.why, " bytes, granted ");
            conf_buf_u64(&t.why, r.bytes);
            conf_buf_str(&t.why, ", want ");
            conf_buf_u64(&t.why, cg_round(ask));
        }
        conf_check(&t, ((uintptr_t)r.rw % 4096u) == 0u && ((uintptr_t)r.rx % 4096u) == 0u,
                   "a view is not page aligned");
        conf_check(&t, cg_zero_bytes(&r), "a new region is not zeroed");
        /* Dirty it, so that the next region (likely the same memory) shows whether the
         * runtime zeroes a reused region. */
        {
            volatile uint32_t *w = (volatile uint32_t *)r.rw;
            uint64_t i;

            for (i = 0; i < r.bytes / 4u; i += 64u)
                w[i] = 0xA5A5A5A5u;
        }
        cg_free(&t, &r);
    }
    if (!t.failed && cg_alloc(&t, granule, &r)) {
        conf_check(&t, cg_zero_bytes(&r), "a region allocated after a freed one is not zeroed");
        cg_free(&t, &r);
    }
    conf_buf_str(&t.note, "1, ");
    conf_buf_u64(&t.note, granule);
    conf_buf_str(&t.note, " and ");
    conf_buf_u64(&t.note, granule + 1u);
    conf_buf_str(&t.note, " bytes granted as whole granules, zeroed");
    conf_end(&t);
}

/* ---- C-CODEGEN.3: the accounting -------------------------------------------------------------- */

static void test_accounting(void)
{
    struct conf_test t;
    aar_code_region r[2];
    aar_info i0, i1, i2;
    aar_heap_info h0, h1, h2;
    uint64_t want;

    conf_begin(&t, "C-CODEGEN.3");
    if (cg_info(&i0) != AAR_OK || aar_get_heap_info(&h0) != AAR_OK) {
        conf_check(&t, 0, "aar_get_info or aar_get_heap_info failed");
        conf_end(&t);
        return;
    }
    if (!cg_alloc(&t, granule, &r[0])) {
        conf_end(&t);
        return;
    }
    if (!cg_alloc(&t, granule * 2u, &r[1])) {
        (void)aar_code_free(&r[0]);
        conf_end(&t);
        return;
    }
    want = r[0].bytes + r[1].bytes;
    (void)cg_info(&i1);
    (void)aar_get_heap_info(&h1);
    if (i1.code_used != i0.code_used + want && conf_fail_first(&t)) {
        conf_buf_str(&t.why, "code_used rose by ");
        conf_buf_u64(&t.why, i1.code_used - i0.code_used);
        conf_buf_str(&t.why, " for ");
        conf_buf_u64(&t.why, want);
        conf_buf_str(&t.why, " bytes of regions");
    }
    if (h1.committed != h0.committed + want && conf_fail_first(&t)) {
        conf_buf_str(&t.why, "aar_heap_info.committed rose by ");
        conf_buf_u64(&t.why, h1.committed - h0.committed);
        conf_buf_str(&t.why, " for ");
        conf_buf_u64(&t.why, want);
        conf_buf_str(&t.why, " bytes of regions");
    }
    conf_check(&t, i1.code_used <= i1.code_limit, "code_used exceeds code_limit");
    cg_free(&t, &r[0]);
    cg_free(&t, &r[1]);
    (void)cg_info(&i2);
    (void)aar_get_heap_info(&h2);
    conf_check(&t, i2.code_used == i0.code_used, "code_used did not fall back after code_free");
    conf_check(&t, h2.committed == h0.committed,
               "aar_heap_info.committed did not fall back after code_free");
    conf_buf_str(&t.note, "code_used and committed rose by ");
    conf_buf_u64(&t.note, want);
    conf_buf_str(&t.note, " and fell back");
    conf_end(&t);
}

/* ---- C-CODEGEN.4: write, sync, call ---------------------------------------------------------- */

static void test_run(void)
{
    struct conf_test t;
    aar_code_region r;
    uint32_t got;
    int rc;

    conf_begin(&t, "C-CODEGEN.4");
    if (cg_alloc(&t, granule, &r)) {
        got = cg_run(&r, 0, 42u, &rc);
        if (rc != AAR_OK)
            why_rc(&t, "code_sync", rc);
        else
            why_value(&t, "the generated function", got, 42u);
        /* The last function of the region: a range that ends at the region's end. */
        got = cg_run(&r, r.bytes - CG_FN_BYTES, 43u, &rc);
        if (rc != AAR_OK)
            why_rc(&t, "code_sync of the last 8 bytes", rc);
        else
            why_value(&t, "the function at the region's end", got, 43u);
        cg_free(&t, &r);
    }
    conf_buf_str(&t.note, "written through rw, called through rx: 42");
    conf_end(&t);
}

/* ---- C-CODEGEN.5: patching in place with a sync of the changed range --------------------------- */

static void test_patch(void)
{
    struct conf_test t;
    aar_code_region r;
    uint64_t off[CG_PATCH_FUNCTIONS];
    uint32_t value[CG_PATCH_FUNCTIONS];
    uint64_t patch_off;
    uint32_t patch_len = 0;
    uint32_t k;
    uint32_t round;
    int rc;

    conf_begin(&t, "C-CODEGEN.5");
    if (!cg_alloc(&t, granule, &r)) {
        conf_end(&t);
        return;
    }
    for (k = 0; k < CG_PATCH_FUNCTIONS; k++) {
        off[k] = (uint64_t)k * CG_PATCH_STRIDE;
        value[k] = k + 1u;
        cg_emit(r.rw, off[k], value[k], &patch_off, &patch_len);
    }
    rc = aar_code_sync_all(&r);
    if (rc != AAR_OK)
        why_rc(&t, "code_sync_all", rc);
    /* Call each function once so that its old instructions are in the caches. */
    for (k = 0; k < CG_PATCH_FUNCTIONS && !t.failed; k++)
        why_value(&t, "a function before patching", cg_call(r.rx, off[k]), value[k]);
    for (round = 0; round < CG_PATCH_ROUNDS && !t.failed; round++) {
        uint32_t f = (round * 7u) % CG_PATCH_FUNCTIONS;
        uint32_t v = (value[f] + 1u + round) & 0xFFu;

        if (v == value[f])
            v = (v + 1u) & 0xFFu;
        patch_off = cg_patch(r.rw, off[f], v, &patch_len);
        rc = aar_code_sync((uint8_t *)r.rx + patch_off, patch_len);
        if (rc != AAR_OK) {
            why_rc(&t, "code_sync of the patched instruction", rc);
            break;
        }
        value[f] = v;
        if (cg_call(r.rx, off[f]) != v && conf_fail_first(&t)) {
            conf_buf_str(&t.why, "patch ");
            conf_buf_u64(&t.why, round);
            conf_buf_str(&t.why, ": the function at +");
            conf_buf_u64(&t.why, off[f]);
            conf_buf_str(&t.why, " returned ");
            conf_buf_u64(&t.why, cg_call(r.rx, off[f]));
            conf_buf_str(&t.why, " after a patch to ");
            conf_buf_u64(&t.why, v);
            conf_buf_str(&t.why, " and a sync of its ");
            conf_buf_u64(&t.why, patch_len);
            conf_buf_str(&t.why, " bytes");
        }
    }
    cg_free(&t, &r);
    conf_buf_u64(&t.note, CG_PATCH_ROUNDS);
    conf_buf_str(&t.note, " patches over ");
    conf_buf_u64(&t.note, CG_PATCH_FUNCTIONS);
    conf_buf_str(&t.note, " functions, each synced over the changed bytes only");
    conf_end(&t);
}

/* ---- C-CODEGEN.6: sync_all after rewriting many functions ------------------------------------- */

static void test_sync_all(void)
{
    struct conf_test t;
    aar_code_region r;
    uint64_t patch_off;
    uint32_t patch_len;
    uint64_t off;
    uint32_t pass;
    uint32_t n = 0;
    int rc;

    conf_begin(&t, "C-CODEGEN.6");
    if (!cg_alloc(&t, granule, &r)) {
        conf_end(&t);
        return;
    }
    for (pass = 0; pass < 3u && !t.failed; pass++) {
        n = 0;
        for (off = 0; off + CG_FN_BYTES <= r.bytes; off += CG_ALL_STRIDE) {
            cg_emit(r.rw, off, (uint32_t)((off / CG_ALL_STRIDE + pass * 3u) & 0xFFu), &patch_off,
                    &patch_len);
            n++;
        }
        rc = aar_code_sync_all(&r);
        if (rc != AAR_OK) {
            why_rc(&t, "code_sync_all", rc);
            break;
        }
        for (off = 0; off + CG_FN_BYTES <= r.bytes && !t.failed; off += CG_ALL_STRIDE) {
            uint32_t want = (uint32_t)((off / CG_ALL_STRIDE + pass * 3u) & 0xFFu);
            uint32_t got = cg_call(r.rx, off);

            if (got != want && conf_fail_first(&t)) {
                conf_buf_str(&t.why, "rewrite ");
                conf_buf_u64(&t.why, pass);
                conf_buf_str(&t.why, ": the function at +");
                conf_buf_u64(&t.why, off);
                conf_buf_str(&t.why, " returned ");
                conf_buf_u64(&t.why, got);
                conf_buf_str(&t.why, ", want ");
                conf_buf_u64(&t.why, want);
            }
        }
    }
    cg_free(&t, &r);
    conf_buf_u64(&t.note, n);
    conf_buf_str(&t.note, " functions rewritten three times, each time one code_sync_all");
    conf_end(&t);
}

/* ---- C-CODEGEN.7: RWX --------------------------------------------------------------------------- */

static void test_rwx(void)
{
    struct conf_test t;
    aar_code_region r;
    uint32_t got;
    int rc;

    conf_begin(&t, "C-CODEGEN.7");
    cg_clear(&r);
    rc = aar_code_alloc(granule, AAR_CODE_RWX, &r);
    if (rc == AAR_E_NOSYS) {
        conf_buf_str(&t.note, "RWX refused with AAR_E_NOSYS");
        conf_end(&t);
        return;
    }
    if (rc != AAR_OK) {
        why_rc(&t, "code_alloc RWX", rc);
        conf_end(&t);
        return;
    }
    conf_check(&t, r.rw != 0 && r.rw == r.rx, "rw and rx differ for an RWX region");
    conf_check(&t, r.flags == AAR_CODE_RWX, "flags is not AAR_CODE_RWX");
    conf_check(&t, r.bytes == granule, "the granted size is not one granule");
    got = cg_run(&r, 0, 42u, &rc);
    if (rc != AAR_OK)
        why_rc(&t, "code_sync", rc);
    else
        why_value(&t, "the RWX function", got, 42u);
    {
        uint32_t len;
        uint64_t at = cg_patch(r.rw, 0, 77u, &len);

        rc = aar_code_sync((uint8_t *)r.rx + at, len);
    }
    if (rc != AAR_OK)
        why_rc(&t, "code_sync after a patch", rc);
    else
        why_value(&t, "the patched RWX function", cg_call(r.rx, 0), 77u);
    cg_free(&t, &r);
    conf_buf_str(&t.note, "RWX granted: one view, write, sync and call work");
    conf_end(&t);
}

/* ---- C-CODEGEN.8: invalid arguments ------------------------------------------------------------- */

static void test_invalid(void)
{
    struct conf_test t;
    aar_code_region r;
    aar_code_region bad;
    uint32_t stack_word = 0;
    int rc;

    conf_begin(&t, "C-CODEGEN.8");
    cg_clear(&r);
    why_code(&t, "code_alloc with flags 0", aar_code_alloc(granule, 0u, &r), AAR_E_INVAL);
    why_code(&t, "code_alloc with DUAL | RWX",
             aar_code_alloc(granule, AAR_CODE_DUAL | AAR_CODE_RWX, &r), AAR_E_INVAL);
    why_code(&t, "code_alloc with flags 4", aar_code_alloc(granule, 4u, &r), AAR_E_INVAL);
    why_code(&t, "code_alloc of 0 bytes", aar_code_alloc(0u, AAR_CODE_DUAL, &r), AAR_E_INVAL);
    why_code(&t, "code_sync of a stack address", aar_code_sync(&stack_word, 4u), AAR_E_INVAL);
    if (cg_alloc(&t, granule, &r)) {
        why_code(&t, "code_sync of 0 bytes", aar_code_sync(r.rx, 0u), AAR_E_INVAL);
        why_code(&t, "code_sync over the region's end",
                 aar_code_sync((uint8_t *)r.rx + r.bytes - 4u, 8u), AAR_E_INVAL);
        why_code(&t, "code_sync past the region's end",
                 aar_code_sync((uint8_t *)r.rx + r.bytes, 4u), AAR_E_INVAL);
        why_code(&t, "code_sync of the rw view", aar_code_sync(r.rw, 4u), AAR_E_INVAL);
        why_code(&t, "code_sync of a range that wraps",
                 aar_code_sync((uint8_t *)r.rx + 4u, ~(uint64_t)0), AAR_E_INVAL);
        bad = r;
        bad.rx = (uint8_t *)r.rx + 4096u;
        why_code(&t, "code_sync_all of a region whose rx is not a base", aar_code_sync_all(&bad),
                 AAR_E_INVAL);
        why_code(&t, "code_free of a region whose rx is not a base", aar_code_free(&bad),
                 AAR_E_INVAL);
        rc = aar_code_sync(r.rx, 4u);
        if (rc != AAR_OK)
            why_rc(&t, "code_sync of the live region after the refusals", rc);
        cg_free(&t, &r);
    }
    conf_buf_str(&t.note, "bad flags, 0 bytes and ranges outside a region's rx view are AAR_E_INVAL");
    conf_end(&t);
}

/* ---- C-CODEGEN.9: four live regions ------------------------------------------------------------- */

static void test_four(void)
{
    struct conf_test t;
    aar_code_region r[AAR_MIN_CODE_REGIONS];
    uint32_t live = 0;
    uint32_t i;
    uint32_t j;
    int rc;

    conf_begin(&t, "C-CODEGEN.9");
    for (i = 0; i < AAR_MIN_CODE_REGIONS; i++) {
        if (!cg_alloc(&t, granule, &r[i]))
            break;
        live++;
    }
    for (i = 0; i < live && !t.failed; i++) {
        for (j = 0; j < live; j++) {
            uintptr_t a = (uintptr_t)r[i].rx;
            uintptr_t b = (uintptr_t)r[j].rx;

            if (i != j && a < b + r[j].bytes && b < a + r[i].bytes)
                conf_check(&t, 0, "two live regions overlap");
        }
        (void)cg_run(&r[i], 0, 10u + i, &rc);
        if (rc != AAR_OK)
            why_rc(&t, "code_sync", rc);
    }
    /* Each runs its own code after all are written. */
    for (i = 0; i < live && !t.failed; i++)
        why_value(&t, "a region's function", cg_call(r[i].rx, 0), 10u + i);
    for (i = 0; i < live; i++)
        cg_free(&t, &r[i]);
    conf_buf_u64(&t.note, live);
    conf_buf_str(&t.note, " regions live at once, each runs its own code");
    conf_end(&t);
}

/* ---- C-CODEGEN.10: free ---------------------------------------------------------------------------- */

static void test_free(void)
{
    struct conf_test t;
    aar_code_region r;
    aar_code_region copy;
    int rc;

    conf_begin(&t, "C-CODEGEN.10");
    if (cg_alloc(&t, granule, &r)) {
        copy = r;
        rc = aar_code_free(&r);
        if (rc != AAR_OK)
            why_rc(&t, "code_free", rc);
        conf_check(&t, cg_is_zero(&r), "code_free did not zero the region structure");
        why_code(&t, "a second code_free", aar_code_free(&copy), AAR_E_INVAL);
        why_code(&t, "code_sync of a freed region", aar_code_sync(copy.rx, 4u), AAR_E_INVAL);
        why_code(&t, "code_sync_all of a freed region", aar_code_sync_all(&copy), AAR_E_INVAL);
    }
    conf_buf_str(&t.note, "the structure is zeroed; a second free is AAR_E_INVAL");
    conf_end(&t);
}

/* ---- C-CODEGEN.11: limits -------------------------------------------------------------------------- */

static void test_limits(void)
{
    struct conf_test t;
    aar_code_region r[CONF_CODEGEN_FILL_MAX];
    aar_code_region big;
    aar_info info;
    uint32_t n = 0;
    uint32_t i;
    int rc = AAR_OK;

    conf_begin(&t, "C-CODEGEN.11");
    (void)cg_info(&info);
    cg_clear(&big);
    why_code(&t, "code_alloc of code_limit plus one granule",
             aar_code_alloc(info.code_limit + granule, AAR_CODE_DUAL, &big), AAR_E_NOMEM);
    while (n < CONF_CODEGEN_FILL_MAX) {
        cg_clear(&r[n]);
        rc = aar_code_alloc(granule, AAR_CODE_DUAL, &r[n]);
        if (rc != AAR_OK)
            break;
        n++;
    }
    if (n < CONF_CODEGEN_FILL_MAX)
        why_code(&t, "the code_alloc after the last region that fit", rc, AAR_E_NOMEM);
    if (n < AAR_MIN_CODE_REGIONS && conf_fail_first(&t)) {
        conf_buf_str(&t.why, "only ");
        conf_buf_u64(&t.why, n);
        conf_buf_str(&t.why, " regions fit");
    }
    for (i = 0; i < n; i++)
        cg_free(&t, &r[i]);
    if (cg_alloc(&t, granule, &r[0]))
        cg_free(&t, &r[0]);
    conf_buf_u64(&t.note, n);
    conf_buf_str(&t.note, n < CONF_CODEGEN_FILL_MAX ? " regions of one granule, then AAR_E_NOMEM"
                                                     : " regions of one granule (the test stops there)");
    conf_end(&t);
}

/* ---- C-CODEGEN.20: a descriptor inside the region it names -------------------------------------- */

/* Copies the descriptor of r into its own writable view at off and frees through that copy:
 * the call must be AAR_E_INVAL and leave the region alone (the copy keeps its bytes and the
 * region still runs code). Returns 1 when the refusal held. */
static int cg_free_from_inside(struct conf_test *t, aar_code_region *r, uint64_t off,
                               const char *what)
{
    aar_code_region *inside = (aar_code_region *)(void *)((uint8_t *)r->rw + off);
    uint32_t got;
    int rc;

    *inside = *r;
    rc = aar_code_free(inside);
    if (rc != AAR_E_INVAL && conf_fail_first(t)) {
        conf_buf_str(&t->why, "code_free of a descriptor in the ");
        conf_buf_str(&t->why, what);
        conf_buf_str(&t->why, " returned ");
        conf_buf_i64(&t->why, rc);
        conf_buf_str(&t->why, ", want AAR_E_INVAL");
    }
    if (rc == AAR_OK)
        return 0; /* the region is gone: nothing else to use */
    if (inside->rw != r->rw || inside->rx != r->rx || inside->bytes != r->bytes ||
        inside->flags != r->flags) {
        if (conf_fail_first(t)) {
            conf_buf_str(&t->why, "the refused code_free changed the descriptor in the ");
            conf_buf_str(&t->why, what);
        }
    }
    got = cg_run(r, 0, 55u, &rc);
    if (rc != AAR_OK)
        why_rc(t, "code_sync after the refused code_free", rc);
    else
        why_value(t, "the region's function after the refused code_free", got, 55u);
    return 1;
}

static void test_free_inside(void)
{
    struct conf_test t;
    aar_code_region r;
    int rc;

    conf_begin(&t, "C-CODEGEN.20");
    if (cg_alloc(&t, granule, &r)) {
        /* At the start of rw, then past the first function. */
        if (cg_free_from_inside(&t, &r, 0, "rw view") &&
            cg_free_from_inside(&t, &r, 4096u, "rw view"))
            cg_free(&t, &r);
    }
    cg_clear(&r);
    rc = aar_code_alloc(granule, AAR_CODE_RWX, &r);
    if (rc == AAR_OK) {
        if (cg_free_from_inside(&t, &r, 4096u, "RWX view"))
            cg_free(&t, &r);
        conf_buf_str(&t.note, "refused for a descriptor in the rw view and in the RWX view; "
                              "the regions kept working and freed normally");
    } else {
        if (rc != AAR_E_NOSYS)
            why_rc(&t, "code_alloc RWX", rc);
        conf_buf_str(&t.note, "refused for a descriptor in the rw view (RWX not granted); "
                              "the region kept working and freed normally");
    }
    conf_end(&t);
}

/* ---- C-CODEGEN.12: the cost of a small sync ------------------------------------------------------- */

static void test_sync_cost(void)
{
    struct conf_test t;
    aar_code_region r;
    uint64_t start;
    uint64_t used;
    uint32_t i;
    int rc = AAR_OK;

    conf_begin(&t, "C-CODEGEN.12");
    if (!cg_alloc(&t, granule, &r)) {
        conf_end(&t);
        return;
    }
    (void)cg_run(&r, 0, 1u, &rc);
    start = aar_time_us();
    for (i = 0; i < CG_SYNC_CALLS && rc == AAR_OK; i++)
        rc = aar_code_sync((uint8_t *)r.rx + (i % 64u) * 64u, 4u);
    used = aar_time_us() - start;
    if (rc != AAR_OK)
        why_rc(&t, "code_sync", rc);
    if (used > (uint64_t)CG_SYNC_CALLS * CG_SYNC_US_EACH && conf_fail_first(&t)) {
        conf_buf_u64(&t.why, CG_SYNC_CALLS);
        conf_buf_str(&t.why, " syncs of 4 bytes took ");
        conf_buf_u64(&t.why, used);
        conf_buf_str(&t.why, " us, more than 20 us each");
    }
    cg_free(&t, &r);
    conf_buf_u64(&t.note, CG_SYNC_CALLS);
    conf_buf_str(&t.note, " syncs of 4 bytes in ");
    conf_buf_u64(&t.note, used);
    conf_buf_str(&t.note, " us");
    conf_end(&t);
}

/* ---- The variants the runner observes from outside -------------------------------------------------- */

static int report(const char *kw, uint64_t a, uint32_t c)
{
    return cmio_kw(kw, (uint32_t)a, (uint32_t)(a >> 32), c) == AAR_OK;
}

static int run_write_rx(void)
{
    aar_code_region r;

    cg_clear(&r);
    if (aar_code_alloc(granule, AAR_CODE_DUAL, &r) != AAR_OK)
        return CONF_CODEGEN_ALLOC;
    if (!report(CONF_CODEGEN_ADDR, (uint64_t)(uintptr_t)r.rx, 0))
        return CONF_CODEGEN_PEER;
    aar_sleep_us(100000u); /* let the runner take the message before the fault */
    *(volatile uint32_t *)r.rx = 0x12345678u;
    return CONF_CODEGEN_NO_FAULT;
}

static int run_exec_rw(void)
{
    aar_code_region r;
    int rc;

    cg_clear(&r);
    if (aar_code_alloc(granule, AAR_CODE_DUAL, &r) != AAR_OK)
        return CONF_CODEGEN_ALLOC;
    (void)cg_run(&r, 0, 42u, &rc);
    if (!report(CONF_CODEGEN_ADDR, (uint64_t)(uintptr_t)r.rw, 0))
        return CONF_CODEGEN_PEER;
    aar_sleep_us(100000u);
    (void)cg_call(r.rw, 0);
    return CONF_CODEGEN_NO_FAULT;
}

static int run_fill(void)
{
    aar_code_region r;
    uint32_t n = 0;
    int rc = AAR_OK;

    while (n < CONF_CODEGEN_FILL_MAX) {
        cg_clear(&r);
        rc = aar_code_alloc(granule, AAR_CODE_DUAL, &r);
        if (rc != AAR_OK)
            break;
        n++;
    }
    if (!report(CONF_CODEGEN_FILLED, n, rc == AAR_OK ? 0u : (uint32_t)rc))
        return CONF_CODEGEN_PEER;
    return CONF_CODEGEN_OK; /* the regions stay allocated: the exit frees them */
}

static const struct {
    const char *id;
    void (*fn)(void);
} tests[] = {
    {"C-CODEGEN.1", test_info},
    {"C-CODEGEN.2", test_alloc_dual},
    {"C-CODEGEN.3", test_accounting},
    {"C-CODEGEN.4", test_run},
    {"C-CODEGEN.5", test_patch},
    {"C-CODEGEN.6", test_sync_all},
    {"C-CODEGEN.7", test_rwx},
    {"C-CODEGEN.8", test_invalid},
    {"C-CODEGEN.9", test_four},
    {"C-CODEGEN.10", test_free},
    {"C-CODEGEN.11", test_limits},
    {"C-CODEGEN.12", test_sync_cost},
    {"C-CODEGEN.20", test_free_inside},
};

int aar_main(int argc, char **argv)
{
    aar_info info;
    const char *variant = conf_arg(argc, argv, "conf:variant");
    int have_info = cg_info(&info) == AAR_OK;
    int have_group = have_info && (info.groups & AAR_GROUP_CODEGEN) != 0u;
    uint32_t i;

    granule = have_info && info.heap_granule ? info.heap_granule : 1024u * 1024u;
    if (variant) {
        if (!have_group)
            return CONF_CODEGEN_NO_GROUP;
        if (!CG_HAVE_CODE)
            return CONF_CODEGEN_NO_CODE;
        if (cmio_streq(variant, CONF_CODEGEN_VARIANT_WRITE_RX))
            return run_write_rx();
        if (cmio_streq(variant, CONF_CODEGEN_VARIANT_EXEC_RW))
            return run_exec_rw();
        if (cmio_streq(variant, CONF_CODEGEN_VARIANT_FILL))
            return run_fill();
        return CONF_CODEGEN_BAD_VARIANT;
    }
    for (i = 0; i < sizeof tests / sizeof tests[0]; i++) {
        if (!have_info)
            conf_fail(tests[i].id, "aar_get_info failed");
        else if (!have_group)
            conf_skip(tests[i].id, "host: AAR_GROUP_CODEGEN is not declared");
        else if (!CG_HAVE_CODE)
            conf_skip(tests[i].id, "host: no instructions for this CPU in the payload");
        else
            tests[i].fn();
    }
    return conf_finish("C-CODEGEN");
}
