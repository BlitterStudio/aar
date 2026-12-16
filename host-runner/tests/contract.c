/*
 * Host-runner contracts that the templates do not cover: the table and its
 * groups, aar_get_info, path rejection, colon paths, message queue
 * backpressure, services, shared buffers and their tokens, display layout,
 * async flip and latest mode, palette sync, the audio ring, code regions and
 * block stores. Exit status is the failing check.
 *
 * SPDX-License-Identifier: MIT
 */
#include "aar/app.h"
#include "aar/ext_zz9000.h"
#include "aar/transport.h"
#include "aar_host.h"

#include <stdio.h>
#include <string.h>

static int fail(int code, const char *msg)
{
    fprintf(stderr, "contract: %s\n", msg);
    return code;
}

static int read_all(int fd, char *buf, uint32_t n)
{
    uint32_t done = 0;

    while (done < n) {
        uint32_t got = 0;
        int rc = aar_file_read(fd, buf + done, n - done, &got);
        if (rc != AAR_OK || got == 0u)
            return rc != AAR_OK ? rc : AAR_E_IO;
        done += got;
    }
    return AAR_OK;
}

static int test_table(int no_gl)
{
    const aar_api *api = aar_api_ptr;
    aar_info info;
    unsigned char big[sizeof(aar_info) + 16];
    unsigned char small[sizeof(aar_info)];
    uint32_t i;
    uint32_t choice = 99u;

    if (!api || api->size != sizeof(aar_api))
        return fail(110, "table size");
    if (!AAR_API_AT_LEAST(api, AAR_API_MINOR))
        return fail(111, "table version");
    if ((api->groups & ~(AAR_GROUP_GL | AAR_GROUP_CODEGEN)) !=
            (AAR_GROUP_DISPLAY | AAR_GROUP_INPUT | AAR_GROUP_AUDIO |
             AAR_GROUP_SERVICES | AAR_GROUP_NET) ||
        api->platform_id != AAR_PLATFORM_NONE)
        return fail(112, "table groups or platform");
#if defined(__linux__) || defined(_WIN32)
    if (!(api->groups & AAR_GROUP_CODEGEN))
        return fail(131, "no code generation group on Linux or Windows");
#endif
    if ((api->groups & AAR_GROUP_CODEGEN) != 0u) {
        if (!api->code_alloc || !api->code_sync || !api->code_sync_all ||
            !api->code_free)
            return fail(132, "a codegen slot is NULL with the group");
    } else if (api->code_alloc || api->code_sync || api->code_sync_all ||
               api->code_free) {
        return fail(132, "a codegen slot is set without the group");
    }
    /* No --block-dir here: the group is absent. */
    if (api->block_list || api->block_open || api->block_close ||
        api->block_read || api->block_write || api->block_flush ||
        api->block_read_async || api->block_write_async || api->block_collect)
        return fail(133, "a block slot is set without --block-dir");
    if (no_gl && (api->groups & AAR_GROUP_GL))
        return fail(118, "--no-gl left the GL group set");
    if (!api->exit || !api->yield || !api->should_stop || !api->time_us ||
        !api->sleep_us || !api->info || !api->heap_range || !api->heap_grow ||
        !api->heap_shrink || !api->heap_info || !api->shared_alloc ||
        !api->shared_free || !api->publish || !api->acquire || !api->log ||
        !api->file_open || !api->file_close || !api->file_read ||
        !api->file_write || !api->file_seek || !api->file_stat ||
        !api->file_list_open || !api->file_list_next ||
        !api->file_list_close || !api->console_write || !api->console_read ||
        !api->event_poll || !api->msg_send || !api->msg_poll || !api->msg_wait ||
        !api->file_delete || !api->file_rename || !api->dir_create ||
        !api->file_set_date || !api->file_set_protect ||
        !api->file_truncate || !api->volume_info || !api->time_unix_us ||
        !api->locale_info || !api->env_get || !api->clip_read ||
        !api->clip_write)
        return fail(113, "a core slot is NULL");
    if (!api->display_open || !api->display_flip || !api->display_flip_async ||
        !api->display_flip_idle || !api->display_refresh ||
        !api->display_vsync || !api->display_set_palette ||
        !api->display_close || !api->display_latest_dropped ||
        !api->display_info || !api->display_modes || !api->display_resize ||
        !api->display_set_title || !api->display_pointer ||
        !api->display_wait_vblank || !api->display_last_present_us)
        return fail(114, "a display slot is NULL");
    if (!api->audio_open || !api->audio_close || !api->audio_stats)
        return fail(115, "an audio slot is NULL");
    if (!api->sha256 || !api->decompress || !api->image_open ||
        !api->image_decode || !api->image_close || !api->audio_decode_open ||
        !api->audio_decode || !api->audio_decode_close)
        return fail(116, "a services slot is NULL");
    if (!api->net_socket || !api->net_close || !api->net_connect ||
        !api->net_bind || !api->net_listen || !api->net_accept ||
        !api->net_send || !api->net_recv || !api->net_shutdown ||
        !api->net_name || !api->net_set_option || !api->net_get_option ||
        !api->net_poll || !api->net_resolve)
        return fail(130, "a net slot is NULL");
    if ((api->groups & AAR_GROUP_GL) != 0u) {
        if (!api->gl_bind || !api->gl_swap || !api->gl_unbind)
            return fail(117, "a GL slot is NULL with the GL group");
    } else if (api->gl_bind || api->gl_swap || api->gl_unbind) {
        return fail(117, "a GL slot is set without the GL group");
    }
    if (aar_requester(NULL, "Message", "OK", &choice) != AAR_E_NOSYS ||
        choice != 99u)
        return fail(119, "the host has no native message requester");

    memset(&info, 0xaa, sizeof info);
    info.size = (uint32_t)sizeof info;
    if (aar_get_info(&info) != AAR_OK)
        return fail(120, "info");
    if (info.size != sizeof info ||
        info.profile != (sizeof(void *) == 8u ? AAR_PROFILE_A64 : AAR_PROFILE_A32) ||
        info.platform_id != AAR_PLATFORM_NONE || info.groups != api->groups ||
        (info.flags & AAR_INFOF_ISOLATED) != 0u ||
        (info.flags & AAR_INFOF_SHARED_COHERENT) == 0u)
        return fail(121, "info identity");
    if (info.heap_granule != AAR_HEAP_GRANULE ||
        info.shared_granule < 64u ||
        (info.shared_granule & (info.shared_granule - 1u)) != 0u ||
        info.msg_capacity != AAR_MSG_CAPACITY ||
        info.stall_limit_ms < AAR_STALL_LIMIT_MIN_MS ||
        info.max_files < AAR_MIN_FILES || info.max_sockets < AAR_MIN_SOCKETS ||
        info.shared_limit != ((uint64_t)AAR_SHARED_DEFAULT_MIB << 20) ||
        info.shared_used != 0u || info.cpu_features != 0u)
        return fail(122, "info limits");
    if (info.code_used != 0u ||
        ((api->groups & AAR_GROUP_CODEGEN) ? info.code_limit < AAR_HEAP_GRANULE
                                           : info.code_limit != 0u))
        return fail(134, "info code limit or use");
    if (info.time_resolution_ns == 0u || info.time_resolution_ns > 1000000u ||
        info.app_cores != 1u)
        return fail(135, "info clock tick or cores");
    for (i = 0; i < 3u; i++)
        if (info.reserved[i] != 0u)
            return fail(123, "info reserved");

    /* A short size fills only that much; a long size is zero past the end. */
    memset(small, 0xaa, sizeof small);
    ((aar_info *)(void *)small)->size = 8u;
    if (aar_get_info((aar_info *)(void *)small) != AAR_OK)
        return fail(124, "short info");
    for (i = 8u; i < sizeof small; i++)
        if (small[i] != 0xaau)
            return fail(125, "info wrote past the caller's size");
    memset(big, 0xaa, sizeof big);
    ((aar_info *)(void *)big)->size = (uint32_t)sizeof big;
    if (aar_get_info((aar_info *)(void *)big) != AAR_OK)
        return fail(126, "long info");
    for (i = sizeof info; i < sizeof big; i++)
        if (big[i] != 0u)
            return fail(127, "info did not zero past what it knows");
    if (aar_get_info(0) != AAR_E_INVAL)
        return fail(128, "NULL info");
    if (aar_ext(AAR_PLATFORM_ZZ9000, AAR_EXT_ZZ9000_MAIN) != 0)
        return fail(129, "the host has no ZZ9000 extension");
    return 0;
}

