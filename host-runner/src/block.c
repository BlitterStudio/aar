/*
 * Block stores (AAR_GROUP_BLOCK, spec 8.11) over the files of one directory,
 * given with --block-dir. Without the option the group is absent.
 *
 * Every regular file in the directory whose name follows the store name rules
 * (1 to 63 bytes of A-Z a-z 0-9 . _ -, not starting with '.') and whose size
 * is a nonzero multiple of 512 is a store of that name; other files are not
 * listed. Names match without regard to ASCII case. Where two files differ
 * only in case, the first in byte order is the store and the other is not
 * listed. A store is READONLY when its file has no owner write permission (on
 * Windows the read-only attribute) or cannot be written by this process.
 *
 * Sectors are 512 bytes; one transfer moves at most 256. An app holds at most
 * 8 open stores; ids are 0 to 7, their own id space. A write open excludes
 * every other open of the store; readers share. Within this process the slot
 * table says so; across processes (two runners on one directory) each open
 * holds an advisory lock on the file, shared for reading and exclusive for
 * writing, taken without waiting: flock on POSIX, LockFileEx on one byte far
 * past the data on Windows, so that the lock does not block I/O. A file
 * system without such locks leaves only the check within this process.
 * block_list reports IN_USE for a store another process holds for writing by
 * trying a shared lock on it. The async
 * calls do the transfer before they return, so their ticket is already
 * complete: block_collect never returns AAR_E_BUSY here, and the one ticket
 * stays outstanding until it is collected. block_flush is fsync
 * (FlushFileBuffers on Windows); block_close flushes first, and the end of the
 * run closes every store the app left open.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _WIN32
#define _FILE_OFFSET_BITS 64
#if defined(__linux__)
/* pread, fsync and flock under -std=c11. Other POSIX hosts show them anyway. */
#define _DEFAULT_SOURCE
#define _XOPEN_SOURCE 700
#endif
#endif

#include "host_internal.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <dirent.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#define BLOCK_PATH_MAX 4096u
/* Windows: the locked byte, at 2^63 - 2^32, past the data of any store. */
#define BLOCK_LOCK_HIGH 0x7fffffffu

struct store {
    char name[AAR_BLOCK_NAME_MAX + 1u];
    uint64_t sectors;
    int readonly;
};

struct block_slot {
    int used;
    int write;
    char name[AAR_BLOCK_NAME_MAX + 1u];
    uint64_t sectors;
#ifdef _WIN32
    HANDLE h;
#else
    int fd;
#endif
};

static const char *block_dir;
static struct block_slot slots[HOST_BLOCK_OPEN];
/* The one ticket of the app: outstanding until block_collect consumes it. */
static uint32_t ticket_id;
static int ticket_live;
static int32_t ticket_status;
static uint32_t next_ticket = 1u;

static int name_char(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
}

static int valid_name(const char *name)
{
    size_t n;

    if (!name || name[0] == 0 || name[0] == '.')
        return 0;
    for (n = 0; name[n]; n++)
        if (n >= AAR_BLOCK_NAME_MAX || !name_char(name[n]))
            return 0;
    return 1;
}

static int lower(int c)
{
    return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c;
}

/* Compares without regard to ASCII case. */
static int fold_cmp(const char *a, const char *b)
{
    while (*a && lower((unsigned char)*a) == lower((unsigned char)*b)) {
        a++;
        b++;
    }
    return lower((unsigned char)*a) - lower((unsigned char)*b);
}

static int same_name(const char *a, const char *b)
{
    return fold_cmp(a, b) == 0;
}

/* By folded name, so that case twins are neighbours, then in byte order, so
 * that the first of them is the one that stays. */
static int store_order(const void *a, const void *b)
{
    const char *x = ((const struct store *)a)->name;
    const char *y = ((const struct store *)b)->name;
    int c = fold_cmp(x, y);

    return c ? c : strcmp(x, y);
}

