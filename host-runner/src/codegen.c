/*
 * Code regions (AAR_GROUP_CODEGEN, spec 8.10). A region is whole heap
 * granules, charged to the private limit of memory.c, and lives until
 * code_free or the end of the run.
 *
 * AAR_CODE_DUAL maps one shared memory object twice: a read-write view and a
 * read-execute view.
 *   Linux: memfd_create. Other POSIX hosts: shm_open (SHM_ANON where it
 *   exists, else a name that is unlinked at once). Both views are mmap'ed
 *   MAP_SHARED.
 *   macOS: mach_vm_allocate for the rw view, mach_vm_remap of it for the rx
 *   view, then mprotect to read and execute.
 *   Windows: an anonymous section (CreateFileMapping) and two MapViewOfFile
 *   views, FILE_MAP_WRITE and FILE_MAP_READ | FILE_MAP_EXECUTE.
 * host_codegen_init maps one small region this way at start, and the group is
 * offered only when its rx view reads what the rw view wrote. A host that
 * refuses executable shared mappings (an SELinux policy, Windows arbitrary
 * code guard) therefore runs without the group.
 *
 * AAR_CODE_RWX is one anonymous mapping that is writable and executable. A
 * host that refuses one returns AAR_E_NOSYS; macOS on arm64 always does,
 * because it allows such a mapping only with MAP_JIT and per-thread write
 * protection, which the API has no call for.
 *
 * code_sync is __builtin___clear_cache on the range (FlushInstructionCache on
 * Windows): nothing on x86, cache maintenance by address on Arm.
 *
 * SPDX-License-Identifier: MIT
 */
#if defined(__linux__)
#define _GNU_SOURCE
#endif

#include "host_internal.h"

#include <stdint.h>
#include <string.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#ifndef ERROR_DYNAMIC_CODE_BLOCKED
#define ERROR_DYNAMIC_CODE_BLOCKED 1655L
#endif
#else
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/mman.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <mach/mach.h>
#include <mach/mach_vm.h>
#endif
#endif

#if defined(__APPLE__) && defined(__aarch64__)
#define HOST_CODE_NO_RWX 1
#endif

/* bytes 0 marks a free slot. */
struct code_slot {
    uint8_t *rw;
    uint8_t *rx;
    uint64_t bytes;
    uint32_t flags;
};

static struct code_slot slots[HOST_CODE_REGIONS];
static int available;

#if defined(_WIN32)

static int map_dual(size_t bytes, uint8_t **rw, uint8_t **rx)
{
    uint64_t size = bytes;
    HANDLE section = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL,
                                        PAGE_EXECUTE_READWRITE | SEC_COMMIT,
                                        (DWORD)(size >> 32), (DWORD)size, NULL);
    void *w;
    void *x;

    if (!section)
        return AAR_E_NOMEM;
    w = MapViewOfFile(section, FILE_MAP_WRITE, 0, 0, bytes);
    x = w ? MapViewOfFile(section, FILE_MAP_READ | FILE_MAP_EXECUTE, 0, 0, bytes)
          : NULL;
    /* The views keep the section alive. */
    CloseHandle(section);
    if (!x) {
        if (w)
            UnmapViewOfFile(w);
        return AAR_E_NOMEM;
    }
    *rw = (uint8_t *)w;
    *rx = (uint8_t *)x;
    return AAR_OK;
}

static int map_rwx(size_t bytes, uint8_t **p)
{
    void *m = VirtualAlloc(NULL, bytes, MEM_COMMIT | MEM_RESERVE,
                           PAGE_EXECUTE_READWRITE);

    if (!m)
        return GetLastError() == ERROR_DYNAMIC_CODE_BLOCKED ? AAR_E_NOSYS
                                                            : AAR_E_NOMEM;
    *p = (uint8_t *)m;
    return AAR_OK;
}

static void unmap_slot(const struct code_slot *s)
{
    if (s->flags == AAR_CODE_RWX) {
        VirtualFree(s->rw, 0, MEM_RELEASE);
        return;
    }
    UnmapViewOfFile(s->rw);
    UnmapViewOfFile(s->rx);
}

static void sync_range(const void *rx, size_t bytes)
{
    FlushInstructionCache(GetCurrentProcess(), rx, bytes);
}

#else /* POSIX */

#if defined(__APPLE__)