static int test_reject(void)
{
    int fd;
    char buf[8];
    uint32_t n = 0;
    const void *mapped = 0;
    uint64_t bytes = 0;
    aar_info info;
    aar_dirent ent;
    aar_stat st;
    int list;
    int saw_ok = 0;
    int saw_dir = 0;
    int saw_dot = 0;

    if (aar_file_open("../outside", AAR_FILE_READ) != AAR_E_ACCES)
        return fail(2, "parent escape was not rejected");
    if (aar_file_open("foo/../../outside", AAR_FILE_READ) != AAR_E_ACCES)
        return fail(3, "nested parent escape was not rejected");
    if (aar_file_open("vol:data", AAR_FILE_READ) != AAR_E_ACCES)
        return fail(4, "colon path was not rejected");
    if (aar_file_open("missing-no-such", AAR_FILE_READ) != AAR_E_NOENT)
        return fail(5, "missing file was not ENOENT");
    if (aar_file_open("ok.txt", 8u) != AAR_E_INVAL)
        return fail(22, "unknown open flag was not EINVAL");
    if (aar_file_open("", AAR_FILE_READ) != AAR_E_INVAL ||
        aar_file_open(0, AAR_FILE_READ) != AAR_E_INVAL)
        return fail(23, "empty or NULL path was not EINVAL");
    fd = aar_file_open("ok.txt", AAR_FILE_READ);
    if (fd < AAR_FD_BASE)
        return fail(6, "ok.txt did not open");
    if (read_all(fd, buf, 3u) != AAR_OK || memcmp(buf, "ok\n", 3) != 0)
        return fail(7, "ok.txt bytes");
    if (aar_file_close(fd) != AAR_OK || aar_file_close(fd) != AAR_E_BADF)
        return fail(24, "close, then close again");
    /* '//' is a parent step, so foo//bar.txt is root/bar.txt. */
    fd = aar_file_open("foo//bar.txt", AAR_FILE_READ);
    if (fd < 0)
        return fail(8, "double-slash parent step failed");
    if (read_all(fd, buf, 4u) != AAR_OK || memcmp(buf, "bar\n", 4) != 0)
        return fail(9, "double-slash resolved to the wrong file");
    aar_file_close(fd);
    if (aar_file_stat("ok.txt", &st) != AAR_OK || st.size != 3u ||
        st.mode != AAR_MODE_FILE || st.mtime <= 0)
        return fail(25, "stat of a file");
    if (aar_file_stat("foo", &st) != AAR_OK || st.mode != AAR_MODE_DIR)
        return fail(26, "stat of a directory");
    if (aar_file_stat("ok.txt", 0) != AAR_E_INVAL)
        return fail(27, "stat into NULL");
    if (aar_map_file("empty.txt", &mapped, &bytes) != AAR_E_NOMEM)
        return fail(10, "empty map_file was not ENOMEM");
    if (aar_map_file("big.bin", &mapped, &bytes) != AAR_E_NOSPC)
        return fail(11, "oversize map_file was not ENOSPC");
    if (aar_map_file("ok.txt", &mapped, &bytes) != AAR_OK || bytes != 3u ||
        memcmp(mapped, "ok\n", 3) != 0)
        return fail(12, "map_file bytes");
    info.size = (uint32_t)sizeof info;
    if (aar_get_info(&info) != AAR_OK || info.shared_used == 0u)
        return fail(28, "a mapped file is not charged to the shared limit");
    aar_unmap_file(mapped);
    if (aar_get_info(&info) != AAR_OK || info.shared_used != 0u)
        return fail(29, "unmap did not release the shared charge");
    list = aar_file_list_open(".");
    if (list < AAR_FD_BASE)
        return fail(13, "list_open");
    for (;;) {
        int rc = aar_file_list_next(list, &ent);
        if (rc == AAR_E_NOENT)
            break;
        if (rc != AAR_OK)
            return fail(14, "list_next");
        if (strcmp(ent.name, ".") == 0 || strcmp(ent.name, "..") == 0)
            saw_dot = 1;
        if (strcmp(ent.name, "ok.txt") == 0)
            saw_ok = 1;
        if (strcmp(ent.name, "foo") == 0 && ent.mode == AAR_MODE_DIR)
            saw_dir = 1;
    }
    aar_file_list_close(list);
    if (saw_dot)
        return fail(15, "list returned . or ..");
    if (!saw_ok)
        return fail(16, "list missed ok.txt");
    if (!saw_dir)
        return fail(21, "list did not report foo as a directory");
    fd = aar_file_open("round.bin",
                       AAR_FILE_READ | AAR_FILE_WRITE | AAR_FILE_CREATE |
                       AAR_FILE_TRUNCATE);
    if (fd < 0)
        return fail(17, "create");
    if (aar_file_write(fd, "abcd", 4u, &n) != AAR_OK || n != 4u)
        return fail(18, "write");
    {
        int64_t pos = -1;
        if (aar_file_seek(fd, 1, AAR_SEEK_SET, &pos) != AAR_OK || pos != 1)
            return fail(19, "seek");
        if (aar_file_seek(fd, 0, AAR_SEEK_END, 0) != AAR_OK)
            return fail(30, "seek with a NULL out_pos");
        if (aar_file_seek(fd, 1, 7, &pos) != AAR_E_INVAL)
            return fail(31, "bad whence");
        if (aar_file_seek(fd, 1, AAR_SEEK_SET, 0) != AAR_OK)
            return fail(32, "seek back");
    }
    if (read_all(fd, buf, 3u) != AAR_OK || memcmp(buf, "bcd", 3) != 0)
        return fail(20, "read after seek");
    aar_file_close(fd);
    /* An id remembers how it was opened (spec 7.1). */
    fd = aar_file_open("round.bin", AAR_FILE_READ);
    if (fd < 0)
        return fail(192, "open read-only");
    if (aar_file_write(fd, "x", 1u, &n) != AAR_E_BADF)
        return fail(192, "write through a read-only id");
    aar_file_close(fd);
    fd = aar_file_open("round.bin", AAR_FILE_WRITE);
    if (fd < 0)
        return fail(193, "open write-only");
    if (aar_file_read(fd, buf, 1u, &n) != AAR_E_BADF)
        return fail(193, "read through a write-only id");
    aar_file_close(fd);
    (void)n;
    return 0;
}

