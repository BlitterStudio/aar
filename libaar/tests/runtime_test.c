/*
 * libaar libc-flavour test app, run by runtime_test.sh under tests/loader.c.
 * Checks the entry contract (argc, argv, table), .preinit_array and
 * .init_array (priorities too), newlib over libaar layer 2 (printf, malloc
 * across heap grow and shrink, aar_alloc, fopen for every mode, stat, fstat
 * and the dates of open files, the working directory and directory streams),
 * and the wrappers on a table without the optional slots. Prints "runtime_test PASS"
 * and returns 0 when everything holds.
 *
 * SPDX-License-Identifier: MIT
 */
#define _DEFAULT_SOURCE 1
#include <errno.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/times.h>
#include <time.h>
#include <utime.h>
#include <fcntl.h>
#include <signal.h>
#include <dirent.h>
#include <unistd.h>

#include "aar/app.h"
#include "aar/note.h"
#include "aar/ext_zz9000.h"
#include "net_fake.h"

#include <arpa/inet.h>
#include <netdb.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/select.h>

AAR_NOTE(0, 0, 0, 0)

/* newlib declares sbrk only outside strict C11. */
extern void *sbrk(ptrdiff_t increment);

/* newlib's <utime.h> has the structure and no prototype. */
extern int utime(const char *path, const struct utimbuf *times);

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            printf("FAIL line %d: %s (errno %d)\n", __LINE__, #cond, errno); \
            return 1;                                                        \
        }                                                                    \
    } while (0)

static int order[4];
static int steps;

static void note_step(int id)
{
    if (steps < 4)
        order[steps++] = id;
}

static void preinit_fn(void)
{
    note_step(1);
}

static void (*const preinit_entry)(void)
    __attribute__((section(".preinit_array"), used)) = preinit_fn;

__attribute__((constructor(101))) static void early_ctor(void)
{
    note_step(2);
}

__attribute__((constructor)) static void default_ctor(void)
{
    note_step(3);
}

static int test_init_arrays(void)
{
    CHECK(steps == 3 && order[0] == 1 && order[1] == 2 && order[2] == 3);
    return 0;
}

static int test_heap(void)
{
    aar_heap_info h0, h1, h2;
    char *big;
    void *p;
    int i;

    big = malloc(5u << 20);
    CHECK(big);
    memset(big, 0xa5, 5u << 20);
    CHECK((unsigned char)big[(5u << 20) - 1] == 0xa5);
    free(big);
    for (i = 0; i < 200; i++) {
        p = malloc(100000);
        CHECK(p);
        memset(p, i, 100000);
        free(p);
    }

    /* sbrk beyond the committed heap grows it; giving it back shrinks it. */
    CHECK(aar_get_heap_info(&h0) == AAR_OK);
    p = sbrk(6 << 20);
    CHECK(p != (void *)-1);
    memset(p, 1, 6u << 20);
    CHECK(aar_get_heap_info(&h1) == AAR_OK && h1.committed >= h0.committed);
    CHECK(sbrk(-(6 << 20)) != (void *)-1);
    CHECK(aar_get_heap_info(&h2) == AAR_OK && h2.committed < h1.committed);
    errno = 0;
    CHECK(sbrk(100 << 20) == (void *)-1 && errno == ENOMEM);

    p = aar_alloc(100, 64);
    CHECK(p && ((size_t)p & 63) == 0);
    aar_free(p);
    p = aar_alloc(10, 4096);
    CHECK(p && ((size_t)p & 4095) == 0);
    aar_free(p);
    p = aar_alloc(10, 0);
    CHECK(p);
    aar_free(p);
    CHECK(aar_alloc(10, 3) == NULL);
    return 0;
}

static int test_files(void)
{
    char buf[64];
    struct stat st;
    FILE *f;
    long n;

    f = fopen("t1.txt", "w");
    CHECK(f && fprintf(f, "hello file %d\n", 7) > 0 && fclose(f) == 0);
    f = fopen("t1.txt", "r");
    CHECK(f && fgets(buf, sizeof buf, f));
    CHECK(strcmp(buf, "hello file 7\n") == 0 && fgets(buf, sizeof buf, f) == NULL);
    fclose(f);

    f = fopen("t1.txt", "a");
    CHECK(f);
    fputs("more\n", f);
    fclose(f);
    f = fopen("t1.txt", "r+");
    CHECK(f);
    fseek(f, 0, SEEK_END);
    CHECK(ftell(f) == 18);
    fseek(f, 6, SEEK_SET);
    CHECK(fgetc(f) == 'f');
    fclose(f);

    CHECK(stat("t1.txt", &st) == 0 && st.st_size == 18 && S_ISREG(st.st_mode));
    errno = 0;
    CHECK(stat("nope.txt", &st) == -1 && errno == ENOENT);
    errno = 0;
    CHECK(fopen("nope.txt", "r") == NULL && errno == ENOENT);

    f = fopen("t1.txt", "w+");
    CHECK(f);
    fputs("abc", f);
    rewind(f);
    CHECK(fgetc(f) == 'a');
    fclose(f);
    f = fopen("t1.txt", "r");
    CHECK(f);
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    CHECK(n == 3);
    fclose(f);

    /* O_APPEND holds for every write, not only at open: an lseek back to 0
     * must not make the next write overwrite the start. */
    {
        int fd = open("t1.txt", O_WRONLY | O_APPEND);

        CHECK(fd >= 0);
        CHECK(lseek(fd, 0, SEEK_SET) == 0);
        CHECK(write(fd, "X", 1) == 1);
        CHECK(close(fd) == 0);
    }
    f = fopen("t1.txt", "r");
    CHECK(f && fgets(buf, sizeof buf, f));
    CHECK(strcmp(buf, "abcX") == 0);
    fclose(f);
    return 0;
}

static int slurp(const char *path, char *buf, size_t size)
{
    int fd = open(path, O_RDONLY);
    ssize_t n;

    if (fd < 0)
        return -1;
    n = read(fd, buf, size - 1);
    close(fd);
    if (n < 0)
        return -1;
    buf[n] = 0;
    return (int)n;
}

static unsigned stat_calls_so_far(void)
{
    struct stat st;

    /* loader.c answers this path with the count of the other stat calls. */
    return stat("stat-calls.magic", &st) == 0 ? (unsigned)st.st_size : ~0u;
}