static int map_dual(size_t bytes, uint8_t **rw, uint8_t **rx)
{
    mach_vm_address_t w = 0;
    mach_vm_address_t x = 0;
    vm_prot_t cur = VM_PROT_NONE;
    vm_prot_t max = VM_PROT_NONE;

    if (mach_vm_allocate(mach_task_self(), &w, bytes, VM_FLAGS_ANYWHERE) !=
        KERN_SUCCESS)
        return AAR_E_NOMEM;
    if (mach_vm_remap(mach_task_self(), &x, bytes, 0, VM_FLAGS_ANYWHERE,
                      mach_task_self(), w, FALSE, &cur, &max,
                      VM_INHERIT_NONE) != KERN_SUCCESS) {
        mach_vm_deallocate(mach_task_self(), w, bytes);
        return AAR_E_NOMEM;
    }
    if (mprotect((void *)(uintptr_t)x, bytes, PROT_READ | PROT_EXEC) != 0) {
        mach_vm_deallocate(mach_task_self(), x, bytes);
        mach_vm_deallocate(mach_task_self(), w, bytes);
        return AAR_E_NOMEM;
    }
    *rw = (uint8_t *)(uintptr_t)w;
    *rx = (uint8_t *)(uintptr_t)x;
    return AAR_OK;
}

static void unmap_dual(const struct code_slot *s)
{
    mach_vm_deallocate(mach_task_self(), (mach_vm_address_t)(uintptr_t)s->rw,
                       (mach_vm_size_t)s->bytes);
    mach_vm_deallocate(mach_task_self(), (mach_vm_address_t)(uintptr_t)s->rx,
                       (mach_vm_size_t)s->bytes);
}

#else

/* An anonymous shared memory object of bytes, or -1. */
static int code_object(size_t bytes)
{
    int fd;

#if defined(__linux__)
    fd = memfd_create("aar-code", MFD_CLOEXEC);
#elif defined(SHM_ANON)
    fd = shm_open(SHM_ANON, O_RDWR | O_CREAT, 0600);
#else
    {
        static unsigned serial;
        char name[64];

        snprintf(name, sizeof name, "/aar-code-%ld-%u", (long)getpid(), serial++);
        fd = shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0600);
        if (fd >= 0)
            shm_unlink(name);
    }