static int test_abs(void)
{
    int fd;
    char buf[8];

    fd = aar_file_open("vol:data", AAR_FILE_READ);
    if (fd < 0)
        return fail(40, "abs colon path did not open");
    if (read_all(fd, buf, 6u) != AAR_OK || memcmp(buf, "abs-ok", 6) != 0)
        return fail(41, "abs colon bytes");
    aar_file_close(fd);
    return 0;
}

static int test_input(void)
{
    aar_event ev;
    uint32_t n = 0;
    int saw_key = 0;
    int saw_break = 0;
    int saw_lowmem = 0;
    int i;

    if (aar_event_poll(&ev, 1u, 0) != AAR_E_INVAL ||
        aar_event_poll(0, 1u, &n) != AAR_E_INVAL)
        return fail(50, "poll with NULL arguments");
    for (i = 0; i < 8; i++) {
        if (aar_event_poll(&ev, 1u, &n) != AAR_OK)
            return fail(51, "poll");
        if (n == 0u)
            break;
        if (ev.type == AAR_EV_KEY_DOWN && ev.code == 0x22u && ev.buttons == 8u)
            saw_key = 1;
        if (ev.type == AAR_EV_BREAK && ev.code == AAR_BREAK_CTRL_D)
            saw_break = 1;
        if (ev.type == AAR_EV_LOW_MEMORY && ev.code == 0u && ev.dx == 0 &&
            ev.dy == 0 && ev.buttons == 0u)
            saw_lowmem = 1;
    }
    if (!saw_key || !saw_break)
        return fail(52, "scripted key or break missing");
    if (!saw_lowmem)
        return fail(53, "scripted low-memory event missing");
    return 0;
}

static int test_display(void)
{
    static const aar_menu_entry menu[] = {
        { .kind = AAR_MENU_TITLE, .label = "Project" },
        { .id = 1u, .kind = AAR_MENU_ITEM, .label = "Open" },
    };
    aar_surface s;
    aar_surface t;
    uint32_t rgb = 0x00ff0000u;
    int idle;

    if (aar_display_flip_idle() != AAR_E_INVAL ||
        aar_display_vsync() != AAR_E_INVAL)
        return fail(60, "calls without a display");
    if (aar_display_open(4u, 2u, 99u, AAR_DISPLAY_VSYNC, &s) != AAR_E_INVAL ||
        aar_display_open(0u, 2u, AAR_FMT_RGB565, 0, &s) != AAR_E_INVAL ||
        aar_display_open(AAR_DISPLAY_MAX_DIM + 1u, 2u, AAR_FMT_RGB565, 0, &s) !=
            AAR_E_INVAL ||
        aar_display_open(4u, 2u, AAR_FMT_RGB565, 1u << 9, &s) != AAR_E_INVAL ||
        aar_display_open(4u, 2u, AAR_FMT_RGB565, 0, 0) != AAR_E_INVAL)
        return fail(61, "bad open arguments");

    if (aar_display_open(4u, 2u, AAR_FMT_RGB565, AAR_DISPLAY_VSYNC, &s) != AAR_OK)
        return fail(62, "rgb565 open");
    if (s.layout != AAR_LAYOUT_RGB565_BE || !s.back || s.back == s.front ||
        s.format != AAR_FMT_RGB565 || s.pitch < 8u)
        return fail(63, "rgb565 layout or buffers");
    if ((s.caps & AAR_DISPCAP_ASYNC) == 0u || (s.caps & AAR_DISPCAP_LATEST) != 0u ||
        (s.caps & AAR_DISPCAP_PALETTE_SYNC) != 0u)
        return fail(64, "plain open caps");
    if (aar_api_ptr->display_set_menu ||
        aar_display_set_menu(s.id, menu, 2u) != AAR_E_NOSYS ||
        aar_display_set_menu(s.id, NULL, 0u) != AAR_E_NOSYS)
        return fail(87, "the host has no native menu strip");
    if (aar_display_open(4u, 2u, AAR_FMT_RGB565, 0, &t) != AAR_E_BUSY)
        return fail(65, "second open was not EBUSY");
    if (aar_display_latest_dropped() != 0u)
        return fail(66, "dropped count without latest");
    if (aar_display_flip_async(s.id) != AAR_OK)
        return fail(67, "async flip");
    idle = aar_display_flip_idle();
    if (idle != 0)
        return fail(68, "async flip was already idle");
    if (aar_display_flip(s.id) != AAR_E_BUSY ||
        aar_display_flip_async(s.id) != AAR_E_BUSY ||
        aar_display_refresh(&s) != AAR_E_BUSY)
        return fail(69, "a pending flip was not EBUSY");
    aar_yield();
    if (aar_display_flip_idle() != 1)
        return fail(70, "async flip did not complete on yield");
    if (aar_display_refresh(&s) != AAR_OK)
        return fail(71, "refresh after the flip");
    if (aar_display_flip(s.id + 1u) != AAR_E_INVAL ||
        aar_display_close(s.id + 1u) != AAR_E_INVAL)
        return fail(72, "bad surface id");
    if (aar_display_close(s.id) != AAR_OK)
        return fail(73, "close");

    memset(&s, 0, sizeof s);
    if (aar_display_open(4u, 2u, AAR_FMT_RGB565,
                         AAR_DISPLAY_VSYNC | AAR_DISPLAY_LATEST, &s) != AAR_OK)
        return fail(74, "latest open");
    if ((s.caps & AAR_DISPCAP_LATEST) == 0u)
        return fail(75, "latest was not granted");
    if (aar_display_flip_async(s.id) != AAR_OK ||
        aar_display_flip_idle() != 1)
        return fail(76, "latest idle");
    if (aar_display_latest_dropped() != 0u)
        return fail(77, "dropped before a replacement");
    if (aar_display_flip_async(s.id) != AAR_OK)
        return fail(78, "second latest flip");
    if (aar_display_latest_dropped() != 1u)
        return fail(79, "dropped count");
    aar_display_close(s.id);

    if (aar_display_open(4u, 2u, AAR_FMT_CLUT8, 0, &s) != AAR_OK)
        return fail(80, "clut8 open");
    if (s.layout != AAR_LAYOUT_CLUT8 || (s.caps & AAR_DISPCAP_CLUT8) == 0u)
        return fail(81, "clut8 layout or caps");
    if (aar_display_set_palette(s.id, 0u, 1u, &rgb) != AAR_OK)
        return fail(82, "palette");
    if (aar_display_set_palette(s.id, 0u, 1u, 0) != AAR_E_INVAL ||
        aar_display_set_palette(s.id, 255u, 2u, &rgb) != AAR_E_INVAL)
        return fail(83, "bad palette");
    aar_display_close(s.id);
    if (aar_display_open(2u, 2u, AAR_FMT_BGRA8888, 0, &s) != AAR_OK)
        return fail(84, "bgra open");
    if (s.layout != AAR_LAYOUT_BGRA8888)
        return fail(85, "bgra layout");
    if (aar_display_set_palette(s.id, 0u, 1u, &rgb) != AAR_E_INVAL)
        return fail(86, "palette on a non-CLUT8 surface");
    aar_display_close(s.id);

    /* resize frees the buffers, so its result must not lie in one. */
    if (aar_display_open(64u, 48u, AAR_FMT_RGB565,
                         AAR_DISPLAY_WINDOW | AAR_DISPLAY_RESIZABLE, &s) != AAR_OK ||
        (s.caps & AAR_DISPCAP_RESIZE) == 0u)
        return fail(88, "resizable open");
    {
        uint8_t *back = (uint8_t *)s.back;
        aar_surface *in_back =
            (aar_surface *)(void *)(back + s.pitch * s.height - sizeof s);
        aar_surface *in_front = (aar_surface *)(void *)((uint8_t *)s.front + 8);
        aar_display_info di;

        memset(in_back, 0x77, sizeof s);
        if (aar_display_resize(s.id, 32u, 24u, in_back) != AAR_E_INVAL ||
            aar_display_resize(s.id, 32u, 24u, in_front) != AAR_E_INVAL)
            return fail(89, "resize wrote into a display buffer");
        if (back[s.pitch * s.height - 1u] != 0x77u)
            return fail(90, "a refused resize changed the buffer");
        di.size = (uint32_t)sizeof di;
        if (aar_display_get_info(s.id, &di) != AAR_OK || di.width != 64u ||
            di.height != 48u)
            return fail(91, "a refused resize changed the surface");
        if (aar_display_resize(s.id, 32u, 24u, &t) != AAR_OK || t.width != 32u)
            return fail(92, "resize");
    }
    aar_display_close(s.id);
    return 0;
}