/* O_CREAT, O_TRUNC and O_EXCL reach the runtime as one open call each. */
static int test_open_flags(void)
{
    char buf[16];
    unsigned before;
    int fd;

    fd = open("flags.txt", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    CHECK(fd >= 0 && write(fd, "keep", 4) == 4 && close(fd) == 0);

    /* O_CREAT | O_EXCL on an existing file fails and leaves it alone. */
    errno = 0;
    CHECK(open("flags.txt", O_WRONLY | O_CREAT | O_EXCL, 0644) == -1);
    CHECK(errno == EEXIST);
    CHECK(slurp("flags.txt", buf, sizeof buf) == 4 && strcmp(buf, "keep") == 0);

    /* O_CREAT without O_TRUNC keeps the contents, and a write lands at 0. */
    fd = open("flags.txt", O_RDWR | O_CREAT, 0644);
    CHECK(fd >= 0);
    CHECK(read(fd, buf, 2) == 2 && memcmp(buf, "ke", 2) == 0);
    CHECK(lseek(fd, 0, SEEK_SET) == 0 && write(fd, "K", 1) == 1);
    CHECK(close(fd) == 0);
    CHECK(slurp("flags.txt", buf, sizeof buf) == 4 && strcmp(buf, "Keep") == 0);

    /* O_TRUNC alone truncates an existing file and does not create. */
    fd = open("flags.txt", O_WRONLY | O_TRUNC);
    CHECK(fd >= 0 && close(fd) == 0);
    CHECK(slurp("flags.txt", buf, sizeof buf) == 0);
    errno = 0;
    CHECK(open("flags-missing.txt", O_WRONLY | O_TRUNC) == -1 && errno == ENOENT);
    errno = 0;
    CHECK(open("flags-missing.txt", O_WRONLY) == -1 && errno == ENOENT);

    /* O_CREAT | O_EXCL on a missing file creates it, and the open is one call
     * of the runtime: no stat of the path comes first that a file appearing
     * in between could outrun. */
    before = stat_calls_so_far();
    fd = open("flags-new.txt", O_WRONLY | O_CREAT | O_EXCL, 0644);
    CHECK(fd >= 0 && write(fd, "new", 3) == 3 && close(fd) == 0);
    CHECK(stat_calls_so_far() == before);
    CHECK(slurp("flags-new.txt", buf, sizeof buf) == 3 && strcmp(buf, "new") == 0);

    /* O_CREAT | O_TRUNC creates or replaces. */
    fd = open("flags-new.txt", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    CHECK(fd >= 0 && write(fd, "z", 1) == 1 && close(fd) == 0);
    CHECK(slurp("flags-new.txt", buf, sizeof buf) == 1 && strcmp(buf, "z") == 0);
    CHECK(stat_calls_so_far() == before);
    return 0;
}

/* A size the 32-bit off_t of A32 cannot hold is an error, not a wrapped
 * value; on A64 the size is exact. The loader answers "huge.bin" with 3 GiB. */
static int test_big_size(void)
{
    struct stat st;
    int fd;

    errno = 0;
    if (sizeof(off_t) == 4) {
        CHECK(stat("huge.bin", &st) == -1 && errno == EOVERFLOW);
    } else {
        CHECK(stat("huge.bin", &st) == 0);
        CHECK((long long)st.st_size == (3ll << 30));
    }
    fd = open("huge.bin", O_RDONLY);
    CHECK(fd >= 0);
    CHECK(lseek(fd, 5, SEEK_SET) == 5);
    errno = 0;
    if (sizeof(off_t) == 4) {
        CHECK(fstat(fd, &st) == -1 && errno == EOVERFLOW);
    } else {
        CHECK(fstat(fd, &st) == 0);
        CHECK((long long)st.st_size == (3ll << 30));
    }
    /* The failed or successful fstat put the position back. */
    CHECK(lseek(fd, 0, SEEK_CUR) == 5);
    CHECK(close(fd) == 0);
    return 0;
}

static int test_wrappers(void)
{
    aar_info info;
    uint32_t choice = 99u;
    char buf[4];

    info.size = (uint32_t)sizeof info;
    CHECK(aar_get_info(&info) == AAR_OK);
    CHECK(aar_publish(buf, 1) == AAR_OK && aar_acquire(buf, 1) == AAR_OK);
    /* The table has no display, audio or GL group (and with CORE_ONLY no
     * optional slot at all). */
    CHECK(aar_display_vsync() == AAR_E_NOSYS);
    CHECK(aar_audio_close() == AAR_E_NOSYS);
    CHECK(aar_gl_bind(1) == NULL);
    glClear(1);
    CHECK(aar_ext(AAR_PLATFORM_ZZ9000, 1) == NULL);
    /* No extension table: the bind wrapper finds nothing and binds nothing. */
    CHECK(aar_zz9000_gl_bind_flags(1, 0) == NULL);
    glClear(1);
    CHECK(aar_display_latest_dropped() == 0);
    memcpy(buf, "old", sizeof buf);
    CHECK(aar_file_request(0, NULL, NULL, buf, sizeof buf) == AAR_E_NOSYS);
    CHECK(memcmp(buf, "old", sizeof buf) == 0);
    CHECK(aar_requester(NULL, "Message", "OK", &choice) == AAR_E_NOSYS);
    CHECK(choice == 99u);
    CHECK(aar_display_set_menu(1u, NULL, 0u) == AAR_E_NOSYS);
    return 0;
}

static int write_text(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");

    CHECK(f && fputs(text, f) >= 0 && fclose(f) == 0);
    return 0;
}

static int exists(const char *path)
{
    struct stat st;

    return stat(path, &st) == 0;
}

/* unlink, remove, mkdir, rmdir, rename. */
static int test_names(void)
{
    char buf[16];

    CHECK(write_text("u.txt", "x") == 0);
    CHECK(unlink("u.txt") == 0 && !exists("u.txt"));
    errno = 0;
    CHECK(unlink("u.txt") == -1 && errno == ENOENT);
    CHECK(write_text("u.txt", "x") == 0);
    CHECK(remove("u.txt") == 0 && !exists("u.txt"));

    CHECK(mkdir("d1", 0755) == 0 && exists("d1"));
    errno = 0;
    CHECK(mkdir("d1", 0755) == -1 && errno == EEXIST);
    errno = 0;
    CHECK(mkdir("nope/sub", 0755) == -1 && errno == ENOENT);
    CHECK(write_text("d1/in.txt", "x") == 0);
    errno = 0;
    CHECK(rmdir("d1") == -1 && errno == ENOTEMPTY);
    errno = 0;
    CHECK(rmdir("d1/in.txt") == -1 && errno == ENOTDIR && exists("d1/in.txt"));
    CHECK(unlink("d1/in.txt") == 0);
    CHECK(rmdir("d1") == 0 && !exists("d1"));
    errno = 0;
    CHECK(rmdir("d1") == -1 && errno == ENOENT);
    CHECK(mkdir("d2", 0755) == 0 && remove("d2") == 0 && !exists("d2"));

    /* rename replaces an existing target, as POSIX says. */
    CHECK(write_text("a.txt", "A") == 0 && write_text("b.txt", "B") == 0);
    CHECK(rename("a.txt", "b.txt") == 0);
    CHECK(!exists("a.txt") && slurp("b.txt", buf, sizeof buf) == 1 && buf[0] == 'A');
    CHECK(rename("b.txt", "c.txt") == 0 && !exists("b.txt") && exists("c.txt"));
    errno = 0;
    CHECK(rename("a.txt", "c.txt") == -1 && errno == ENOENT);
    CHECK(slurp("c.txt", buf, sizeof buf) == 1 && buf[0] == 'A');
    /* A rename onto itself changes nothing. */
    CHECK(rename("c.txt", "c.txt") == 0 && slurp("c.txt", buf, sizeof buf) == 1);
    errno = 0;
    CHECK(rename("a.txt", "a.txt") == -1 && errno == ENOENT);
    CHECK(mkdir("d3", 0755) == 0 && rename("d3", "d4") == 0 && exists("d4"));
    CHECK(rmdir("d4") == 0 && unlink("c.txt") == 0);
    return 0;
}

static int test_truncate(void)
{
    char buf[32];
    struct stat st;
    int fd;

    fd = open("tr.txt", O_RDWR | O_CREAT | O_TRUNC, 0644);
    CHECK(fd >= 0 && write(fd, "hello world", 11) == 11);
    CHECK(ftruncate(fd, 5) == 0 && fstat(fd, &st) == 0 && st.st_size == 5);
    CHECK(lseek(fd, 0, SEEK_CUR) == 11);
    CHECK(ftruncate(fd, 8) == 0 && fstat(fd, &st) == 0 && st.st_size == 8);
    CHECK(close(fd) == 0);
    CHECK(slurp("tr.txt", buf, sizeof buf) == 8 && memcmp(buf, "hello\0\0\0", 8) == 0);

    CHECK(truncate("tr.txt", 2) == 0 && stat("tr.txt", &st) == 0 && st.st_size == 2);
    CHECK(truncate("tr.txt", 0) == 0 && stat("tr.txt", &st) == 0 && st.st_size == 0);
    errno = 0;
    CHECK(truncate("tr-missing.txt", 0) == -1 && errno == ENOENT);
    errno = 0;
    CHECK(truncate("tr.txt", -1) == -1 && errno == EINVAL);

    /* An id opened for reading only cannot be truncated; the console is not
     * a file. */
    fd = open("tr.txt", O_RDONLY);
    CHECK(fd >= 0);
    errno = 0;
    CHECK(ftruncate(fd, 0) == -1 && errno == EBADF);
    CHECK(close(fd) == 0);
    errno = 0;
    CHECK(ftruncate(1, 0) == -1 && errno == EINVAL);
    CHECK(unlink("tr.txt") == 0);
    return 0;
}

static mode_t perm_of(const char *path)
{
    struct stat st;

    return stat(path, &st) == 0 ? (st.st_mode & 0777) : (mode_t)~0u;
}

/* chmod, the permission bits of stat and fstat, and the protection bits that
 * chmod leaves alone. */
static int test_modes(void)
{
    struct stat st, st2;
    aar_stat as;
    int fd;

    CHECK(write_text("m.txt", "m") == 0);
    CHECK(chmod("m.txt", 0755) == 0 && perm_of("m.txt") == 0755);
    CHECK(chmod("m.txt", 0644) == 0 && perm_of("m.txt") == 0644);
    CHECK(chmod("m.txt", 0444) == 0 && perm_of("m.txt") == 0444);
    fd = open("m.txt", O_RDONLY);
    /* fstat takes the mode, the permission bits and the date from a stat of
     * the path the descriptor was opened with. */
    CHECK(fd >= 0 && fstat(fd, &st) == 0 && S_ISREG(st.st_mode));
    CHECK((st.st_mode & 0777) == 0444 && st.st_size == 1 && st.st_mtime != 0);
    CHECK(stat("m.txt", &st2) == 0 && st2.st_mtime == st.st_mtime);
    CHECK(close(fd) == 0);
    /* The client refuses to delete what is write protected. */
    errno = 0;
    CHECK(unlink("m.txt") == -1 && errno == EACCES && exists("m.txt"));
    CHECK(aar_file_stat("m.txt", &as) == AAR_OK);
    CHECK((as.protect & (AAR_PROT_WRITE | AAR_PROT_DELETE | AAR_PROT_EXECUTE)) ==
          (AAR_PROT_WRITE | AAR_PROT_DELETE | AAR_PROT_EXECUTE));
    CHECK(!(as.protect & AAR_PROT_READ));

    CHECK(chmod("m.txt", 0644) == 0);
    CHECK(aar_file_set_protect("m.txt", AAR_PROT_ARCHIVE | AAR_PROT_SCRIPT) == AAR_OK);
    CHECK(perm_of("m.txt") == 0755);
    CHECK(chmod("m.txt", 0600) == 0);
    CHECK(aar_file_stat("m.txt", &as) == AAR_OK);
    CHECK(as.protect == (AAR_PROT_ARCHIVE | AAR_PROT_SCRIPT | AAR_PROT_EXECUTE));
    CHECK(perm_of("m.txt") == 0644);
    errno = 0;
    CHECK(chmod("m-missing.txt", 0644) == -1 && errno == ENOENT);

    CHECK(mkdir("md", 0755) == 0 && stat("md", &st) == 0 && S_ISDIR(st.st_mode));
    CHECK(rmdir("md") == 0 && unlink("m.txt") == 0);
    return 0;
}

/* fstat gives the size of the open file, and the mode and date of the path it
 * was opened with. After the path was renamed and replaced, those are the
 * replacement's; after it was deleted, fstat falls back to a regular file
 * with mode 0644 and the date 0. The raw AAR calls do the renaming, so
 * nothing in the libc layer can track it. */
static int test_fstat_descriptor(void)
{
    struct stat st;
    struct utimbuf ub;
    int fd;

    CHECK(write_text("fd-open.txt", "12345") == 0);
    ub.actime = 1400000000;
    ub.modtime = 1400000000;
    CHECK(utime("fd-open.txt", &ub) == 0);
    fd = open("fd-open.txt", O_RDONLY);
    CHECK(fd >= 0 && fstat(fd, &st) == 0 && st.st_size == 5);
    CHECK((st.st_mode & 0777) == 0644 && st.st_mtime == 1400000000);

    /* The path is renamed away and a dated file of another size and mode
     * takes its name. */
    CHECK(aar_file_rename("fd-open.txt", "fd-moved.txt", 0) == AAR_OK);
    CHECK(write_text("fd-repl.txt", "abcdefg") == 0);
    ub.actime = 1500000000;
    ub.modtime = 1500000000;
    CHECK(utime("fd-repl.txt", &ub) == 0 && chmod("fd-repl.txt", 0755) == 0);
    CHECK(aar_file_rename("fd-repl.txt", "fd-open.txt", AAR_RENAME_REPLACE) == AAR_OK);
    CHECK(fstat(fd, &st) == 0 && st.st_size == 5 && (st.st_mode & 0777) == 0755 &&
          st.st_mtime == 1500000000);
    CHECK(stat("fd-open.txt", &st) == 0 && st.st_size == 7 && st.st_mtime == 1500000000);
    CHECK(lseek(fd, 0, SEEK_END) == 5);

    /* The path is deleted: fstat has nothing to ask about. */
    CHECK(aar_file_delete("fd-open.txt") == AAR_OK);
    CHECK(fstat(fd, &st) == 0 && st.st_size == 5 && S_ISREG(st.st_mode) &&
          (st.st_mode & 0777) == 0644 && st.st_mtime == 0);
    CHECK(close(fd) == 0);
    CHECK(unlink("fd-moved.txt") == 0);
    return 0;
}

/* runtime_test.sh starts the loader with CLOSE_SETS_DATE=1: closing a file
 * that was written dates it now, as AmigaDOS does. A copy that keeps the
 * source's date sets it while the destination is open, with fstat and
 * futimes or with stat and utime on the path; the date must survive the
 * close. */
static int copy_keeping_date(const char *from, const char *to, int by_path)
{
    char buf[8];
    struct stat src, dst;
    struct timeval tv[2];
    struct utimbuf ub;
    ssize_t n;
    int in = open(from, O_RDONLY);
    int out = open(to, O_WRONLY | O_CREAT | O_TRUNC, 0644);

    CHECK(in >= 0 && out >= 0);
    while ((n = read(in, buf, sizeof buf)) > 0)
        CHECK(write(out, buf, (size_t)n) == n);
    CHECK(n == 0);
    if (by_path) {
        CHECK(stat(from, &src) == 0);
        ub.actime = src.st_mtime;
        ub.modtime = src.st_mtime;
        CHECK(utime(to, &ub) == 0);
    } else {
        CHECK(fstat(in, &src) == 0);
        tv[0].tv_sec = src.st_mtime;
        tv[0].tv_usec = 0;
        tv[1] = tv[0];
        CHECK(futimes(out, tv) == 0);
    }
    /* While the file is open, fstat reports the date set on it. */
    CHECK(fstat(out, &dst) == 0 && dst.st_mtime == src.st_mtime &&
          dst.st_size == src.st_size);
    CHECK(close(in) == 0 && close(out) == 0);
    return 0;
}

static int test_keep_date(void)
{
    struct utimbuf ub;
    struct timespec ts[2];
    struct stat st;
    int fd;

    CHECK(write_text("kd-src.txt", "keep my date, please") == 0);
    ub.actime = 1234567890;
    ub.modtime = 1234567890;
    CHECK(utime("kd-src.txt", &ub) == 0);
    CHECK(copy_keeping_date("kd-src.txt", "kd-fd.txt", 0) == 0);
    CHECK(stat("kd-fd.txt", &st) == 0 && st.st_mtime == 1234567890 && st.st_size == 20);
    CHECK(copy_keeping_date("kd-src.txt", "kd-path.txt", 1) == 0);
    CHECK(stat("kd-path.txt", &st) == 0 && st.st_mtime == 1234567890 && st.st_size == 20);

    /* The loader does date a written file at its close. */
    CHECK(utime("kd-path.txt", &ub) == 0);
    fd = open("kd-path.txt", O_WRONLY | O_APPEND);
    CHECK(fd >= 0 && write(fd, "!", 1) == 1 && close(fd) == 0);
    CHECK(stat("kd-path.txt", &st) == 0 && st.st_mtime != 1234567890);

    /* futimens: an explicit time, then UTIME_OMIT, which keeps it. */
    fd = open("kd-path.txt", O_WRONLY | O_APPEND);
    CHECK(fd >= 0);
    ts[0].tv_sec = 0;
    ts[0].tv_nsec = UTIME_OMIT;
    ts[1].tv_sec = 1111111111;
    ts[1].tv_nsec = 0;
    CHECK(futimens(fd, ts) == 0);
    ts[1].tv_nsec = UTIME_OMIT;
    CHECK(futimens(fd, ts) == 0);
    ts[1].tv_nsec = 1000000000L;
    errno = 0;
    CHECK(futimens(fd, ts) == -1 && errno == EINVAL);
    CHECK(write(fd, "?", 1) == 1 && close(fd) == 0);
    CHECK(stat("kd-path.txt", &st) == 0 && st.st_mtime == 1111111111);

    /* utimensat by path; UTIME_OMIT changes nothing. */
    ts[1].tv_sec = 1222222222;
    ts[1].tv_nsec = 5;
    CHECK(utimensat(AT_FDCWD, "kd-path.txt", ts, 0) == 0);
    ts[1].tv_nsec = UTIME_OMIT;
    CHECK(utimensat(AT_FDCWD, "kd-path.txt", ts, 0) == 0);
    CHECK(stat("kd-path.txt", &st) == 0 && st.st_mtime == 1222222222);
    errno = 0;
    CHECK(utimensat(AT_FDCWD, "kd-missing.txt", ts, 0) == -1 && errno == ENOENT);

    /* Only a descriptor that open made has a path to date. */
    errno = 0;
    CHECK(futimes(1, NULL) == -1 && errno == EBADF);

    /* A date the client refuses (the loader refuses one before 1978, as
     * AmigaDOS has none) leaves the pending date of an open writer alone. */
    fd = open("kd-path.txt", O_WRONLY | O_APPEND);
    CHECK(fd >= 0 && write(fd, "+", 1) == 1);
    ub.modtime = 1333333333;
    CHECK(utime("kd-path.txt", &ub) == 0);
    ub.modtime = 100;
    errno = 0;
    CHECK(utime("kd-path.txt", &ub) == -1 && errno == EINVAL);
    CHECK(fstat(fd, &st) == 0 && st.st_mtime == 1333333333);
    CHECK(close(fd) == 0);
    CHECK(stat("kd-path.txt", &st) == 0 && st.st_mtime == 1333333333);
    CHECK(unlink("kd-src.txt") == 0 && unlink("kd-fd.txt") == 0 &&
          unlink("kd-path.txt") == 0);
    return 0;
}

/* Two descriptors write one file. A date set through the first must survive
 * the close of the second, which the loader dates again because it wrote. */
static int test_shared_date(void)
{
    struct timeval tv[2];
    struct stat st;
    int a = open("sd.txt", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    int b = open("sd.txt", O_WRONLY);

    CHECK(a >= 0 && b >= 0 && write(a, "a", 1) == 1 && write(b, "b", 1) == 1);
    tv[0].tv_sec = 1444444444;
    tv[0].tv_usec = 0;
    tv[1] = tv[0];
    CHECK(futimes(a, tv) == 0);
    CHECK(fstat(b, &st) == 0 && st.st_mtime == 1444444444);
    CHECK(close(a) == 0 && close(b) == 0);
    CHECK(stat("sd.txt", &st) == 0 && st.st_mtime == 1444444444);
    CHECK(unlink("sd.txt") == 0);
    return 0;
}

/* Takes every byte of the heap, in blocks from 1 MiB down to the smallest,
 * each holding the next one, so that the next malloc fails. */
static void *take_heap(void)
{
    void *list = NULL;
    size_t size;

    for (size = 1u << 20; size >= sizeof(void *); size /= 2) {
        void *p;

        while ((p = malloc(size)) != NULL) {
            *(void **)p = list;
            list = p;
        }
    }
    return list;
}

static void give_heap(void *list)
{
    while (list) {
        void *next = *(void **)list;

        free(list);
        list = next;
    }
}

/* open allocates what it keeps about the descriptor before the client opens
 * the file: when the heap is full, it fails with ENOMEM and has not
 * truncated or created anything. */
static int test_open_nomem(void)
{
    char buf[16];
    void *held;
    int trunc_fd, creat_fd, trunc_errno, creat_errno;

    CHECK(write_text("nomem.txt", "intact") == 0);
    held = take_heap();
    errno = 0;
    trunc_fd = open("nomem.txt", O_WRONLY | O_TRUNC);
    trunc_errno = errno;
    errno = 0;
    creat_fd = open("nomem-new.txt", O_WRONLY | O_CREAT | O_EXCL, 0644);
    creat_errno = errno;
    give_heap(held);
    CHECK(trunc_fd == -1 && trunc_errno == ENOMEM);
    CHECK(creat_fd == -1 && creat_errno == ENOMEM);
    CHECK(slurp("nomem.txt", buf, sizeof buf) == 6 && strcmp(buf, "intact") == 0);
    CHECK(!exists("nomem-new.txt"));
    CHECK(unlink("nomem.txt") == 0);
    return 0;
}

/* The number of directory lists the loader has open (AAR_OPEN_LISTS). */
static unsigned open_lists(void)
{
    char buf[16];
    uint32_t n = 0;

    return aar_env_get("AAR_OPEN_LISTS", buf, sizeof buf, &n) == AAR_OK ?
           (unsigned)strtoul(buf, NULL, 10) : ~0u;
}

/* The loader answers the first close of a list in a directory named
 * busy-close with AAR_E_BUSY: the list stays open, and the stream must keep
 * it until a close succeeds. */
static int test_busy_list_close(void)
{
    struct dirent *e;
    DIR *dir;

    CHECK(mkdir("busy-close", 0755) == 0 && write_text("busy-close/f.txt", "f") == 0);
    CHECK(open_lists() == 0);
    dir = opendir("busy-close");
    CHECK(dir && open_lists() == 1);
    e = readdir(dir);
    CHECK(e && strcmp(e->d_name, "f.txt") == 0 && readdir(dir) == NULL);
    /* The rewind cannot close the old list yet: no second list opens, and
     * the next readdir finishes the rewind. */
    rewinddir(dir);
    CHECK(open_lists() == 1);
    e = readdir(dir);
    CHECK(e && strcmp(e->d_name, "f.txt") == 0 && open_lists() == 1);
    /* The reopened list answers its first close with AAR_E_BUSY too. */
    errno = 0;
    CHECK(closedir(dir) == -1 && errno == EBUSY && open_lists() == 1);
    CHECK(closedir(dir) == 0 && open_lists() == 0);
    CHECK(unlink("busy-close/f.txt") == 0 && rmdir("busy-close") == 0);
    return 0;
}

/* The path that the loader's last file call received (loader.c serves it as
 * AAR_LAST_PATH), read around newlib's getenv cache. */
static int last_path_is(const char *want)
{
    char buf[AAR_PATH_MAX + 1];
    uint32_t n = 0;

    return aar_env_get("AAR_LAST_PATH", buf, sizeof buf, &n) == AAR_OK &&
           strcmp(buf, want) == 0;
}

static int cwd_is(const char *want)
{
    char buf[AAR_PATH_MAX + 2];

    return getcwd(buf, sizeof buf) == buf && strcmp(buf, want) == 0;
}

/* The entries of a directory listing: one bit per name in names, and bit 31
 * for any other name or a wrong type. names ends with NULL; a name that
 * starts with '/' is a directory. */
static unsigned listing(const char *path, const char *const *names)
{
    DIR *dir = opendir(path);
    struct dirent *e;
    unsigned seen = 0;
    int i;

    if (!dir)
        return 1u << 31;
    while ((e = readdir(dir)) != NULL) {
        unsigned bit = 1u << 31;

        for (i = 0; names[i]; i++) {
            const char *name = names[i] + (names[i][0] == '/');
            unsigned char type = names[i][0] == '/' ? DT_DIR : DT_REG;

            if (strcmp(e->d_name, name) == 0 && e->d_type == type && e->d_ino != 0)
                bit = 1u << i;
        }
        seen |= bit;
    }
    if (closedir(dir) != 0)
        seen |= 1u << 31;
    return seen;
}

/* chdir and getcwd, and every path through them: relative to the working
 * directory, a leading '/' from the root, ".." folded, a climb above the root
 * refused by the client, and a volume path passed on unchanged (the loader
 * runs with ABS_PATHS=1 and serves VOL: from the directory VOL). */
static int test_cwd(void)
{
    static const char *const in_b[] = { "moved.txt", "f2.txt", "/sub", NULL };
    static const char *const in_root[] = { "/cw", "/VOL", "top.txt", NULL };
    char buf[16];
    char longname[AAR_PATH_MAX + 2];
    struct stat st;
    struct dirent *e;
    DIR *dir;
    char *p;

    CHECK(cwd_is("/"));
    CHECK(mkdir("cw", 0755) == 0 && mkdir("cw/a", 0755) == 0 && mkdir("cw/a/b", 0755) == 0);
    CHECK(write_text("top.txt", "T") == 0);

    CHECK(chdir("cw/a") == 0 && cwd_is("/cw/a"));
    CHECK(write_text("in-a.txt", "A") == 0 && last_path_is("cw/a/in-a.txt"));
    /* A leading '/' is the client's root, which the client refused before. */
    CHECK(exists("/cw/a/in-a.txt") && last_path_is("cw/a/in-a.txt"));
    CHECK(slurp("/top.txt", buf, sizeof buf) == 1 && buf[0] == 'T' && last_path_is("top.txt"));
    CHECK(slurp("../../top.txt", buf, sizeof buf) == 1 && last_path_is("top.txt"));
    CHECK(chdir("b") == 0 && cwd_is("/cw/a/b"));
    CHECK(exists("./.././in-a.txt") && last_path_is("cw/a/in-a.txt"));

    /* What getcwd gives resolves back to the same directory. */
    p = getcwd(NULL, 0);
    CHECK(p && strcmp(p, "/cw/a/b") == 0);
    CHECK(chdir("/") == 0 && cwd_is("/") && chdir(p) == 0 && cwd_is("/cw/a/b"));
    free(p);
    errno = 0;
    CHECK(getcwd(buf, 7) == NULL && errno == ERANGE);
    errno = 0;
    CHECK(getcwd(buf, 0) == NULL && errno == EINVAL);

    /* ".." above the root stays in the path, and the client refuses it. */
    errno = 0;
    CHECK(stat("../../../../top.txt", &st) == -1 && errno == EACCES &&
          last_path_is("../top.txt"));
    errno = 0;
    CHECK(chdir("../../../..") == -1 && errno == EACCES && cwd_is("/cw/a/b"));
    errno = 0;
    CHECK(chdir("/top.txt") == -1 && errno == ENOTDIR && cwd_is("/cw/a/b"));
    errno = 0;
    CHECK(chdir("nope") == -1 && errno == ENOENT);
    errno = 0;
    CHECK(stat("", &st) == -1 && errno == ENOENT);
    memset(longname, 'x', sizeof longname - 1);
    longname[sizeof longname - 1] = 0;
    errno = 0;
    CHECK(stat(longname, &st) == -1 && errno == ENAMETOOLONG);

    /* The calls that change files take relative paths too. */
    CHECK(chdir("..") == 0 && cwd_is("/cw/a"));
    CHECK(rename("in-a.txt", "b/moved.txt") == 0 && !exists("in-a.txt"));
    CHECK(exists("/cw/a/b/moved.txt") && truncate("b/moved.txt", 0) == 0);
    CHECK(chmod("b/moved.txt", 0644) == 0 && utime("b/moved.txt", NULL) == 0);
    CHECK(write_text("b/f2.txt", "2") == 0 && mkdir("b/sub", 0755) == 0);
    CHECK(lstat("b/sub", &st) == 0 && S_ISDIR(st.st_mode));

    /* Directory listings, from the working directory and from the root. */
    CHECK(listing("b", in_b) == 7u);
    /* The root holds the files of the earlier tests as well. */
    CHECK(chdir("b") == 0 && listing(".", in_b) == 7u && (listing("/", in_root) & 7u) == 5u);
    dir = opendir("sub");
    CHECK(dir && readdir(dir) == NULL);
    CHECK(write_text("sub/late.txt", "L") == 0);
    rewinddir(dir);
    e = readdir(dir);
    CHECK(e && strcmp(e->d_name, "late.txt") == 0 && readdir(dir) == NULL);
    CHECK(closedir(dir) == 0);
    errno = 0;
    CHECK(opendir("moved.txt") == NULL && errno == ENOTDIR);
    errno = 0;
    CHECK(opendir("nope") == NULL && errno == ENOENT);
    CHECK(unlink("sub/late.txt") == 0 && rmdir("sub") == 0);

    /* A volume path reaches the client unchanged. */
    CHECK(mkdir("/VOL", 0755) == 0 && mkdir("/VOL/Games", 0755) == 0);
    (void)stat("VOL:Games/./x//y/..", &st);
    CHECK(last_path_is("VOL:Games/./x//y/.."));
    CHECK(chdir("VOL:Games") == 0 && cwd_is("VOL:Games"));
    CHECK(write_text("g.txt", "G") == 0 && last_path_is("VOL:Games/g.txt"));
    CHECK(exists("/VOL/Games/g.txt") && exists("../Games/./g.txt") &&
          last_path_is("VOL:Games/g.txt"));
    /* ".." above a volume stops at the volume. */
    CHECK(chdir("..") == 0 && cwd_is("VOL:"));
    CHECK(chdir("../..") == 0 && cwd_is("VOL:"));
    CHECK(exists("Games/g.txt") && last_path_is("VOL:Games/g.txt"));
    CHECK(chdir("VOL:Games") == 0 && unlink("g.txt") == 0);

    /* chdir keeps a volume path as the client got it, and a relative path
     * folds onto what AmigaDOS reads there: "VOL:a//b" is VOL:b. */
    CHECK(mkdir("/VOL/a", 0755) == 0 && mkdir("/VOL/b", 0755) == 0);
    CHECK(chdir("VOL:a//b") == 0 && cwd_is("VOL:a//b"));
    CHECK(write_text("x.txt", "X") == 0 && last_path_is("VOL:b/x.txt"));
    CHECK(exists("/VOL/b/x.txt") && exists("../a/../b/x.txt") &&
          last_path_is("VOL:b/x.txt"));
    CHECK(stat(".", &st) == 0 && last_path_is("VOL:b") && unlink("x.txt") == 0);
    CHECK(chdir("/") == 0 && rmdir("VOL/a") == 0 && rmdir("VOL/b") == 0);

    CHECK(chdir("/") == 0 && cwd_is("/"));
    CHECK(rmdir("VOL/Games") == 0 && rmdir("VOL") == 0);
    CHECK(unlink("cw/a/b/moved.txt") == 0 && unlink("cw/a/b/f2.txt") == 0);
    CHECK(rmdir("cw/a/b") == 0 && rmdir("cw/a") == 0 && rmdir("cw") == 0);
    CHECK(unlink("top.txt") == 0);
    return 0;
}

static int test_utime(void)
{
    struct utimbuf ub;
    struct timeval tv[2];
    struct stat st;
    time_t now;

    CHECK(write_text("ut.txt", "t") == 0);
    ub.actime = 1000000000;
    ub.modtime = 1500000000;
    CHECK(utime("ut.txt", &ub) == 0 && stat("ut.txt", &st) == 0);
    CHECK(st.st_mtime == 1500000000);
    tv[0].tv_sec = 1;
    tv[0].tv_usec = 0;
    tv[1].tv_sec = 1600000000;
    tv[1].tv_usec = 500000;
    CHECK(utimes("ut.txt", tv) == 0 && stat("ut.txt", &st) == 0);
    CHECK(st.st_mtime == 1600000000);
    /* A NULL time is now. */
    CHECK(utime("ut.txt", NULL) == 0 && stat("ut.txt", &st) == 0);
    now = time(NULL);
    CHECK(st.st_mtime >= now - 5 && st.st_mtime <= now + 5);
    CHECK(utimes("ut.txt", NULL) == 0 && stat("ut.txt", &st) == 0);
    CHECK(st.st_mtime >= now - 5 && st.st_mtime <= now + 5);
    errno = 0;
    CHECK(utime("ut-missing.txt", &ub) == -1 && errno == ENOENT);
    CHECK(unlink("ut.txt") == 0);
    return 0;
}

/* runtime_test.sh starts the loader with UNIX_US_BASE=1700000000123456. */
static int test_clock(void)
{
    struct timeval a, b;
    struct tms t;
    clock_t c0, c1;
    time_t now, again;

    CHECK(gettimeofday(&a, NULL) == 0);
    CHECK(a.tv_sec >= 1700000000 && a.tv_sec < 1700000000 + 120);
    CHECK(a.tv_usec >= 0 && a.tv_usec < 1000000);
    CHECK(gettimeofday(&b, NULL) == 0);
    CHECK(b.tv_sec > a.tv_sec || (b.tv_sec == a.tv_sec && b.tv_usec >= a.tv_usec));
    now = time(&again);
    CHECK(now == again && now >= a.tv_sec && now <= a.tv_sec + 5);

    c0 = clock();
    CHECK(c0 != (clock_t)-1);
    aar_sleep_us(30000);
    c1 = clock();
    CHECK(c1 - c0 >= (clock_t)(25 * CLOCKS_PER_SEC / 1000));
    CHECK(c1 - c0 < (clock_t)(5 * CLOCKS_PER_SEC));
    CHECK(times(&t) != (clock_t)-1 && t.tms_utime >= c1 && t.tms_stime == 0);
    return 0;
}

static unsigned host_env_calls(void)
{
    char buf[16];
    uint32_t n = 0;

    /* The loader's counter, read around newlib's cache. */
    if (aar_env_get("AAR_ENV_CALLS", buf, sizeof buf, &n) != AAR_OK)
        return ~0u;
    return (unsigned)atoi(buf);
}

/* runtime_test.sh starts the loader with AAR_TEST_VAR=hello and an
 * AAR_TEST_LONG of 300 characters. */
static int test_env(void)
{
    const char *v, *again;
    unsigned calls;
    struct tm local, utc;
    time_t t = 1700000000;

    calls = host_env_calls();
    CHECK(calls != ~0u);
    v = getenv("AAR_TEST_VAR");
    CHECK(v && strcmp(v, "hello") == 0);
    again = getenv("AAR_TEST_VAR");
    CHECK(again == v);
    CHECK(host_env_calls() == calls + 1);

    v = getenv("AAR_TEST_LONG");
    CHECK(v && strlen(v) == 300 && v[299] == 'z');
    CHECK(getenv("AAR_TEST_MISSING") == NULL);
    calls = host_env_calls();
    CHECK(getenv("AAR_TEST_MISSING") == NULL);
    CHECK(host_env_calls() == calls);
    CHECK(getenv("") == NULL && getenv("A=B") == NULL);

    /* The program's changes stay in the program. */
    CHECK(setenv("AAR_TEST_VAR", "kept", 0) == 0);
    CHECK(strcmp(getenv("AAR_TEST_VAR"), "hello") == 0);
    CHECK(setenv("AAR_TEST_VAR", "changed", 1) == 0);
    CHECK(strcmp(getenv("AAR_TEST_VAR"), "changed") == 0);
    CHECK(unsetenv("AAR_TEST_VAR") == 0 && getenv("AAR_TEST_VAR") == NULL);
    CHECK(setenv("AAR_TEST_VAR", "again", 0) == 0);
    CHECK(strcmp(getenv("AAR_TEST_VAR"), "again") == 0);
    CHECK(putenv("AAR_TEST_PUT=1") == 0 && strcmp(getenv("AAR_TEST_PUT"), "1") == 0);
    CHECK(putenv("AAR_TEST_PUT") == 0 && getenv("AAR_TEST_PUT") == NULL);
    errno = 0;
    CHECK(setenv("", "x", 1) == -1 && errno == EINVAL);
    errno = 0;
    CHECK(setenv("A=B", "x", 1) == -1 && errno == EINVAL);
    errno = 0;
    CHECK(unsetenv("A=B") == -1 && errno == EINVAL);

    /* newlib's own readers (here tzset) see the same table. */
    CHECK(setenv("TZ", "XYZ-1", 1) == 0);
    tzset();
    local = *localtime(&t);
    utc = *gmtime(&t);
    CHECK(local.tm_hour == (utc.tm_hour + 1) % 24);
    CHECK(unsetenv("TZ") == 0);
    return 0;
}

static int test_net_fd(void)
{
    static const struct { int aar, posix; } errors[] = {
        { AAR_E_AGAIN, EAGAIN }, { AAR_E_INPROGRESS, EINPROGRESS },
        { AAR_E_ALREADY, EALREADY }, { AAR_E_ISCONN, EISCONN },
        { AAR_E_NOTCONN, ENOTCONN }, { AAR_E_CONNREFUSED, ECONNREFUSED },
        { AAR_E_CONNRESET, ECONNRESET }, { AAR_E_ADDRINUSE, EADDRINUSE },
        { AAR_E_ADDRNOTAVAIL, EADDRNOTAVAIL }, { AAR_E_UNREACH, EHOSTUNREACH },
        { AAR_E_TIMEDOUT, ETIMEDOUT }, { AAR_E_ACCES, EACCES },
        { AAR_E_BADF, EBADF }, { AAR_E_NOSYS, ENOSYS },
        { AAR_E_NOSPC, EMSGSIZE }, { AAR_E_IO, EIO },
    };
    struct sockaddr_in in = {0}, from;
    struct sockaddr_in6 in6 = {0}, local;
    struct pollfd pf[4];
    struct timeval time = { .tv_usec = 20001 };
    struct stat st;
    fd_set rd, wr;
    char buf[4];
    socklen_t len;
    int s, peer, file, value;

    s = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, IPPROTO_TCP);
    CHECK(s == TEST_SOCKET && fcntl(s, F_GETFL) == (O_RDWR | O_NONBLOCK));
    CHECK(fcntl(s, F_SETFL, 0) == 0 && fcntl(s, F_GETFL) == O_RDWR);
    value = 1;
    CHECK(ioctl(s, FIONBIO, &value) == 0 && (fcntl(s, F_GETFL) & O_NONBLOCK));
    test_options[AAR_SO_NREAD] = 23;
    CHECK(ioctl(s, FIONREAD, &value) == 0 && value == 23);
    CHECK(setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &time, sizeof time) == 0);
    CHECK(test_options[AAR_SO_RCVTIMEO_MS] == 21);
    len = sizeof time;
    CHECK(getsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &time, &len) == 0 &&
          time.tv_sec == 0 && time.tv_usec == 21000);
    test_options[AAR_SO_ERROR] = (uint32_t)AAR_E_CONNREFUSED;
    len = sizeof value;
    CHECK(getsockopt(s, SOL_SOCKET, SO_ERROR, &value, &len) == 0 &&
          value == ECONNREFUSED);
    CHECK(getsockopt(s, SOL_SOCKET, SO_ERROR, &value, &len) == 0 && value == 0);

    in.sin_family = AF_INET;
    in.sin_port = htons(8080);
    CHECK(inet_pton(AF_INET, "192.0.2.1", &in.sin_addr) == 1);
    for (size_t i = 0; i < sizeof errors / sizeof *errors; i++) {
        test_connect_rc = errors[i].aar;
        CHECK(connect(s, (struct sockaddr *)&in, sizeof in) == -1 &&
              errno == errors[i].posix);
    }
    test_connect_rc = 0;
    CHECK(connect(s, (struct sockaddr *)&in, sizeof in) == 0);
    in6.sin6_family = AF_INET6;
    in6.sin6_port = htons(9000);
    in6.sin6_scope_id = 5;
    CHECK(inet_pton(AF_INET6, "fe80::1", &in6.sin6_addr) == 1);
    CHECK(bind(s, (struct sockaddr *)&in6, sizeof in6) == 0 && listen(s, 7) == 0);
    len = sizeof from;
    peer = accept(s, (struct sockaddr *)&from, &len);
    CHECK(peer == TEST_PEER && len == sizeof from && from.sin_family == AF_INET &&
          from.sin_port == in.sin_port && from.sin_addr.s_addr == in.sin_addr.s_addr);
    len = sizeof value;
    CHECK(getsockopt(peer, SOL_SOCKET, SO_TYPE, &value, &len) == 0 && value == SOCK_STREAM);
    len = sizeof local;
    CHECK(getsockname(peer, (struct sockaddr *)&local, &len) == 0 &&
          len == sizeof local && local.sin6_port == htons(9000) &&
          local.sin6_scope_id == 5 && local.sin6_addr.s6_addr[15] == 1);
    len = sizeof from.sin_family;
    CHECK(getpeername(peer, (struct sockaddr *)&from, &len) == 0 && len == sizeof from);
    CHECK(sendto(peer, "abc", 3, MSG_DONTWAIT, (struct sockaddr *)&in, sizeof in) == 2);
    CHECK(write(peer, "abc", 3) == 2);
    len = sizeof from;
    CHECK(recvfrom(peer, buf, sizeof buf, MSG_PEEK, (struct sockaddr *)&from, &len) == 2 &&
          memcmp(buf, "xy", 2) == 0 && from.sin_port == htons(8080));
    CHECK(read(peer, buf, sizeof buf) == 2 && memcmp(buf, "xy", 2) == 0);
    CHECK(shutdown(peer, SHUT_WR) == 0);
    CHECK(fstat(peer, &st) == 0 && S_ISSOCK(st.st_mode));
    CHECK(lseek(peer, 0, SEEK_CUR) == -1 && errno == ESPIPE);
    CHECK(isatty(peer) == 0 && errno == ENOTTY);

    file = open("net-test.txt", O_RDWR | O_CREAT | O_TRUNC, 0600);
    CHECK(file >= AAR_FD_BASE && file != s && file != peer && file < FD_SETSIZE);
    CHECK(write(file, "x", 1) == 1 && fstat(file, &st) == 0 && S_ISREG(st.st_mode));
    CHECK(send(file, "x", 1, 0) == -1 && errno == ENOTSOCK);
    pf[0] = (struct pollfd){ s, POLLRDNORM, 0 };
    pf[1] = (struct pollfd){ peer, 0, 0 };
    pf[2] = (struct pollfd){ -1, POLLOUT, POLLNVAL };
    CHECK(poll(pf, 3, 50) == 2 && test_poll_timeout == 50000 &&
          pf[0].revents == POLLRDNORM && pf[1].revents == POLLHUP && pf[2].revents == 0);
    pf[3] = (struct pollfd){ file, POLLOUT, 0 };
    CHECK(poll(pf, 4, 50) == 3 && test_poll_timeout == 0 && pf[3].revents == POLLOUT);
    test_busy_file = file;
    CHECK(poll(&pf[3], 1, 0) == 1 && pf[3].revents == POLLOUT);
    test_busy_file = -1;
    FD_ZERO(&rd);
    FD_ZERO(&wr);
    FD_SET(peer, &rd);
    FD_SET(s, &rd);
    FD_SET(s, &wr);
    FD_SET(file, &wr);
    CHECK(select(peer + 1, &rd, &wr, NULL, NULL) == 3 && test_poll_timeout == 0 &&
          FD_ISSET(peer, &rd) && FD_ISSET(s, &rd) && FD_ISSET(file, &wr) && !FD_ISSET(s, &wr));
    test_slept = 0;
    CHECK(poll(NULL, 0, 10) == 0 && test_slept == 10000u);
    CHECK(poll(NULL, 0, 5000000) == 0 && test_slept == 5000010000ull);

    CHECK(close(file) == 0 && unlink("net-test.txt") == 0 && close(peer) == 0);
    test_close_rc = AAR_E_BUSY;
    CHECK(close(s) == -1 && errno == EBUSY);
    test_close_rc = AAR_OK;
    CHECK(close(s) == 0);
    s = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(s == TEST_SOCKET);
    test_close_rc = AAR_E_IO;
    CHECK(close(s) == -1 && errno == EIO);
    test_close_rc = 0;
    CHECK(send(s, "x", 1, 0) == -1 && errno == EBADF);
    CHECK(poll(pf, 1, 0) == 1 && pf[0].revents == POLLNVAL);
    return 0;
}

