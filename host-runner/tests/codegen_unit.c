/*
 * Unit checks for the code generation group of the host runner. Includes
 * codegen.c directly; memory.c is linked, so the charge against the private
 * limit is the real one. Exits 77 on a host that offers no code regions.
 *
 * SPDX-License-Identifier: MIT
 */
#include "../src/codegen.c"

#include <stdio.h>
#include <stdlib.h>

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            fprintf(stderr, "codegen_unit: %s:%d: %s\n", __FILE__, __LINE__, \
                    #cond);                                                  \
            exit(1);                                                         \
        }                                                                    \
    } while (0)

#define CHECK_RC(call, want)                                                 \
    do {                                                                     \
        int rc_ = (call);                                                    \
        if (rc_ != (want)) {                                                 \
            fprintf(stderr, "codegen_unit: %s:%d: %s = %d, want %d\n",       \
                    __FILE__, __LINE__, #call, rc_, (int)(want));            \
            exit(1);                                                         \
        }                                                                    \
    } while (0)

static aar_api api;

/* "return 42" for the host CPU, or 0 bytes where the test knows none. */
static size_t ret42(uint8_t *out)
{
#if defined(__x86_64__) || defined(__i386__)
    static const uint8_t code[] = {0xb8, 0x2a, 0x00, 0x00, 0x00, 0xc3};
#elif defined(__aarch64__)
    static const uint8_t code[] = {0x40, 0x05, 0x80, 0x52, 0xc0, 0x03, 0x5f, 0xd6};
#elif defined(__arm__) && !defined(__thumb__)
    static const uint8_t code[] = {0x2a, 0x00, 0xa0, 0xe3, 0x1e, 0xff, 0x2f, 0xe1};
#else
    static const uint8_t code[1];
    (void)out;
    (void)code;
    return 0;
#endif
#if defined(__x86_64__) || defined(__i386__) || defined(__aarch64__) || \
    (defined(__arm__) && !defined(__thumb__))
    memcpy(out, code, sizeof code);
    return sizeof code;
#endif
}

static int call(const void *rx)
{
    int (*fn)(void);

    memcpy(&fn, &rx, sizeof fn);
    return fn();
}

static void test_alloc_and_run(void)
{
    aar_code_region r;
    aar_heap_info hi;
    size_t n;
    uint64_t i;

    memset(&r, 0xaa, sizeof r);
    CHECK_RC(api.code_alloc(100u, AAR_CODE_DUAL, &r), AAR_OK);
    CHECK(r.bytes == AAR_HEAP_GRANULE && r.flags == AAR_CODE_DUAL &&
          r.reserved == 0u && r.rw && r.rx && r.rw != r.rx);
    for (i = 0; i < r.bytes; i += 4093u)
        CHECK(((const uint8_t *)r.rx)[i] == 0u);
    CHECK(host_code_used() == r.bytes);
    CHECK_RC(api.heap_info(&hi), AAR_OK);
    CHECK(hi.committed == r.bytes && hi.pool_free == hi.limit - r.bytes);
    /* The rx view shows what the rw view wrote. */
    ((uint8_t *)r.rw)[r.bytes - 1u] = 0x77u;
    CHECK(((volatile const uint8_t *)r.rx)[r.bytes - 1u] == 0x77u);
    n = ret42((uint8_t *)r.rw + 64);
    if (n) {
        CHECK_RC(api.code_sync((const uint8_t *)r.rx + 64, n), AAR_OK);
        CHECK(call((const uint8_t *)r.rx + 64) == 42);
    }
    CHECK_RC(api.code_sync_all(&r), AAR_OK);
    CHECK_RC(api.code_free(&r), AAR_OK);
    CHECK(r.bytes == 0u && r.flags == 0u && !r.rw && !r.rx);
    CHECK(host_code_used() == 0u);
    CHECK_RC(api.heap_info(&hi), AAR_OK);
    CHECK(hi.committed == 0u);
}

static void test_rwx(void)
{
    aar_code_region r;
    size_t n;
    int rc = api.code_alloc(1u, AAR_CODE_RWX, &r);

    if (rc == AAR_E_NOSYS) {
        CHECK(host_code_used() == 0u);
        return;
    }
    CHECK_RC(rc, AAR_OK);
    CHECK(r.flags == AAR_CODE_RWX && r.rw == r.rx && r.bytes == AAR_HEAP_GRANULE);
    n = ret42((uint8_t *)r.rw);
    if (n) {
        CHECK_RC(api.code_sync(r.rx, n), AAR_OK);
        CHECK(call(r.rx) == 42);
    }
    CHECK_RC(api.code_free(&r), AAR_OK);
}

static void test_bad_arguments(void)
{
    aar_code_region r;
    aar_code_region old;

    memset(&r, 0, sizeof r);
    CHECK_RC(api.code_alloc(1u, AAR_CODE_DUAL, 0), AAR_E_INVAL);
    CHECK_RC(api.code_alloc(0u, AAR_CODE_DUAL, &r), AAR_E_INVAL);
    CHECK_RC(api.code_alloc(1u, 0u, &r), AAR_E_INVAL);
    CHECK_RC(api.code_alloc(1u, AAR_CODE_DUAL | AAR_CODE_RWX, &r), AAR_E_INVAL);
    CHECK_RC(api.code_alloc(1u, 4u, &r), AAR_E_INVAL);
    CHECK_RC(api.code_alloc(HOST_CODE_LIMIT + 1u, AAR_CODE_DUAL, &r), AAR_E_NOMEM);
    CHECK_RC(api.code_alloc(UINT64_MAX, AAR_CODE_DUAL, &r), AAR_E_NOMEM);
    CHECK(host_code_used() == 0u);

    CHECK_RC(api.code_alloc(1u, AAR_CODE_DUAL, &r), AAR_OK);
    /* Ranges: inside the rx view of one live region only. */
    CHECK_RC(api.code_sync(r.rx, 0u), AAR_E_INVAL);
    CHECK_RC(api.code_sync(0, 1u), AAR_E_INVAL);
    CHECK_RC(api.code_sync(r.rw, 1u), AAR_E_INVAL);
    CHECK_RC(api.code_sync((const uint8_t *)r.rx + r.bytes, 1u), AAR_E_INVAL);
    CHECK_RC(api.code_sync((const uint8_t *)r.rx + r.bytes - 1u, 2u), AAR_E_INVAL);
    CHECK_RC(api.code_sync((const uint8_t *)r.rx - 1, 2u), AAR_E_INVAL);
    CHECK_RC(api.code_sync((const uint8_t *)r.rx + 1, UINT64_MAX), AAR_E_INVAL);
    CHECK_RC(api.code_sync((const uint8_t *)r.rx + r.bytes - 1u, 1u), AAR_OK);
    CHECK_RC(api.code_sync(r.rx, r.bytes), AAR_OK);
    /* sync_all and free take the base of a live region. */
    old = r;
    old.rx = (uint8_t *)r.rx + 1;
    CHECK_RC(api.code_sync_all(&old), AAR_E_INVAL);
    CHECK_RC(api.code_free(&old), AAR_E_INVAL);
    old.rx = r.rw;
    CHECK_RC(api.code_free(&old), AAR_E_INVAL);
    CHECK_RC(api.code_sync_all(0), AAR_E_INVAL);
    CHECK_RC(api.code_free(0), AAR_E_INVAL);
    old = r;
    CHECK_RC(api.code_free(&r), AAR_OK);
    /* Double free, by the zeroed region and by a copy of the old one. */
    CHECK_RC(api.code_free(&r), AAR_E_INVAL);
    CHECK_RC(api.code_free(&old), AAR_E_INVAL);
    CHECK_RC(api.code_sync_all(&old), AAR_E_INVAL);
    CHECK_RC(api.code_sync(old.rx, 1u), AAR_E_INVAL);
    CHECK(host_code_used() == 0u);
}

/* The private limit holds HOST_CODE_REGIONS regions; heap and code share it. */
static void test_quota(void)
{
    aar_code_region r[HOST_CODE_REGIONS + 1];
    aar_code_region extra;
    void *brk = 0;
    int n = 0;
    int i;

    CHECK(HOST_CODE_REGIONS >= (int)AAR_MIN_CODE_REGIONS);
    while (n <= HOST_CODE_REGIONS &&
           api.code_alloc(AAR_HEAP_GRANULE, AAR_CODE_DUAL, &r[n]) == AAR_OK)
        n++;
    CHECK(n == HOST_CODE_REGIONS);
    CHECK(host_code_used() == HOST_CODE_LIMIT);
    CHECK_RC(api.code_alloc(1u, AAR_CODE_DUAL, &extra), AAR_E_NOMEM);
    CHECK_RC(api.heap_grow(AAR_HEAP_GRANULE, &brk), AAR_E_NOMEM);
    CHECK_RC(api.code_free(&r[0]), AAR_OK);
    CHECK_RC(api.heap_grow(AAR_HEAP_GRANULE, &brk), AAR_OK);
    CHECK_RC(api.code_alloc(1u, AAR_CODE_DUAL, &extra), AAR_E_NOMEM);
    CHECK_RC(api.heap_shrink(AAR_HEAP_GRANULE, &brk), AAR_OK);
    /* Two granules do not fit in one free granule. */
    CHECK_RC(api.code_alloc(AAR_HEAP_GRANULE + 1u, AAR_CODE_DUAL, &extra),
             AAR_E_NOMEM);
    for (i = 1; i < n; i++)
        CHECK_RC(api.code_free(&r[i]), AAR_OK);
    CHECK(host_code_used() == 0u);
    CHECK_RC(api.code_alloc(2u * AAR_HEAP_GRANULE, AAR_CODE_DUAL, &extra), AAR_OK);
    CHECK(extra.bytes == 2u * AAR_HEAP_GRANULE);
    CHECK_RC(api.code_free(&extra), AAR_OK);
}

/* A region struct that lies in the region it names is refused, and the
 * region stays: freeing it would unmap the struct before zeroing it. */
static void test_region_inside(void)
{
    aar_code_region r;
    aar_code_region *in_rw;
    aar_code_region *in_rx;

    CHECK_RC(api.code_alloc(1u, AAR_CODE_DUAL, &r), AAR_OK);
    in_rw = (aar_code_region *)(void *)((uint8_t *)r.rw + 128);
    in_rx = (aar_code_region *)(void *)((uint8_t *)r.rx + 128);
    memcpy(in_rw, &r, sizeof r);
    CHECK_RC(api.code_free(in_rw), AAR_E_INVAL);
    CHECK_RC(api.code_free(in_rx), AAR_E_INVAL);
    in_rw = (aar_code_region *)(void *)((uint8_t *)r.rw + r.bytes - sizeof r);
    memcpy(in_rw, &r, sizeof r);
    CHECK_RC(api.code_free(in_rw), AAR_E_INVAL);
    CHECK(memcmp(in_rw, &r, sizeof r) == 0);
    CHECK(host_code_used() == r.bytes);
    CHECK_RC(api.code_sync_all(&r), AAR_OK);
    CHECK_RC(api.code_free(&r), AAR_OK);

    if (api.code_alloc(1u, AAR_CODE_RWX, &r) == AAR_OK) {
        in_rw = (aar_code_region *)(void *)((uint8_t *)r.rw + 64);
        memcpy(in_rw, &r, sizeof r);
        CHECK_RC(api.code_free(in_rw), AAR_E_INVAL);
        CHECK_RC(api.code_free(&r), AAR_OK);
    }
    CHECK(host_code_used() == 0u);
}

/* The end of the run frees what the app left. */
static void test_shutdown(void)
{
    aar_code_region a, b;

    CHECK_RC(api.code_alloc(1u, AAR_CODE_DUAL, &a), AAR_OK);
    CHECK_RC(api.code_alloc(1u, AAR_CODE_DUAL, &b), AAR_OK);
    host_codegen_shutdown();
    CHECK(host_code_used() == 0u);
    CHECK_RC(api.code_free(&a), AAR_E_INVAL);
}

int main(void)
{
    host_memory_init();
    host_codegen_init();
    if (!host_codegen_available()) {
#if defined(__linux__) || defined(_WIN32)
        fprintf(stderr, "codegen_unit: no DUAL mapping on this host\n");
        return 1;
#else
        fprintf(stderr, "codegen_unit: SKIP, no DUAL mapping on this host\n");
        return 77;
#endif
    }
    memset(&api, 0, sizeof api);
    host_memory_bind(&api);
    host_codegen_bind(&api);
    CHECK(api.code_alloc && api.code_sync && api.code_sync_all && api.code_free);
    test_alloc_and_run();
    test_rwx();
    test_bad_arguments();
    test_quota();
    test_region_inside();
    test_shutdown();
    host_memory_shutdown();
    puts("codegen_unit: ok");
    return 0;
}
