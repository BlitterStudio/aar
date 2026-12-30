/*
 * aar_* wrappers. Every runtime call goes through the table in aar_api_ptr. A
 * slot is read only when the table's size covers it, and a NULL slot means
 * the runtime does not implement the call. The wrappers then return
 * AAR_E_NOSYS (or 0, NULL, nothing) as aar/app.h documents.
 *
 * This file is part of layer 1 and has no libc dependency: it is linked into
 * both the libc and the freestanding flavour.
 *
 * SPDX-License-Identifier: MIT
 */
#include "aar_internal.h"
#include "aar/ext_zz9000.h"

const aar_api *aar_api_ptr;
static const aar_gl *bound_gl;

/* aar_info.flags & AAR_INFOF_SHARED_COHERENT, read once. */
#define COHERENCE_UNKNOWN 0u
#define COHERENCE_NO      1u
#define COHERENCE_YES     2u
static uint32_t shared_coherence;

void aar_crt0_bind(const aar_api *api)
{
    aar_api_ptr = api;
    bound_gl = 0;
    shared_coherence = COHERENCE_UNKNOWN;
}

const aar_gl *aar_gl_bound(void)
{
    return bound_gl;
}

void aar_exit(int code)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, exit) && api->exit)
        api->exit(code);
    for (;;)
        ;
}

#ifndef AAR_FREESTANDING
/* threads.c sets these when the app creates its first thread. */
void (*aar_thread_yield_hook)(void);
void (*aar_thread_sleep_hook)(uint32_t us);
#endif

void aar_yield(void)
{
    const aar_api *api = aar_api_ptr;

#ifndef AAR_FREESTANDING
    if (aar_thread_yield_hook)
        aar_thread_yield_hook();
#endif
    if (AAR_API_COVERS(api, yield) && api->yield)
        api->yield();
}

int aar_should_stop(void)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, should_stop) && api->should_stop)
        return api->should_stop();
    return AAR_E_NOSYS;
}

uint64_t aar_time_us(void)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, time_us) && api->time_us)
        return api->time_us();
    return 0;
}

#ifndef AAR_FREESTANDING
void aar_runtime_sleep_us(uint32_t us)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, sleep_us) && api->sleep_us)
        api->sleep_us(us);
}

void aar_sleep_us(uint32_t us)
{
    if (aar_thread_sleep_hook)
        aar_thread_sleep_hook(us);
    else
        aar_runtime_sleep_us(us);
}
#else
void aar_sleep_us(uint32_t us)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, sleep_us) && api->sleep_us)
        api->sleep_us(us);
}
#endif

int aar_get_info(aar_info *out)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, info) && api->info)
        return api->info(out);
    return AAR_E_NOSYS;
}

void aar_heap_range(void **base, uint64_t *bytes)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, heap_range) && api->heap_range) {
        api->heap_range(base, bytes);
        return;
    }
    if (base)
        *base = 0;
    if (bytes)
        *bytes = 0;
}

int aar_heap_grow(uint64_t bytes, void **old_break)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, heap_grow) && api->heap_grow)
        return api->heap_grow(bytes, old_break);
    return AAR_E_NOSYS;
}

int aar_heap_shrink(uint64_t bytes, void **new_break)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, heap_shrink) && api->heap_shrink)
        return api->heap_shrink(bytes, new_break);
    return AAR_E_NOSYS;
}

int aar_get_heap_info(aar_heap_info *out)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, heap_info) && api->heap_info)
        return api->heap_info(out);
    return AAR_E_NOSYS;
}

int aar_shared_alloc(uint64_t bytes, uint32_t align, uint32_t flags,
                     aar_shared *out)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, shared_alloc) && api->shared_alloc)
        return api->shared_alloc(bytes, align, flags, out);
    return AAR_E_NOSYS;
}

int aar_shared_free(void *p)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, shared_free) && api->shared_free)
        return api->shared_free(p);
    return AAR_E_NOSYS;
}

/* Whether the runtime keeps the app and the host coherent without cache
 * maintenance (AAR_INFOF_SHARED_COHERENT). That cannot change while the app
 * runs, so it is asked once. A runtime without the info call, or one that
 * fails it, counts as not coherent: the table call is then always made. */