static int test_net_names(void)
{
    struct addrinfo hints = { .ai_socktype = SOCK_DGRAM, .ai_flags = AI_NUMERICHOST |
                                                                  AI_NUMERICSERV };
    struct addrinfo *res = NULL;
    struct hostent *he;
    char host[INET6_ADDRSTRLEN], service[6];
    uint8_t bytes[16];
    struct in_addr legacy;

    CHECK(getaddrinfo("fe80::1%5", "9000", &hints, &res) == 0 && res && !res->ai_next);
    CHECK(res->ai_family == AF_INET6 && res->ai_protocol == IPPROTO_UDP);
    CHECK(getnameinfo(res->ai_addr, res->ai_addrlen, host, sizeof host,
                      service, sizeof service, NI_NUMERICHOST | NI_NUMERICSERV) == 0 &&
          strcmp(host, "fe80::1%5") == 0 && strcmp(service, "9000") == 0);
    freeaddrinfo(res);
    CHECK(getaddrinfo("example.test", "90", &hints, &res) == EAI_NONAME && !res);
    hints.ai_flags = AI_PASSIVE;
    hints.ai_family = AF_INET;
    CHECK(getaddrinfo(NULL, "80", &hints, &res) == 0 &&
          ((struct sockaddr_in *)res->ai_addr)->sin_addr.s_addr == htonl(INADDR_ANY));
    freeaddrinfo(res);
    CHECK(getaddrinfo("example.test", "53", &hints, &res) == 0 &&
          ((struct sockaddr_in *)res->ai_addr)->sin_addr.s_addr == htonl(0xc0000201u) &&
          ((struct sockaddr_in *)res->ai_addr)->sin_port == htons(53));
    freeaddrinfo(res);
    CHECK(getaddrinfo("missing.test", NULL, &hints, &res) == EAI_NONAME);
    he = gethostbyname("example.test");
    CHECK(he && he->h_addrtype == AF_INET && he->h_length == 4 &&
          memcmp(he->h_addr_list[0], test_v4.addr, 4) == 0 && !he->h_addr_list[1]);
    CHECK(inet_pton(AF_INET6, "::ffff:192.0.2.1", bytes) == 1 &&
          inet_ntop(AF_INET6, bytes, host, sizeof host) == host &&
          strcmp(host, "::ffff:192.0.2.1") == 0);
    CHECK(inet_pton(AF_INET6, "1:2:3:4:5:6:7:8::", bytes) == 0);
    CHECK(inet_pton(AF_INET, "300.0.2.1", bytes) == 0);
    CHECK(inet_aton("0xc0000201", &legacy) == 1 &&
          strcmp(inet_ntoa(legacy), "192.0.2.1") == 0 && inet_addr("bad") == INADDR_NONE);
    return 0;
}

