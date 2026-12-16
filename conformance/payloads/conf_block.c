/*
 * Conformance payload for C-BLOCK (spec 8.11): block stores. See
 * conformance/TESTS.md for the ids, conf.h for the protocol and conf_block.h for
 * the arguments and the variants the runner starts.
 *
 * The rows that need a store use the ones the operator named
 * (conf:block=<rw> and conf:block-ro=<ro>). The rw store is overwritten. Without a named store
 * those rows are skipped with a reason; the rows that need no store (the list,
 * the name rules, bad ids) always run.
 *
 * SPDX-License-Identifier: MIT
 */
#include "aar/app.h"
#include "aar/note.h"

#include "conf.h"
#include "conf_block.h"
#include "conf_msgio.h"

AAR_NOTE(0, 0, 0, AAR_GROUP_BLOCK)

#define BLK_LIST_TRIES 8u
#define BLK_COLLECT_US 10000000u
#define BLK_BUF_MAX ((uint64_t)32u * 1024u * 1024u)
#define BLK_MIN_SECTORS 8u /* the rw store the tests need: they use sectors 0 to 6 and the last */

static struct {
    int have_peer;
    char rw[AAR_BLOCK_NAME_MAX + 1u];
    char ro[AAR_BLOCK_NAME_MAX + 1u];
    aar_block_info rwi; /* the list record of the rw store, when listed */
    aar_block_info roi;
    int rw_listed, ro_listed;
    int rw_long, ro_long; /* a named store has more than 63 bytes */
    int list_rc;          /* block_list while looking for them */
} g;

/* ---- Helpers ----------------------------------------------------------------------- */

static void zero(void *p, uint32_t n)
{
    uint32_t i;

    for (i = 0; i < n; i++)
        ((uint8_t *)p)[i] = 0;
}

static char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
}

