/*
 * Layer 2 of libaar: glue for a PIC newlib. Not linked into a freestanding
 * image.
 *
 * Heap. The private heap starts as the range the runtime reports through
 * heap_range. _sbrk then grows and shrinks it at its end in whole heap
 * granules through heap_grow and heap_shrink. This is not a firmware _sbrk.
 *
 * Descriptors 0, 1 and 2 are the console: writes go to console_write, which
 * writes every byte or fails, and reads return 0 at the end of input. They are
 * separate from aar_log. Descriptors 3 and above are the ids that
 * aar_file_open returns (AAR_FD_BASE is 3), so fopen, fread, fwrite, fseek
 * and fclose work over aar_file_*. _isatty reports 0 everywhere, so stdio
 * buffers fully and exit flushes it.
 *
 * Paths and the working directory. Every function here that takes a path
 * resolves it first (resolve): a path with a volume or assign prefix (a ':'
 * in its first component) goes to the client unchanged, a leading '/' starts
 * at the client's root, and any other path starts at the working directory.
 * "." and ".." are folded as text; a ".." above the root stays in the path,
 * so the client refuses it, and one above a volume prefix stops there. A
 * working directory on a volume is first read as AmigaDOS reads it, with an
 * empty component as the parent. The root itself is passed as ".". A result
 * longer than AAR_PATH_MAX is ENAMETOOLONG. `chdir` checks with
 * aar_file_stat that the resolved path is a directory and keeps that exact
 * path, and `getcwd` gives "/", "/a/b" or the volume path as chdir kept it.
 * The aar_file_* calls themselves do not know the working directory.
 * `opendir`, `readdir`, `rewinddir` and `closedir` are aar_file_list_*;
 * <sys/dirent.h> comes from libaar/posix. A list close that answers
 * AAR_E_BUSY keeps the stream and its list id.
 *
 * Files and directories. `_unlink` is aar_file_delete and removes a file or an
 * empty directory, which is what `remove` needs. `rename` and `_rename` are
 * aar_file_rename with AAR_RENAME_REPLACE, so an existing target is replaced
 * as POSIX says; AmigaDOS has no atomic replace, so the client deletes the
 * target and then renames, and a failure in between loses it. `mkdir`,
 * `_mkdir`, `rmdir`, `ftruncate`, `truncate`, `chmod`, `utime` and `utimes`
 * are aar_dir_create, aar_file_delete, aar_file_truncate, aar_file_set_protect
 * and aar_file_set_date. `chmod` maps the owner bits of the mode onto the
 * AmigaDOS bits (see mode_to_protect) and keeps the archive, pure, script and
 * hold bits; `_stat` and `lstat` map them back. `_open` keeps the resolved
 * path of each descriptor (struct fd_file). `_fstat` gives the size from the
 * descriptor and the mode, permission bits and date from aar_file_stat of
 * that path, which names another file after a rename; when that stat fails,
 * a regular file, 0644 and the date 0. AmigaDOS dates a written file when it
 * is closed, so a date set while the file is open is kept as the pending
 * date of every descriptor open on that path: `futimes` and `futimens` set
 * it, and so do `utime`, `utimes` and `utimensat` once the client accepted
 * the date while a descriptor has the path open for writing. `_fstat`
 * reports a pending date, and the `_close` that leaves no descriptor open
 * for writing on the path sets it with aar_file_set_date after the file is
 * closed.
 *
 * Time. `_gettimeofday` (and so `time`) is aar_time_unix_us. `_times` (and so
 * `clock`) counts aar_time_us from the start of the program, in
 * CLOCKS_PER_SEC ticks, all of it as user time. `clock_gettime` reads
 * CLOCK_REALTIME from aar_time_unix_us and CLOCK_MONOTONIC from aar_time_us;
 * both have a resolution of 1 microsecond. The sleeps (nanosleep and the
 * rest) are in threads.c, because they run the app's other threads.
 *
 * Random numbers. `_getentropy`, which newlib's getentropy and arc4random
 * call, is aar_random_bytes. It fails when the runtime has no secure source;
 * nothing here falls back to a clock. arc4random has no error return and
 * raises SIGKILL when getentropy fails, so `_kill` ends the app for it.
 *
 * sysconf. This file defines `__wrap_sysconf`, and the link passes
 * -Wl,--wrap=sysconf: newlib's malloc asks sysconf for the page size, which
 * would pull newlib's A32 sysconf.o, which knows nothing else. The wrapper
 * answers the page size, the clock tick and the number of processors, 1.
 *
 * Environment. `getenv`, `_getenv_r`, `setenv`, `unsetenv` and `putenv` use a
 * private table. A name is read from the host with aar_env_get the first time
 * it is asked for and then stays as it was found; setenv, unsetenv and putenv
 * change only this table, never the host's. A pointer that getenv returned
 * stays valid until that name is set or unset. newlib's `environ` is not
 * used and stays empty. This file defines `__wrap_getenv` and
 * `__wrap__getenv_r`, not `getenv` and `_getenv_r`: libstdc++ pulls newlib's
 * getenv.o out of libc, and a second definition would clash with it or lose to
 * it by archive order. The link must pass -Wl,--wrap=getenv
 * -Wl,--wrap=_getenv_r (mk/aar.mk and cmake/aar.cmake do), which sends every
 * reference to the wrappers and keeps newlib's members out.
 *
 * Not provided, and so a link error when used: _link (so `link`), fchmod,
 * symlink, readlink, fsync, fchdir. The table has no such calls.
 *
 * Sockets. With AAR_GROUP_NET the runtime picks socket ids from the id space
 * of its open files, so a socket is a descriptor: `_read`, `_write`, `_close`,
 * `_fstat`, `_lseek`, `_isatty` and `ftruncate` here know which descriptors
 * are sockets (sock_kind, filled by socket and accept in sockets.c) and send
 * those to aar_net_*; a socket is never a file. The POSIX socket calls, poll,
 * select, fcntl, ioctl and the name and address functions are in sockets.c.
 *
 * aar_alloc and aar_free sit on newlib's malloc.
 *
 * SPDX-License-Identifier: MIT
 */
#define _DEFAULT_SOURCE 1
#include "aar_internal.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/time.h>
#include <sys/times.h>
#include <time.h>
#include <utime.h>
#include <unistd.h>

/* ---- Errors ------------------------------------------------------------- */

static int errno_of(int rc)
{
    switch (rc) {
    case AAR_E_INVAL:    return EINVAL;
    case AAR_E_NOMEM:    return ENOMEM;
    case AAR_E_BUSY:     return EBUSY;
    case AAR_E_NOENT:    return ENOENT;
    case AAR_E_ACCES:    return EACCES;
    case AAR_E_NOSYS:    return ENOSYS;
    case AAR_E_TIMEDOUT: return ETIMEDOUT;
    case AAR_E_FAULT:    return EFAULT;
    case AAR_E_NOSPC:    return ENOSPC;
    case AAR_E_EXIST:    return EEXIST;
    case AAR_E_BADF:     return EBADF;
    default:             return EIO;
    }
}