static int store_path(const char *name, char *out)
{
    int n = snprintf(out, BLOCK_PATH_MAX, "%s/%s", block_dir, name);

    return n > 0 && (unsigned)n < BLOCK_PATH_MAX ? 0 : -1;
}

/* Adds one directory entry to the list when it is a store. */
static int consider(struct store **list, uint32_t *n, uint32_t *cap,
                    const char *name, uint64_t size, int readonly)
{
    struct store *s;

    if (!valid_name(name) || size == 0u || size % HOST_BLOCK_SECTOR != 0u)
        return 0;
    if (*n == *cap) {
        uint32_t grow = *cap ? *cap * 2u : 16u;
        s = (struct store *)realloc(*list, grow * sizeof *s);
        if (!s)
            return -1;
        *list = s;
        *cap = grow;
    }
    s = &(*list)[(*n)++];
    memset(s, 0, sizeof *s);
    memcpy(s->name, name, strlen(name) + 1u);
    s->sectors = size / HOST_BLOCK_SECTOR;
    s->readonly = readonly;
    return 0;
}

/* The stores, sorted by name, with case duplicates removed. Returns AAR_OK
 * and a malloc'ed list (NULL when empty), or AAR_E_IO / AAR_E_NOMEM. */
static int scan(struct store **out, uint32_t *out_n)
{
    struct store *list = 0;
    uint32_t n = 0;
    uint32_t cap = 0;
    uint32_t i;
    uint32_t kept;
    char path[BLOCK_PATH_MAX];
#ifdef _WIN32
    WIN32_FIND_DATAA fd;
    HANDLE find;

    if (store_path("*", path) != 0)
        return AAR_E_IO;
    find = FindFirstFileA(path, &fd);
    if (find == INVALID_HANDLE_VALUE)
        return GetLastError() == ERROR_FILE_NOT_FOUND ? AAR_OK : AAR_E_IO;
    do {
        uint64_t size;

        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            continue;
        size = (uint64_t)fd.nFileSizeHigh << 32 | fd.nFileSizeLow;
        if (consider(&list, &n, &cap, fd.cFileName, size,
                     (fd.dwFileAttributes & FILE_ATTRIBUTE_READONLY) != 0) != 0) {
            FindClose(find);
            free(list);
            return AAR_E_NOMEM;
        }
    } while (FindNextFileA(find, &fd));
    FindClose(find);
#else
    DIR *dir = opendir(block_dir);
    struct dirent *ent;

    if (!dir)
        return AAR_E_IO;
    while ((ent = readdir(dir)) != 0) {
        struct stat st;

        if (!valid_name(ent->d_name) || store_path(ent->d_name, path) != 0 ||
            stat(path, &st) != 0 || !S_ISREG(st.st_mode))
            continue;
        if (consider(&list, &n, &cap, ent->d_name, (uint64_t)st.st_size,
                     !(st.st_mode & S_IWUSR) || access(path, W_OK) != 0) != 0) {
            closedir(dir);
            free(list);
            return AAR_E_NOMEM;
        }
    }
    closedir(dir);
#endif
    if (n > 1u)
        qsort(list, n, sizeof *list, store_order);
    for (i = 0, kept = 0; i < n; i++) {
        if (kept && same_name(list[kept - 1u].name, list[i].name))
            continue;
        if (kept != i)
            list[kept] = list[i];
        kept++;
    }
    *out = list;
    *out_n = kept;
    return AAR_OK;
}

static int writer_open(const char *name)
{
    int i;

    for (i = 0; i < HOST_BLOCK_OPEN; i++)
        if (slots[i].used && slots[i].write && strcmp(slots[i].name, name) == 0)
            return 1;
    return 0;
}

static int any_open(const char *name)
{
    int i;

    for (i = 0; i < HOST_BLOCK_OPEN; i++)
        if (slots[i].used && strcmp(slots[i].name, name) == 0)
            return 1;
    return 0;
}