static int test_services(void)
{
    static const uint8_t abc[] = {'a', 'b', 'c'};
    static const uint8_t expect[32] = {
        0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea, 0x41, 0x41, 0x40,
        0xde, 0x5d, 0xae, 0x22, 0x23, 0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17,
        0x7a, 0x9c, 0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad
    };
    static const uint8_t empty[32] = {
        0xe3, 0xb0, 0xc4, 0x42, 0x98, 0xfc, 0x1c, 0x14, 0x9a, 0xfb, 0xf4,
        0xc8, 0x99, 0x6f, 0xb9, 0x24, 0x27, 0xae, 0x41, 0xe4, 0x64, 0x9b,
        0x93, 0x4c, 0xa4, 0x95, 0x99, 0x1b, 0x78, 0x52, 0xb8, 0x55
    };
    uint8_t digest[32];
    uint8_t msg[AAR_MSG_BYTES];
    uint32_t i;
    int rc;

    if (aar_sha256(abc, 3u, digest) != AAR_OK || memcmp(digest, expect, 32) != 0)
        return fail(90, "sha256");
    if (aar_sha256(0, 0u, digest) != AAR_OK || memcmp(digest, empty, 32) != 0)
        return fail(91, "sha256 of nothing");
    if (aar_sha256(abc, 3u, 0) != AAR_E_INVAL)
        return fail(92, "sha256 into NULL");
    if (aar_decompress(AAR_COMPRESS_ZLIB, 0, abc, 3u, digest, 32u, 0) !=
        AAR_E_NOSYS)
        return fail(93, "decompress");
    if (aar_image_open(0, 0, 0) != AAR_E_NOSYS)
        return fail(94, "image");
    if (aar_audio_decode_open(AAR_AUDIO_MP3, 0) != AAR_E_NOSYS)
        return fail(95, "audio decode");
    if (aar_gl_bind(1u) != 0)
        return fail(96, "gl bind");
    memset(msg, 0x5a, sizeof msg);
    for (i = 0; i < AAR_MSG_CAPACITY; i++) {
        rc = aar_msg_send(msg);
        if (rc != AAR_OK)
            return fail(97, "msg send before full");
    }
    if (aar_msg_send(msg) != AAR_E_BUSY)
        return fail(98, "msg queue did not report EBUSY at AAR_MSG_CAPACITY");
    if (aar_msg_send(0) != AAR_E_INVAL || aar_msg_poll(0) != AAR_E_INVAL)
        return fail(99, "msg NULL arguments");
    if (aar_msg_poll(msg) != 1)
        return fail(100, "msg poll");
    if (aar_msg_send(msg) != AAR_OK)
        return fail(101, "msg send after poll");
    return 0;
}