#endif
    if (fd < 0)
        return -1;
    if (ftruncate(fd, (off_t)bytes) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int map_dual(size_t bytes, uint8_t **rw, uint8_t **rx)
{
    int fd = code_object(bytes);
    void *w;
    void *x;

    if (fd < 0)
        return AAR_E_NOMEM;
    w = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    x = w == MAP_FAILED ? MAP_FAILED
                        : mmap(NULL, bytes, PROT_READ | PROT_EXEC, MAP_SHARED,
                               fd, 0);
    /* The mappings keep the object alive. */
    close(fd);
    if (x == MAP_FAILED) {
        if (w != MAP_FAILED)
            munmap(w, bytes);
        return AAR_E_NOMEM;
    }
    *rw = (uint8_t *)w;
    *rx = (uint8_t *)x;
    return AAR_OK;
}

static void unmap_dual(const struct code_slot *s)
{
    munmap(s->rw, (size_t)s->bytes);
    munmap(s->rx, (size_t)s->bytes);
}

#endif

static int map_rwx(size_t bytes, uint8_t **p)
{
#if defined(HOST_CODE_NO_RWX)
    (void)bytes;
    (void)p;
    return AAR_E_NOSYS;
#else
    void *m = mmap(NULL, bytes, PROT_READ | PROT_WRITE | PROT_EXEC,
                   MAP_PRIVATE | MAP_ANON, -1, 0);

    if (m == MAP_FAILED)
        return errno == ENOMEM ? AAR_E_NOMEM : AAR_E_NOSYS;
    *p = (uint8_t *)m;
    return AAR_OK;
#endif
}

static void unmap_slot(const struct code_slot *s)
{
    if (s->flags == AAR_CODE_RWX)
        munmap(s->rw, (size_t)s->bytes);
    else
        unmap_dual(s);
}

static void sync_range(const void *rx, size_t bytes)
{
    char *p = (char *)(uintptr_t)rx;

    __builtin___clear_cache(p, p + bytes);
}

#endif

static struct code_slot *slot_at_base(const void *rx)
{
    int i;

    if (!rx)
        return 0;
    for (i = 0; i < HOST_CODE_REGIONS; i++)
        if (slots[i].bytes && slots[i].rx == (const uint8_t *)rx)
            return &slots[i];
    return 0;
}

static void release_slot(struct code_slot *s)
{
    unmap_slot(s);
    host_code_release(s->bytes);
    memset(s, 0, sizeof *s);
}

static int api_code_alloc(uint64_t bytes, uint32_t flags, aar_code_region *out)
{
    struct code_slot *s = 0;
    uint64_t granted;
    uint8_t *rw = 0;
    uint8_t *rx = 0;
    int rc;
    int i;

    if (!out || bytes == 0u ||
        (flags != AAR_CODE_DUAL && flags != AAR_CODE_RWX))
        return AAR_E_INVAL;
#if defined(HOST_CODE_NO_RWX)
    if (flags == AAR_CODE_RWX)
        return AAR_E_NOSYS;
#endif
    if (bytes > HOST_CODE_LIMIT)
        return AAR_E_NOMEM;
    granted = (bytes + AAR_HEAP_GRANULE - 1u) & ~(uint64_t)(AAR_HEAP_GRANULE - 1u);
    if (granted > HOST_CODE_LIMIT - host_code_used())
        return AAR_E_NOMEM;
    for (i = 0; i < HOST_CODE_REGIONS && !s; i++)
        if (!slots[i].bytes)
            s = &slots[i];
    if (!s)
        return AAR_E_NOMEM;
    rc = host_code_charge(granted);
    if (rc != AAR_OK)
        return rc;
    if (flags == AAR_CODE_DUAL) {
        rc = map_dual((size_t)granted, &rw, &rx);
    } else {
        rc = map_rwx((size_t)granted, &rw);
        rx = rw;
    }
    if (rc != AAR_OK) {
        host_code_release(granted);
        return rc;
    }
    s->rw = rw;
    s->rx = rx;
    s->bytes = granted;
    s->flags = flags;
    memset(out, 0, sizeof *out);
    out->bytes = granted;
    out->flags = flags;
    out->rw = rw;
    out->rx = rx;
    return AAR_OK;
}

static int api_code_sync(const void *rx, uint64_t bytes)
{
    uintptr_t p = (uintptr_t)rx;
    int i;

    if (!rx || bytes == 0u)
        return AAR_E_INVAL;
    for (i = 0; i < HOST_CODE_REGIONS; i++) {
        uintptr_t base = (uintptr_t)slots[i].rx;

        if (slots[i].bytes && p >= base && p - base < slots[i].bytes &&
            bytes <= slots[i].bytes - (p - base)) {
            sync_range(rx, (size_t)bytes);
            return AAR_OK;
        }
    }
    return AAR_E_INVAL;
}

static int api_code_sync_all(const aar_code_region *region)
{
    struct code_slot *s = region ? slot_at_base(region->rx) : 0;

    if (!s)
        return AAR_E_INVAL;
    sync_range(s->rx, (size_t)s->bytes);
    return AAR_OK;
}

/* 1 when any byte of [p, p + n) lies in [base, base + bytes). */
static int overlaps(const void *p, size_t n, const uint8_t *base, uint64_t bytes)
{
    uintptr_t a = (uintptr_t)p;
    uintptr_t b = (uintptr_t)base;

    return a < b + bytes && b < a + n;
}

static int api_code_free(aar_code_region *region)
{
    struct code_slot *s = region ? slot_at_base(region->rx) : 0;

    if (!s)
        return AAR_E_INVAL;
    /* *region is zeroed after the unmap, so it must not lie in the region. */
    if (overlaps(region, sizeof *region, s->rw, s->bytes) ||
        overlaps(region, sizeof *region, s->rx, s->bytes))
        return AAR_E_INVAL;
    release_slot(s);
    memset(region, 0, sizeof *region);
    return AAR_OK;
}

/* One small DUAL region: the rx view must show what the rw view wrote. 64 KiB
 * is whole pages on every host page size. */
void host_codegen_init(void)
{
    const size_t probe = 64u * 1024u;
    uint8_t *rw = 0;
    uint8_t *rx = 0;
    struct code_slot s;

    memset(slots, 0, sizeof slots);
    available = 0;
    if (map_dual(probe, &rw, &rx) != AAR_OK)
        return;
    rw[probe - 1u] = 0x5au;
    available = rw != rx && *(volatile uint8_t *)&rx[probe - 1u] == 0x5au;
    s.rw = rw;
    s.rx = rx;
    s.bytes = probe;
    s.flags = AAR_CODE_DUAL;
    unmap_slot(&s);
}

int host_codegen_available(void)
{
    return available;
}

void host_codegen_shutdown(void)
{
    int i;

    for (i = 0; i < HOST_CODE_REGIONS; i++)
        if (slots[i].bytes)
            release_slot(&slots[i]);
}

void host_codegen_bind(aar_api *api)
{
    if (!available)
        return;
    api->code_alloc = api_code_alloc;
    api->code_sync = api_code_sync;
    api->code_sync_all = api_code_sync_all;
    api->code_free = api_code_free;
}