static int shared_is_coherent(void)
{
    if (shared_coherence == COHERENCE_UNKNOWN) {
        aar_info info;

        shared_coherence = COHERENCE_NO;
        info.size = (uint32_t)sizeof(info);
        info.flags = 0;
        if (aar_get_info(&info) == AAR_OK &&
            (info.flags & AAR_INFOF_SHARED_COHERENT) != 0u)
            shared_coherence = COHERENCE_YES;
    }
    return shared_coherence == COHERENCE_YES;
}

/* Where the runtime is coherent the call is a barrier and nothing else. */
int aar_publish(const void *p, uint64_t bytes)
{
    const aar_api *api = aar_api_ptr;

    if (shared_is_coherent()) {
        __atomic_thread_fence(__ATOMIC_RELEASE);
        return AAR_OK;
    }
    if (AAR_API_COVERS(api, publish) && api->publish)
        return api->publish(p, bytes);
    return AAR_E_NOSYS;
}

int aar_acquire(const void *p, uint64_t bytes)
{
    const aar_api *api = aar_api_ptr;

    if (shared_is_coherent()) {
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        return AAR_OK;
    }
    if (AAR_API_COVERS(api, acquire) && api->acquire)
        return api->acquire(p, bytes);
    return AAR_E_NOSYS;
}

void aar_log(const char *msg, uint32_t len)
{
    const aar_api *api = aar_api_ptr;

    if (!msg)
        return;

    if (AAR_API_COVERS(api, log) && api->log)
        api->log(msg, len);
}

int aar_file_open(const char *path, uint32_t flags)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, file_open) && api->file_open)
        return api->file_open(path, flags);
    return AAR_E_NOSYS;
}

int aar_file_close(int fd)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, file_close) && api->file_close)
        return api->file_close(fd);
    return AAR_E_NOSYS;
}

int aar_file_read(int fd, void *buf, uint32_t len, uint32_t *out_n)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, file_read) && api->file_read)
        return api->file_read(fd, buf, len, out_n);
    return AAR_E_NOSYS;
}

int aar_file_write(int fd, const void *buf, uint32_t len, uint32_t *out_n)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, file_write) && api->file_write)
        return api->file_write(fd, buf, len, out_n);
    return AAR_E_NOSYS;
}

int aar_file_seek(int fd, int64_t off, int whence, int64_t *out_pos)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, file_seek) && api->file_seek)
        return api->file_seek(fd, off, whence, out_pos);
    return AAR_E_NOSYS;
}

int aar_file_stat(const char *path, aar_stat *out)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, file_stat) && api->file_stat)
        return api->file_stat(path, out);
    return AAR_E_NOSYS;
}

int aar_file_list_open(const char *path)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, file_list_open) && api->file_list_open)
        return api->file_list_open(path);
    return AAR_E_NOSYS;
}

int aar_file_list_next(int list, aar_dirent *out)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, file_list_next) && api->file_list_next)
        return api->file_list_next(list, out);
    return AAR_E_NOSYS;
}

int aar_file_list_close(int list)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, file_list_close) && api->file_list_close)
        return api->file_list_close(list);
    return AAR_E_NOSYS;
}

int aar_console_write(const void *buf, uint32_t len, uint32_t *out_n)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, console_write) && api->console_write)
        return api->console_write(buf, len, out_n);
    return AAR_E_NOSYS;
}

int aar_console_read(void *buf, uint32_t len, uint32_t *out_n)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, console_read) && api->console_read)
        return api->console_read(buf, len, out_n);
    return AAR_E_NOSYS;
}

int aar_event_poll(aar_event *out, uint32_t max, uint32_t *out_n)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, event_poll) && api->event_poll)
        return api->event_poll(out, max, out_n);
    return AAR_E_NOSYS;
}

int aar_msg_send(const void *msg)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, msg_send) && api->msg_send)
        return api->msg_send(msg);
    return AAR_E_NOSYS;
}

int aar_msg_poll(void *msg)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, msg_poll) && api->msg_poll)
        return api->msg_poll(msg);
    return AAR_E_NOSYS;
}

int aar_msg_wait(uint32_t timeout_us)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, msg_wait) && api->msg_wait)
        return api->msg_wait(timeout_us);
    return AAR_E_NOSYS;
}

const void *aar_ext(uint32_t platform_id, uint32_t ext_id)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, ext) && api->ext)
        return api->ext(platform_id, ext_id);
    return 0;
}

int aar_map_file(const char *path, const void **data, uint64_t *bytes)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, map_file) && api->map_file)
        return api->map_file(path, data, bytes);
    return AAR_E_NOSYS;
}