static int test_memory(void)
{
    aar_shared a;
    aar_shared b;
    aar_shared blocks[AAR_SHARED_MIN_BLOCKS];
    aar_info info;
    void *p = 0;
    uint8_t *raw;
    uint32_t i;

    info.size = (uint32_t)sizeof info;
    if (aar_get_info(&info) != AAR_OK)
        return fail(130, "info");
    if (aar_shared_alloc(100u, 0u, 0u, &a) != AAR_OK)
        return fail(131, "shared alloc");
    if (a.bytes != info.shared_granule || !a.ptr || a.haddr == 0u ||
        (a.flags & AAR_SHAREDF_COHERENT) == 0u ||
        ((uintptr_t)a.ptr & (info.shared_granule - 1u)) != 0u)
        return fail(132, "shared block fields");
    for (i = 0; i < 100u; i++)
        if (((uint8_t *)a.ptr)[i] != 0u)
            return fail(133, "shared block is not zeroed");
    if (aar_shared_alloc(100u, 0u, 1u, &b) != AAR_E_INVAL ||
        aar_shared_alloc(0u, 0u, 0u, &b) != AAR_E_INVAL ||
        aar_shared_alloc(100u, 0u, 0u, 0) != AAR_E_INVAL ||
        aar_shared_alloc(100u, 3u * info.shared_granule, 0u, &b) != AAR_E_INVAL)
        return fail(134, "bad shared alloc arguments");
    if (aar_get_info(&info) != AAR_OK || info.shared_used != a.bytes)
        return fail(135, "shared_used after one block");

    /* The token resolves to the block, and only to the block. */
    if (aar_host_shared_resolve(a.haddr, 0u, 100u, &p) != AAR_OK || p != a.ptr)
        return fail(136, "resolve the whole block");
    if (aar_host_shared_resolve(a.haddr, 64u, 8u, &p) != AAR_OK ||
        p != (uint8_t *)a.ptr + 64)
        return fail(137, "resolve an interior range");
    if (aar_host_shared_resolve(a.haddr, a.bytes, 1u, &p) != AAR_E_INVAL ||
        aar_host_shared_resolve(a.haddr, 1u, a.bytes, &p) != AAR_E_INVAL ||
        aar_host_shared_resolve(a.haddr + 1u, 0u, 1u, &p) != AAR_E_INVAL)
        return fail(138, "resolve outside the block");
    raw = (uint8_t *)a.ptr;
    raw[5] = 0x7e;
    if (aar_publish(a.ptr, 8u) != AAR_OK || aar_acquire(a.ptr, 8u) != AAR_OK ||
        raw[5] != 0x7e)
        return fail(139, "publish and acquire");

    /* Alignment past the granule applies to the pointer and the token. */
    if (aar_shared_alloc(1u, 4u * info.shared_granule, 0u, &b) != AAR_OK ||
        ((uintptr_t)b.ptr & (4u * info.shared_granule - 1u)) != 0u ||
        (b.haddr & (4u * info.shared_granule - 1u)) != 0u)
        return fail(140, "aligned shared block");
    if (b.haddr < a.haddr + a.bytes && a.haddr < b.haddr + b.bytes)
        return fail(141, "tokens overlap");
    if (aar_shared_free((uint8_t *)b.ptr + 1) != AAR_E_INVAL ||
        aar_shared_free(0) != AAR_E_INVAL)
        return fail(142, "free of a non-base pointer");
    if (aar_shared_free(b.ptr) != AAR_OK || aar_shared_free(b.ptr) != AAR_E_INVAL)
        return fail(143, "free, then free again");
    if (aar_host_shared_resolve(b.haddr, 0u, 1u, &p) != AAR_E_INVAL)
        return fail(144, "a freed token still resolves");

    /* The default limit is 16 MiB; the promised block count is met. */
    if (aar_shared_alloc(16u << 20, 0u, 0u, &b) != AAR_E_NOMEM)
        return fail(145, "the limit does not count the live block");
    if (aar_shared_free(a.ptr) != AAR_OK)
        return fail(146, "free the first block");
    if (aar_shared_alloc(16u << 20, 0u, 0u, &b) != AAR_OK)
        return fail(147, "a block of the whole limit");
    if (aar_shared_alloc(1u, 0u, 0u, &a) != AAR_E_NOMEM)
        return fail(148, "alloc past the limit");
    if (aar_shared_free(b.ptr) != AAR_OK)
        return fail(149, "free the big block");
    for (i = 0; i < AAR_SHARED_MIN_BLOCKS; i++)
        if (aar_shared_alloc(1u, 0u, 0u, &blocks[i]) != AAR_OK)
            return fail(150, "fewer blocks than AAR_SHARED_MIN_BLOCKS");
    if (aar_shared_alloc(1u, 0u, 0u, &a) != AAR_E_NOMEM)
        return fail(151, "alloc past the block count");
    for (i = 0; i < AAR_SHARED_MIN_BLOCKS; i++)
        if (aar_shared_free(blocks[i].ptr) != AAR_OK)
            return fail(152, "free a block");
    if (aar_get_info(&info) != AAR_OK || info.shared_used != 0u)
        return fail(153, "shared_used after freeing everything");

    /* The private allocator. */
    p = aar_alloc(100u, 64u);
    if (!p || ((uintptr_t)p & 63u) != 0u)
        return fail(154, "aar_alloc alignment");
    aar_free(p);
    p = aar_alloc(10u, 4096u);
    if (!p || ((uintptr_t)p & 4095u) != 0u)
        return fail(155, "aar_alloc page alignment");
    aar_free(p);
    p = aar_alloc(10u, 0u);
    if (!p)
        return fail(156, "aar_alloc default alignment");
    aar_free(p);
    if (aar_alloc(10u, 3u) != 0)
        return fail(157, "aar_alloc accepted an odd alignment");
    aar_free(0);
    return 0;
}

static int test_audio(void)
{
    aar_audio audio;
    aar_audio_stats stats;
    uint32_t i;

    if (aar_audio_close() != AAR_E_INVAL)
        return fail(160, "close without a stream");
    if (aar_audio_open(11025u, 2u, &audio) != AAR_E_INVAL ||
        aar_audio_open(AAR_AUDIO_RATE_22050, 1u, &audio) != AAR_E_INVAL ||
        aar_audio_open(AAR_AUDIO_RATE_22050, 2u, 0) != AAR_E_INVAL)
        return fail(161, "bad audio open arguments");
    memset(&audio, 0xaa, sizeof audio);
    if (aar_audio_open(AAR_AUDIO_RATE_22050, 2u, &audio) != AAR_OK)
        return fail(162, "audio open");
    if (audio.rate != AAR_AUDIO_RATE_22050 || audio.channels != 2u ||
        audio.flags != 0u || audio.frames == 0u ||
        (audio.frames & (audio.frames - 1u)) != 0u || !audio.samples ||
        !audio.read_frame || !audio.write_frame)
        return fail(163, "audio fields");
    if (*audio.read_frame != 0u || *audio.write_frame != 0u)
        return fail(164, "audio indices start at 0");
    if (aar_audio_open(AAR_AUDIO_RATE_22050, 2u, &audio) != AAR_E_BUSY)
        return fail(165, "second audio open was not EBUSY");
    memset(&stats, 0xaa, sizeof stats);
    stats.size = (uint32_t)sizeof stats;
    if (aar_audio_get_stats(&stats) != AAR_OK || stats.underruns != 0u)
        return fail(166, "audio stats");
    for (i = 0; i < 6u; i++)
        if (stats.reserved[i] != 0u)
            return fail(167, "audio stats reserved");
    if (aar_audio_get_stats(0) != AAR_E_INVAL)
        return fail(168, "audio stats into NULL");
    if (aar_audio_close() != AAR_OK)
        return fail(169, "audio close");
    if (aar_audio_get_stats(&stats) != AAR_E_INVAL)
        return fail(170, "stats on a closed stream");
    if (aar_audio_open(AAR_AUDIO_RATE_48000, 2u, &audio) != AAR_OK ||
        audio.rate != AAR_AUDIO_RATE_48000)
        return fail(171, "48000 Hz was not granted");
    if (aar_audio_close() != AAR_OK)
        return fail(172, "second close");
    return 0;
}

