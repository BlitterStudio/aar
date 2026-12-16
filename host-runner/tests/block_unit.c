/*
 * Unit checks for the block group of the host runner. Includes block.c
 * directly and serves stores from block_unit.dir in the working directory,
 * which it creates and removes.
 *
 * SPDX-License-Identifier: MIT
 */
#include "../src/block.c"

#include <stdio.h>
#include <stdlib.h>

#ifdef _WIN32
#include <direct.h>
#include <io.h>
#include <sys/stat.h>
#define make_dir(p) _mkdir(p)
#define make_readonly(p) _chmod((p), _S_IREAD)
#define make_writable(p) _chmod((p), _S_IREAD | _S_IWRITE)
#else
#include <sys/wait.h>
#define make_dir(p) mkdir((p), 0700)
#define make_readonly(p) chmod((p), 0444)
#define make_writable(p) chmod((p), 0644)
#endif

#define DIR_NAME "block_unit.dir"

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            fprintf(stderr, "block_unit: %s:%d: %s\n", __FILE__, __LINE__,   \
                    #cond);                                                  \
            exit(1);                                                         \
        }                                                                    \
    } while (0)

#define CHECK_RC(call, want)                                                 \
    do {                                                                     \
        int rc_ = (call);                                                    \
        if (rc_ != (want)) {                                                 \
            fprintf(stderr, "block_unit: %s:%d: %s = %d, want %d\n",         \
                    __FILE__, __LINE__, #call, rc_, (int)(want));            \
            exit(1);                                                         \
        }                                                                    \
    } while (0)

#define LONG63 "abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyzabcdefghijk"
#define LONG64 LONG63 "l"

static aar_api api;
static uint8_t big[(HOST_BLOCK_MAX_SECTORS + 1u) * HOST_BLOCK_SECTOR + 1u];
static uint8_t back[(HOST_BLOCK_MAX_SECTORS + 1u) * HOST_BLOCK_SECTOR];

static const char *const files[] = {
    "Disk.img", "ro.img", "odd.img", "empty.img", ".hidden.img",
    "bad name.img", LONG64, "A.img", "B.img",
#ifndef _WIN32
    /* Case twins, only where the file system tells them apart. In byte order
     * B.img falls between A.img and a.img. */
    "disk.img", "a.img",
#endif
};

static void path_of(const char *name, char *out, size_t n)
{
    snprintf(out, n, DIR_NAME "/%s", name);
}

static void make_file(const char *name, uint32_t bytes)
{
    char path[256];
    FILE *fp;
    uint32_t i;

    path_of(name, path, sizeof path);
    fp = fopen(path, "wb");
    CHECK(fp != 0);
    for (i = 0; i < bytes; i++)
        fputc(0, fp);
    CHECK(fclose(fp) == 0);
}

static void cleanup(void)
{
    char path[256];
    size_t i;

    path_of("ro.img", path, sizeof path);
    make_writable(path);
    for (i = 0; i < sizeof files / sizeof files[0]; i++) {
        path_of(files[i], path, sizeof path);
        remove(path);
    }
    path_of("sub.img", path, sizeof path);
    rmdir(path);
    rmdir(DIR_NAME);
}

static void setup(void)
{
    char path[256];

    cleanup();
    CHECK(make_dir(DIR_NAME) == 0);
    make_file("Disk.img", 512u * HOST_BLOCK_SECTOR);
    make_file("ro.img", 8u * HOST_BLOCK_SECTOR);
    make_file("odd.img", 700u);
    make_file("empty.img", 0u);
    make_file(".hidden.img", HOST_BLOCK_SECTOR);
    make_file("bad name.img", HOST_BLOCK_SECTOR);
    make_file(LONG64, HOST_BLOCK_SECTOR);
    make_file("A.img", HOST_BLOCK_SECTOR);
    make_file("B.img", HOST_BLOCK_SECTOR);
#ifndef _WIN32
    make_file("disk.img", 2u * HOST_BLOCK_SECTOR);
    make_file("a.img", 2u * HOST_BLOCK_SECTOR);
#endif
    path_of("sub.img", path, sizeof path);
    CHECK(make_dir(path) == 0);
    path_of("ro.img", path, sizeof path);
    CHECK(make_readonly(path) == 0);
}

static const aar_block_info *find(const aar_block_info *list, uint32_t n,
                                  const char *name)
{
    uint32_t i;

    for (i = 0; i < n; i++)
        if (strcmp(list[i].name, name) == 0)
            return &list[i];
    return 0;
}

static void test_list(void)
{
    aar_block_info out[8];
    const aar_block_info *d;
    const aar_block_info *r;
    const aar_block_info *a;
    aar_block_info info;
    uint32_t n = 99u;
    uint32_t i, j;

    CHECK_RC(api.block_list(out, 8u, 0), AAR_E_INVAL);
    CHECK_RC(api.block_list(0, 1u, &n), AAR_E_INVAL);
    CHECK_RC(api.block_list(0, 0u, &n), AAR_E_NOSPC);
    CHECK(n == 4u);
    n = 0u;
    memset(out, 0xaa, sizeof out);
    CHECK_RC(api.block_list(out, 1u, &n), AAR_E_NOSPC);
    CHECK(n == 4u && out[1].sector_size == 0xaaaaaaaau);
    memset(out, 0xaa, sizeof out);
    CHECK_RC(api.block_list(out, 8u, &n), AAR_OK);
    CHECK(n == 4u);
    d = find(out, n, "Disk.img");
    r = find(out, n, "ro.img");
    a = find(out, n, "A.img");
    CHECK(d && r && a && find(out, n, "B.img"));
    /* No two listed names are case twins, and open picks the listed one. */
    for (i = 0; i < n; i++)
        for (j = i + 1u; j < n; j++)
            CHECK(!same_name(out[i].name, out[j].name));
    CHECK(a->sector_count == 1u);
    i = (uint32_t)api.block_open("a.img", AAR_BLOCK_READ, &info);
    CHECK((int)i >= 0 && strcmp(info.name, "A.img") == 0 && info.sector_count == 1u);
    CHECK_RC(api.block_close((int)i), AAR_OK);
    CHECK(d->sector_count == 512u && d->sector_size == 512u && d->flags == 0u &&
          d->max_sectors >= AAR_MIN_BLOCK_SECTORS);
    CHECK(r->sector_count == 8u && r->flags == AAR_BLOCKF_READONLY);
    for (i = 0; i < 3u; i++)
        CHECK(d->reserved[i] == 0u && r->reserved[i] == 0u);
    /* The order stays while nothing changes. */
    {
        aar_block_info again[8];
        CHECK_RC(api.block_list(again, 8u, &n), AAR_OK);
        CHECK(strcmp(again[0].name, out[0].name) == 0 &&
              strcmp(again[1].name, out[1].name) == 0);
    }
}

static void test_names_and_modes(void)
{
    CHECK_RC(api.block_open(0, AAR_BLOCK_READ, 0), AAR_E_INVAL);
    CHECK_RC(api.block_open("", AAR_BLOCK_READ, 0), AAR_E_INVAL);
    CHECK_RC(api.block_open(".hidden.img", AAR_BLOCK_READ, 0), AAR_E_INVAL);
    CHECK_RC(api.block_open("bad name.img", AAR_BLOCK_READ, 0), AAR_E_INVAL);
    CHECK_RC(api.block_open("sub/x.img", AAR_BLOCK_READ, 0), AAR_E_INVAL);
    CHECK_RC(api.block_open("..", AAR_BLOCK_READ, 0), AAR_E_INVAL);
    CHECK_RC(api.block_open(LONG64, AAR_BLOCK_READ, 0), AAR_E_INVAL);
    CHECK_RC(api.block_open(LONG63, AAR_BLOCK_READ, 0), AAR_E_NOENT);
    CHECK_RC(api.block_open("missing.img", AAR_BLOCK_READ, 0), AAR_E_NOENT);
    /* Files that are not stores. */
    CHECK_RC(api.block_open("odd.img", AAR_BLOCK_READ, 0), AAR_E_NOENT);
    CHECK_RC(api.block_open("empty.img", AAR_BLOCK_READ, 0), AAR_E_NOENT);
    CHECK_RC(api.block_open("sub.img", AAR_BLOCK_READ, 0), AAR_E_NOENT);
    CHECK_RC(api.block_open("Disk.img", 0u, 0), AAR_E_INVAL);
    CHECK_RC(api.block_open("Disk.img", AAR_BLOCK_WRITE, 0), AAR_E_INVAL);
    CHECK_RC(api.block_open("Disk.img", 4u, 0), AAR_E_INVAL);
    CHECK_RC(api.block_open("Disk.img", AAR_BLOCK_READ | AAR_BLOCK_WRITE | 4u, 0),
             AAR_E_INVAL);
}

static void test_exclusive_and_readonly(void)
{
    aar_block_info info;
    aar_block_info out[8];
    uint32_t n = 0;
    int w, r1, r2, ro;
    int ids[HOST_BLOCK_OPEN + 1];
    int count = 0;
    int i;

    memset(&info, 0xaa, sizeof info);
    w = api.block_open("DISK.IMG", AAR_BLOCK_READ | AAR_BLOCK_WRITE, &info);
    CHECK(w >= 0);
    CHECK(strcmp(info.name, "Disk.img") == 0 && info.sector_count == 512u &&
          info.flags == AAR_BLOCKF_IN_USE);
    CHECK_RC(api.block_list(out, 8u, &n), AAR_OK);
    CHECK(find(out, n, "Disk.img")->flags == AAR_BLOCKF_IN_USE);
    CHECK(find(out, n, "ro.img")->flags == AAR_BLOCKF_READONLY);
    CHECK_RC(api.block_open("disk.img", AAR_BLOCK_READ, 0), AAR_E_BUSY);
    CHECK_RC(api.block_open("Disk.img", AAR_BLOCK_READ | AAR_BLOCK_WRITE, 0),
             AAR_E_BUSY);
    CHECK_RC(api.block_open("ro.img", AAR_BLOCK_READ | AAR_BLOCK_WRITE, 0),
             AAR_E_ACCES);
    ro = api.block_open("RO.img", AAR_BLOCK_READ, &info);
    CHECK(ro >= 0 && ro != w);
    CHECK(info.flags == AAR_BLOCKF_READONLY && strcmp(info.name, "ro.img") == 0);
    CHECK_RC(api.block_write(ro, 0u, 1u, big), AAR_E_BADF);
    CHECK_RC(api.block_close(ro), AAR_OK);
    CHECK_RC(api.block_close(w), AAR_OK);
    CHECK_RC(api.block_close(w), AAR_E_BADF);

    /* Readers share; a writer waits for all of them. */
    r1 = api.block_open("Disk.img", AAR_BLOCK_READ, &info);
    r2 = api.block_open("Disk.img", AAR_BLOCK_READ, 0);
    CHECK(r1 >= 0 && r2 >= 0 && r1 != r2 && info.flags == 0u);
    CHECK_RC(api.block_list(out, 8u, &n), AAR_OK);
    CHECK(find(out, n, "Disk.img")->flags == 0u);
    CHECK_RC(api.block_open("Disk.img", AAR_BLOCK_READ | AAR_BLOCK_WRITE, 0),
             AAR_E_BUSY);
    CHECK_RC(api.block_close(r1), AAR_OK);
    CHECK_RC(api.block_open("Disk.img", AAR_BLOCK_READ | AAR_BLOCK_WRITE, 0),
             AAR_E_BUSY);
    CHECK_RC(api.block_close(r2), AAR_OK);

    /* The open limit. */
    for (;;) {
        int id = api.block_open("Disk.img", AAR_BLOCK_READ, 0);
        if (id < 0) {
            CHECK_RC(id, AAR_E_NOMEM);
            break;
        }
        CHECK(count <= HOST_BLOCK_OPEN);
        ids[count++] = id;
    }
    CHECK(count == HOST_BLOCK_OPEN && count >= (int)AAR_MIN_BLOCK_OPEN);
    for (i = 0; i < count; i++)
        CHECK_RC(api.block_close(ids[i]), AAR_OK);
}

static void test_transfers(void)
{
    char path[256];
    FILE *fp;
    uint32_t i;
    int id;
    int rd;

    id = api.block_open("Disk.img", AAR_BLOCK_READ | AAR_BLOCK_WRITE, 0);
    CHECK(id >= 0);
    /* Bounds and ids. */
    CHECK_RC(api.block_read(id, 0u, 0u, back), AAR_E_INVAL);
    CHECK_RC(api.block_read(id, 0u, HOST_BLOCK_MAX_SECTORS + 1u, back), AAR_E_INVAL);
    CHECK_RC(api.block_read(id, 512u, 1u, back), AAR_E_INVAL);
    CHECK_RC(api.block_read(id, 511u, 2u, back), AAR_E_INVAL);
    CHECK_RC(api.block_read(id, UINT64_MAX, 2u, back), AAR_E_INVAL);
    CHECK_RC(api.block_write(id, UINT64_MAX - 1u, 2u, big), AAR_E_INVAL);
    CHECK_RC(api.block_read(id, 0u, 1u, 0), AAR_E_INVAL);
    CHECK_RC(api.block_write(id, 0u, 1u, 0), AAR_E_INVAL);
    CHECK_RC(api.block_read(-1, 0u, 1u, back), AAR_E_BADF);
    CHECK_RC(api.block_read(HOST_BLOCK_OPEN, 0u, 1u, back), AAR_E_BADF);
    CHECK_RC(api.block_flush(-1), AAR_E_BADF);
    CHECK_RC(api.block_close(99), AAR_E_BADF);

    /* buf has no alignment rule: write from an odd address. */
    for (i = 0; i < sizeof big; i++)
        big[i] = (uint8_t)(i * 7u + 3u);
    CHECK_RC(api.block_write(id, 10u, HOST_BLOCK_MAX_SECTORS, big + 1), AAR_OK);
    CHECK_RC(api.block_write(id, 511u, 1u, big + 1), AAR_OK);
    CHECK_RC(api.block_flush(id), AAR_OK);
    CHECK_RC(api.block_close(id), AAR_OK);

    rd = api.block_open("Disk.img", AAR_BLOCK_READ, 0);
    CHECK(rd >= 0);
    CHECK_RC(api.block_write(rd, 0u, 1u, big), AAR_E_BADF);
    CHECK_RC(api.block_flush(rd), AAR_OK);
    memset(back, 0, sizeof back);
    CHECK_RC(api.block_read(rd, 10u, HOST_BLOCK_MAX_SECTORS, back), AAR_OK);
    CHECK(memcmp(back, big + 1, HOST_BLOCK_MAX_SECTORS * HOST_BLOCK_SECTOR) == 0);
    CHECK_RC(api.block_read(rd, 9u, 1u, back), AAR_OK);
    for (i = 0; i < HOST_BLOCK_SECTOR; i++)
        CHECK(back[i] == 0u);
    CHECK_RC(api.block_close(rd), AAR_OK);

    /* The bytes are in the file at sector * 512. */
    path_of("Disk.img", path, sizeof path);
    fp = fopen(path, "rb");
    CHECK(fp != 0);
    CHECK(fseek(fp, 511L * HOST_BLOCK_SECTOR, SEEK_SET) == 0);
    CHECK(fread(back, 1, HOST_BLOCK_SECTOR, fp) == HOST_BLOCK_SECTOR);
    fclose(fp);
    CHECK(memcmp(back, big + 1, HOST_BLOCK_SECTOR) == 0);
}

static void test_tickets(void)
{
    uint32_t t1 = 0, t2 = 0, t3 = 0;
    int32_t st = 99;
    int id, rd;

    id = api.block_open("Disk.img", AAR_BLOCK_READ | AAR_BLOCK_WRITE, 0);
    CHECK(id >= 0);
    rd = api.block_open("ro.img", AAR_BLOCK_READ, 0);
    CHECK(rd >= 0);
    /* Checked like the sync calls; an error takes no ticket. */
    CHECK_RC(api.block_read_async(id, 512u, 1u, back, &t1), AAR_E_INVAL);
    CHECK_RC(api.block_read_async(id, 0u, 0u, back, &t1), AAR_E_INVAL);
    CHECK_RC(api.block_read_async(-1, 0u, 1u, back, &t1), AAR_E_BADF);
    CHECK_RC(api.block_write_async(rd, 0u, 1u, big, &t1), AAR_E_BADF);
    CHECK_RC(api.block_read_async(id, 0u, 1u, back, 0), AAR_E_INVAL);
    CHECK(t1 == 0u);
    CHECK_RC(api.block_collect(0u, &st), AAR_E_STALE);
    CHECK_RC(api.block_collect(1u, &st), AAR_E_STALE);

    big[0] = 0x42u;
    CHECK_RC(api.block_write_async(id, 3u, 1u, big, &t1), AAR_OK);
    CHECK(t1 != 0u);
    /* Pending until collected, though the transfer is done. */
    CHECK_RC(api.block_read_async(id, 3u, 1u, back, &t2), AAR_E_BUSY);
    CHECK_RC(api.block_write_async(id, 3u, 1u, big, &t2), AAR_E_BUSY);
    CHECK(t2 == 0u);
    CHECK_RC(api.block_collect(t1 + 1u, &st), AAR_E_STALE);
    CHECK_RC(api.block_collect(t1, 0), AAR_E_INVAL);
    CHECK_RC(api.block_collect(t1, &st), AAR_OK);
    CHECK(st == AAR_OK);
    CHECK_RC(api.block_collect(t1, &st), AAR_E_STALE);

    memset(back, 0, HOST_BLOCK_SECTOR);
    CHECK_RC(api.block_read_async(id, 3u, 1u, back, &t2), AAR_OK);
    CHECK(t2 != 0u && t2 != t1);
    /* Closing keeps the ticket collectable. */
    CHECK_RC(api.block_close(id), AAR_OK);
    st = 99;
    CHECK_RC(api.block_collect(t2, &st), AAR_OK);
    CHECK(st == AAR_OK && back[0] == 0x42u);
    CHECK_RC(api.block_read_async(rd, 7u, 1u, back, &t3), AAR_OK);
    CHECK(t3 != 0u && t3 != t2);
    CHECK_RC(api.block_collect(t3, &st), AAR_OK);
    CHECK(st == AAR_OK);
    CHECK_RC(api.block_close(rd), AAR_OK);
}

#ifndef _WIN32
/* A second process (another runner on the same directory) holds Disk.img
 * with mode until told to let go. Returns its pid; *child_fd tells it. */
static pid_t hold_elsewhere(uint32_t mode, int *child_fd)
{
    int to_child[2];
    int to_parent[2];
    pid_t pid;
    char c = 0;

    CHECK(pipe(to_child) == 0 && pipe(to_parent) == 0);
    pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        int id;

        /* Only the parent's end may stay open, or the read never ends. */
        close(to_child[1]);
        close(to_parent[0]);
        id = api.block_open("Disk.img", mode, 0);
        c = id >= 0 ? 'y' : 'n';
        if (write(to_parent[1], &c, 1) != 1 || read(to_child[0], &c, 1) < 0)
            _exit(2);
        _exit(id >= 0 ? 0 : 1);
    }
    close(to_child[0]);
    close(to_parent[1]);
    CHECK(read(to_parent[0], &c, 1) == 1 && c == 'y');
    close(to_parent[0]);
    *child_fd = to_child[1];
    return pid;
}