static void fill_info(aar_block_info *info, const struct store *s, int in_use)
{
    memset(info, 0, sizeof *info);
    info->sector_count = s->sectors;
    info->sector_size = HOST_BLOCK_SECTOR;
    info->flags = (s->readonly ? AAR_BLOCKF_READONLY : 0u) |
                  (in_use ? AAR_BLOCKF_IN_USE : 0u);
    info->max_sectors = HOST_BLOCK_MAX_SECTORS;
    memcpy(info->name, s->name, strlen(s->name) + 1u);
}

/* ---- Host file calls --------------------------------------------------- */

static int os_open(struct block_slot *b, const char *path, int write)
{
#ifdef _WIN32
    b->h = CreateFileA(path, GENERIC_READ | (write ? GENERIC_WRITE : 0u),
                       FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                       FILE_ATTRIBUTE_NORMAL, NULL);
    if (b->h != INVALID_HANDLE_VALUE)
        return AAR_OK;
    return GetLastError() == ERROR_ACCESS_DENIED ? AAR_E_ACCES : AAR_E_IO;
#else
    b->fd = open(path, (write ? O_RDWR : O_RDONLY) | O_CLOEXEC);
    if (b->fd >= 0)
        return AAR_OK;
    return errno == EACCES || errno == EROFS || errno == EPERM ? AAR_E_ACCES
                                                               : AAR_E_IO;
#endif
}

static int os_flush(struct block_slot *b)
{
    if (!b->write)
        return AAR_OK;
#ifdef _WIN32
    return FlushFileBuffers(b->h) ? AAR_OK : AAR_E_IO;
#else
    return fsync(b->fd) == 0 ? AAR_OK : AAR_E_IO;
#endif
}

/* The lock of an open: shared for reading, exclusive for writing. Returns
 * AAR_E_BUSY when another open holds a lock that conflicts. */
static int os_lock(struct block_slot *b, int write)
{
#ifdef _WIN32
    OVERLAPPED ov;

    memset(&ov, 0, sizeof ov);
    ov.OffsetHigh = BLOCK_LOCK_HIGH;
    if (LockFileEx(b->h, (write ? LOCKFILE_EXCLUSIVE_LOCK : 0u) |
                             LOCKFILE_FAIL_IMMEDIATELY,
                   0, 1, 0, &ov))
        return AAR_OK;
    return GetLastError() == ERROR_LOCK_VIOLATION ? AAR_E_BUSY : AAR_E_IO;
#else
    if (flock(b->fd, (write ? LOCK_EX : LOCK_SH) | LOCK_NB) == 0)
        return AAR_OK;
    if (errno == EWOULDBLOCK || errno == EAGAIN)
        return AAR_E_BUSY;
    /* The file system has no locks: only this process is checked. */
    if (errno == ENOLCK || errno == EOPNOTSUPP || errno == EINVAL)
        return AAR_OK;
    return AAR_E_IO;
#endif
}

/* Closing ends the lock. */
static void os_close(struct block_slot *b)
{
#ifdef _WIN32
    OVERLAPPED ov;

    /* Windows may keep a lock for a while after the handle closes. */
    memset(&ov, 0, sizeof ov);
    ov.OffsetHigh = BLOCK_LOCK_HIGH;
    UnlockFileEx(b->h, 0, 1, 0, &ov);
    CloseHandle(b->h);
#else
    close(b->fd);
#endif
}

/* 1 when an open elsewhere holds the store's write lock. */
static int locked_for_write(const char *name)
{
    struct block_slot probe;
    char path[BLOCK_PATH_MAX];
    int busy;

    if (store_path(name, path) != 0 || os_open(&probe, path, 0) != AAR_OK)
        return 0;
    busy = os_lock(&probe, 0) == AAR_E_BUSY;
    os_close(&probe);
    return busy;
}