/* aar_msg_wait without a script: sends loop back into the queue. */
static int test_msgwait(void)
{
    uint8_t msg[AAR_MSG_BYTES];
    uint64_t start;
    uint64_t took;

    memset(msg, 0x11, sizeof msg);
    if (aar_msg_wait(0u) != AAR_E_TIMEDOUT)
        return fail(180, "zero timeout on an empty queue");
    start = aar_time_us();
    if (aar_msg_wait(40000u) != AAR_E_TIMEDOUT)
        return fail(181, "empty queue did not time out");
    took = aar_time_us() - start;
    if (took < 35000u || took > 5000000u)
        return fail(182, "timeout length");
    if (aar_msg_send(msg) != AAR_OK)
        return fail(183, "loopback send");
    start = aar_time_us();
    if (aar_msg_wait(5000000u) != AAR_OK)
        return fail(184, "queued message not ready");
    if (aar_time_us() - start > 1000000u)
        return fail(185, "a queued message still waited");
    if (aar_msg_wait(0u) != AAR_OK)
        return fail(186, "wait consumed the message");
    if (aar_msg_poll(msg) != 1)
        return fail(187, "poll after wait");
    if (aar_msg_wait(0u) != AAR_E_TIMEDOUT)
        return fail(188, "queue not empty after poll");
    return 0;
}

/* Parks on an empty queue; the test harness stops the runner. */
static int test_msgwaitstop(void)
{
    if (aar_msg_wait(30000000u) != AAR_E_IO)
        return fail(190, "stop did not end the wait with AAR_E_IO");
    return 0;
}

/* An empty wait must sleep: the harness measures the CPU time it burns. */
static int test_msgwaitidle(void)
{
    if (aar_msg_wait(1500000u) != AAR_E_TIMEDOUT)
        return fail(191, "idle wait did not time out");
    return 0;
}

/* Without --net every network call is refused. */
static int test_netoff(void)
{
    if (aar_net_socket(AAR_AF_INET, AAR_SOCK_STREAM, 0) != AAR_E_ACCES)
        return fail(200, "networking was not refused without --net");
    return 0;
}

/* With --net: socket ids and file ids are told apart, and a loopback stream
 * works through the wrappers. Two sockets stay open when the app ends. */
static int test_net(void)
{
    int files[AAR_MIN_FILES];
    int l, c, s, i;
    aar_sockaddr a, peer;
    aar_stat st;
    aar_dirent ent;
    char buf[8];
    uint32_t n = 0;
    uint32_t v = 0;
    int64_t pos;

    l = aar_net_socket(AAR_AF_INET, AAR_SOCK_STREAM, 0);
    if (l < AAR_FD_BASE)
        return fail(201, "net_socket");
    for (i = 0; i < (int)AAR_MIN_FILES; i++) {
        files[i] = aar_file_open("ok.txt", AAR_FILE_READ);
        if (files[i] < AAR_FD_BASE || files[i] == l)
            return fail(202, "a file id equals a socket id, or no 16 files");
    }
    if (aar_file_open("ok.txt", AAR_FILE_READ) != AAR_E_NOMEM)
        return fail(203, "the 17th file");
    /* File calls on a socket id. */
    if (aar_file_read(l, buf, 4, &n) != AAR_E_BADF ||
        aar_file_write(l, "x", 1, &n) != AAR_E_BADF ||
        aar_file_seek(l, 0, AAR_SEEK_SET, &pos) != AAR_E_BADF ||
        aar_file_truncate(l, 0) != AAR_E_BADF ||
        aar_file_list_next(l, &ent) != AAR_E_BADF ||
        aar_file_list_close(l) != AAR_E_BADF ||
        aar_file_close(l) != AAR_E_BADF)
        return fail(204, "a file call accepted a socket id");
    /* Net calls on a file id. */
    memset(&a, 0, sizeof a);
    a.family = AAR_AF_INET;
    if (aar_net_close(files[0]) != AAR_E_BADF ||
        aar_net_connect(files[0], &a) != AAR_E_BADF ||
        aar_net_send(files[0], "x", 1, 0, 0, &n) != AAR_E_BADF ||
        aar_net_recv(files[0], buf, 4, 0, 0, &n) != AAR_E_BADF ||
        aar_net_get_option(files[0], AAR_SO_NONBLOCK, &v) != AAR_E_BADF)
        return fail(205, "a net call accepted a file id");
    for (i = 0; i < (int)AAR_MIN_FILES; i++)
        if (aar_file_close(files[i]) != AAR_OK)
            return fail(206, "file close");
    if (aar_file_stat("ok.txt", &st) != AAR_OK)
        return fail(207, "stat");

    /* A loopback stream through the wrappers. */
    a.addr[0] = 127;
    a.addr[3] = 1;
    if (aar_net_bind(l, &a) != AAR_OK || aar_net_listen(l, 2) != AAR_OK ||
        aar_net_name(l, AAR_NAME_LOCAL, &a) != AAR_OK || a.port == 0)
        return fail(208, "bind, listen, name");
    c = aar_net_socket(AAR_AF_INET, AAR_SOCK_STREAM, 0);
    if (c < AAR_FD_BASE || aar_net_connect(c, &a) != AAR_OK)
        return fail(209, "connect");
    s = aar_net_accept(l, &peer);
    if (s < AAR_FD_BASE || s == c || s == l)
        return fail(210, "accept");
    if (aar_net_send(c, "ping", 4, 0, 0, &n) != AAR_OK || n != 4 ||
        aar_net_recv(s, buf, sizeof buf, 0, 0, &n) != AAR_OK || n != 4 ||
        memcmp(buf, "ping", 4) != 0)
        return fail(211, "send and recv");
    if (aar_net_close(c) != AAR_OK ||
        aar_net_recv(s, buf, sizeof buf, 0, 0, &n) != AAR_OK || n != 0)
        return fail(212, "end of stream");
    if (aar_net_resolve("localhost", AAR_AF_INET, &a, 1, &n) != AAR_OK || n != 1)
        return fail(213, "resolve localhost");
    return 0;
}

