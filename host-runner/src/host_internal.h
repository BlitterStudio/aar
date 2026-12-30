/*
 * Shared state for the SDL2 host runner. Not an app header.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef AAR_HOST_INTERNAL_H
#define AAR_HOST_INTERNAL_H

#include "aar/app.h"
#include "aar/transport.h"

#include <stdint.h>

/* Files and lists: AAR_MIN_FILES of each, ids from AAR_FD_BASE. The count is
 * an int because ids and slot indexes are. */
#define HOST_FD_BASE AAR_FD_BASE
#define HOST_FD_COUNT ((int)AAR_MIN_FILES)
#define HOST_PATH_MAX AAR_PATH_MAX

/* Sockets: AAR_MIN_SOCKETS ids that follow the file ids, so that an id never
 * names a file and a socket at once (net.c). */
#define HOST_SOCK_BASE (HOST_FD_BASE + HOST_FD_COUNT)
#define HOST_SOCK_COUNT ((int)AAR_MIN_SOCKETS)

/* One queue per direction, AAR_QUEUE_DEPTH_DEFAULT slots, one kept free. */
#define HOST_MSG_SLOTS AAR_QUEUE_DEPTH_DEFAULT
#define HOST_MSG_CAP AAR_MSG_CAPACITY
#define HOST_MSG_BYTES AAR_MSG_BYTES

#define HOST_AUDIO_FRAMES 8192u
#define HOST_INPUT_CAP 256u

/* Shared buffers: 4 KiB granule, the default limit, and a table that holds
 * the promised AAR_SHARED_MIN_BLOCKS app blocks plus runtime-owned file maps. */
#define HOST_SHARED_GRANULE 4096u
#define HOST_SHARED_LIMIT ((uint64_t)AAR_SHARED_DEFAULT_MIB << 20)
#define HOST_SHARED_APP_BLOCKS AAR_SHARED_MIN_BLOCKS
#define HOST_SHARED_MAP_BLOCKS 16u
#define HOST_SHARED_TOKEN_BASE 0x033f0000u
#define HOST_MAP_LIMIT (16u << 20)

/* Private heap: an arena reserved up front, committed in AAR_HEAP_GRANULE. */
#define HOST_ARENA_BYTES (8u << 20)

/* Code regions: at most the private limit, in at most this many regions (the
 * limit holds that many heap granules). */
#define HOST_CODE_LIMIT ((uint64_t)HOST_ARENA_BYTES)
#define HOST_CODE_REGIONS ((int)(HOST_ARENA_BYTES / AAR_HEAP_GRANULE))

/* Block stores: 512-byte sectors, at most 256 per transfer, 8 open stores. */
#define HOST_BLOCK_SECTOR 512u
#define HOST_BLOCK_MAX_SECTORS 256u
#define HOST_BLOCK_OPEN 8

/* What the table's groups word says this runner implements: the groups below
 * always, AAR_GROUP_GL when host_gl_init found a usable context,
 * AAR_GROUP_CODEGEN when the host maps code regions (host_codegen_init) and
 * AAR_GROUP_BLOCK with --block-dir. The network group is always present:
 * without --net every call is AAR_E_ACCES. */
#define HOST_GROUPS_BASE (AAR_GROUP_DISPLAY | AAR_GROUP_INPUT | \
                          AAR_GROUP_AUDIO | AAR_GROUP_SERVICES | \
                          AAR_GROUP_NET)
#define HOST_GROUPS (HOST_GROUPS_BASE | \
                     (host_gl_available() ? AAR_GROUP_GL : 0u) | \
                     (host_codegen_available() ? AAR_GROUP_CODEGEN : 0u) | \
                     (host_block_available() ? AAR_GROUP_BLOCK : 0u))

struct host_options {
    const char *root;
    int scale;
    int headless;
    int abs_paths;
    uint32_t frames_limit;
    const char *input_path;
    int audio_null;
    uint32_t audio_frames;
    const char *audio_dump;
    const char *msg_script;
    const char *msg_out;
    const char *dump_front;
    int selftest;
    int no_gl;
    int net;
    int no_async_files;
    const char *env_dir;
    const char *block_dir;
};

struct host_options *host_options(void);
int host_sdl_video_ok(void);
int host_stop_requested(void);
void host_request_stop(void);
int host_stop_event_pending(void);

uint64_t host_time_us(void);
uint32_t host_time_ms(void);
void host_pump(void);
void host_sleep_until(uint64_t deadline);
void host_idle_slice(void);

int host_files_init(const char *root, int abs_paths, int no_async_files);
void host_files_stop(void);
void host_files_shutdown(void);
void host_files_bind(aar_api *api);