static int os_xfer(struct block_slot *b, uint64_t sector, uint32_t count,
                   uint8_t *buf, int write)
{
    uint64_t off = sector * HOST_BLOCK_SECTOR;
    uint32_t left = count * HOST_BLOCK_SECTOR;

    while (left) {
#ifdef _WIN32
        OVERLAPPED ov;
        DWORD done = 0;
        BOOL ok;

        memset(&ov, 0, sizeof ov);
        ov.Offset = (DWORD)off;
        ov.OffsetHigh = (DWORD)(off >> 32);
        ok = write ? WriteFile(b->h, buf, left, &done, &ov)
                   : ReadFile(b->h, buf, left, &done, &ov);
        if (!ok || done == 0u)
            return AAR_E_IO;
#else
        ssize_t done = write ? pwrite(b->fd, buf, left, (off_t)off)
                             : pread(b->fd, buf, left, (off_t)off);
        if (done < 0 && errno == EINTR)
            continue;
        if (done <= 0)
            return AAR_E_IO;
#endif
        buf += done;
        off += (uint64_t)done;
        left -= (uint32_t)done;
    }
    return AAR_OK;
}

/* ---- The table calls --------------------------------------------------- */

static struct block_slot *slot_of(int id)
{
    if (id < 0 || id >= HOST_BLOCK_OPEN || !slots[id].used)
        return 0;
    return &slots[id];
}

/* The checks every read and write makes, sync or async. */
static int check(int id, uint64_t sector, uint32_t count, const void *buf,
                 int write, struct block_slot **out)
{
    struct block_slot *b = slot_of(id);

    if (!b || (write && !b->write))
        return AAR_E_BADF;
    if (!buf || count == 0u || count > HOST_BLOCK_MAX_SECTORS ||
        sector > b->sectors || count > b->sectors - sector)
        return AAR_E_INVAL;
    *out = b;
    return AAR_OK;
}

static int api_block_list(aar_block_info *out, uint32_t max, uint32_t *out_n)
{
    struct store *list = 0;
    uint32_t n = 0;
    uint32_t i;
    int rc;

    if (!out_n || (max && !out))
        return AAR_E_INVAL;
    rc = scan(&list, &n);
    if (rc != AAR_OK)
        return rc;
    for (i = 0; i < n && i < max; i++)
        fill_info(&out[i], &list[i],
                  writer_open(list[i].name) || locked_for_write(list[i].name));
    free(list);
    *out_n = n;
    return n > max ? AAR_E_NOSPC : AAR_OK;
}

static int api_block_open(const char *name, uint32_t mode, aar_block_info *info)
{
    struct store *list = 0;
    struct store *s = 0;
    struct block_slot *b = 0;
    char path[BLOCK_PATH_MAX];
    uint32_t n = 0;
    uint32_t i;
    int write = mode == (AAR_BLOCK_READ | AAR_BLOCK_WRITE);
    int rc;
    int id;

    if (!valid_name(name) || (mode != AAR_BLOCK_READ && !write))
        return AAR_E_INVAL;
    rc = scan(&list, &n);
    if (rc != AAR_OK)
        return rc;
    for (i = 0; i < n && !s; i++)
        if (same_name(list[i].name, name))
            s = &list[i];
    if (!s)
        rc = AAR_E_NOENT;
    else if (write && s->readonly)
        rc = AAR_E_ACCES;
    else if (write ? any_open(s->name) : writer_open(s->name))
        rc = AAR_E_BUSY;
    for (id = 0; rc == AAR_OK && id < HOST_BLOCK_OPEN && !b; id++)
        if (!slots[id].used)
            b = &slots[id];
    if (rc == AAR_OK && !b)
        rc = AAR_E_NOMEM;
    if (rc == AAR_OK && store_path(s->name, path) != 0)
        rc = AAR_E_IO;
    if (rc == AAR_OK)
        rc = os_open(b, path, write);
    if (rc == AAR_OK) {
        rc = os_lock(b, write);
        if (rc != AAR_OK)
            os_close(b);
    }
    if (rc == AAR_OK) {
        b->used = 1;
        b->write = write;
        b->sectors = s->sectors;
        memcpy(b->name, s->name, sizeof b->name);
        if (info)
            fill_info(info, s, write);
        rc = (int)(b - slots);
    }
    free(list);
    return rc;
}