static void let_go(pid_t pid, int child_fd)
{
    int status = 0;

    close(child_fd);
    CHECK(waitpid(pid, &status, 0) == pid);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

/* Exclusivity holds across processes, and block_list sees their writer. */
static void test_other_process(void)
{
    aar_block_info out[8];
    uint32_t n = 0;
    pid_t pid;
    int fd;
    int id;

    pid = hold_elsewhere(AAR_BLOCK_READ | AAR_BLOCK_WRITE, &fd);
    CHECK_RC(api.block_open("Disk.img", AAR_BLOCK_READ | AAR_BLOCK_WRITE, 0),
             AAR_E_BUSY);
    CHECK_RC(api.block_open("Disk.img", AAR_BLOCK_READ, 0), AAR_E_BUSY);
    CHECK_RC(api.block_list(out, 8u, &n), AAR_OK);
    CHECK(find(out, n, "Disk.img")->flags == AAR_BLOCKF_IN_USE);
    CHECK(find(out, n, "A.img")->flags == 0u);
    let_go(pid, fd);
    CHECK_RC(api.block_list(out, 8u, &n), AAR_OK);
    CHECK(find(out, n, "Disk.img")->flags == 0u);

    pid = hold_elsewhere(AAR_BLOCK_READ, &fd);
    CHECK_RC(api.block_open("Disk.img", AAR_BLOCK_READ | AAR_BLOCK_WRITE, 0),
             AAR_E_BUSY);
    id = api.block_open("Disk.img", AAR_BLOCK_READ, 0);
    CHECK(id >= 0);
    CHECK_RC(api.block_list(out, 8u, &n), AAR_OK);
    CHECK(find(out, n, "Disk.img")->flags == 0u);
    CHECK_RC(api.block_close(id), AAR_OK);
    let_go(pid, fd);

    id = api.block_open("Disk.img", AAR_BLOCK_READ | AAR_BLOCK_WRITE, 0);
    CHECK(id >= 0);
    CHECK_RC(api.block_close(id), AAR_OK);
}
#endif

#ifdef __linux__
/* Simulate a filesystem without flock support; other tests use real locks. */
static int lock_unsupported;

int __real_flock(int fd, int operation);

int __wrap_flock(int fd, int operation)
{
    if (lock_unsupported) {
        errno = EOPNOTSUPP;
        return -1;
    }
    return __real_flock(fd, operation);
}

static void test_lock_unsupported(void)
{
    lock_unsupported = 1;
    CHECK_RC(api.block_open("Disk.img", AAR_BLOCK_READ, 0), AAR_E_IO);
    CHECK_RC(api.block_open("Disk.img", AAR_BLOCK_READ | AAR_BLOCK_WRITE, 0),
             AAR_E_IO);
    lock_unsupported = 0;
}
#endif

/* The end of the run closes what the app left open, and a missing directory
 * is refused at start. */
static void test_lifetime(void)
{
    int id = api.block_open("Disk.img", AAR_BLOCK_READ | AAR_BLOCK_WRITE, 0);

    CHECK(id >= 0);
    host_block_shutdown();
    CHECK_RC(api.block_flush(id), AAR_E_BADF);
    id = api.block_open("Disk.img", AAR_BLOCK_READ | AAR_BLOCK_WRITE, 0);
    CHECK(id >= 0);
    host_block_shutdown();
    CHECK(host_block_init(DIR_NAME "/no-such-dir") == -1);
    CHECK(!host_block_available());
    CHECK(host_block_init(0) == 0);
    CHECK(!host_block_available());
}

int main(void)
{
    setup();
    CHECK(host_block_init(DIR_NAME) == 0);
    CHECK(host_block_available());
    memset(&api, 0, sizeof api);
    host_block_bind(&api);
    CHECK(api.block_list && api.block_open && api.block_close &&
          api.block_read && api.block_write && api.block_flush &&
          api.block_read_async && api.block_write_async && api.block_collect);
    test_list();
    test_names_and_modes();
    test_exclusive_and_readonly();
    test_transfers();
    test_tickets();
#ifndef _WIN32
    test_other_process();
#endif
#ifdef __linux__
    test_lock_unsupported();
#endif
    test_lifetime();
    cleanup();
    puts("block_unit: ok");
    return 0;
}