int host_env_init(void);
void host_env_bind(aar_api *api);
void host_random_bind(aar_api *api);

int host_display_init(void);
void host_display_shutdown(void);
void host_display_bind(aar_api *api);
void host_display_pump(void);
void host_display_dump(const char *path);
int host_display_selftest(void);
uint32_t host_display_flips(void);
void host_display_cancel_tracked(void);
void host_display_present_complete(uint64_t frame_id, uint32_t reason);

/* display.c, for input.c: the caps the open display was granted (0 without
 * one) and the events of its window. host_display_focus returns 1 when the
 * focus state changed. host_display_window_resized returns 1, with the new
 * surface size, when the app should get AAR_EV_RESIZE. host_display_to_surface
 * turns a window position into surface pixels. */
uint32_t host_display_caps(void);
uint32_t host_display_window_id(void);
int host_display_focus(uint32_t window_id, int gained);
int host_display_window_resized(uint32_t window_id, int w, int h,
                                uint32_t *sw, uint32_t *sh);
void host_display_expose(uint32_t window_id);
void host_display_to_surface(int x, int y, int *sx, int *sy);

/* display.c, for hostgl.c. gl_open turns the window of the open surface into
 * one with an OpenGL pixel format, gl_close gives it back as a software
 * window, gl_store puts a rendered frame (RGBA, bottom row first) into the
 * surface. */
int host_display_gl_open(uint32_t surface_id, void **window, int32_t *w,
                         int32_t *h);
void host_display_gl_close(void);
void host_display_gl_store(const uint8_t *rgba, uint32_t w, uint32_t h);

/* hostgl.c. host_gl_init probes for an OpenGL compatibility context with a
 * depth buffer of at least 16 bits and returns 1 when there is one; the video
 * driver must be initialised. host_gl_release deletes a bound context without
 * touching the window. */
int host_gl_init(void);
int host_gl_available(void);
void host_gl_bind(aar_api *api);
void host_gl_swap(uint64_t frame_id);
void host_gl_release(void);
void host_gl_shutdown(void);
/* The bound context, if any, moves to another window of the same pixel
 * format that has the new surface size. Returns -1 when it cannot. */
int host_gl_set_window(void *window, int32_t w, int32_t h);

int host_input_init(void);
void host_input_shutdown(void);
void host_input_bind(aar_api *api);
void host_input_pump(void);
int host_input_selftest(void);

int host_audio_init(void);
void host_audio_shutdown(void);
void host_audio_bind(aar_api *api);
void host_audio_pump(void);
uint32_t host_audio_frames_consumed(void);

void host_console_bind(aar_api *api);

int host_messages_init(void);
void host_messages_shutdown(void);
void host_messages_bind(aar_api *api);
void host_messages_pump(void);

void host_services_bind(aar_api *api);
int host_services_selftest(void);

void host_memory_init(void);
void host_memory_shutdown(void);
void host_memory_bind(aar_api *api);
/* Called when the free pool falls below its low-water mark (AAR_EV_LOW_MEMORY);
 * input.c sets it to queue the event. */
void host_memory_set_low_notify(void (*fn)(void));

/* Shared blocks owned by the runtime itself (file maps): charged to the shared
 * limit but not counted toward the app's blocks. */
int host_shared_alloc(uint64_t bytes, int runtime_owned, aar_shared *out);
void host_shared_free_runtime(const void *p);
uint64_t host_shared_used(void);

/* net.c: the network group. host_net_shutdown closes every socket the app
 * left open. Without --net (host_options()->net) every call is AAR_E_ACCES. */
void host_net_init(void);
void host_net_shutdown(void);
void host_net_bind(aar_api *api);

/* memory.c, for codegen.c: code bytes charged to the private limit. */
int host_code_charge(uint64_t bytes);
void host_code_release(uint64_t bytes);
uint64_t host_code_used(void);

/* codegen.c: the code generation group. host_codegen_init tries one DUAL
 * mapping and offers the group only when that works; host_codegen_shutdown
 * unmaps every region the app left. */
void host_codegen_init(void);
int host_codegen_available(void);
void host_codegen_shutdown(void);
void host_codegen_bind(aar_api *api);

/* block.c: the block group, over the files of a directory (--block-dir).
 * host_block_init returns -1 when the directory cannot be read.
 * host_block_shutdown flushes and closes every store the app left open. */
int host_block_init(const char *dir);
int host_block_available(void);
void host_block_shutdown(void);
void host_block_bind(aar_api *api);

#endif