static int api_block_close(int id)
{
    struct block_slot *b = slot_of(id);
    int rc;

    if (!b)
        return AAR_E_BADF;
    rc = os_flush(b);
    os_close(b);
    memset(b, 0, sizeof *b);
    return rc;
}

static int api_block_read(int id, uint64_t sector, uint32_t count, void *buf)
{
    struct block_slot *b = 0;
    int rc = check(id, sector, count, buf, 0, &b);

    return rc != AAR_OK ? rc : os_xfer(b, sector, count, (uint8_t *)buf, 0);
}

static int api_block_write(int id, uint64_t sector, uint32_t count,
                           const void *buf)
{
    struct block_slot *b = 0;
    int rc = check(id, sector, count, buf, 1, &b);

    return rc != AAR_OK ? rc
                        : os_xfer(b, sector, count, (uint8_t *)(uintptr_t)buf, 1);
}

static int api_block_flush(int id)
{
    struct block_slot *b = slot_of(id);

    return b ? os_flush(b) : AAR_E_BADF;
}

static int submit(int id, uint64_t sector, uint32_t count, const void *buf,
                  int write, uint32_t *ticket)
{
    struct block_slot *b = 0;
    int rc = check(id, sector, count, buf, write, &b);

    if (rc != AAR_OK)
        return rc;
    if (!ticket)
        return AAR_E_INVAL;
    if (ticket_live)
        return AAR_E_BUSY;
    ticket_status = os_xfer(b, sector, count, (uint8_t *)(uintptr_t)buf, write);
    ticket_id = next_ticket++;
    if (next_ticket == 0u)
        next_ticket = 1u;
    ticket_live = 1;
    *ticket = ticket_id;
    return AAR_OK;
}

static int api_block_read_async(int id, uint64_t sector, uint32_t count,
                                void *buf, uint32_t *ticket)
{
    return submit(id, sector, count, buf, 0, ticket);
}

static int api_block_write_async(int id, uint64_t sector, uint32_t count,
                                 const void *buf, uint32_t *ticket)
{
    return submit(id, sector, count, buf, 1, ticket);
}

static int api_block_collect(uint32_t ticket, int32_t *status)
{
    if (!status)
        return AAR_E_INVAL;
    if (!ticket_live || ticket == 0u || ticket != ticket_id)
        return AAR_E_STALE;
    *status = ticket_status;
    ticket_live = 0;
    return AAR_OK;
}

int host_block_init(const char *dir)
{
    struct store *list = 0;
    uint32_t n = 0;

    memset(slots, 0, sizeof slots);
    ticket_live = 0;
    block_dir = dir;
    if (!dir)
        return 0;
    if (scan(&list, &n) != AAR_OK) {
        block_dir = 0;
        return -1;
    }
    free(list);
    return 0;
}

int host_block_available(void)
{
    return block_dir != 0;
}

void host_block_shutdown(void)
{
    int i;

    for (i = 0; i < HOST_BLOCK_OPEN; i++)
        if (slots[i].used)
            (void)api_block_close(i);
    ticket_live = 0;
}

void host_block_bind(aar_api *api)
{
    if (!block_dir)
        return;
    api->block_list = api_block_list;
    api->block_open = api_block_open;
    api->block_close = api_block_close;
    api->block_read = api_block_read;
    api->block_write = api_block_write;
    api->block_flush = api_block_flush;
    api->block_read_async = api_block_read_async;
    api->block_write_async = api_block_write_async;
    api->block_collect = api_block_collect;
}