static int fail(int rc)
{
    errno = errno_of(rc);
    return -1;
}

/* The errno of an AAR_E_* code from a socket call. The codes that mean
 * something else for a file (NOSPC: a datagram too large) are mapped here. */
int aar_net_errno(int rc)
{
    switch (rc) {
    case AAR_E_INVAL:      return EINVAL;
    case AAR_E_NOMEM:      return ENOMEM;
    case AAR_E_BUSY:       return EBUSY;
    case AAR_E_ACCES:      return EACCES;
    case AAR_E_NOSYS:      return ENOSYS;
    case AAR_E_TIMEDOUT:   return ETIMEDOUT;
    case AAR_E_FAULT:      return EFAULT;
    case AAR_E_NOSPC:      return EMSGSIZE;
    case AAR_E_BADF:       return EBADF;
    case AAR_E_AGAIN:      return EAGAIN;
    case AAR_E_INPROGRESS: return EINPROGRESS;
    case AAR_E_ALREADY:    return EALREADY;
    case AAR_E_ISCONN:     return EISCONN;
    case AAR_E_NOTCONN:    return ENOTCONN;
    case AAR_E_CONNREFUSED: return ECONNREFUSED;
    case AAR_E_CONNRESET:  return ECONNRESET;
    case AAR_E_ADDRINUSE:  return EADDRINUSE;
    case AAR_E_ADDRNOTAVAIL: return EADDRNOTAVAIL;
    case AAR_E_UNREACH:    return EHOSTUNREACH;
    default:               return EIO;
    }
}

static int fail_net(int rc)
{
    errno = aar_net_errno(rc);
    return -1;
}

/* ---- The working directory ---------------------------------------------- */

/* The working directory: "" is the client's root, "a/b" a folded directory
 * under it, and a path with a volume or assign prefix ("VOL:", "VOL:a/b") is
 * kept exactly as chdir sent it to the client. It belongs to the process, as
 * in POSIX, and nothing in this section switches threads. */
static char cwd[AAR_PATH_MAX + 1];

/* The length of the volume or assign prefix of path: up to and including a
 * ':' in its first component. 0 for a path without one. */
static size_t volume_prefix(const char *path)
{
    size_t i;

    for (i = 0; path[i] && path[i] != '/'; i++)
        if (path[i] == ':')
            return i + 1;
    return 0;
}

/* Folds the components of rel onto the len bytes of out, whose first keep
 * bytes are a volume prefix. Empty components and "." are dropped, and ".."
 * removes the last component. ".." with no component left stops at a volume
 * prefix and otherwise stays in the result, where the client refuses it.
 * Returns the new length, or (size_t)-1 when the result would not fit in
 * AAR_PATH_MAX bytes. */
static size_t fold(char *out, size_t len, size_t keep, const char *rel)
{
    while (*rel) {
        size_t n = 0;
        int add;

        while (rel[n] && rel[n] != '/')
            n++;
        add = n != 0 && !(n == 1 && rel[0] == '.');
        if (n == 2 && rel[0] == '.' && rel[1] == '.') {
            size_t start = len;

            while (start > keep && out[start - 1] != '/')
                start--;
            if (start < len && (keep || !(len - start == 2 && out[start] == '.' &&
                                          out[start + 1] == '.'))) {
                len = start > keep ? start - 1 : start;
                add = 0;
            } else if (keep) {
                add = 0;
            }
        }
        if (add) {
            if (len + (len > keep) + n > AAR_PATH_MAX)
                return (size_t)-1;
            if (len > keep)
                out[len++] = '/';
            memcpy(out + len, rel, n);
            len += n;
        }
        rel += n;
        if (*rel == '/')
            rel++;
    }
    out[len] = 0;
    return len;
}

/* Copies a volume path to out as AmigaDOS reads it, with the parent markers
 * resolved: after the keep bytes of the prefix, a '/' that starts a
 * component (a leading one, or the second of two) is the parent, which stops
 * at the volume, and a '/' after a name only separates. Any name, "." and
 * ".." too, is a name. Returns the length, never more than strlen(path). */
static size_t amiga_fold(char *out, const char *path, size_t keep)
{
    const char *p = path + keep;
    size_t len = keep;

    memcpy(out, path, keep);
    while (*p) {
        if (*p == '/') {
            while (len > keep && out[len - 1] != '/')
                len--;
            if (len > keep)
                len--;
            p++;
            continue;
        }
        if (len > keep)
            out[len++] = '/';
        while (*p && *p != '/')
            out[len++] = *p++;
        if (*p == '/')
            p++;
    }
    out[len] = 0;
    return len;
}

/* The path that the aar_file_* calls get for path: a path with a volume or
 * assign prefix unchanged, a path with a leading '/' from the client's root,
 * any other from the working directory, folded. A working directory on a
 * volume is read as AmigaDOS reads it (amiga_fold) before the relative path
 * folds onto it. The root itself is ".". Returns 0, or -1 with errno set. */
static int resolve(const char *path, char out[AAR_PATH_MAX + 1])
{
    size_t len = 0;
    size_t keep = 0;

    if (!path) {
        errno = EFAULT;
        return -1;
    }
    if (!path[0]) {
        errno = ENOENT;
        return -1;
    }
    if (volume_prefix(path)) {
        len = strlen(path);
        if (len > AAR_PATH_MAX) {
            errno = ENAMETOOLONG;
            return -1;
        }
        memcpy(out, path, len + 1);
        return 0;
    }
    if (path[0] != '/') {
        keep = volume_prefix(cwd);
        if (keep) {
            len = amiga_fold(out, cwd, keep);
        } else {
            len = strlen(cwd);
            memcpy(out, cwd, len);
        }
    }
    len = fold(out, len, keep, path);
    if (len == (size_t)-1) {
        errno = ENAMETOOLONG;
        return -1;
    }
    if (len == 0)
        memcpy(out, ".", 2);
    return 0;
}

/* The new working directory is checked and kept as the exact path that the
 * other calls would send for path, so chdir and stat agree on what it
 * names. */
int chdir(const char *path)
{
    char full[AAR_PATH_MAX + 1];
    aar_stat as;
    int rc;

    if (resolve(path, full) != 0)
        return -1;
    rc = aar_file_stat(full, &as);
    if (rc != AAR_OK)
        return fail(rc);
    if (as.mode != AAR_MODE_DIR) {
        errno = ENOTDIR;
        return -1;
    }
    if (strcmp(full, ".") == 0)
        cwd[0] = 0;
    else
        memcpy(cwd, full, strlen(full) + 1);
    return 0;
}

/* "/" for the root, "/a/b" under it, "VOL:a/b" on a volume: chdir and the
 * other calls resolve each of them back to the same directory. A NULL buf
 * asks for a malloc'd copy, of size bytes or, with size 0, as long as
 * needed. */