void aar_unmap_file(const void *data)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, unmap_file) && api->unmap_file)
        api->unmap_file(data);
}

int aar_display_open(uint32_t w, uint32_t h, uint32_t format, uint32_t flags,
                     aar_surface *out)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, display_open) && api->display_open)
        return api->display_open(w, h, format, flags, out);
    return AAR_E_NOSYS;
}

int aar_display_flip(uint32_t id)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, display_flip) && api->display_flip)
        return api->display_flip(id);
    return AAR_E_NOSYS;
}

int aar_display_flip_async(uint32_t id)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, display_flip_async) && api->display_flip_async)
        return api->display_flip_async(id);
    return AAR_E_NOSYS;
}

int aar_display_flip_idle(void)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, display_flip_idle) && api->display_flip_idle)
        return api->display_flip_idle();
    return AAR_E_NOSYS;
}

int aar_display_refresh(aar_surface *s)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, display_refresh) && api->display_refresh)
        return api->display_refresh(s);
    return AAR_E_NOSYS;
}

int aar_display_vsync(void)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, display_vsync) && api->display_vsync)
        return api->display_vsync();
    return AAR_E_NOSYS;
}

int aar_display_set_palette(uint32_t id, uint32_t first, uint32_t count,
                            const uint32_t *rgb)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, display_set_palette) && api->display_set_palette)
        return api->display_set_palette(id, first, count, rgb);
    return AAR_E_NOSYS;
}

int aar_display_close(uint32_t id)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, display_close) && api->display_close)
        return api->display_close(id);
    return AAR_E_NOSYS;
}

uint32_t aar_display_latest_dropped(void)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, display_latest_dropped) &&
        api->display_latest_dropped)
        return api->display_latest_dropped();
    return 0;
}

int aar_audio_open(uint32_t rate, uint32_t channels, aar_audio *out)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, audio_open) && api->audio_open)
        return api->audio_open(rate, channels, out);
    return AAR_E_NOSYS;
}

int aar_audio_close(void)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, audio_close) && api->audio_close)
        return api->audio_close();
    return AAR_E_NOSYS;
}

int aar_audio_get_stats(aar_audio_stats *out)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, audio_stats) && api->audio_stats)
        return api->audio_stats(out);
    return AAR_E_NOSYS;
}

const aar_gl *aar_gl_bind(uint32_t surface_id)
{
    const aar_api *api = aar_api_ptr;

    bound_gl = 0;
    if (AAR_API_COVERS(api, gl_bind) && api->gl_bind)
        bound_gl = api->gl_bind(surface_id);
    return bound_gl;
}

void aar_gl_swap(void)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, gl_swap) && api->gl_swap)
        api->gl_swap();
}

void aar_gl_unbind(void)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, gl_unbind) && api->gl_unbind)
        api->gl_unbind();
    bound_gl = 0;
}

const aar_gl *aar_zz9000_gl_bind_flags(uint32_t surface_id, uint32_t flags)
{
    const aar_ext_zz9000 *z = (const aar_ext_zz9000 *)
        aar_ext(AAR_PLATFORM_ZZ9000, AAR_EXT_ZZ9000_MAIN);

    bound_gl = 0;
    if (AAR_EXT_ZZ9000_COVERS(z, gl_bind_flags) && z->gl_bind_flags)
        bound_gl = z->gl_bind_flags(surface_id, flags);
    return bound_gl;
}

int aar_sha256(const void *data, uint64_t bytes, uint8_t digest[32])
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, sha256) && api->sha256)
        return api->sha256(data, bytes, digest);
    return AAR_E_NOSYS;
}

int aar_decompress(uint32_t algorithm, uint32_t flags, const void *src,
                   uint64_t src_bytes, void *dst, uint64_t dst_bytes,
                   aar_service_result *out)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, decompress) && api->decompress)
        return api->decompress(algorithm, flags, src, src_bytes, dst,
                               dst_bytes, out);
    return AAR_E_NOSYS;
}

int aar_image_open(const aar_image_params *params, uint32_t *session,
                   aar_image_result *out)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, image_open) && api->image_open)
        return api->image_open(params, session, out);
    return AAR_E_NOSYS;
}

int aar_image_decode(uint32_t session, const void *src, uint32_t src_bytes,
                     uint32_t flags, aar_image_result *out)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, image_decode) && api->image_decode)
        return api->image_decode(session, src, src_bytes, flags, out);
    return AAR_E_NOSYS;
}