static uint32_t shown_colour(void)
{
    uint32_t rgb = 0xdeadbeefu;

    if (aar_host_display_palette(0u, 1u, &rgb) != AAR_OK)
        return 0xdeadbeefu;
    return rgb;
}

/* AAR_DISPLAY_PALETTE_SYNC: a change is shown with the next flipped frame. */
static int test_palette(void)
{
    const uint32_t red = 0x00ff0000u, green = 0x0000ff00u, blue = 0x000000ffu;
    aar_surface s;
    uint32_t rgb;

    /* Without the flag a change applies at once. */
    if (aar_display_open(4u, 2u, AAR_FMT_CLUT8, 0, &s) != AAR_OK ||
        (s.caps & AAR_DISPCAP_PALETTE_SYNC) != 0u)
        return fail(220, "clut8 open without palette sync");
    if (aar_display_set_palette(s.id, 0u, 1u, &red) != AAR_OK ||
        shown_colour() != red)
        return fail(221, "a palette change without the cap waited");
    aar_display_close(s.id);

    if (aar_display_open(4u, 2u, AAR_FMT_CLUT8, AAR_DISPLAY_PALETTE_SYNC, &s) !=
            AAR_OK ||
        (s.caps & AAR_DISPCAP_PALETTE_SYNC) == 0u)
        return fail(222, "palette sync was not granted");
    if (shown_colour() != 0u)
        return fail(223, "palette entry 0 does not start black");
    if (aar_display_set_palette(s.id, 0u, 1u, &red) != AAR_OK ||
        shown_colour() != 0u)
        return fail(224, "a palette change took effect before the flip");
    if (aar_display_flip(s.id) != AAR_OK || shown_colour() != red)
        return fail(225, "a palette change missed the flip");
    /* Calls between flips apply in order with the next frame. */
    rgb = blue;
    if (aar_display_set_palette(s.id, 0u, 1u, &rgb) != AAR_OK ||
        aar_display_set_palette(s.id, 0u, 1u, &green) != AAR_OK ||
        aar_display_flip_async(s.id) != AAR_OK || shown_colour() != red)
        return fail(226, "an async flip showed its palette before its frame");
    /* A change after the async flip belongs to the frame after it. */
    if (aar_display_set_palette(s.id, 0u, 1u, &blue) != AAR_OK)
        return fail(227, "palette while a flip is pending");
    aar_yield();
    if (aar_display_flip_idle() != 1 || shown_colour() != green)
        return fail(228, "the pending frame did not bring its palette");
    if (aar_display_flip(s.id) != AAR_OK || shown_colour() != blue)
        return fail(229, "the next flip did not bring the later change");
    aar_display_close(s.id);

    /* Latest mode: a replaced frame's change goes with its replacement. */
    if (aar_display_open(4u, 2u, AAR_FMT_CLUT8,
                         AAR_DISPLAY_LATEST | AAR_DISPLAY_PALETTE_SYNC, &s) != AAR_OK)
        return fail(230, "latest open with palette sync");
    if (aar_display_set_palette(s.id, 0u, 1u, &red) != AAR_OK ||
        aar_display_flip_async(s.id) != AAR_OK ||
        aar_display_set_palette(s.id, 1u, 1u, &green) != AAR_OK ||
        aar_display_flip_async(s.id) != AAR_OK || shown_colour() != 0u)
        return fail(231, "latest flips showed a palette early");
    aar_yield();
    if (shown_colour() != red ||
        aar_host_display_palette(1u, 1u, &rgb) != AAR_OK || rgb != green)
        return fail(232, "the replacing frame lost a palette change");
    aar_display_close(s.id);
    return 0;
}

/* "return 42" for the host CPU; 0 where this test knows none. */
static uint32_t ret42(uint8_t *out)
{
#if defined(__x86_64__) || defined(__i386__)
    static const uint8_t code[] = {0xb8, 0x2a, 0x00, 0x00, 0x00, 0xc3};
#elif defined(__aarch64__)
    static const uint8_t code[] = {0x40, 0x05, 0x80, 0x52, 0xc0, 0x03, 0x5f, 0xd6};
#elif defined(__arm__) && !defined(__thumb__)
    static const uint8_t code[] = {0x2a, 0x00, 0xa0, 0xe3, 0x1e, 0xff, 0x2f, 0xe1};
#else
#define CONTRACT_NO_RET42 1
#endif
#ifdef CONTRACT_NO_RET42
    (void)out;
    return 0u;
#else
    memcpy(out, code, sizeof code);
    return (uint32_t)sizeof code;
#endif
}

/* A DUAL region runs host code written through rw; the region is charged to
 * the private limit. Two regions stay live when the app ends. */
static int test_codegen(void)
{
    const aar_api *api = aar_api_ptr;
    aar_code_region r, r2, r3, old;
    aar_heap_info hi;
    aar_info info;
    int (*fn)(void);
    const void *entry;
    uint32_t n;

    if (!(api->groups & AAR_GROUP_CODEGEN))
        return fail(240, "no code generation group");
    if (api->code_alloc(0u, AAR_CODE_DUAL, &r) != AAR_E_INVAL ||
        api->code_alloc(1u, 0u, &r) != AAR_E_INVAL ||
        api->code_alloc(1u, AAR_CODE_DUAL | AAR_CODE_RWX, &r) != AAR_E_INVAL ||
        api->code_alloc(1u, AAR_CODE_DUAL, 0) != AAR_E_INVAL)
        return fail(241, "bad code_alloc arguments");
    if (api->code_alloc(100u, AAR_CODE_DUAL, &r) != AAR_OK ||
        r.bytes != AAR_HEAP_GRANULE || r.flags != AAR_CODE_DUAL ||
        !r.rw || !r.rx || r.rw == r.rx)
        return fail(242, "dual region");
    info.size = (uint32_t)sizeof info;
    if (aar_get_info(&info) != AAR_OK || info.code_used != r.bytes ||
        aar_get_heap_info(&hi) != AAR_OK || hi.committed < r.bytes)
        return fail(243, "code bytes are not charged");
    n = ret42((uint8_t *)r.rw + 32);
    if (n) {
        entry = (const uint8_t *)r.rx + 32;
        if (api->code_sync(entry, n) != AAR_OK)
            return fail(244, "code_sync");
        memcpy(&fn, &entry, sizeof fn);
        if (fn() != 42)
            return fail(245, "generated code did not return 42");
    }
    if (api->code_sync(r.rx, 0u) != AAR_E_INVAL ||
        api->code_sync(r.rw, 1u) != AAR_E_INVAL ||
        api->code_sync((const uint8_t *)r.rx + r.bytes - 1u, 2u) != AAR_E_INVAL ||
        api->code_sync_all(&r) != AAR_OK)
        return fail(246, "sync ranges");
    if (api->code_alloc(1u, AAR_CODE_DUAL, &r2) != AAR_OK ||
        api->code_alloc(1u, AAR_CODE_DUAL, &r3) != AAR_OK)
        return fail(247, "more regions");
    {
        aar_code_region *inside =
            (aar_code_region *)(void *)((uint8_t *)r2.rw + 64);

        memcpy(inside, &r2, sizeof r2);
        if (api->code_free(inside) != AAR_E_INVAL ||
            api->code_sync_all(&r2) != AAR_OK)
            return fail(250, "code_free took a region struct inside its region");
    }
    old = r;
    if (api->code_free(&r) != AAR_OK || r.rx || r.bytes ||
        api->code_free(&old) != AAR_E_INVAL || api->code_free(&r) != AAR_E_INVAL)
        return fail(248, "free, then free again");
    if (aar_get_info(&info) != AAR_OK || info.code_used != r2.bytes + r3.bytes)
        return fail(249, "code_used after a free");
    return 0;
}