static int test_net(void)
{
    const aar_api *saved = aar_api_ptr;
    aar_api fake = {0};
    int rc;

    CHECK(aar_net_socket(AAR_AF_INET, AAR_SOCK_STREAM, 0) == AAR_E_NOSYS);
    CHECK(socket(AF_INET, SOCK_STREAM, 0) == -1 && errno == EAFNOSUPPORT);
    memcpy(&fake, saved, saved->size < sizeof fake ? saved->size : sizeof fake);
    fake.size = sizeof fake;
    install_test_net(&fake);
    aar_api_ptr = &fake;
    rc = test_net_fd() || test_net_names();
    aar_api_ptr = saved;
    return rc;
}

/* The minor 7 slots: each fake records its arguments and returns its own
 * mark, so a wrapper that calls the wrong slot or drops or reorders an
 * argument fails. On A32 a uint64_t takes an even register pair or 8 aligned
 * stack bytes, which moves the arguments after it. */
static struct {
    int calls;
    int id;
    uint64_t u64;
    uint32_t u32;
    const void *p;
    const void *q;
} m7;

static void m7_note(int id, uint64_t u64, uint32_t u32, const void *p, const void *q)
{
    m7.calls++;
    m7.id = id;
    m7.u64 = u64;
    m7.u32 = u32;
    m7.p = p;
    m7.q = q;
}