int aar_image_close(uint32_t session)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, image_close) && api->image_close)
        return api->image_close(session);
    return AAR_E_NOSYS;
}

int aar_audio_decode_open(uint32_t codec, uint32_t *session)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, audio_decode_open) && api->audio_decode_open)
        return api->audio_decode_open(codec, session);
    return AAR_E_NOSYS;
}

int aar_audio_decode(uint32_t session, const void *src, uint32_t src_bytes,
                     uint32_t flags, int16_t *pcm, uint32_t pcm_frames,
                     aar_audio_decode_result *out)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, audio_decode) && api->audio_decode)
        return api->audio_decode(session, src, src_bytes, flags, pcm,
                                 pcm_frames, out);
    return AAR_E_NOSYS;
}

int aar_audio_decode_close(uint32_t session)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, audio_decode_close) && api->audio_decode_close)
        return api->audio_decode_close(session);
    return AAR_E_NOSYS;
}

int aar_net_socket(uint32_t family, uint32_t type, uint32_t flags)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, net_socket) && api->net_socket)
        return api->net_socket(family, type, flags);
    return AAR_E_NOSYS;
}

int aar_net_close(int s)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, net_close) && api->net_close)
        return api->net_close(s);
    return AAR_E_NOSYS;
}

int aar_net_connect(int s, const aar_sockaddr *to)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, net_connect) && api->net_connect)
        return api->net_connect(s, to);
    return AAR_E_NOSYS;
}

int aar_net_bind(int s, const aar_sockaddr *addr)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, net_bind) && api->net_bind)
        return api->net_bind(s, addr);
    return AAR_E_NOSYS;
}

int aar_net_listen(int s, uint32_t backlog)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, net_listen) && api->net_listen)
        return api->net_listen(s, backlog);
    return AAR_E_NOSYS;
}

int aar_net_accept(int s, aar_sockaddr *peer)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, net_accept) && api->net_accept)
        return api->net_accept(s, peer);
    return AAR_E_NOSYS;
}

int aar_net_send(int s, const void *buf, uint32_t len, uint32_t flags,
                 const aar_sockaddr *to, uint32_t *out_n)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, net_send) && api->net_send)
        return api->net_send(s, buf, len, flags, to, out_n);
    return AAR_E_NOSYS;
}

int aar_net_recv(int s, void *buf, uint32_t len, uint32_t flags,
                 aar_sockaddr *from, uint32_t *out_n)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, net_recv) && api->net_recv)
        return api->net_recv(s, buf, len, flags, from, out_n);
    return AAR_E_NOSYS;
}

int aar_net_shutdown(int s, uint32_t how)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, net_shutdown) && api->net_shutdown)
        return api->net_shutdown(s, how);
    return AAR_E_NOSYS;
}

int aar_net_name(int s, uint32_t which, aar_sockaddr *out)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, net_name) && api->net_name)
        return api->net_name(s, which, out);
    return AAR_E_NOSYS;
}

int aar_net_set_option(int s, uint32_t option, uint32_t value)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, net_set_option) && api->net_set_option)
        return api->net_set_option(s, option, value);
    return AAR_E_NOSYS;
}

int aar_net_get_option(int s, uint32_t option, uint32_t *value)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, net_get_option) && api->net_get_option)
        return api->net_get_option(s, option, value);
    return AAR_E_NOSYS;
}

int aar_net_poll(aar_pollfd *fds, uint32_t n, uint32_t timeout_us,
                 uint32_t *out_n)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, net_poll) && api->net_poll)
        return api->net_poll(fds, n, timeout_us, out_n);
    return AAR_E_NOSYS;
}

int aar_net_resolve(const char *host, uint32_t family, aar_sockaddr *out,
                    uint32_t max, uint32_t *out_n)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, net_resolve) && api->net_resolve)
        return api->net_resolve(host, family, out, max, out_n);
    return AAR_E_NOSYS;
}

int aar_file_delete(const char *path)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, file_delete) && api->file_delete)
        return api->file_delete(path);
    return AAR_E_NOSYS;
}

int aar_file_rename(const char *from, const char *to, uint32_t flags)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, file_rename) && api->file_rename)
        return api->file_rename(from, to, flags);
    return AAR_E_NOSYS;
}

int aar_dir_create(const char *path)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, dir_create) && api->dir_create)
        return api->dir_create(path);
    return AAR_E_NOSYS;
}

int aar_file_set_date(const char *path, int64_t mtime)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, file_set_date) && api->file_set_date)
        return api->file_set_date(path, mtime);
    return AAR_E_NOSYS;
}