char *getcwd(char *buf, size_t size)
{
    const char *lead = volume_prefix(cwd) ? "" : "/";
    size_t need = strlen(lead) + strlen(cwd) + 1;

    if (buf && size == 0) {
        errno = EINVAL;
        return NULL;
    }
    if (!buf && size == 0)
        size = need;
    if (size < need) {
        errno = ERANGE;
        return NULL;
    }
    if (!buf && !(buf = malloc(size))) {
        errno = ENOMEM;
        return NULL;
    }
    memcpy(buf, lead, strlen(lead));
    memcpy(buf + strlen(lead), cwd, strlen(cwd) + 1);
    return buf;
}

/* ---- Sockets among the descriptors -------------------------------------- */

/* Two bits per descriptor: zero for non-sockets, otherwise AAR_SOCK_*.
 * The inline map handles the usual small ids without allocating. */
static uint32_t sock_inline[8];
static uint32_t *sock_overflow;
static size_t sock_words;

int aar_sock_kind(int fd)
{
    unsigned word = (unsigned)fd / 16u;
    unsigned shift = ((unsigned)fd % 16u) * 2u;
    size_t base = sizeof sock_inline / sizeof *sock_inline;

    if (fd < 0)
        return 0;
    if (word < base)
        return (int)((sock_inline[word] >> shift) & 3u);
    word -= (unsigned)base;
    return word < sock_words ? (int)((sock_overflow[word] >> shift) & 3u) : 0;
}

int aar_sock_set_kind(int fd, int kind)
{
    unsigned word = (unsigned)fd / 16u;
    unsigned shift = ((unsigned)fd % 16u) * 2u;
    size_t base = sizeof sock_inline / sizeof *sock_inline;
    uint32_t *p;

    if (word < base) {
        p = &sock_inline[word];
    } else {
        word -= (unsigned)base;
        if (word >= sock_words) {
            size_t words = (size_t)word + 1;

            if (!kind)
                return 0;
            p = realloc(sock_overflow, words * sizeof *p);
            if (!p)
                return -1;
            memset(p + sock_words, 0, (words - sock_words) * sizeof *p);
            sock_overflow = p;
            sock_words = words;
        }
        p = &sock_overflow[word];
    }
    *p = (*p & ~(3u << shift)) | ((uint32_t)kind << shift);
    return 0;
}

/* ---- Heap --------------------------------------------------------------- */

static uint8_t *heap_base;
static uint8_t *heap_brk;
static uint8_t *heap_end;
static uint32_t heap_step;
static int heap_ready;

static int heap_init(void)
{
    void *base = 0;
    uint64_t bytes = 0;
    aar_info info;

    if (heap_ready)
        return 1;
    aar_heap_range(&base, &bytes);
    if (!base || bytes > (uint64_t)((uintptr_t)-1 - (uintptr_t)base))
        return 0;
    heap_step = AAR_HEAP_GRANULE;
    info.size = (uint32_t)sizeof(info);
    info.heap_granule = 0;
    if (aar_get_info(&info) == AAR_OK && info.heap_granule != 0u &&
        (info.heap_granule & (info.heap_granule - 1u)) == 0u)
        heap_step = info.heap_granule;
    heap_base = (uint8_t *)base;
    heap_end = heap_base + (size_t)bytes;
    heap_brk = heap_base;
    heap_ready = 1;
    return 1;
}

/* Commit at least `need` more bytes at the heap end. */
static int heap_extend(size_t need)
{
    uint64_t mask = (uint64_t)heap_step - 1u;
    uint64_t bytes;
    void *old_break = 0;

    if ((uint64_t)need > UINT64_MAX - mask)
        return 0;
    bytes = ((uint64_t)need + mask) & ~mask;
    if (bytes > (uint64_t)((uintptr_t)-1 - (uintptr_t)heap_end))
        return 0;
    if (aar_heap_grow(bytes, &old_break) != AAR_OK ||
        (uint8_t *)old_break != heap_end)
        return 0;
    heap_end += (size_t)bytes;
    return 1;
}

/* Return whole granules above the break, keeping one granule of slack. */
static void heap_trim(void)
{
    size_t spare = (size_t)(heap_end - heap_brk);
    size_t bytes;
    void *new_break = 0;

    if (spare < 2u * (size_t)heap_step)
        return;
    bytes = (spare - heap_step) & ~((size_t)heap_step - 1u);
    if (aar_heap_shrink(bytes, &new_break) == AAR_OK)
        heap_end = (uint8_t *)new_break;
}

void *_sbrk(ptrdiff_t increment)
{
    uint8_t *previous;
    size_t step;

    if (!heap_init()) {
        errno = ENOMEM;
        return (void *)-1;
    }
    previous = heap_brk;
    if (increment >= 0) {
        size_t room = (size_t)(heap_end - heap_brk);

        step = (size_t)increment;
        if (step > room && !heap_extend(step - room)) {
            errno = ENOMEM;
            return (void *)-1;
        }
    } else {
        step = (size_t)(-(increment + 1)) + 1u;
        if (step > (size_t)(heap_brk - heap_base)) {
            errno = ENOMEM;
            return (void *)-1;
        }
    }
    heap_brk = previous + increment;
    if (increment < 0)
        heap_trim();
    return previous;
}

/* ---- Process ------------------------------------------------------------ */

void _exit(int code)
{
    aar_exit(code);
    for (;;)
        ;
}

int _isatty(int fd)
{
    if (aar_sock_kind(fd))
        errno = ENOTTY;
    return 0;
}

/* There are no signals between programs. SIGKILL to the app itself must not
 * return: newlib's arc4random raises it when getentropy fails, and would go on
 * with an all-zero key. */
int _kill(int pid, int sig)
{
    static const char msg[] =
        "aar: SIGKILL raised; arc4random does this without a source of random bytes";

    if (pid == getpid() && sig == SIGKILL) {
        aar_log(msg, sizeof msg - 1u);
        _exit(128 + SIGKILL);
    }
    errno = ENOSYS;
    return -1;
}

int _getpid(void)
{
    return 1;
}

/* getentropy(3): at most 256 bytes, and EIO for more. */
int _getentropy(void *buf, size_t len)
{
    int rc;

    if (len > AAR_RANDOM_MAX) {
        errno = EIO;
        return -1;
    }
    if (len == 0)
        return 0;
    rc = aar_random_bytes(buf, (uint32_t)len);
    return rc == AAR_OK ? 0 : fail(rc);
}

/* ---- Files and console -------------------------------------------------- */

static int is_console(int fd)
{
    return fd >= 0 && fd < AAR_FD_BASE;
}

/* What _open remembers about a file descriptor. The table has no fstat and
 * no call that dates an open file, so the path the file was opened with
 * stands in for the file: fstat asks the client about it, and the close
 * applies a pending date to it. The records of the open files form a list,
 * and _open allocates its record before the file is opened, so that no
 * allocation can fail after the client has created or truncated a file. */
struct fd_file {
    struct fd_file *next;
    int fd;
    int64_t mtime;   /* the pending date, Unix seconds */
    uint8_t pending; /* a close sets mtime on path */
    uint8_t writes;  /* opened for writing */
    uint8_t append;  /* O_APPEND: every write seeks to the end first, so
                      * another writer extending the file, or an lseek,
                      * cannot make a write land before the end */
    char path[];     /* the resolved path */
};