static int m7_code_alloc(uint64_t bytes, uint32_t flags, aar_code_region *out)
{
    m7_note(0, bytes, flags, out, NULL);
    return 201;
}

static int m7_code_sync(const void *rx, uint64_t bytes)
{
    m7_note(0, bytes, 0, rx, NULL);
    return 202;
}

static int m7_code_sync_all(const aar_code_region *region)
{
    m7_note(0, 0, 0, region, NULL);
    return 203;
}

static int m7_code_free(aar_code_region *region)
{
    m7_note(0, 0, 0, region, NULL);
    return 204;
}

static int m7_block_list(aar_block_info *out, uint32_t max, uint32_t *out_n)
{
    m7_note(0, 0, max, out, out_n);
    return 205;
}

static int m7_block_open(const char *name, uint32_t mode, aar_block_info *info)
{
    m7_note(0, 0, mode, name, info);
    return 206;
}

static int m7_block_close(int id)
{
    m7_note(id, 0, 0, NULL, NULL);
    return 207;
}

static int m7_block_read(int id, uint64_t sector, uint32_t count, void *buf)
{
    m7_note(id, sector, count, buf, NULL);
    return 208;
}

static int m7_block_write(int id, uint64_t sector, uint32_t count, const void *buf)
{
    m7_note(id, sector, count, buf, NULL);
    return 209;
}