static int test_blockoff(void)
{
    if (aar_api_ptr->groups & AAR_GROUP_BLOCK)
        return fail(260, "block group without --block-dir");
    return 0;
}

/* --block-dir with rw.img (1 MiB) and ro.img (read-only, 64 KiB). The store
 * rw.img stays open for writing with sector 5 written when the app ends; the
 * harness checks that the bytes reached the file. */
static int test_block(void)
{
    const aar_api *api = aar_api_ptr;
    aar_block_info list[4];
    aar_block_info info;
    uint8_t sector[512];
    uint8_t back[512];
    uint32_t n = 0;
    uint32_t t = 0;
    int32_t st = 1;
    int w, r;

    if (!(api->groups & AAR_GROUP_BLOCK) || !api->block_list ||
        !api->block_open || !api->block_close || !api->block_read ||
        !api->block_write || !api->block_flush || !api->block_read_async ||
        !api->block_write_async || !api->block_collect)
        return fail(261, "block group or slot missing with --block-dir");
    if (api->block_list(0, 0u, &n) != AAR_E_NOSPC || n != 2u ||
        api->block_list(list, 4u, &n) != AAR_OK || n != 2u)
        return fail(262, "block_list");
    if (api->block_open("bad/name", AAR_BLOCK_READ, 0) != AAR_E_INVAL ||
        api->block_open("nosuch.img", AAR_BLOCK_READ, 0) != AAR_E_NOENT ||
        api->block_open("rw.img", AAR_BLOCK_WRITE, 0) != AAR_E_INVAL ||
        api->block_open("RO.IMG", AAR_BLOCK_READ | AAR_BLOCK_WRITE, 0) !=
            AAR_E_ACCES)
        return fail(263, "block_open errors");
    w = api->block_open("RW.img", AAR_BLOCK_READ | AAR_BLOCK_WRITE, &info);
    if (w < 0 || info.sector_count != 2048u || info.sector_size != 512u ||
        info.max_sectors < AAR_MIN_BLOCK_SECTORS ||
        info.flags != AAR_BLOCKF_IN_USE || strcmp(info.name, "rw.img") != 0)
        return fail(264, "write open");
    if (api->block_open("rw.img", AAR_BLOCK_READ, 0) != AAR_E_BUSY)
        return fail(265, "a reader got a store open for writing");
    r = api->block_open("ro.img", AAR_BLOCK_READ, &info);
    if (r < 0 || r == w || info.flags != AAR_BLOCKF_READONLY ||
        info.sector_count != 128u)
        return fail(266, "read open");
    if (api->block_write(r, 0u, 1u, sector) != AAR_E_BADF ||
        api->block_read(w, 2048u, 1u, back) != AAR_E_INVAL ||
        api->block_read(w, 0u, 0u, back) != AAR_E_INVAL ||
        api->block_read(-1, 0u, 1u, back) != AAR_E_BADF)
        return fail(267, "transfer errors");
    memset(sector, 0x5a, sizeof sector);
    if (api->block_write_async(w, 5u, 1u, sector, &t) != AAR_OK || t == 0u ||
        api->block_read_async(r, 0u, 1u, back, &t) != AAR_E_BUSY ||
        api->block_collect(t + 1u, &st) != AAR_E_STALE ||
        api->block_collect(t, &st) != AAR_OK || st != AAR_OK ||
        api->block_collect(t, &st) != AAR_E_STALE)
        return fail(268, "ticket rules");
    if (api->block_read(w, 5u, 1u, back) != AAR_OK ||
        memcmp(back, sector, sizeof back) != 0)
        return fail(269, "read back");
    if (api->block_close(r) != AAR_OK || api->block_close(r) != AAR_E_BADF)
        return fail(270, "close");
    return 0;
}

int aar_main(int argc, char **argv)
{
    const char *mode = argc > 1 ? argv[1] : "";

    if (strcmp(mode, "table") == 0)
        return test_table(argc > 2 && strcmp(argv[2], "nogl") == 0);
    if (strcmp(mode, "reject") == 0)
        return test_reject();
    if (strcmp(mode, "abs") == 0)
        return test_abs();
    if (strcmp(mode, "input") == 0)
        return test_input();
    if (strcmp(mode, "display") == 0)
        return test_display();
    if (strcmp(mode, "services") == 0)
        return test_services();
    if (strcmp(mode, "memory") == 0)
        return test_memory();
    if (strcmp(mode, "audio") == 0)
        return test_audio();
    if (strcmp(mode, "msgwait") == 0)
        return test_msgwait();
    if (strcmp(mode, "msgwaitstop") == 0)
        return test_msgwaitstop();
    if (strcmp(mode, "msgwaitidle") == 0)
        return test_msgwaitidle();
    if (strcmp(mode, "netoff") == 0)
        return test_netoff();
    if (strcmp(mode, "net") == 0)
        return test_net();
    if (strcmp(mode, "palette") == 0)
        return test_palette();
    if (strcmp(mode, "codegen") == 0)
        return test_codegen();
    if (strcmp(mode, "block") == 0)
        return test_block();
    if (strcmp(mode, "blockoff") == 0)
        return test_blockoff();
    return fail(1, "usage: contract <table|reject|abs|input|display|services|"
                   "memory|audio|msgwait|msgwaitstop|msgwaitidle|netoff|net|"
                   "palette|codegen|block|blockoff>");
}