static struct fd_file *fd_files;

static struct fd_file *fd_file(int fd)
{
    struct fd_file *file;

    for (file = fd_files; file; file = file->next)
        if (file->fd == fd)
            return file;
    return NULL;
}

/* Takes the record of fd out of the list and returns it, or NULL. */
static struct fd_file *fd_file_unlink(int fd)
{
    struct fd_file **link;

    for (link = &fd_files; *link; link = &(*link)->next) {
        if ((*link)->fd == fd) {
            struct fd_file *file = *link;

            *link = file->next;
            return file;
        }
    }
    return NULL;
}

/* The pending date is one per path: every open record of the path carries
 * the latest one, so whichever descriptor closes last applies it. */
static void path_set_pending(const char *path, int64_t mtime)
{
    struct fd_file *file;

    for (file = fd_files; file; file = file->next) {
        if (strcmp(file->path, path) == 0) {
            file->mtime = mtime;
            file->pending = 1;
        }
    }
}

/* An open record of path, one opened for writing if writes. */
static struct fd_file *path_open(const char *path, int writes)
{
    struct fd_file *file;

    for (file = fd_files; file; file = file->next)
        if ((!writes || file->writes) && strcmp(file->path, path) == 0)
            return file;
    return NULL;
}

int _open(const char *path, int flags, ...)
{
    char full[AAR_PATH_MAX + 1];
    int access = flags & O_ACCMODE;
    struct fd_file *file;
    struct fd_file *other;
    uint32_t aflags;
    size_t n;
    int fd;

    if (resolve(path, full) != 0)
        return -1;
    if (access == O_RDONLY)
        aflags = AAR_FILE_READ;
    else if (access == O_WRONLY)
        aflags = AAR_FILE_WRITE;
    else
        aflags = AAR_FILE_READ | AAR_FILE_WRITE;

    /* O_CREAT, O_TRUNC and O_EXCL map one to one onto the flags of
     * aar_file_open, which the runtime applies as a single operation. No
     * existence check comes first: the client's open decides, so a file that
     * appears in between cannot be replaced by mistake. O_EXCL means
     * something only together with O_CREAT. */
    if ((flags & (O_CREAT | O_TRUNC)) != 0 && access == O_RDONLY) {
        errno = EINVAL;
        return -1;
    }
    if ((flags & O_CREAT) != 0) {
        aflags |= AAR_FILE_CREATE;
        if ((flags & O_EXCL) != 0)
            aflags |= AAR_FILE_EXCL;
    }
    if ((flags & O_TRUNC) != 0)
        aflags |= AAR_FILE_TRUNCATE;

    n = strlen(full) + 1;
    file = malloc(sizeof *file + n);
    if (!file) {
        errno = ENOMEM;
        return -1;
    }
    memset(file, 0, sizeof *file);
    memcpy(file->path, full, n);
    file->writes = (aflags & AAR_FILE_WRITE) != 0;
    file->append = (flags & O_APPEND) != 0;

    fd = aar_file_open(full, aflags);
    if (fd < 0) {
        free(file);
        return fail(fd);
    }
    if (file->append) {
        int64_t pos = 0;
        int rc = aar_file_seek(fd, 0, AAR_SEEK_END, &pos);

        if (rc != AAR_OK) {
            (void)aar_file_close(fd);
            free(file);
            return fail(rc);
        }
    }
    /* A record left by an id whose close failed is stale now. */
    free(fd_file_unlink(fd));
    file->fd = fd;
    other = path_open(full, 0);
    if (other && other->pending) {
        file->mtime = other->mtime;
        file->pending = 1;
    }
    file->next = fd_files;
    fd_files = file;
    return fd;
}

int _close(int fd)
{
    int rc;

    if (is_console(fd))
        return 0;
    if (aar_sock_kind(fd)) {
        /* A busy transport never submitted the close. A native close
         * error, on the other hand, still releases the socket id. */
        rc = aar_net_close(fd);
        if (rc != AAR_E_BUSY)
            aar_sock_set_kind(fd, 0);
        return rc == AAR_OK ? 0 : fail_net(rc);
    }
    rc = aar_file_close(fd);
    if (rc != AAR_E_BUSY) {
        struct fd_file *file = fd_file_unlink(fd);

        /* The client dates a written file when it closes it, so a date set
         * while the file was open is set again now, unless another
         * descriptor still has the file open for writing: that one carries
         * the same date and sets it at its own close. The data is on disk
         * whatever the date answers, so its failure is not the close's. */
        if (rc == AAR_OK && file && file->pending &&
            !path_open(file->path, 1)) {
            struct fd_file *other;

            (void)aar_file_set_date(file->path, file->mtime);
            for (other = fd_files; other; other = other->next)
                if (strcmp(other->path, file->path) == 0)
                    other->pending = 0;
        }
        free(file);
    }
    return rc == AAR_OK ? 0 : fail(rc);
}

ssize_t _write(int fd, const void *buf, size_t count)
{
    const uint8_t *bytes = (const uint8_t *)buf;
    struct fd_file *file;
    size_t done = 0;

    if (fd < 0 || (fd < AAR_FD_BASE && fd != 1 && fd != 2)) {
        errno = EBADF;
        return -1;
    }
    if (count != 0 && !bytes) {
        errno = EFAULT;
        return -1;
    }
    if (count != 0 && aar_sock_kind(fd)) {
        /* As write(2) on a socket: what the send took, which may be less
         * than asked. */
        uint32_t sent = 0;
        uint32_t part = aar_socket_chunk(count);
        int src = aar_net_send(fd, bytes, part, 0, NULL, &sent);

        if (src != AAR_OK)
            return fail_net(src);
        if (sent > part) {
            errno = EIO;
            return -1;
        }
        return (ssize_t)sent;
    }
    file = count != 0 ? fd_file(fd) : NULL;
    if (file && file->append) {
        int64_t pos = 0;
        int rc = aar_file_seek(fd, 0, AAR_SEEK_END, &pos);

        if (rc != AAR_OK)
            return fail(rc);
    }
    while (done < count) {
        uint32_t wrote = 0;
        uint32_t chunk = count - done > UINT32_MAX ? UINT32_MAX :
                         (uint32_t)(count - done);
        int rc = is_console(fd) ?
                 aar_console_write(bytes + done, chunk, &wrote) :
                 aar_file_write(fd, bytes + done, chunk, &wrote);

        if (rc != AAR_OK || wrote > chunk) {
            errno = rc != AAR_OK ? errno_of(rc) : EIO;
            return done ? (ssize_t)done : -1;
        }
        done += wrote;
        if (wrote != chunk) {
            errno = EIO;
            return (ssize_t)done;
        }
    }
    return (ssize_t)done;
}