static int name_eq_nocase(const char *a, const char *b)
{
    while (*a && lower(*a) == lower(*b)) {
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static int name_eq(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

static int name_valid(const char *s, uint32_t max)
{
    uint32_t n = 0;

    while (n < max && s[n]) {
        char c = s[n];

        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
              c == '.' || c == '_' || c == '-'))
            return 0;
        n++;
    }
    return n >= 1u && n <= AAR_BLOCK_NAME_MAX && n < max && s[0] != '.';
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

static void fill(uint8_t *p, uint64_t first, uint32_t count, uint32_t size, uint32_t seed)
{
    uint32_t s;
    uint32_t i;

    for (s = 0; s < count; s++) {
        for (i = 0; i < size; i++)
            p[(uint64_t)s * size + i] = conf_block_byte(first + s, i, seed);
    }
}

/* Index of the first byte that differs from the pattern, or -1. */
static int64_t differs(const uint8_t *p, uint64_t first, uint32_t count, uint32_t size,
                       uint32_t seed)
{
    uint32_t s;
    uint32_t i;

    for (s = 0; s < count; s++) {
        for (i = 0; i < size; i++) {
            if (p[(uint64_t)s * size + i] != conf_block_byte(first + s, i, seed))
                return (int64_t)((uint64_t)s * size + i);
        }
    }
    return -1;
}

static void why_differs(struct conf_test *t, const char *what, int64_t at)
{
    if (at >= 0 && conf_fail_first(t)) {
        conf_buf_str(&t->why, what);
        conf_buf_str(&t->why, ": byte ");
        conf_buf_u64(&t->why, (uint64_t)at);
        conf_buf_str(&t->why, " differs from what was written");
    }
}

/* A buffer of count sectors plus 8 bytes of slack for misaligned use, or NULL. */
static uint8_t *sectors(uint32_t count, uint32_t size)
{
    uint64_t bytes = (uint64_t)count * size + 8u;

    if (bytes > BLK_BUF_MAX)
        return 0;
    return (uint8_t *)aar_alloc(bytes, 16u);
}

/* The reason a store row cannot run; NULL when the rw store is usable. */
static const char *rw_missing(void)
{
    if (!g.rw[0])
        return g.have_peer ? "no store: run aar-conf with BLOCK=<rw store>,<ro store>"
                           : "host: no store named (conf:block=<rw store>)";
    return 0;
}

/* Why a named store was not found: its name, the list call, or its absence. */
static void why_unlisted(struct conf_test *t, const char *name, int too_long)
{
    t->failed = 1;
    if (too_long) {
        conf_buf_str(&t->why, "a BLOCK store name has more than 63 bytes");
    } else if (g.list_rc != AAR_OK) {
        conf_buf_str(&t->why, "block_list of every store returned ");
        conf_buf_i64(&t->why, g.list_rc);
    } else {
        conf_buf_str(&t->why, "the BLOCK store ");
        conf_buf_str(&t->why, name);
        conf_buf_str(&t->why, " is not in block_list");
    }
}

/* Begins a row that needs the rw store. Returns 0 when it was skipped or failed. */
static int need_rw(struct conf_test *t, const char *id)
{
    const char *why = rw_missing();

    if (why) {
        conf_skip(id, why);
        return 0;
    }
    conf_begin(t, id);
    if (!g.rw_listed) {
        why_unlisted(t, g.rw, g.rw_long);
        conf_end(t);
        return 0;
    }
    if (g.rwi.flags & AAR_BLOCKF_READONLY) {
        conf_buf_str(&t->why, "the BLOCK rw store ");
        conf_buf_str(&t->why, g.rw);
        conf_buf_str(&t->why, " is read-only");
        t->failed = 1;
        conf_end(t);
        return 0;
    }
    if (g.rwi.sector_count < BLK_MIN_SECTORS) {
        conf_buf_str(&t->why, "the BLOCK rw store ");
        conf_buf_str(&t->why, g.rw);
        conf_buf_str(&t->why, " has fewer than 8 sectors");
        t->failed = 1;
        conf_end(t);
        return 0;
    }
    return 1;
}

static int open_rw(struct conf_test *t, uint32_t mode, aar_block_info *info)
{
    int id = aar_block_open(g.rw, mode, info);

    if (id < 0)
        why_rc(t, mode & AAR_BLOCK_WRITE ? "block_open of the rw store for writing"
                                         : "block_open of the rw store for reading", id);
    return id;
}

static void close_id(struct conf_test *t, int id)
{
    int rc;

    if (id < 0)
        return;
    rc = aar_block_close(id);
    if (rc != AAR_OK)
        why_rc(t, "block_close", rc);
}

/* Collects a ticket, waiting while it is pending. Returns the collect code; *status gets
 * the transfer's result on AAR_OK. */
static int collect(uint32_t ticket, int32_t *status)
{
    uint64_t start = aar_time_us();
    int rc;

    for (;;) {
        rc = aar_block_collect(ticket, status);
        if (rc != AAR_E_BUSY || aar_time_us() - start > BLK_COLLECT_US)
            return rc;
        aar_sleep_us(1000u);
    }
}

/* Reads every record of the store list into memory from aar_alloc (*out, NULL when there
 * are none; the caller frees it) and sets *n. The spec sets no limit on the number of
 * stores, so the buffer is sized by the count; when the list grows between the counting
 * call and the full one, the call is repeated with the new count. Returns the code of the
 * last block_list (AAR_OK when *out holds the list), or AAR_E_NOMEM without memory. */
static int list_all(aar_block_info **out, uint32_t *n)
{
    uint32_t want = 0;
    uint32_t tries;
    int rc;

    *out = 0;
    *n = 0;
    rc = aar_block_list(0, 0u, &want);
    if (rc != AAR_OK && rc != AAR_E_NOSPC)
        return rc;
    for (tries = 0; tries < BLK_LIST_TRIES; tries++) {
        aar_block_info *recs = 0;
        uint32_t got = 0;

        if (want) {
            recs = (aar_block_info *)aar_alloc((uint64_t)want * sizeof *recs, 16u);
            if (!recs)
                return AAR_E_NOMEM;
        }
        rc = aar_block_list(recs, want, &got);
        if (rc == AAR_OK && got <= want) {
            *out = recs;
            *n = got;
            return AAR_OK;
        }
        if (recs)
            aar_free(recs);
        if (rc != AAR_E_NOSPC || got <= want)
            return rc == AAR_OK ? AAR_E_NOSPC : rc;
        want = got;
    }
    return AAR_E_NOSPC;
}

static void list_free(aar_block_info *recs)
{
    if (recs)
        aar_free(recs);
}

static uint32_t find(const aar_block_info *recs, uint32_t n, const char *name)
{
    uint32_t i;

    for (i = 0; i < n; i++) {
        if (name_eq_nocase(recs[i].name, name))
            return i;
    }
    return 0xFFFFFFFFu;
}

/* ---- C-BLOCK.1: the list -------------------------------------------------------------- */

static void check_record(struct conf_test *t, const aar_block_info *r)
{
    const char *what = 0;

    if (!name_valid(r->name, (uint32_t)sizeof r->name))
        what = "a record's name breaks the name rules or is not terminated";
    else if (r->sector_size < 512u || (r->sector_size & (r->sector_size - 1u)) != 0u)
        what = "a record's sector_size is not a power of two of at least 512";
    else if (r->max_sectors < AAR_MIN_BLOCK_SECTORS)
        what = "a record's max_sectors is below 128";
    else if (r->sector_count == 0u)
        what = "a record has no sectors";
    else if ((r->flags & ~(AAR_BLOCKF_READONLY | AAR_BLOCKF_IN_USE)) != 0u)
        what = "a record has an undefined flag";
    else if (r->reserved[0] || r->reserved[1] || r->reserved[2])
        what = "a record's reserved words are not 0";
    if (what && conf_fail_first(t)) {
        conf_buf_str(&t->why, what);
        conf_buf_str(&t->why, " (");
        conf_buf_str(&t->why, name_valid(r->name, (uint32_t)sizeof r->name) ? r->name : "?");
        conf_buf_str(&t->why, ")");
    }
}

static void test_list(void)
{
    struct conf_test t;
    aar_block_info *recs;
    aar_block_info *again;
    aar_block_info two[2];
    uint32_t count = 0xFFFFFFFFu;
    uint32_t n;
    uint32_t n2;
    uint32_t i;
    uint32_t j;
    int rc;

    conf_begin(&t, "C-BLOCK.1");
    rc = aar_block_list(0, 0u, &count);
    if (count == 0u)
        why_code(&t, "block_list with max 0 and no stores", rc, AAR_OK);
    else
        why_code(&t, "block_list with max 0", rc, AAR_E_NOSPC);
    rc = list_all(&recs, &n);
    why_code(&t, "block_list with room for every store", rc, AAR_OK);
    if (n != count && conf_fail_first(&t)) {
        conf_buf_str(&t.why, "the counting call says ");
        conf_buf_u64(&t.why, count);
        conf_buf_str(&t.why, " stores, the full call ");
        conf_buf_u64(&t.why, n);
    }
    for (i = 0; i < n; i++) {
        check_record(&t, &recs[i]);
        for (j = 0; j < i; j++) {
            if (name_eq_nocase(recs[i].name, recs[j].name))
                conf_check(&t, 0, "two records have the same name, ignoring case");
        }
    }
    rc = list_all(&again, &n2);
    why_code(&t, "a second block_list", rc, AAR_OK);
    conf_check(&t, n2 == n, "a second block_list gives another count");
    for (i = 0; i < n && i < n2; i++) {
        if (!name_eq(recs[i].name, again[i].name)) {
            conf_check(&t, 0, "a second block_list gives another order");
            break;
        }
    }
    if (n >= 2u) {
        zero(two, (uint32_t)sizeof two);
        two[1].sector_size = 0xA5A5A5A5u;
        n2 = 0;
        rc = aar_block_list(two, 1u, &n2);
        why_code(&t, "block_list with max 1 of several stores", rc, AAR_E_NOSPC);
        conf_check(&t, n2 == n, "block_list with max 1 does not set the full count");
        conf_check(&t, name_eq(two[0].name, recs[0].name), "block_list with max 1 wrote another record");
        conf_check(&t, two[1].sector_size == 0xA5A5A5A5u, "block_list with max 1 wrote a second record");
    }
    list_free(recs);
    list_free(again);
    conf_buf_u64(&t.note, n);
    conf_buf_str(&t.note, " stores listed");
    conf_end(&t);
}

/* ---- C-BLOCK.2: name rules -------------------------------------------------------------- */

static void test_names(void)
{
    static const char *const bad[] = {
        "", ".conf", "a/b", "a:b", "a b", "a\\b", "a*", "conf\xc3\xa9",
    };
    struct conf_test t;
    aar_block_info *recs;
    char longname[AAR_BLOCK_NAME_MAX + 2u];
    uint32_t n;
    uint32_t i;
    int rc;

    conf_begin(&t, "C-BLOCK.2");
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        rc = aar_block_open(bad[i], AAR_BLOCK_READ, 0);
        if (rc != AAR_E_INVAL && conf_fail_first(&t)) {
            conf_buf_str(&t.why, "block_open of the name \"");
            conf_buf_str(&t.why, bad[i]);
            conf_buf_str(&t.why, "\" returned ");
            conf_buf_i64(&t.why, rc);
            conf_buf_str(&t.why, ", want AAR_E_INVAL");
        }
        if (rc >= 0)
            (void)aar_block_close(rc);
    }
    for (i = 0; i < AAR_BLOCK_NAME_MAX + 1u; i++)
        longname[i] = 'q';
    longname[AAR_BLOCK_NAME_MAX + 1u] = '\0';
    rc = aar_block_open(longname, AAR_BLOCK_READ, 0);
    why_code(&t, "block_open of a 64-byte name", rc, AAR_E_INVAL);
    if (rc >= 0)
        (void)aar_block_close(rc);
    rc = list_all(&recs, &n);
    why_code(&t, "block_list", rc, AAR_OK);
    longname[AAR_BLOCK_NAME_MAX] = '\0'; /* 63 bytes: a valid name */
    if (find(recs, n, longname) == 0xFFFFFFFFu) {
        rc = aar_block_open(longname, AAR_BLOCK_READ, 0);
        why_code(&t, "block_open of an unlisted 63-byte name", rc, AAR_E_NOENT);
        if (rc >= 0)
            (void)aar_block_close(rc);
    }
    if (find(recs, n, "conf-no-such-store") == 0xFFFFFFFFu) {
        rc = aar_block_open("conf-no-such-store", AAR_BLOCK_READ, 0);
        why_code(&t, "block_open of an unlisted name", rc, AAR_E_NOENT);
        if (rc >= 0)
            (void)aar_block_close(rc);
    }
    list_free(recs);
    conf_buf_str(&t.note, "bad names are AAR_E_INVAL, unknown ones AAR_E_NOENT");
    conf_end(&t);
}

/* ---- C-BLOCK.3: names compare without case ---------------------------------------------------- */

static void test_case(void)
{
    struct conf_test t;
    aar_block_info info;
    char flipped[AAR_BLOCK_NAME_MAX + 1u];
    uint32_t i;
    int id;

    if (!need_rw(&t, "C-BLOCK.3"))
        return;
    for (i = 0; g.rw[i]; i++) {
        char c = g.rw[i];

        flipped[i] = c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A')
                                          : (c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c);
    }
    flipped[i] = '\0';
    zero(&info, (uint32_t)sizeof info);
    id = aar_block_open(flipped, AAR_BLOCK_READ, &info);
    if (id < 0) {
        why_rc(&t, "block_open of the rw store's name in the other case", id);
    } else {
        conf_check(&t, name_eq_nocase(info.name, g.rw), "the record names another store");
        conf_check(&t, info.sector_count == g.rwi.sector_count, "the record has another sector_count");
        close_id(&t, id);
    }
    conf_buf_str(&t.note, "opened as ");
    conf_buf_str(&t.note, flipped);
    conf_end(&t);
}

/* ---- C-BLOCK.4: open modes and the record -------------------------------------------------------- */

static void test_open(void)
{
    static const uint32_t bad_modes[] = { 0u, AAR_BLOCK_WRITE, 4u, 7u, 0x80000001u };
    struct conf_test t;
    aar_block_info info;
    uint32_t i;
    int id;
    int id2;

    if (!need_rw(&t, "C-BLOCK.4"))
        return;
    for (i = 0; i < sizeof bad_modes / sizeof bad_modes[0]; i++) {
        id = aar_block_open(g.rw, bad_modes[i], 0);
        if (id != AAR_E_INVAL && conf_fail_first(&t)) {
            conf_buf_str(&t.why, "block_open with mode ");
            conf_buf_u64(&t.why, bad_modes[i]);
            conf_buf_str(&t.why, " returned ");
            conf_buf_i64(&t.why, id);
        }
        if (id >= 0)
            (void)aar_block_close(id);
    }
    zero(&info, (uint32_t)sizeof info);
    info.flags = 0xFFFFFFFFu;
    id = open_rw(&t, AAR_BLOCK_READ, &info);
    if (id >= 0) {
        conf_check(&t, name_eq_nocase(info.name, g.rw), "the record of a read open names another store");
        conf_check(&t, info.sector_count == g.rwi.sector_count && info.sector_size == g.rwi.sector_size &&
                           info.max_sectors == g.rwi.max_sectors,
                   "the record of a read open differs from the list record");
        conf_check(&t, (info.flags & AAR_BLOCKF_IN_USE) == 0u, "a read open reports AAR_BLOCKF_IN_USE");
        id2 = aar_block_open(g.rw, AAR_BLOCK_READ, 0);
        if (id2 < 0)
            why_rc(&t, "a second read open with info NULL", id2);
        else
            conf_check(&t, id2 != id, "two opens have the same id");
        close_id(&t, id2);
        close_id(&t, id);
    }
    zero(&info, (uint32_t)sizeof info);
    id = open_rw(&t, AAR_BLOCK_READ | AAR_BLOCK_WRITE, &info);
    if (id >= 0) {
        conf_check(&t, (info.flags & AAR_BLOCKF_IN_USE) != 0u,
                   "a write open does not report AAR_BLOCKF_IN_USE");
        conf_check(&t, (info.flags & AAR_BLOCKF_READONLY) == 0u, "a write open reports AAR_BLOCKF_READONLY");
        close_id(&t, id);
    }
    conf_buf_str(&t.note, "bad modes refused; read and write opens give the store's record");
    conf_end(&t);
}

/* ---- C-BLOCK.5: one writer ------------------------------------------------------------------ */

/* The flags of the store's record, or 0xFFFFFFFF when the list fails or lacks it. */
static uint32_t listed_flags(const char *name)
{
    aar_block_info *recs;
    uint32_t n;
    uint32_t k;
    uint32_t flags = 0xFFFFFFFFu;

    if (list_all(&recs, &n) != AAR_OK)
        return flags;
    k = find(recs, n, name);
    if (k != 0xFFFFFFFFu)
        flags = recs[k].flags;
    list_free(recs);
    return flags;
}

static void test_exclusive(void)
{
    struct conf_test t;
    int w;
    int r1;
    int r2;
    int rc;

    if (!need_rw(&t, "C-BLOCK.5"))
        return;
    w = open_rw(&t, AAR_BLOCK_READ | AAR_BLOCK_WRITE, 0);
    if (w >= 0) {
        rc = aar_block_open(g.rw, AAR_BLOCK_READ, 0);
        why_code(&t, "a read open while a writer has the store", rc, AAR_E_BUSY);
        if (rc >= 0)
            (void)aar_block_close(rc);
        rc = aar_block_open(g.rw, AAR_BLOCK_READ | AAR_BLOCK_WRITE, 0);
        why_code(&t, "a second write open", rc, AAR_E_BUSY);
        if (rc >= 0)
            (void)aar_block_close(rc);
        conf_check(&t, (listed_flags(g.rw) & AAR_BLOCKF_IN_USE) != 0u,
                   "block_list does not show AAR_BLOCKF_IN_USE while the store is open for writing");
        close_id(&t, w);
        conf_check(&t, (listed_flags(g.rw) & AAR_BLOCKF_IN_USE) == 0u,
                   "block_list shows AAR_BLOCKF_IN_USE after the writer closed");
    }
    r1 = open_rw(&t, AAR_BLOCK_READ, 0);
    r2 = open_rw(&t, AAR_BLOCK_READ, 0);
    if (r1 >= 0 && r2 >= 0) {
        rc = aar_block_open(g.rw, AAR_BLOCK_READ | AAR_BLOCK_WRITE, 0);
        why_code(&t, "a write open while readers have the store", rc, AAR_E_BUSY);
        if (rc >= 0)
            (void)aar_block_close(rc);
        conf_check(&t, (listed_flags(g.rw) & AAR_BLOCKF_IN_USE) == 0u,
                   "block_list shows AAR_BLOCKF_IN_USE with only readers");
    }
    close_id(&t, r1);
    close_id(&t, r2);
    conf_buf_str(&t.note, "a writer excludes every other open; readers share");
    conf_end(&t);
}

/* ---- C-BLOCK.6: read-only ---------------------------------------------------------------------- */

static void test_readonly(void)
{
    struct conf_test t;
    uint8_t *buf;
    int id;
    int rc;

    if (!need_rw(&t, "C-BLOCK.6"))
        return;
    if (!g.ro[0]) {
        /* The platform may have no read-only store: check what the rw store can show. */
        buf = sectors(1u, g.rwi.sector_size);
        id = buf ? aar_block_open(g.rw, AAR_BLOCK_READ, 0) : -1;
        if (!buf)
            conf_check(&t, 0, "no memory for a sector");
        else if (id < 0)
            why_rc(&t, "a read open of the rw store", id);
        else
            why_code(&t, "block_write on a read open of the rw store", aar_block_write(id, 0u, 1u, buf),
                     AAR_E_BADF);
        close_id(&t, id);
        if (buf)
            aar_free(buf);
        conf_buf_str(&t.note, "no read-only store named in BLOCK: AAR_E_ACCES not checked; a write on "
                              "a read open is AAR_E_BADF");
        conf_end(&t);
        return;
    }
    if (!g.ro_listed) {
        why_unlisted(&t, g.ro, g.ro_long);
        conf_end(&t);
        return;
    }
    conf_check(&t, (g.roi.flags & AAR_BLOCKF_READONLY) != 0u,
               "the ro store is not listed with AAR_BLOCKF_READONLY");
    rc = aar_block_open(g.ro, AAR_BLOCK_READ | AAR_BLOCK_WRITE, 0);
    why_code(&t, "a write open of the read-only store", rc, AAR_E_ACCES);
    if (rc >= 0)
        (void)aar_block_close(rc);
    buf = sectors(1u, g.roi.sector_size);
    if (!buf) {
        conf_check(&t, 0, "no memory for a sector");
        conf_end(&t);
        return;
    }
    id = aar_block_open(g.ro, AAR_BLOCK_READ, 0);
    if (id < 0) {
        why_rc(&t, "a read open of the read-only store", id);
    } else {
        rc = aar_block_read(id, 0u, 1u, buf);
        why_code(&t, "block_read of the read-only store", rc, AAR_OK);
        rc = aar_block_write(id, 0u, 1u, buf);
        why_code(&t, "block_write on a read open", rc, AAR_E_BADF);
        close_id(&t, id);
    }
    if (g.rw_listed && !(g.rwi.flags & AAR_BLOCKF_READONLY)) {
        id = aar_block_open(g.rw, AAR_BLOCK_READ, 0);
        if (id >= 0) {
            rc = aar_block_write(id, 0u, 1u, buf);
            why_code(&t, "block_write on a read open of the rw store", rc, AAR_E_BADF);
            close_id(&t, id);
        }
    }
    aar_free(buf);
    conf_buf_str(&t.note, "write open AAR_E_ACCES, reads work, writes on read opens AAR_E_BADF");
    conf_end(&t);
}

/* ---- C-BLOCK.7: bounds ------------------------------------------------------------------------- */

static void test_bounds(void)
{
    struct conf_test t;
    uint8_t *buf;
    uint64_t sc;
    uint32_t ticket;
    uint32_t k;
    int id;
    int rc;
    struct {
        uint64_t sector;
        uint32_t count;
        const char *what;
    } cases[6];

    if (!need_rw(&t, "C-BLOCK.7"))
        return;
    sc = g.rwi.sector_count;
    cases[0].sector = 0u;
    cases[0].count = 0u;
    cases[0].what = "count 0";
    cases[1].sector = 0u;
    cases[1].count = g.rwi.max_sectors + 1u;
    cases[1].what = "count max_sectors + 1";
    cases[2].sector = sc;
    cases[2].count = 1u;
    cases[2].what = "the sector after the last";
    cases[3].sector = sc - 1u;
    cases[3].count = 2u;
    cases[3].what = "two sectors from the last";
    cases[4].sector = ~(uint64_t)0;
    cases[4].count = 1u;
    cases[4].what = "sector 2^64-1";
    cases[5].sector = ~(uint64_t)0;
    cases[5].count = 2u;
    cases[5].what = "a range that wraps";
    buf = sectors(2u, g.rwi.sector_size);
    id = open_rw(&t, AAR_BLOCK_READ | AAR_BLOCK_WRITE, 0);
    if (buf && id >= 0) {
        for (k = 0; k < 6u; k++) {
            rc = aar_block_read(id, cases[k].sector, cases[k].count, buf);
            if (rc != AAR_E_INVAL && conf_fail_first(&t)) {
                conf_buf_str(&t.why, "block_read with ");
                conf_buf_str(&t.why, cases[k].what);
                conf_buf_str(&t.why, " returned ");
                conf_buf_i64(&t.why, rc);
            }
            rc = aar_block_write(id, cases[k].sector, cases[k].count, buf);
            if (rc != AAR_E_INVAL && conf_fail_first(&t)) {
                conf_buf_str(&t.why, "block_write with ");
                conf_buf_str(&t.why, cases[k].what);
                conf_buf_str(&t.why, " returned ");
                conf_buf_i64(&t.why, rc);
            }
            ticket = 0xA5A5A5A5u;
            rc = aar_block_read_async(id, cases[k].sector, cases[k].count, buf, &ticket);
            if ((rc != AAR_E_INVAL || ticket != 0xA5A5A5A5u) && conf_fail_first(&t)) {
                conf_buf_str(&t.why, "block_read_async with ");
                conf_buf_str(&t.why, cases[k].what);
                conf_buf_str(&t.why, " returned ");
                conf_buf_i64(&t.why, rc);
                conf_buf_str(&t.why, rc == AAR_E_INVAL ? " but wrote a ticket" : "");
            }
            if (rc == AAR_OK) {
                int32_t st;

                (void)collect(ticket, &st);
            }
            ticket = 0xA5A5A5A5u;
            rc = aar_block_write_async(id, cases[k].sector, cases[k].count, buf, &ticket);
            if ((rc != AAR_E_INVAL || ticket != 0xA5A5A5A5u) && conf_fail_first(&t)) {
                conf_buf_str(&t.why, "block_write_async with ");
                conf_buf_str(&t.why, cases[k].what);
                conf_buf_str(&t.why, " returned ");
                conf_buf_i64(&t.why, rc);
                conf_buf_str(&t.why, rc == AAR_E_INVAL ? " but wrote a ticket" : "");
            }
            if (rc == AAR_OK) {
                int32_t st;

                (void)collect(ticket, &st);
            }
        }
        rc = aar_block_read(id, sc - 1u, 1u, buf);
        why_code(&t, "block_read of the last sector", rc, AAR_OK);
    } else if (!buf) {
        conf_check(&t, 0, "no memory for two sectors");
    }
    close_id(&t, id);
    if (buf)
        aar_free(buf);
    conf_buf_str(&t.note, "count 0, too many sectors, past the end and wrapping ranges are AAR_E_INVAL");
    conf_end(&t);
}

/* ---- C-BLOCK.8: one sector and max_sectors -------------------------------------------------------- */

static void test_counts(void)
{
    struct conf_test t;
    uint32_t size;
    uint32_t most;
    uint8_t *buf;
    int id;
    int rc;

    if (!need_rw(&t, "C-BLOCK.8"))
        return;
    size = g.rwi.sector_size;
    most = g.rwi.max_sectors;
    if ((uint64_t)most > g.rwi.sector_count)
        most = (uint32_t)g.rwi.sector_count;
    buf = sectors(most, size);
    if (!buf) {
        conf_buf_str(&t.why, "no memory for max_sectors (");
        conf_buf_u64(&t.why, most);
        conf_buf_str(&t.why, ") sectors of the store");
        t.failed = 1;
        conf_end(&t);
        return;
    }
    id = open_rw(&t, AAR_BLOCK_READ | AAR_BLOCK_WRITE, 0);
    if (id >= 0) {
        fill(buf, 0u, most, size, 3u);
        rc = aar_block_write(id, 0u, most, buf);
        why_code(&t, "block_write of max_sectors", rc, AAR_OK);
        zero(buf, most * size);
        rc = aar_block_read(id, 0u, most, buf);
        why_code(&t, "block_read of max_sectors", rc, AAR_OK);
        if (rc == AAR_OK)
            why_differs(&t, "max_sectors read back", differs(buf, 0u, most, size, 3u));
        fill(buf, 1u, 1u, size, 4u);
        rc = aar_block_write(id, 1u, 1u, buf);
        why_code(&t, "block_write of one sector", rc, AAR_OK);
        zero(buf, size * 3u);
        rc = aar_block_read(id, 0u, 3u <= most ? 3u : most, buf);
        why_code(&t, "block_read of three sectors", rc, AAR_OK);
        if (rc == AAR_OK && most >= 3u) {
            why_differs(&t, "the sector before a one-sector write", differs(buf, 0u, 1u, size, 3u));
            why_differs(&t, "a one-sector write", differs(buf + size, 1u, 1u, size, 4u));
            why_differs(&t, "the sector after a one-sector write",
                        differs(buf + 2u * size, 2u, 1u, size, 3u));
        }
        close_id(&t, id);
    }
    aar_free(buf);
    conf_buf_str(&t.note, "1 and ");
    conf_buf_u64(&t.note, most);
    conf_buf_str(&t.note, " sectors in one call");
    conf_end(&t);
}

/* ---- C-BLOCK.9: bad ids ------------------------------------------------------------------------ */

static void test_badf(void)
{
    static const int ids[] = { -1, 9999, 0x7FFFFFFF };
    struct conf_test t;
    uint8_t buf[512];
    uint32_t ticket;
    uint32_t k;
    int id;
    int rc;

    conf_begin(&t, "C-BLOCK.9");
    zero(buf, (uint32_t)sizeof buf);
    for (k = 0; k < sizeof ids / sizeof ids[0]; k++) {
        why_code(&t, "block_read of a bad id", aar_block_read(ids[k], 0u, 1u, buf), AAR_E_BADF);
        why_code(&t, "block_write of a bad id", aar_block_write(ids[k], 0u, 1u, buf), AAR_E_BADF);
        why_code(&t, "block_flush of a bad id", aar_block_flush(ids[k]), AAR_E_BADF);
        why_code(&t, "block_close of a bad id", aar_block_close(ids[k]), AAR_E_BADF);
        ticket = 0xA5A5A5A5u;
        rc = aar_block_read_async(ids[k], 0u, 1u, buf, &ticket);
        why_code(&t, "block_read_async of a bad id", rc, AAR_E_BADF);
        conf_check(&t, ticket == 0xA5A5A5A5u, "a refused block_read_async wrote a ticket");
        rc = aar_block_write_async(ids[k], 0u, 1u, buf, &ticket);
        why_code(&t, "block_write_async of a bad id", rc, AAR_E_BADF);
        conf_check(&t, ticket == 0xA5A5A5A5u, "a refused block_write_async wrote a ticket");
    }
    if (!rw_missing() && g.rw_listed) {
        id = aar_block_open(g.rw, AAR_BLOCK_READ, 0);
        if (id >= 0) {
            close_id(&t, id);
            why_code(&t, "block_read of a closed id", aar_block_read(id, 0u, 1u, buf), AAR_E_BADF);
            why_code(&t, "block_close of a closed id", aar_block_close(id), AAR_E_BADF);
        } else {
            why_rc(&t, "block_open of the rw store", id);
        }
        conf_buf_str(&t.note, "bad and closed ids are AAR_E_BADF");
    } else {
        conf_buf_str(&t.note, "bad ids are AAR_E_BADF (no store for a closed id)");
    }
    conf_end(&t);
}

/* ---- C-BLOCK.10: round trip at both ends, any alignment -------------------------------------------- */

static void test_round_trip(void)
{
    struct conf_test t;
    uint32_t size;
    uint64_t last;
    uint8_t *buf;
    int id;
    int rc;

    if (!need_rw(&t, "C-BLOCK.10"))
        return;
    size = g.rwi.sector_size;
    last = g.rwi.sector_count - 1u;
    buf = sectors(2u, size);
    if (!buf) {
        conf_check(&t, 0, "no memory for two sectors");
        conf_end(&t);
        return;
    }
    id = open_rw(&t, AAR_BLOCK_READ | AAR_BLOCK_WRITE, 0);
    if (id >= 0) {
        /* Buffers one and three bytes off alignment. */
        fill(buf + 1, 0u, 1u, size, 5u);
        rc = aar_block_write(id, 0u, 1u, buf + 1);
        why_code(&t, "block_write of the first sector", rc, AAR_OK);
        fill(buf + 3, last, 1u, size, 6u);
        rc = aar_block_write(id, last, 1u, buf + 3);
        why_code(&t, "block_write of the last sector", rc, AAR_OK);
        zero(buf, 2u * size + 8u);
        rc = aar_block_read(id, 0u, 1u, buf + 3);
        why_code(&t, "block_read of the first sector", rc, AAR_OK);
        if (rc == AAR_OK)
            why_differs(&t, "the first sector", differs(buf + 3, 0u, 1u, size, 5u));
        zero(buf, 2u * size + 8u);
        rc = aar_block_read(id, last, 1u, buf + 1);
        why_code(&t, "block_read of the last sector", rc, AAR_OK);
        if (rc == AAR_OK)
            why_differs(&t, "the last sector", differs(buf + 1, last, 1u, size, 6u));
        close_id(&t, id);
    }
    aar_free(buf);
    conf_buf_str(&t.note, "sectors 0 and ");
    conf_buf_u64(&t.note, last);
    conf_buf_str(&t.note, " through misaligned buffers");
    conf_end(&t);
}

/* ---- C-BLOCK.11: flush and close ----------------------------------------------------------------- */

static void test_flush_close(void)
{
    struct conf_test t;
    uint8_t *buf;
    int id;
    int rid;
    int rc;

    if (!need_rw(&t, "C-BLOCK.11"))
        return;
    buf = sectors(1u, g.rwi.sector_size);
    if (!buf) {
        conf_check(&t, 0, "no memory for a sector");
        conf_end(&t);
        return;
    }
    id = open_rw(&t, AAR_BLOCK_READ | AAR_BLOCK_WRITE, 0);
    if (id >= 0) {
        rc = aar_block_flush(id);
        why_code(&t, "block_flush with nothing written", rc, AAR_OK);
        fill(buf, 2u, 1u, g.rwi.sector_size, 7u);
        rc = aar_block_write(id, 2u, 1u, buf);
        why_code(&t, "block_write", rc, AAR_OK);
        rc = aar_block_flush(id);
        why_code(&t, "block_flush after a write", rc, AAR_OK);
        rc = aar_block_close(id);
        why_code(&t, "block_close", rc, AAR_OK);
        why_code(&t, "a second block_close", aar_block_close(id), AAR_E_BADF);
        why_code(&t, "block_flush of the closed id", aar_block_flush(id), AAR_E_BADF);
    }
    rid = open_rw(&t, AAR_BLOCK_READ, 0);
    if (rid >= 0) {
        why_code(&t, "block_flush of a read open", aar_block_flush(rid), AAR_OK);
        close_id(&t, rid);
    }
    aar_free(buf);
    conf_buf_str(&t.note, "flush and close return AAR_OK; a closed id is AAR_E_BADF");
    conf_end(&t);
}

/* ---- C-BLOCK.12: asynchronous transfers ------------------------------------------------------------ */

static void test_async(void)
{
    struct conf_test t;
    uint32_t size;
    uint8_t *wbuf;
    uint8_t *rbuf;
    uint32_t ticket = 0;
    uint32_t other;
    int32_t status;
    int id;
    int rc;

    if (!need_rw(&t, "C-BLOCK.12"))
        return;
    size = g.rwi.sector_size;
    wbuf = sectors(2u, size);
    rbuf = sectors(2u, size);
    id = wbuf && rbuf ? open_rw(&t, AAR_BLOCK_READ | AAR_BLOCK_WRITE, 0) : -1;
    if (!wbuf || !rbuf)
        conf_check(&t, 0, "no memory for the buffers");
    if (id >= 0) {
        fill(wbuf + 1, 4u, 2u, size, 8u);
        rc = aar_block_write_async(id, 4u, 2u, wbuf + 1, &ticket);
        why_code(&t, "block_write_async", rc, AAR_OK);
        conf_check(&t, rc != AAR_OK || ticket != 0u, "block_write_async gave ticket 0");
        if (rc == AAR_OK) {
            other = 0xA5A5A5A5u;
            rc = aar_block_read_async(id, 4u, 1u, rbuf, &other);
            why_code(&t, "a second submission before the first ticket was collected", rc, AAR_E_BUSY);
            if (rc == AAR_OK)
                (void)collect(other, &status);
            else
                conf_check(&t, other == 0xA5A5A5A5u, "a refused second submission wrote a ticket");
            status = 1;
            rc = collect(ticket, &status);
            why_code(&t, "block_collect of the write", rc, AAR_OK);
            why_code(&t, "the write's status", (int)status, AAR_OK);
            why_code(&t, "a second block_collect of the ticket", aar_block_collect(ticket, &status),
                     AAR_E_STALE);
        }
        rc = aar_block_read_async(id, 4u, 2u, rbuf + 3, &ticket);
        why_code(&t, "block_read_async", rc, AAR_OK);
        if (rc == AAR_OK) {
            status = 1;
            rc = collect(ticket, &status);
            why_code(&t, "block_collect of the read", rc, AAR_OK);
            why_code(&t, "the read's status", (int)status, AAR_OK);
            if (rc == AAR_OK && status == AAR_OK)
                why_differs(&t, "the asynchronous read", differs(rbuf + 3, 4u, 2u, size, 8u));
        }
        why_code(&t, "block_collect of ticket 0", aar_block_collect(0u, &status), AAR_E_STALE);
        why_code(&t, "block_collect of a ticket never given", aar_block_collect(0x7EADBEEFu, &status),
                 AAR_E_STALE);
        /* Closing with a ticket pending waits for it; the ticket stays collectable. */
        fill(wbuf, 6u, 1u, size, 9u);
        rc = aar_block_write_async(id, 6u, 1u, wbuf, &ticket);
        why_code(&t, "block_write_async before a close", rc, AAR_OK);
        why_code(&t, "block_close with a ticket pending", aar_block_close(id), AAR_OK);
        id = -1;
        if (rc == AAR_OK) {
            status = 1;
            rc = aar_block_collect(ticket, &status);
            why_code(&t, "block_collect after the close", rc, AAR_OK);
            why_code(&t, "the status of the write closed over", (int)status, AAR_OK);
        }
        id = open_rw(&t, AAR_BLOCK_READ, 0);
        if (id >= 0) {
            zero(rbuf, size);
            rc = aar_block_read(id, 6u, 1u, rbuf);
            if (rc == AAR_OK)
                why_differs(&t, "the write closed over", differs(rbuf, 6u, 1u, size, 9u));
            close_id(&t, id);
        }
    }
    if (wbuf)
        aar_free(wbuf);
    if (rbuf)
        aar_free(rbuf);
    conf_buf_str(&t.note, "one ticket at a time, collect consumes it, then AAR_E_STALE");
    conf_end(&t);
}

/* ---- C-BLOCK.13: data persists across close and open ------------------------------------------------ */

static void test_persist(void)
{
    struct conf_test t;
    uint32_t size;
    uint64_t at;
    uint8_t *buf;
    int id;
    int rc;

    if (!need_rw(&t, "C-BLOCK.13"))
        return;
    size = g.rwi.sector_size;
    at = g.rwi.sector_count / 2u;
    buf = sectors(1u, size);
    if (!buf) {
        conf_check(&t, 0, "no memory for a sector");
        conf_end(&t);
        return;
    }
    id = open_rw(&t, AAR_BLOCK_READ | AAR_BLOCK_WRITE, 0);
    if (id >= 0) {
        fill(buf, at, 1u, size, 10u);
        rc = aar_block_write(id, at, 1u, buf);
        why_code(&t, "block_write", rc, AAR_OK);
        close_id(&t, id);
    }
    id = open_rw(&t, AAR_BLOCK_READ, 0);
    if (id >= 0) {
        zero(buf, size);
        rc = aar_block_read(id, at, 1u, buf);
        why_code(&t, "block_read after reopening", rc, AAR_OK);
        if (rc == AAR_OK)
            why_differs(&t, "the sector after close and open", differs(buf, at, 1u, size, 10u));
        close_id(&t, id);
    }
    aar_free(buf);
    conf_buf_str(&t.note, "sector ");
    conf_buf_u64(&t.note, at);
    conf_buf_str(&t.note, " kept its data across close and open");
    conf_end(&t);
}

/* ---- C-BLOCK.14: the open limit ---------------------------------------------------------------------- */

static void test_open_limit(void)
{
    struct conf_test t;
    int ids[64];
    uint32_t n = 0;
    uint32_t i;
    int rc = AAR_OK;

    if (!need_rw(&t, "C-BLOCK.14"))
        return;
    while (n < 64u) {
        rc = aar_block_open(g.rw, AAR_BLOCK_READ, 0);
        if (rc < 0)
            break;
        ids[n++] = rc;
    }
    if (n < AAR_MIN_BLOCK_OPEN && conf_fail_first(&t)) {
        conf_buf_str(&t.why, "only ");
        conf_buf_u64(&t.why, n);
        conf_buf_str(&t.why, " opens at once, then ");
        conf_buf_i64(&t.why, rc);
    }
    if (n < 64u)
        why_code(&t, "the open beyond the limit", rc, AAR_E_NOMEM);
    for (i = 0; i < n; i++)
        close_id(&t, ids[i]);
    rc = aar_block_open(g.rw, AAR_BLOCK_READ, 0);
    if (rc < 0)
        why_rc(&t, "block_open after closing them", rc);
    else
        close_id(&t, rc);
    conf_buf_u64(&t.note, n);
    conf_buf_str(&t.note, n < 64u ? " opens at once, then AAR_E_NOMEM" : " opens at once (the test stops there)");
    conf_end(&t);
}

/* ---- Variants of the runner ------------------------------------------------------------------------ */

static int persist(int write, uint32_t seed)
{
    aar_block_info info;
    uint8_t *buf;
    uint64_t last;
    int id;
    int rc;

    if (!write && (listed_flags(g.rw) & AAR_BLOCKF_IN_USE) != 0u)
        return CONF_BLOCK_IN_USE;
    zero(&info, (uint32_t)sizeof info);
    id = aar_block_open(g.rw, AAR_BLOCK_READ | AAR_BLOCK_WRITE, &info);
    if (id < 0)
        return CONF_BLOCK_OPEN;
    last = info.sector_count - 1u;
    buf = sectors(1u, info.sector_size);
    if (!buf)
        return CONF_BLOCK_NOMEM;
    if (write) {
        fill(buf, 0u, 1u, info.sector_size, seed);
        rc = aar_block_write(id, 0u, 1u, buf);
        fill(buf, last, 1u, info.sector_size, seed);
        if (rc == AAR_OK)
            rc = aar_block_write(id, last, 1u, buf);
        /* No flush, no close: the exit must do both. */
        return rc == AAR_OK ? CONF_BLOCK_OK : CONF_BLOCK_IO;
    }
    rc = aar_block_read(id, 0u, 1u, buf);
    if (rc != AAR_OK)
        return CONF_BLOCK_IO;
    if (differs(buf, 0u, 1u, info.sector_size, seed) >= 0)
        return CONF_BLOCK_DIFFERS;
    rc = aar_block_read(id, last, 1u, buf);
    if (rc != AAR_OK)
        return CONF_BLOCK_IO;
    if (differs(buf, last, 1u, info.sector_size, seed) >= 0)
        return CONF_BLOCK_DIFFERS;
    (void)aar_block_close(id);
    aar_free(buf);
    return CONF_BLOCK_OK;
}

/* ---- main ------------------------------------------------------------------------------------------- */

/* The value of argument `name` into dst. A value of more than 63 bytes sets *too_long and
 * leaves a placeholder, so that the rows fail and say why instead of using a cut name. */
static void read_store(int argc, char **argv, const char *name, char *dst, int *too_long)
{
    const char *v = conf_arg(argc, argv, name);
    uint32_t n = 0;

    dst[0] = '\0';
    *too_long = 0;
    if (!v)
        return;
    while (v[n])
        n++;
    if (n > AAR_BLOCK_NAME_MAX) {
        *too_long = 1;
        dst[0] = '?';
        dst[1] = '\0';
        return;
    }
    for (n = 0; v[n]; n++)
        dst[n] = v[n];
    dst[n] = '\0';
}

/* conf:block=<rw> and conf:block-ro=<ro> into g.rw and g.ro: two arguments, so that each
 * stays within AAR_MIN_ARG_BYTES. */
static void read_stores(int argc, char **argv)
{
    read_store(argc, argv, "conf:block", g.rw, &g.rw_long);
    read_store(argc, argv, "conf:block-ro", g.ro, &g.ro_long);
}

static void find_stores(void)
{
    aar_block_info *recs;
    uint32_t n;
    uint32_t k;

    g.list_rc = list_all(&recs, &n);
    if (g.list_rc != AAR_OK)
        return;
    if (g.rw[0] && !g.rw_long && (k = find(recs, n, g.rw)) != 0xFFFFFFFFu) {
        g.rwi = recs[k];
        g.rw_listed = 1;
    }
    if (g.ro[0] && !g.ro_long && (k = find(recs, n, g.ro)) != 0xFFFFFFFFu) {
        g.roi = recs[k];
        g.ro_listed = 1;
    }
    list_free(recs);
}

static const struct {
    const char *id;
    void (*fn)(void);
} tests[] = {
    {"C-BLOCK.1", test_list},
    {"C-BLOCK.2", test_names},
    {"C-BLOCK.3", test_case},
    {"C-BLOCK.4", test_open},
    {"C-BLOCK.5", test_exclusive},
    {"C-BLOCK.6", test_readonly},
    {"C-BLOCK.7", test_bounds},
    {"C-BLOCK.8", test_counts},
    {"C-BLOCK.9", test_badf},
    {"C-BLOCK.10", test_round_trip},
    {"C-BLOCK.11", test_flush_close},
    {"C-BLOCK.12", test_async},
    {"C-BLOCK.13", test_persist},
    {"C-BLOCK.14", test_open_limit},
};

int aar_main(int argc, char **argv)
{
    aar_info info = { .size = sizeof info };
    const char *variant = conf_arg(argc, argv, "conf:variant");
    int have_info = aar_get_info(&info) == AAR_OK;
    int have_group = have_info && (info.groups & AAR_GROUP_BLOCK) != 0u;
    uint32_t seed = 0;
    uint32_t i;

    g.have_peer = conf_have_peer(argc, argv);
    read_stores(argc, argv);
    if (have_group)
        find_stores();
    if (variant && !cmio_streq(variant, CONF_BLOCK_VARIANT_MAIN)) {
        int persist_write = cmio_streq(variant, CONF_BLOCK_VARIANT_PERSIST_WRITE);

        if (!persist_write && !cmio_streq(variant, CONF_BLOCK_VARIANT_PERSIST_READ))
            return CONF_BLOCK_BAD_VARIANT;
        if (!have_group)
            return CONF_BLOCK_NO_GROUP;
        if (!g.rw[0] || !conf_arg_u32(argc, argv, "conf:seed", &seed))
            return CONF_BLOCK_NO_STORE;
        return persist(persist_write, seed);
    }
    for (i = 0; i < sizeof tests / sizeof tests[0]; i++) {
        if (!have_info)
            conf_fail(tests[i].id, "aar_get_info failed");
        else if (!have_group)
            conf_skip(tests[i].id, "host: AAR_GROUP_BLOCK is not declared");
        else
            tests[i].fn();
    }
    return conf_finish("C-BLOCK");
}