static int m7_block_flush(int id)
{
    m7_note(id, 0, 0, NULL, NULL);
    return 210;
}

static int m7_block_read_async(int id, uint64_t sector, uint32_t count, void *buf,
                               uint32_t *ticket)
{
    m7_note(id, sector, count, buf, ticket);
    return 211;
}

static int m7_block_write_async(int id, uint64_t sector, uint32_t count,
                                const void *buf, uint32_t *ticket)
{
    m7_note(id, sector, count, buf, ticket);
    return 212;
}

static int m7_block_collect(uint32_t ticket, int32_t *status)
{
    m7_note(0, 0, ticket, status, NULL);
    return 213;
}

static void m7_install(aar_api *t)
{
    t->code_alloc = m7_code_alloc;
    t->code_sync = m7_code_sync;
    t->code_sync_all = m7_code_sync_all;
    t->code_free = m7_code_free;
    t->block_list = m7_block_list;
    t->block_open = m7_block_open;
    t->block_close = m7_block_close;
    t->block_read = m7_block_read;
    t->block_write = m7_block_write;
    t->block_flush = m7_block_flush;
    t->block_read_async = m7_block_read_async;
    t->block_write_async = m7_block_write_async;
    t->block_collect = m7_block_collect;
}

/* Every minor 7 wrapper returns AAR_E_NOSYS without calling its slot when
 * the codegen group (code) or the block group (block) is not served. */