ssize_t _read(int fd, void *buf, size_t count)
{
    uint32_t got = 0;
    uint32_t chunk;
    int rc;

    if (fd < 0 || (fd < AAR_FD_BASE && fd != 0)) {
        errno = EBADF;
        return -1;
    }
    if (count != 0 && !buf) {
        errno = EFAULT;
        return -1;
    }
    if (count == 0)
        return 0;
    if (aar_sock_kind(fd)) {
        chunk = aar_socket_chunk(count);
        rc = aar_net_recv(fd, buf, chunk, 0, NULL, &got);
        if (rc != AAR_OK)
            return fail_net(rc);
    } else {
        chunk = count > UINT32_MAX ? UINT32_MAX : (uint32_t)count;
        rc = is_console(fd) ? aar_console_read(buf, chunk, &got) :
                              aar_file_read(fd, buf, chunk, &got);
        if (rc != AAR_OK) {
            errno = errno_of(rc);
            return -1;
        }
    }
    if (got > chunk) {
        errno = EIO;
        return -1;
    }
    return (ssize_t)got;
}

/* True when v is a non-negative value the target's off_t holds: 31 bits on
 * A32, where off_t is a 32-bit long, 63 bits on A64. */
static int off_fits(uint64_t v)
{
    return v <= (uint64_t)((off_t)(~((uint64_t)1 << (8 * sizeof(off_t) - 1))));
}

off_t _lseek(int fd, off_t offset, int whence)
{
    int64_t pos = 0;
    int rc;

    if (is_console(fd) || aar_sock_kind(fd)) {
        errno = ESPIPE;
        return -1;
    }
    if (whence != SEEK_SET && whence != SEEK_CUR && whence != SEEK_END) {
        errno = EINVAL;
        return -1;
    }
    rc = aar_file_seek(fd, (int64_t)offset, whence, &pos);
    if (rc != AAR_OK)
        return fail(rc);
    if (pos < 0 || !off_fits((uint64_t)pos)) {
        errno = EOVERFLOW;
        return -1;
    }
    return (off_t)pos;
}

/* The owner bits of a POSIX mode and the AmigaDOS protection bits (spec 7.1;
 * bits 0 to 3 mean DENY). Read, write and execute map to AAR_PROT_READ,
 * AAR_PROT_WRITE and AAR_PROT_EXECUTE; a mode without write also sets
 * AAR_PROT_DELETE, as AmigaDOS read-only protection does. Group and other bits
 * of a mode, and the set-id and sticky bits, are ignored: the table has no
 * such concept. */
#define PROT_PERM_MASK (AAR_PROT_DELETE | AAR_PROT_EXECUTE | AAR_PROT_WRITE | \
                        AAR_PROT_READ)

static uint32_t mode_to_protect(mode_t mode)
{
    uint32_t p = 0;

    if (!(mode & S_IRUSR))
        p |= AAR_PROT_READ;
    if (!(mode & S_IWUSR))
        p |= AAR_PROT_WRITE | AAR_PROT_DELETE;
    if (!(mode & S_IXUSR))
        p |= AAR_PROT_EXECUTE;
    return p;
}

/* The permission bits stat reports. The owner gets what the protection bits
 * allow; group and other get the same read and execute, and no write. */
static mode_t protect_to_perm(uint32_t protect)
{
    mode_t u = 0;

    if (!(protect & AAR_PROT_READ))
        u |= 4;
    if (!(protect & AAR_PROT_WRITE))
        u |= 2;
    if (!(protect & AAR_PROT_EXECUTE))
        u |= 1;
    return (mode_t)((u << 6) | ((u & 5u) << 3) | (u & 5u));
}

static void fill_stat(struct stat *st, const aar_stat *as)
{
    st->st_mode = (as->mode == AAR_MODE_DIR ? S_IFDIR : S_IFREG) |
                  protect_to_perm(as->protect);
    st->st_mtime = (time_t)as->mtime;
    st->st_blksize = 4096;
}

/* The table has no fstat: the size is found by seeking, then the position is
 * put back. The mode, the permission bits and the date come from a stat of
 * the path the descriptor was opened with, which may name another file by
 * now; when that stat fails, or the file was not opened by _open, they are a
 * regular file, 0644 and 0. A date that futimes, futimens or utime set while
 * the file is open is reported in place of the client's. */
int _fstat(int fd, struct stat *st)
{
    struct fd_file *file;
    aar_stat as;
    int64_t pos = 0;
    int64_t end = 0;
    int rc;

    memset(st, 0, sizeof(*st));
    if (aar_sock_kind(fd)) {
        st->st_mode = S_IFSOCK | 0600;
        st->st_blksize = 4096;
        return 0;
    }
    if (is_console(fd)) {
        st->st_mode = S_IFCHR | 0600;
        return 0;
    }
    rc = aar_file_seek(fd, 0, AAR_SEEK_CUR, &pos);
    if (rc == AAR_OK)
        rc = aar_file_seek(fd, 0, AAR_SEEK_END, &end);
    if (rc == AAR_OK)
        rc = aar_file_seek(fd, pos, AAR_SEEK_SET, &pos);
    if (rc != AAR_OK)
        return fail(rc);
    if (end < 0 || !off_fits((uint64_t)end)) {
        errno = EOVERFLOW;
        return -1;
    }
    st->st_mode = S_IFREG | 0644;
    st->st_blksize = 4096;
    file = fd_file(fd);
    if (file && aar_file_stat(file->path, &as) == AAR_OK)
        fill_stat(st, &as);
    if (file && file->pending)
        st->st_mtime = (time_t)file->mtime;
    st->st_size = (off_t)end;
    return 0;
}

int _stat(const char *path, struct stat *st)
{
    char full[AAR_PATH_MAX + 1];
    aar_stat as;
    int rc;

    if (resolve(path, full) != 0)
        return -1;
    rc = aar_file_stat(full, &as);
    if (rc != AAR_OK)
        return fail(rc);
    /* off_t is 32 bits on A32: a size it cannot hold is an error, not a
     * wrapped value. */
    if (!off_fits(as.size)) {
        errno = EOVERFLOW;
        return -1;
    }
    memset(st, 0, sizeof(*st));
    fill_stat(st, &as);
    st->st_size = (off_t)as.size;
    return 0;
}

/* The table has no links, so every path names the object itself. */
int lstat(const char *path, struct stat *st)
{
    return _stat(path, st);
}

/* ---- Changing files and directories ------------------------------------- */

/* A delete that fails on a directory that still has entries reports
 * AAR_E_EXIST (spec 7.1); POSIX calls that ENOTEMPTY. */
static int fail_delete(int rc)
{
    if (rc == AAR_E_EXIST) {
        errno = ENOTEMPTY;
        return -1;
    }
    return fail(rc);
}

int _unlink(const char *path)
{
    char full[AAR_PATH_MAX + 1];
    int rc;

    if (resolve(path, full) != 0)
        return -1;
    rc = aar_file_delete(full);
    return rc == AAR_OK ? 0 : fail_delete(rc);
}