int aar_file_set_protect(const char *path, uint32_t protect)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, file_set_protect) && api->file_set_protect)
        return api->file_set_protect(path, protect);
    return AAR_E_NOSYS;
}

int aar_file_truncate(int fd, uint64_t size)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, file_truncate) && api->file_truncate)
        return api->file_truncate(fd, size);
    return AAR_E_NOSYS;
}

int aar_get_volume_info(const char *path, aar_volume_info *out)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, volume_info) && api->volume_info)
        return api->volume_info(path, out);
    return AAR_E_NOSYS;
}

int aar_file_get_comment(const char *path, void *buf, uint32_t bytes,
                         uint32_t *out_n)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, file_get_comment) && api->file_get_comment)
        return api->file_get_comment(path, buf, bytes, out_n);
    return AAR_E_NOSYS;
}

int aar_file_set_comment(const char *path, const void *data, uint32_t bytes)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, file_set_comment) && api->file_set_comment)
        return api->file_set_comment(path, data, bytes);
    return AAR_E_NOSYS;
}

int aar_file_request(uint32_t flags, const char *title, const char *initial_path,
                     char *path, uint32_t capacity)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, file_request) && api->file_request)
        return api->file_request(flags, title, initial_path, path, capacity);
    return AAR_E_NOSYS;
}

int aar_requester(const char *title, const char *text, const char *buttons,
                  uint32_t *choice)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, requester) && api->requester)
        return api->requester(title, text, buttons, choice);
    return AAR_E_NOSYS;
}

static int file_async_available(const aar_api *api)
{
    return AAR_API_COVERS(api, file_collect) && api->file_read_async &&
           api->file_write_async && api->file_collect;
}

int aar_file_read_async(int fd, void *buf, uint32_t len, uint32_t *ticket)
{
    const aar_api *api = aar_api_ptr;

    return file_async_available(api) ? api->file_read_async(fd, buf, len, ticket)
                                     : AAR_E_NOSYS;
}

int aar_file_write_async(int fd, const void *buf, uint32_t len, uint32_t *ticket)
{
    const aar_api *api = aar_api_ptr;

    return file_async_available(api) ? api->file_write_async(fd, buf, len, ticket)
                                     : AAR_E_NOSYS;
}

int aar_file_collect(uint32_t ticket, int32_t *status, uint32_t *out_n)
{
    const aar_api *api = aar_api_ptr;

    return file_async_available(api) ? api->file_collect(ticket, status, out_n)
                                     : AAR_E_NOSYS;
}

int aar_time_unix_us(int64_t *out_us)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, time_unix_us) && api->time_unix_us)
        return api->time_unix_us(out_us);
    return AAR_E_NOSYS;
}

int aar_get_locale_info(aar_locale_info *out)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, locale_info) && api->locale_info)
        return api->locale_info(out);
    return AAR_E_NOSYS;
}

int aar_env_get(const char *name, char *buf, uint32_t bytes, uint32_t *out_n)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, env_get) && api->env_get)
        return api->env_get(name, buf, bytes, out_n);
    return AAR_E_NOSYS;
}

int aar_clip_read(uint32_t unit, uint32_t type, void *buf, uint32_t bytes,
                  uint32_t *out_n)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, clip_read) && api->clip_read)
        return api->clip_read(unit, type, buf, bytes, out_n);
    return AAR_E_NOSYS;
}

int aar_clip_write(uint32_t unit, uint32_t type, const void *data,
                   uint32_t bytes)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, clip_write) && api->clip_write)
        return api->clip_write(unit, type, data, bytes);
    return AAR_E_NOSYS;
}

int aar_display_get_info(uint32_t id, aar_display_info *out)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, display_info) && api->display_info)
        return api->display_info(id, out);
    return AAR_E_NOSYS;
}

int aar_display_modes(aar_display_mode *out, uint32_t max, uint32_t *out_n)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, display_modes) && api->display_modes)
        return api->display_modes(out, max, out_n);
    return AAR_E_NOSYS;
}

int aar_display_resize(uint32_t id, uint32_t w, uint32_t h, aar_surface *out)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, display_resize) && api->display_resize)
        return api->display_resize(id, w, h, out);
    return AAR_E_NOSYS;
}

int aar_display_set_title(uint32_t id, const char *title)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, display_set_title) && api->display_set_title)
        return api->display_set_title(id, title);
    return AAR_E_NOSYS;
}