static int m7_refused(int code, int block)
{
    aar_code_region region = {0};
    aar_block_info info = {0};
    uint32_t n = 0, ticket = 0;
    int32_t status = 0;
    char buf[4] = {0};

    m7.calls = 0;
    if (code) {
        CHECK(aar_code_alloc(4096, AAR_CODE_DUAL, &region) == AAR_E_NOSYS);
        CHECK(aar_code_sync(buf, 4) == AAR_E_NOSYS);
        CHECK(aar_code_sync_all(&region) == AAR_E_NOSYS);
        CHECK(aar_code_free(&region) == AAR_E_NOSYS);
    }
    if (block) {
        CHECK(aar_block_list(&info, 1, &n) == AAR_E_NOSYS);
        CHECK(aar_block_open("disk", AAR_BLOCK_READ, &info) == AAR_E_NOSYS);
        CHECK(aar_block_close(3) == AAR_E_NOSYS);
        CHECK(aar_block_read(3, 0, 1, buf) == AAR_E_NOSYS);
        CHECK(aar_block_write(3, 0, 1, buf) == AAR_E_NOSYS);
        CHECK(aar_block_flush(3) == AAR_E_NOSYS);
        CHECK(aar_block_read_async(3, 0, 1, buf, &ticket) == AAR_E_NOSYS);
        CHECK(aar_block_write_async(3, 0, 1, buf, &ticket) == AAR_E_NOSYS);
        CHECK(aar_block_collect(1, &status) == AAR_E_NOSYS);
    }
    CHECK(m7.calls == 0);
    return 0;
}