int rmdir(const char *path)
{
    char full[AAR_PATH_MAX + 1];
    aar_stat as;
    int rc;

    if (resolve(path, full) != 0)
        return -1;
    /* file_delete removes a file as well, and rmdir on a file must not. */
    rc = aar_file_stat(full, &as);
    if (rc != AAR_OK)
        return fail(rc);
    if (as.mode != AAR_MODE_DIR) {
        errno = ENOTDIR;
        return -1;
    }
    rc = aar_file_delete(full);
    return rc == AAR_OK ? 0 : fail_delete(rc);
}

/* newlib calls _rename only where it has no _link; here rename is defined
 * directly, because its link and unlink fallback cannot replace a target. */
int _rename(const char *from, const char *to)
{
    char full_from[AAR_PATH_MAX + 1];
    char full_to[AAR_PATH_MAX + 1];
    int rc;

    if (resolve(from, full_from) != 0 || resolve(to, full_to) != 0)
        return -1;
    if (strcmp(full_from, full_to) == 0) {
        /* A rename onto itself does nothing. The client does that for any two names of one
         * object (spec 7.1); this shortcut for equal paths saves the call and the delete. */
        aar_stat as;

        rc = aar_file_stat(full_from, &as);
        return rc == AAR_OK ? 0 : fail(rc);
    }
    rc = aar_file_rename(full_from, full_to, AAR_RENAME_REPLACE);
    return rc == AAR_OK ? 0 : fail_delete(rc);
}

int rename(const char *from, const char *to)
{
    return _rename(from, to);
}

int _mkdir(const char *path, mode_t mode)
{
    char full[AAR_PATH_MAX + 1];
    int rc;

    (void)mode;
    if (resolve(path, full) != 0)
        return -1;
    rc = aar_dir_create(full);
    return rc == AAR_OK ? 0 : fail(rc);
}

int mkdir(const char *path, mode_t mode)
{
    return _mkdir(path, mode);
}

int ftruncate(int fd, off_t length)
{
    int rc;

    if (is_console(fd) || aar_sock_kind(fd) || length < 0) {
        errno = EINVAL;
        return -1;
    }
    rc = aar_file_truncate(fd, (uint64_t)length);
    return rc == AAR_OK ? 0 : fail(rc);
}

int truncate(const char *path, off_t length)
{
    char full[AAR_PATH_MAX + 1];
    int fd;
    int rc;

    if (resolve(path, full) != 0)
        return -1;
    if (length < 0) {
        errno = EINVAL;
        return -1;
    }
    fd = aar_file_open(full, AAR_FILE_WRITE);
    if (fd < 0)
        return fail(fd);
    rc = aar_file_truncate(fd, (uint64_t)length);
    if (aar_file_close(fd) != AAR_OK && rc == AAR_OK)
        rc = AAR_E_IO;
    return rc == AAR_OK ? 0 : fail(rc);
}

int chmod(const char *path, mode_t mode)
{
    char full[AAR_PATH_MAX + 1];
    aar_stat as;
    int rc;

    if (resolve(path, full) != 0)
        return -1;
    /* The permission bits are replaced; the archive, pure, script and hold
     * bits stay as they are, so the current ones are read first. */
    rc = aar_file_stat(full, &as);
    if (rc != AAR_OK)
        return fail(rc);
    rc = aar_file_set_protect(full, (as.protect & ~(uint32_t)PROT_PERM_MASK & 0xffu) |
                                    mode_to_protect(mode));
    return rc == AAR_OK ? 0 : fail(rc);
}

/* ---- Time --------------------------------------------------------------- */

/* Unix seconds now, rounded down. */
static int unix_now(int64_t *seconds)
{
    int64_t us = 0;
    int rc = aar_time_unix_us(&us);

    if (rc != AAR_OK)
        return rc;
    *seconds = us / 1000000 - (us % 1000000 < 0 ? 1 : 0);
    return AAR_OK;
}

/* Sets the date of a resolved path. The client dates a written file again
 * when it closes it, so while _open has the path open for writing the date
 * also becomes the pending date of the path's descriptors, and the last
 * close sets it once more. While such a descriptor is open, a client that
 * refuses the date because the file is in use (AAR_E_BUSY) does not make
 * this fail. A date the client refuses otherwise changes nothing. */
static int set_path_date(const char *full, int64_t mtime)
{
    int writer = path_open(full, 1) != NULL;
    int rc = aar_file_set_date(full, mtime);

    if (rc != AAR_OK && !(rc == AAR_E_BUSY && writer))
        return fail(rc);
    if (writer)
        path_set_pending(full, mtime);
    return 0;
}

/* The modification time that a timespec pair asks for, as futimens and
 * utimensat take it: 1 with *mtime set, 0 for UTIME_OMIT, or -1 with errno.
 * NULL and UTIME_NOW are now. The access time is checked and then ignored. */
static int timespec_mtime(const struct timespec ts[2], int64_t *mtime)
{
    int i;
    int rc;

    for (i = 0; ts && i < 2; i++) {
        if (ts[i].tv_nsec != UTIME_NOW && ts[i].tv_nsec != UTIME_OMIT &&
            (ts[i].tv_nsec < 0 || ts[i].tv_nsec >= 1000000000L)) {
            errno = EINVAL;
            return -1;
        }
    }
    if (ts && ts[1].tv_nsec == UTIME_OMIT)
        return 0;
    if (ts && ts[1].tv_nsec != UTIME_NOW) {
        *mtime = (int64_t)ts[1].tv_sec;
        return 1;
    }
    rc = unix_now(mtime);
    return rc == AAR_OK ? 1 : fail(rc);
}

int utime(const char *path, const struct utimbuf *times)
{
    char full[AAR_PATH_MAX + 1];
    int64_t mtime = 0;
    int rc = AAR_OK;

    if (resolve(path, full) != 0)
        return -1;
    if (times)
        mtime = (int64_t)times->modtime;
    else
        rc = unix_now(&mtime);
    return rc == AAR_OK ? set_path_date(full, mtime) : fail(rc);
}

/* Only the modification time (tv[1]) is kept: the table has no access time. */
int utimes(const char *path, const struct timeval tv[2])
{
    char full[AAR_PATH_MAX + 1];
    int64_t mtime = 0;
    int rc = AAR_OK;

    if (resolve(path, full) != 0)
        return -1;
    if (tv)
        mtime = (int64_t)tv[1].tv_sec;
    else
        rc = unix_now(&mtime);
    return rc == AAR_OK ? set_path_date(full, mtime) : fail(rc);
}

/* There are no directory descriptors: dirfd must be AT_FDCWD unless the path
 * is absolute. There are no links either, so AT_SYMLINK_NOFOLLOW changes
 * nothing. */
int utimensat(int dirfd, const char *path, const struct timespec ts[2], int flags)
{
    char full[AAR_PATH_MAX + 1];
    int64_t mtime = 0;
    aar_stat as;
    int want;
    int rc;

    if ((flags & ~AT_SYMLINK_NOFOLLOW) != 0) {
        errno = EINVAL;
        return -1;
    }
    if (path && dirfd != AT_FDCWD && path[0] != '/' && !volume_prefix(path)) {
        errno = EBADF;
        return -1;
    }
    if (resolve(path, full) != 0)
        return -1;
    want = timespec_mtime(ts, &mtime);
    if (want < 0)
        return -1;
    if (want)
        return set_path_date(full, mtime);
    /* Nothing to set; the path must still exist. */
    rc = aar_file_stat(full, &as);
    return rc == AAR_OK ? 0 : fail(rc);
}