int aar_display_set_menu(uint32_t surface_id, const aar_menu_entry *entries,
                         uint32_t count)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, display_set_menu) && api->display_set_menu)
        return api->display_set_menu(surface_id, entries, count);
    return AAR_E_NOSYS;
}

int aar_code_alloc(uint64_t bytes, uint32_t flags, aar_code_region *out)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, code_alloc) && api->code_alloc)
        return api->code_alloc(bytes, flags, out);
    return AAR_E_NOSYS;
}

int aar_code_sync(const void *rx, uint64_t bytes)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, code_sync) && api->code_sync)
        return api->code_sync(rx, bytes);
    return AAR_E_NOSYS;
}

int aar_code_sync_all(const aar_code_region *region)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, code_sync_all) && api->code_sync_all)
        return api->code_sync_all(region);
    return AAR_E_NOSYS;
}

int aar_code_free(aar_code_region *region)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, code_free) && api->code_free)
        return api->code_free(region);
    return AAR_E_NOSYS;
}

int aar_block_list(aar_block_info *out, uint32_t max, uint32_t *out_n)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, block_list) && api->block_list)
        return api->block_list(out, max, out_n);
    return AAR_E_NOSYS;
}

int aar_block_open(const char *name, uint32_t mode, aar_block_info *info)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, block_open) && api->block_open)
        return api->block_open(name, mode, info);
    return AAR_E_NOSYS;
}

int aar_block_close(int id)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, block_close) && api->block_close)
        return api->block_close(id);
    return AAR_E_NOSYS;
}

int aar_block_read(int id, uint64_t sector, uint32_t count, void *buf)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, block_read) && api->block_read)
        return api->block_read(id, sector, count, buf);
    return AAR_E_NOSYS;
}

int aar_block_write(int id, uint64_t sector, uint32_t count, const void *buf)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, block_write) && api->block_write)
        return api->block_write(id, sector, count, buf);
    return AAR_E_NOSYS;
}

int aar_block_flush(int id)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, block_flush) && api->block_flush)
        return api->block_flush(id);
    return AAR_E_NOSYS;
}

int aar_block_read_async(int id, uint64_t sector, uint32_t count, void *buf,
                         uint32_t *ticket)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, block_read_async) && api->block_read_async)
        return api->block_read_async(id, sector, count, buf, ticket);
    return AAR_E_NOSYS;
}

int aar_block_write_async(int id, uint64_t sector, uint32_t count,
                          const void *buf, uint32_t *ticket)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, block_write_async) && api->block_write_async)
        return api->block_write_async(id, sector, count, buf, ticket);
    return AAR_E_NOSYS;
}

int aar_block_collect(uint32_t ticket, int32_t *status)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, block_collect) && api->block_collect)
        return api->block_collect(ticket, status);
    return AAR_E_NOSYS;
}

int aar_random_bytes(void *buf, uint32_t len)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, random_bytes) && api->random_bytes)
        return api->random_bytes(buf, len);
    return AAR_E_NOSYS;
}

int aar_display_pointer(uint32_t id, uint32_t mode, const aar_pointer *image)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, display_pointer) && api->display_pointer)
        return api->display_pointer(id, mode, image);
    return AAR_E_NOSYS;
}

int aar_display_wait_vblank(uint32_t timeout_us)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, display_wait_vblank) && api->display_wait_vblank)
        return api->display_wait_vblank(timeout_us);
    return AAR_E_NOSYS;
}

uint64_t aar_display_last_present_us(void)
{
    const aar_api *api = aar_api_ptr;

    if (AAR_API_COVERS(api, display_last_present_us) &&
        api->display_last_present_us)
        return api->display_last_present_us();
    return 0;
}

int aar_display_present(uint32_t id, uint32_t flags, uint64_t *frame_id)
{
    const aar_api *api = aar_api_ptr;

    if (!frame_id)
        return AAR_E_INVAL;
    if (AAR_API_COVERS(api, display_present) && api->display_present)
        return api->display_present(id, flags, frame_id);
    *frame_id = 0;
    return AAR_E_NOSYS;
}

int aar_display_present_poll(aar_present_result *out)
{
    const aar_api *api = aar_api_ptr;

    if (!out)
        return AAR_E_INVAL;
    if (AAR_API_COVERS(api, display_present_poll) && api->display_present_poll)
        return api->display_present_poll(out);
    return AAR_E_NOSYS;
}