static int m7_passes(void)
{
    const uint64_t big = 0x123456789ABCDEF0ull;
    aar_code_region region = {0};
    aar_block_info info = {0};
    uint32_t n = 0, ticket = 0;
    int32_t status = 0;
    char buf[4] = {0};

    m7.calls = 0;
    CHECK(aar_code_alloc(big, AAR_CODE_RWX, &region) == 201 &&
          m7.u64 == big && m7.u32 == AAR_CODE_RWX && m7.p == &region);
    CHECK(aar_code_sync(buf + 1, big) == 202 && m7.p == buf + 1 && m7.u64 == big);
    CHECK(aar_code_sync_all(&region) == 203 && m7.p == &region);
    CHECK(aar_code_free(&region) == 204 && m7.p == &region);
    CHECK(aar_block_list(&info, 0x80000001u, &n) == 205 &&
          m7.p == &info && m7.u32 == 0x80000001u && m7.q == &n);
    CHECK(aar_block_open("disk", AAR_BLOCK_READ | AAR_BLOCK_WRITE, &info) == 206 &&
          strcmp((const char *)m7.p, "disk") == 0 &&
          m7.u32 == (AAR_BLOCK_READ | AAR_BLOCK_WRITE) && m7.q == &info);
    CHECK(aar_block_close(-7) == 207 && m7.id == -7);
    CHECK(aar_block_read(5, big, 0xFFFFFFFEu, buf) == 208 &&
          m7.id == 5 && m7.u64 == big && m7.u32 == 0xFFFFFFFEu && m7.p == buf);
    CHECK(aar_block_write(6, ~big, 3, buf + 2) == 209 &&
          m7.id == 6 && m7.u64 == ~big && m7.u32 == 3 && m7.p == buf + 2);
    CHECK(aar_block_flush(8) == 210 && m7.id == 8);
    CHECK(aar_block_read_async(9, big, 128, buf, &ticket) == 211 &&
          m7.id == 9 && m7.u64 == big && m7.u32 == 128 && m7.p == buf && m7.q == &ticket);
    CHECK(aar_block_write_async(10, ~big, 2, buf + 3, &ticket) == 212 &&
          m7.id == 10 && m7.u64 == ~big && m7.u32 == 2 && m7.p == buf + 3 &&
          m7.q == &ticket);
    CHECK(aar_block_collect(0xFEDCBA98u, &status) == 213 &&
          m7.u32 == 0xFEDCBA98u && m7.p == &status);
    CHECK(m7.calls == 13);
    return 0;
}

static int test_codegen_block(void)
{
    const aar_api *saved = aar_api_ptr;
    aar_api fake = {0};
    int rc;

    /* The loader's table serves neither group. */
    if (m7_refused(1, 1))
        return 1;
    memcpy(&fake, saved, saved->size < sizeof fake ? saved->size : sizeof fake);
    aar_api_ptr = &fake;
    m7_install(&fake);
    /* A minor 6 table: the slots lie beyond size. */
    fake.size = (uint32_t)offsetof(aar_api, code_alloc);
    rc = m7_refused(1, 1);
    /* Codegen covered, block not. */
    if (!rc) {
        aar_code_region region = {0};

        fake.size = (uint32_t)offsetof(aar_api, block_list);
        rc = m7_refused(0, 1) || aar_code_free(&region) != 204;
    }
    if (!rc) {
        fake.size = sizeof fake;
        rc = m7_passes();
    }
    /* Covered and NULL: not implemented. */
    if (!rc) {
        fake.code_alloc = NULL;
        fake.code_sync = NULL;
        fake.code_sync_all = NULL;
        fake.code_free = NULL;
        fake.block_list = NULL;
        fake.block_open = NULL;
        fake.block_close = NULL;
        fake.block_read = NULL;
        fake.block_write = NULL;
        fake.block_flush = NULL;
        fake.block_read_async = NULL;
        fake.block_write_async = NULL;
        fake.block_collect = NULL;
        rc = m7_refused(1, 1);
    }
    aar_api_ptr = saved;
    return rc;
}

/* ---- random bytes: the wrapper, getentropy and arc4random ---- */

static uint32_t rnd_calls, rnd_len;
static int rnd_rc;

/* Counts, so every call gives different bytes; the test needs no more. */
static int rnd_bytes(void *buf, uint32_t len)
{
    static unsigned char next = 1;
    uint32_t i;

    rnd_calls++;
    rnd_len = len;
    if (rnd_rc != AAR_OK)
        return rnd_rc;
    for (i = 0; i < len; i++)
        ((unsigned char *)buf)[i] = next++;
    return AAR_OK;
}

static int random_checks(aar_api *fake)
{
    unsigned char buf[258];
    uint32_t a, b;

    /* A table that ends before the slot, and a NULL slot. */
    fake->random_bytes = rnd_bytes;
    fake->size = (uint32_t)offsetof(aar_api, random_bytes);
    CHECK(aar_random_bytes(buf, 16) == AAR_E_NOSYS && rnd_calls == 0);
    fake->size = sizeof *fake;
    fake->random_bytes = NULL;
    CHECK(aar_random_bytes(buf, 16) == AAR_E_NOSYS);
    errno = 0;
    CHECK(getentropy(buf, 16) == -1 && errno == ENOSYS);

    fake->random_bytes = rnd_bytes;
    CHECK(aar_random_bytes(buf, 16) == AAR_OK && rnd_calls == 1 && rnd_len == 16);
    memset(buf, 0, sizeof buf);
    CHECK(getentropy(buf + 1, 256) == 0 && rnd_len == 256 && rnd_calls == 2);
    CHECK(buf[0] == 0 && buf[257] == 0 && buf[1] != buf[2]);
    /* Too long is refused and nothing asks the runtime; 0 bytes succeed. */
    errno = 0;
    CHECK(getentropy(buf, 257) == -1 && errno == EIO && rnd_calls == 2);
    CHECK(getentropy(buf, 0) == 0 && rnd_calls == 2);
    /* A source that failed. */
    rnd_rc = AAR_E_IO;
    errno = 0;
    CHECK(getentropy(buf, 16) == -1 && errno == EIO && rnd_calls == 3);
    rnd_rc = AAR_OK;

    a = arc4random();
    b = arc4random();
    CHECK(rnd_calls == 4 && a != b);
    /* Only SIGKILL ends the app. */
    errno = 0;
    CHECK(kill(getpid(), SIGUSR1) == -1 && errno == ENOSYS);
    return 0;
}

static int test_random(void)
{
    const aar_api *saved = aar_api_ptr;
    aar_api fake = {0};
    int rc;

    memcpy(&fake, saved, saved->size < sizeof fake ? saved->size : sizeof fake);
    aar_api_ptr = &fake;
    rc = random_checks(&fake);
    aar_api_ptr = saved;
    return rc;
}

int aar_main(int argc, char **argv)
{
    CHECK(argc == 2 && strcmp(argv[0], "app") == 0 && strcmp(argv[1], "one") == 0);
    CHECK(aar_api_ptr != NULL);
    /* The loader has no random_bytes, so arc4random must not return. */
    if (getenv("AAR_RANDOM_MISSING")) {
        printf("arc4random returned %lu\n", (unsigned long)arc4random());
        return 0;
    }
    if (test_init_arrays() || test_heap() || test_files() ||
        test_open_flags() || test_big_size() || test_wrappers() ||
        test_names() || test_truncate() || test_modes() || test_fstat_descriptor() ||
        test_keep_date() || test_shared_date() || test_open_nomem() ||
        test_busy_list_close() || test_cwd() || test_utime() ||
        test_clock() || test_env() || test_net() || test_codegen_block() ||
        test_random())
        return 1;
    printf("printf %d %s %5.2f\n", 42, "ok", 3.14159);
    puts("runtime_test PASS");
    return 0;
}