/* futimes and futimens record the date as the pending date of every
 * descriptor open on the path: fstat reports it while one is open, and the
 * last close of a descriptor open for writing (or, with none, the close of
 * the descriptor) sets it on the path once the client has closed the file,
 * after the client's own date of the close. Only descriptors that _open
 * opened have a path. */
int futimes(int fd, const struct timeval tv[2])
{
    struct fd_file *file = fd_file(fd);
    int64_t mtime = 0;
    int rc;

    if (!file) {
        errno = EBADF;
        return -1;
    }
    if (tv && (tv[1].tv_usec < 0 || tv[1].tv_usec >= 1000000)) {
        errno = EINVAL;
        return -1;
    }
    if (tv) {
        mtime = (int64_t)tv[1].tv_sec;
    } else {
        rc = unix_now(&mtime);
        if (rc != AAR_OK)
            return fail(rc);
    }
    path_set_pending(file->path, mtime);
    return 0;
}

int futimens(int fd, const struct timespec ts[2])
{
    struct fd_file *file = fd_file(fd);
    int64_t mtime = 0;
    int want;

    if (!file) {
        errno = EBADF;
        return -1;
    }
    want = timespec_mtime(ts, &mtime);
    if (want <= 0)
        return want;
    path_set_pending(file->path, mtime);
    return 0;
}

/* ---- Directories -------------------------------------------------------- */

/* A directory stream is a list id of aar_file_list_open and the path it was
 * opened with, so rewinddir can open the list again. A close that the
 * runtime answers with AAR_E_BUSY did not happen: the list id stays valid and
 * borrowed, so the stream keeps it and tries again later. */
struct aar_dir {
    int list;                  /* negative: rewinddir could not reopen */
    int rewind;                /* a rewind waits for the old list to close */
    ino_t ino;
    char path[AAR_PATH_MAX + 1];
    struct dirent entry;
};

DIR *opendir(const char *path)
{
    DIR *dir;
    aar_stat as;
    int rc;

    dir = malloc(sizeof *dir);
    if (!dir) {
        errno = ENOMEM;
        return NULL;
    }
    if (resolve(path, dir->path) != 0) {
        free(dir);
        return NULL;
    }
    rc = aar_file_stat(dir->path, &as);
    if (rc == AAR_OK && as.mode != AAR_MODE_DIR) {
        free(dir);
        errno = ENOTDIR;
        return NULL;
    }
    if (rc == AAR_OK)
        rc = aar_file_list_open(dir->path);
    if (rc < 0) {
        free(dir);
        (void)fail(rc);
        return NULL;
    }
    dir->list = rc;
    dir->rewind = 0;
    dir->ino = 0;
    return dir;
}

/* Closes the list of the stream and opens it again from the start. While the
 * runtime answers the close with AAR_E_BUSY, the stream keeps its old list,
 * notes the rewind and fails with EBUSY. */
static int dir_reopen(DIR *dir)
{
    int rc;

    if (dir->list >= 0) {
        rc = aar_file_list_close(dir->list);
        if (rc == AAR_E_BUSY) {
            dir->rewind = 1;
            errno = EBUSY;
            return -1;
        }
    }
    dir->rewind = 0;
    dir->ino = 0;
    rc = aar_file_list_open(dir->path);
    dir->list = rc >= 0 ? rc : -1;
    return rc >= 0 ? 0 : fail(rc);
}

/* The client lists the entries of the directory itself, with no "." and
 * "..". The end of the list leaves errno as it was. A rewind that is still
 * waiting for its close is finished first. */
struct dirent *readdir(DIR *dir)
{
    aar_dirent de;
    int rc;

    if (dir && dir->rewind && dir_reopen(dir) != 0)
        return NULL;
    if (!dir || dir->list < 0) {
        errno = EBADF;
        return NULL;
    }
    rc = aar_file_list_next(dir->list, &de);
    if (rc == AAR_E_NOENT)
        return NULL;
    if (rc != AAR_OK) {
        (void)fail(rc);
        return NULL;
    }
    de.name[sizeof de.name - 1] = 0;
    memcpy(dir->entry.d_name, de.name, strlen(de.name) + 1);
    dir->entry.d_type = de.mode == AAR_MODE_DIR ? DT_DIR : DT_REG;
    if (++dir->ino == 0)
        dir->ino = 1;
    dir->entry.d_ino = dir->ino;
    return &dir->entry;
}

void rewinddir(DIR *dir)
{
    if (dir)
        (void)dir_reopen(dir);
}

/* A busy close keeps the stream, so closedir can be called again. */
int closedir(DIR *dir)
{
    int rc = AAR_OK;

    if (!dir) {
        errno = EBADF;
        return -1;
    }
    if (dir->list >= 0)
        rc = aar_file_list_close(dir->list);
    if (rc == AAR_E_BUSY) {
        errno = EBUSY;
        return -1;
    }
    free(dir);
    return rc == AAR_OK ? 0 : fail(rc);
}

/* tz is not filled in: the offset the host knows is in aar_locale_info, and
 * newlib's localtime reads TZ. */
int _gettimeofday(struct timeval *tv, void *tz)
{
    int64_t us = 0;
    int rc;

    (void)tz;
    rc = aar_time_unix_us(&us);
    if (rc != AAR_OK)
        return fail(rc);
    if (tv) {
        int64_t sec = us / 1000000;
        int64_t frac = us % 1000000;

        if (frac < 0) {
            frac += 1000000;
            sec--;
        }
        tv->tv_sec = (time_t)sec;
        tv->tv_usec = (suseconds_t)frac;
    }
    return 0;
}

/* The program's start on aar_time_us. times and clock count from here. */
static uint64_t start_us;

__attribute__((constructor(101))) static void times_start(void)
{
    start_us = aar_time_us();
}

clock_t _times(struct tms *buf)
{
    uint64_t us = aar_time_us() - start_us;
    clock_t ticks = (clock_t)(us / (1000000u / CLOCKS_PER_SEC));

    if (buf) {
        buf->tms_utime = ticks;
        buf->tms_stime = 0;
        buf->tms_cutime = 0;
        buf->tms_cstime = 0;
    }
    return ticks;
}

int clock_gettime(clockid_t clock, struct timespec *ts)
{
    if (!ts) {
        errno = EFAULT;
        return -1;
    }
    if (clock == CLOCK_MONOTONIC) {
        uint64_t us = aar_time_us();

        ts->tv_sec = (time_t)(us / 1000000u);
        ts->tv_nsec = (long)(us % 1000000u) * 1000L;
        return 0;
    }
    if (clock == CLOCK_REALTIME) {
        struct timeval tv;

        if (_gettimeofday(&tv, NULL) != 0)
            return -1;
        ts->tv_sec = tv.tv_sec;
        ts->tv_nsec = (long)tv.tv_usec * 1000L;
        return 0;
    }
    errno = EINVAL;
    return -1;
}

int clock_getres(clockid_t clock, struct timespec *res)
{
    if (clock != CLOCK_MONOTONIC && clock != CLOCK_REALTIME) {
        errno = EINVAL;
        return -1;
    }
    if (res) {
        res->tv_sec = 0;
        res->tv_nsec = 1000;
    }
    return 0;
}

/* ---- sysconf ------------------------------------------------------------ */

long __wrap_sysconf(int name)
{
    switch (name) {
    case _SC_PAGESIZE:
        return 4096;
    case _SC_CLK_TCK:
        return CLOCKS_PER_SEC;
    case _SC_NPROCESSORS_CONF:
    case _SC_NPROCESSORS_ONLN:
        return 1;
    default:
        errno = EINVAL;
        return -1;
    }
}

/* ---- Environment -------------------------------------------------------- */

struct env_var {
    struct env_var *next;
    char *value;            /* NULL: the name is unset */
    char name[];
};

static struct env_var *env_vars;

static struct env_var *env_find(const char *name, size_t len)
{
    struct env_var *v;

    for (v = env_vars; v; v = v->next)
        if (strncmp(v->name, name, len) == 0 && v->name[len] == 0)
            return v;
    return NULL;
}

static struct env_var *env_add(const char *name, size_t len)
{
    struct env_var *v = malloc(sizeof(*v) + len + 1);

    if (!v)
        return NULL;
    v->value = NULL;
    memcpy(v->name, name, len);
    v->name[len] = 0;
    v->next = env_vars;
    env_vars = v;
    return v;
}

/* A name aar_env_get accepts and POSIX allows in the environment. */
static int env_name_ok(const char *name, size_t *len)
{
    size_t n = name ? strlen(name) : 0;

    if (n == 0 || n > 255 || strchr(name, '='))
        return 0;
    *len = n;
    return 1;
}

/* The value of `name` from the host, as a malloc'd string, or NULL. *known is
 * 0 when the host did not answer (policy, no such call, a stop), and then
 * nothing is remembered, so a later call can ask again. */
static char *env_fetch(const char *name, int *known)
{
    char small[256];
    char *buf = small;
    uint32_t n = 0;
    char *value = NULL;
    int rc = aar_env_get(name, small, sizeof small, &n);

    *known = 1;
    if (rc == AAR_E_NOSPC) {
        buf = malloc((size_t)n + 1);
        if (!buf) {
            *known = 0;
            return NULL;
        }
        rc = aar_env_get(name, buf, n + 1, &n);
    }
    if (rc == AAR_OK) {
        value = malloc((size_t)n + 1);
        if (value) {
            memcpy(value, buf, n);
            value[n] = 0;
        } else {
            *known = 0;
        }
    } else if (rc != AAR_E_NOENT) {
        *known = 0;
    }
    if (buf != small)
        free(buf);
    return value;
}

/* The entry for `name`, asking the host the first time. NULL when the table
 * has none and the host gave no answer. */
static struct env_var *env_lookup(const char *name, size_t len)
{
    struct env_var *v = env_find(name, len);
    int known;
    char *value;

    if (v)
        return v;
    value = env_fetch(name, &known);
    if (!known)
        return NULL;
    v = env_add(name, len);
    if (!v) {
        free(value);
        return NULL;
    }
    v->value = value;
    return v;
}

/* The link wraps these two (-Wl,--wrap=getenv -Wl,--wrap=_getenv_r, set by
 * mk/aar.mk and cmake/aar.cmake): every undefined reference to getenv or
 * _getenv_r, from the app, libstdc++ and newlib alike, resolves to the
 * __wrap_ names below. newlib's own getenv.o and getenv_r.o, which define the
 * same names, are then never extracted, whatever the order of libaar.a, libc
 * and libstdc++ on the link line. */
char *__wrap_getenv(const char *name)
{
    size_t len;
    struct env_var *v;

    if (!env_name_ok(name, &len))
        return NULL;
    v = env_lookup(name, len);
    return v ? v->value : NULL;
}

/* The wrapper never inspects Newlib's reentrant context. */
struct _reent;

char *__wrap__getenv_r(struct _reent *reent, const char *name)
{
    (void)reent;
    return __wrap_getenv(name);
}

/* Gives `name` the value `value` (NULL unsets it). */
static int env_store(const char *name, size_t len, const char *value)
{
    struct env_var *v = env_find(name, len);
    char *copy = NULL;

    if (value) {
        size_t n = strlen(value) + 1;

        copy = malloc(n);
        if (!copy) {
            errno = ENOMEM;
            return -1;
        }
        memcpy(copy, value, n);
    }
    if (!v)
        v = env_add(name, len);
    if (!v) {
        free(copy);
        errno = ENOMEM;
        return -1;
    }
    free(v->value);
    v->value = copy;
    return 0;
}

int setenv(const char *name, const char *value, int overwrite)
{
    size_t len;

    if (!env_name_ok(name, &len) || !value) {
        errno = EINVAL;
        return -1;
    }
    if (!overwrite) {
        struct env_var *v = env_lookup(name, len);

        if (v && v->value)
            return 0;
    }
    return env_store(name, len, value);
}

int unsetenv(const char *name)
{
    size_t len;

    if (!env_name_ok(name, &len)) {
        errno = EINVAL;
        return -1;
    }
    return env_store(name, len, NULL);
}

/* The string is copied, not kept: a later change to it does not change the
 * variable. "NAME" without '=' unsets the name, as glibc does. */
int putenv(char *string)
{
    const char *eq = string ? strchr(string, '=') : NULL;
    size_t len;
    char name[256];

    if (!string) {
        errno = EINVAL;
        return -1;
    }
    if (!eq)
        return unsetenv(string);
    len = (size_t)(eq - string);
    if (len == 0 || len > 255) {
        errno = EINVAL;
        return -1;
    }
    memcpy(name, string, len);
    name[len] = 0;
    return setenv(name, eq + 1, 1);
}

/* ---- Private allocator (libaar layer 2) --------------------------------- */

/* align 0 asks for the default alignment. Any other value must be a power of
 * two; one the allocator already guarantees costs nothing extra. */
void *aar_alloc(uint64_t bytes, uint32_t align)
{
    size_t size;

    if (bytes > SIZE_MAX)
        return 0;
    size = (size_t)bytes;
    if (align == 0u)
        align = (uint32_t)_Alignof(max_align_t);
    if ((align & (align - 1u)) != 0u)
        return 0;
    if (align <= (uint32_t)_Alignof(max_align_t))
        return malloc(size ? size : 1u);
    if (size > SIZE_MAX - (align - 1u))
        return 0;
    size = (size + align - 1u) & ~((size_t)align - 1u);
    return aligned_alloc(align, size);
}

void aar_free(void *p)
{
    free(p);
}
