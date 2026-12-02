#define _GNU_SOURCE
#include "hd_compositor.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <unistd.h>
#include <signal.h>
#include <time.h>
#include <poll.h>
#include <pthread.h>
#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <limits.h>
#include <linux/input-event-codes.h>
#include <stddef.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/stat.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#if defined(__ARM_NEON) || defined(__aarch64__)
#include <arm_neon.h>
#endif

#include <hilog/log.h>
#include <native_window/external_window.h>
#include <native_buffer/native_buffer.h>
#include <qos/qos.h>

#include "wayland-server.h"
#include "xdg-shell-server-protocol.h"
#include "viewporter-server-protocol.h"
#include "pointer-constraints-unstable-v1-server-protocol.h"
#include "relative-pointer-unstable-v1-server-protocol.h"
#include "keymap_xkb.h"

#undef LOG_DOMAIN
#undef LOG_TAG
#define LOG_DOMAIN 0x0000
#define LOG_TAG "HD_COMP"
#define LOGI(...) OH_LOG_INFO(LOG_APP, __VA_ARGS__)
#define LOGW(...) OH_LOG_WARN(LOG_APP, __VA_ARGS__)
#define LOGE(...) OH_LOG_ERROR(LOG_APP, __VA_ARGS__)

struct hd_server {
    struct wl_display *display;
    struct wl_event_loop *loop;
    pthread_t thread;
    pthread_t tcp_thread;
    pthread_t present_thread;
    atomic_bool running;
    bool tcp_started;
    bool present_started;

    int abs_fd;
    int tcp_listen_fd;
    int tcp_client_fd;
    struct wl_event_source *abs_source;
    struct wl_event_source *input_source;
    struct wl_event_source *resize_timer;
    struct wl_event_source *bg_frame_timer;
    bool bg_frame_timer_armed;
    int input_read_fd;
    int input_write_fd;
    int keymap_fd;

    pthread_mutex_t window_mutex;
    pthread_mutex_t input_mutex;
    OHNativeWindow *window;
    int buf_w;
    int buf_h;

    atomic_uint frame_count;
    atomic_int last_width;
    atomic_int last_height;
    atomic_int stat_viewport_w;
    atomic_int stat_viewport_h;
    atomic_int stat_target_w;
    atomic_int stat_target_h;
    atomic_int client_count;
    atomic_bool input_debug;
    char socket_path[256];
    char abstract_name[64];
    struct wl_list pointers;
    struct wl_list keyboards;
    struct wl_list toplevels;
    struct wl_list outputs;
    struct wl_list surfaces;
    struct wl_resource *input_surface;
    bool pointer_entered;
    wl_fixed_t pointer_x;
    wl_fixed_t pointer_y;
    bool keys[KEY_CNT];
    uint32_t locked_modifiers;
    int viewport_w;
    int viewport_h;
    int target_w;
    int target_h;
    int pending_target_w;
    int pending_target_h;
    int surface_w;
    int surface_h;
    bool has_viewport_configure;
};

struct hd_surface {
    struct wl_resource *resource;
    struct wl_resource *pending_buffer;
    struct wl_resource *current_buffer;
    struct wl_list frame_callbacks;
    struct wl_list link;
    struct hd_xdg_surface *xdg_surface;
    struct wl_resource *parent_surface;
    struct wl_resource *subsurface_res;
};

struct hd_frame_cb {
    struct wl_resource *resource;
    struct wl_list link;
};

struct hd_pointer_motion {
    bool valid;
    wl_fixed_t x;
    wl_fixed_t y;
};

struct hd_xdg_surface {
    struct wl_resource *resource;
    struct hd_surface *surface;
    struct hd_xdg_toplevel *toplevel;
    int configured;
};

struct hd_xdg_toplevel {
    struct wl_resource *resource;
    struct hd_xdg_surface *xdg_surface;
    struct wl_list link;
    char *title;
    char *app_id;
};

static struct hd_server g_server = {
    .display = NULL,
    .loop = NULL,
    .running = false,
    .abs_fd = -1,
    .tcp_listen_fd = -1,
    .tcp_client_fd = -1,
    .abs_source = NULL,
    .resize_timer = NULL,
    .bg_frame_timer = NULL,
    .bg_frame_timer_armed = false,
    .input_read_fd = -1,
    .input_write_fd = -1,
    .keymap_fd = -1,
    .window_mutex = PTHREAD_MUTEX_INITIALIZER,
    .input_mutex = PTHREAD_MUTEX_INITIALIZER,
    .window = NULL,
    .buf_w = 0,
    .buf_h = 0,
    .frame_count = 0,
    .last_width = 0,
    .last_height = 0,
    .stat_viewport_w = 0,
    .stat_viewport_h = 0,
    .stat_target_w = 0,
    .stat_target_h = 0,
    .client_count = 0,
    .input_debug = false,
};

static void seat_set_surface(struct wl_resource *surface);

static pthread_mutex_t capture_mutex = PTHREAD_MUTEX_INITIALIZER;
static char capture_path[PATH_MAX];
static time_t last_capture;
static time_t capture_until;

/* Cache mmap() of OHNativeWindowBuffer DMA-BUFs across BufferQueue rotations
 * (protected by g_server.window_mutex) so we do not fault & munmap 8 MiB per frame. */
#define HD_NW_MMAP_CACHE_SIZE 8
struct hd_nw_mmap_slot {
    OHNativeWindowBuffer *buf;
    int fd;
    size_t size;
    void *ptr;
};
static struct hd_nw_mmap_slot g_nw_mmap_cache[HD_NW_MMAP_CACHE_SIZE];

static void nw_mmap_cache_clear_locked(void) {
    for (int i = 0; i < HD_NW_MMAP_CACHE_SIZE; ++i) {
        if (g_nw_mmap_cache[i].ptr) {
            munmap(g_nw_mmap_cache[i].ptr, g_nw_mmap_cache[i].size);
            g_nw_mmap_cache[i].ptr = NULL;
        }
        g_nw_mmap_cache[i].buf = NULL;
        g_nw_mmap_cache[i].fd = -1;
        g_nw_mmap_cache[i].size = 0;
    }
}

static void *nw_mmap_cache_get_locked(OHNativeWindowBuffer *buf, int fd, size_t size, bool *out_temp) {
    *out_temp = false;
    if (fd < 0 || size == 0) return NULL;
    int empty = -1;
    for (int i = 0; i < HD_NW_MMAP_CACHE_SIZE; ++i) {
        if (g_nw_mmap_cache[i].buf == buf && g_nw_mmap_cache[i].fd == fd && g_nw_mmap_cache[i].size == size &&
            g_nw_mmap_cache[i].ptr) {
            return g_nw_mmap_cache[i].ptr;
        }
        if (g_nw_mmap_cache[i].buf == buf && g_nw_mmap_cache[i].ptr) {
            munmap(g_nw_mmap_cache[i].ptr, g_nw_mmap_cache[i].size);
            g_nw_mmap_cache[i].ptr = NULL;
            g_nw_mmap_cache[i].buf = NULL;
            g_nw_mmap_cache[i].fd = -1;
            g_nw_mmap_cache[i].size = 0;
        }
        if (empty < 0 && !g_nw_mmap_cache[i].ptr) empty = i;
    }
    void *ptr = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (ptr == MAP_FAILED) return NULL;
    if (empty >= 0) {
        g_nw_mmap_cache[empty].buf = buf;
        g_nw_mmap_cache[empty].fd = fd;
        g_nw_mmap_cache[empty].size = size;
        g_nw_mmap_cache[empty].ptr = ptr;
    } else {
        *out_temp = true;
    }
    return ptr;
}

int hd_compositor_capture_ppm(const char *path) {
    if (!path || strlen(path) + sizeof(".XXXXXX") >= sizeof(capture_path)) return -EINVAL;
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) < 0) return -errno;
    pthread_mutex_lock(&capture_mutex);
    snprintf(capture_path, sizeof(capture_path), "%s", path);
    last_capture = 0;
    capture_until = now.tv_sec + 30;
    pthread_mutex_unlock(&capture_mutex);
    return 0;
}

static void capture_ppm(const uint8_t *pixels, int width, int height, int stride) {
    if (width < 1 || width > 8192 || height < 1 || height > 8192 || stride < width * 4) return;
    char path[PATH_MAX];
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) < 0) return;
    pthread_mutex_lock(&capture_mutex);
    if (now.tv_sec >= capture_until || now.tv_sec == last_capture) {
        pthread_mutex_unlock(&capture_mutex);
        return;
    }
    memcpy(path, capture_path, sizeof(path));
    last_capture = now.tv_sec;
    pthread_mutex_unlock(&capture_mutex);

    char temp[PATH_MAX];
    snprintf(temp, sizeof(temp), "%s.XXXXXX", path);
    int fd = mkstemp(temp);
    if (fd < 0) return;
    FILE *file = fdopen(fd, "wb");
    if (!file) {
        close(fd);
        unlink(temp);
        return;
    }
    uint8_t *row = malloc((size_t)width * 3);
    bool ok = row && fprintf(file, "P6\n%d %d\n255\n", width, height) > 0;
    for (int y = 0; y < height && ok; ++y) {
        const uint8_t *src = pixels + (size_t)y * stride;
        for (int x = 0; x < width; ++x) {
            row[x * 3] = src[x * 4 + 2];
            row[x * 3 + 1] = src[x * 4 + 1];
            row[x * 3 + 2] = src[x * 4];
        }
        ok = fwrite(row, 3, width, file) == (size_t)width;
    }
    free(row);
    if (fclose(file) != 0) ok = false;
    if (!ok || rename(temp, path) < 0) unlink(temp);
}

/* === Bounds-safe ARM64 NEON XRGB8888 -> RGBA8888 blit === */
static void blit_xrgb_to_rgba_safe(const uint8_t *src, uint32_t src_w, uint32_t src_h, uint32_t src_stride, size_t src_bytes,
                                   uint8_t *dst, int dst_w, int dst_h, int dst_stride, size_t dst_bytes) {
    if (!src || !dst || dst_w <= 0 || dst_h <= 0 || dst_stride <= 0 || src_stride == 0) return;
    uint32_t copy_w = src_w;
    if ((uint32_t)dst_w < copy_w) copy_w = (uint32_t)dst_w;
    if ((uint32_t)(dst_stride / 4) < copy_w) copy_w = (uint32_t)(dst_stride / 4);
    if (src_stride / 4 < copy_w) copy_w = src_stride / 4;

    uint32_t copy_h = src_h;
    if ((uint32_t)dst_h < copy_h) copy_h = (uint32_t)dst_h;
    uint32_t max_dst_rows = (uint32_t)(dst_bytes / (size_t)dst_stride);
    if (max_dst_rows < copy_h) copy_h = max_dst_rows;
    uint32_t max_src_rows = (uint32_t)(src_bytes / (size_t)src_stride);
    if (max_src_rows < copy_h) copy_h = max_src_rows;

#if defined(__ARM_NEON) || defined(__aarch64__)
    static const uint8_t kShufBytes[16] = {
        2, 1, 0, 3,  6, 5, 4, 7,  10, 9, 8, 11,  14, 13, 12, 15
    };
    const uint8x16_t shuf = vld1q_u8(kShufBytes);
    const uint8x16_t alpha_mask = vreinterpretq_u8_u32(vdupq_n_u32(0xFF000000u));
#endif
    for (uint32_t y = 0; y < copy_h; y++) {
        const uint8_t *srow = src + (size_t)y * (size_t)src_stride;
        uint8_t *drow = dst + (size_t)y * (size_t)dst_stride;
        uint32_t x = 0;
#if defined(__ARM_NEON) || defined(__aarch64__)
        for (; x + 16 <= copy_w; x += 16) {
            const uint8_t *sp = srow + (size_t)x * 4;
            uint8_t *dp = drow + (size_t)x * 4;
            __builtin_prefetch(sp + 256, 0, 0);
            uint8x16_t v0 = vorrq_u8(vqtbl1q_u8(vld1q_u8(sp),      shuf), alpha_mask);
            uint8x16_t v1 = vorrq_u8(vqtbl1q_u8(vld1q_u8(sp + 16), shuf), alpha_mask);
            uint8x16_t v2 = vorrq_u8(vqtbl1q_u8(vld1q_u8(sp + 32), shuf), alpha_mask);
            uint8x16_t v3 = vorrq_u8(vqtbl1q_u8(vld1q_u8(sp + 48), shuf), alpha_mask);
            vst1q_u8(dp,      v0);
            vst1q_u8(dp + 16, v1);
            vst1q_u8(dp + 32, v2);
            vst1q_u8(dp + 48, v3);
        }
#endif
        const uint32_t *s32 = (const uint32_t *)srow;
        uint32_t *d32 = (uint32_t *)drow;
        for (; x < copy_w; x++) {
            uint32_t px = s32[x];
            uint8_t b = px & 0xFF;
            uint8_t g = (px >> 8) & 0xFF;
            uint8_t r = (px >> 16) & 0xFF;
            d32[x] = (0xFFu << 24) | ((uint32_t)b << 16) | ((uint32_t)g << 8) | (uint32_t)r;
        }
    }
}

/* === wl_surface callbacks === */
static void surface_destroy(struct wl_client *client, struct wl_resource *resource) {
    (void)client;
    wl_resource_destroy(resource);
}

static void surface_attach(struct wl_client *client, struct wl_resource *resource,
                           struct wl_resource *buffer, int32_t x, int32_t y) {
    (void)client; (void)x; (void)y;
    struct hd_surface *surface = wl_resource_get_user_data(resource);
    if (surface) {
        surface->pending_buffer = buffer;
    }
}

static void surface_damage(struct wl_client *client, struct wl_resource *resource,
                           int32_t x, int32_t y, int32_t width, int32_t height) {
    (void)client; (void)resource; (void)x; (void)y; (void)width; (void)height;
}

static void frame_callback_destroy(struct wl_resource *resource) {
    struct hd_frame_cb *callback = wl_resource_get_user_data(resource);
    wl_list_remove(&callback->link);
    free(callback);
}

static void surface_frame(struct wl_client *client, struct wl_resource *resource, uint32_t callback_id) {
    struct hd_surface *surface = wl_resource_get_user_data(resource);
    if (!surface) return;
    struct hd_frame_cb *cb = calloc(1, sizeof(*cb));
    if (!cb) return;
    cb->resource = wl_resource_create(client, &wl_callback_interface, 1, callback_id);
    if (!cb->resource) {
        free(cb);
        wl_client_post_no_memory(client);
        return;
    }
    wl_list_insert(&surface->frame_callbacks, &cb->link);
    wl_resource_set_implementation(cb->resource, NULL, cb, frame_callback_destroy);
}

static void surface_set_opaque_region(struct wl_client *client, struct wl_resource *resource, struct wl_resource *region) {
    (void)client; (void)resource; (void)region;
}

static void surface_set_input_region(struct wl_client *client, struct wl_resource *resource, struct wl_resource *region) {
    (void)client; (void)resource; (void)region;
}

static uint64_t now_us(void);
static void raise_thread_qos(const char *name);
static void wait_and_close_fence(int fence_fd);

static void present_surface(const uint8_t *pixels, int width, int height, int stride, uint32_t format) {
    static uint64_t wl_stat_t0 = 0;
    static uint32_t wl_stat_frames = 0;
    static uint64_t wl_stat_req = 0, wl_stat_blit = 0, wl_stat_flush = 0;

    g_server.frame_count++;
    g_server.surface_w = width;
    g_server.surface_h = height;
    g_server.last_width = width;
    g_server.last_height = height;

    if (g_server.frame_count <= 5 || g_server.frame_count % 60 == 0) {
        LOGI("Frame #%{public}u: %{public}dx%{public}d stride=%{public}d fmt=0x%{public}08x",
             g_server.frame_count, width, height, stride, format);
    }

    uint64_t t0 = now_us();
    uint64_t t1 = t0, t2 = t0, t3 = t0;
    bool presented = false;

    pthread_mutex_lock(&g_server.window_mutex);
    OHNativeWindow *win = g_server.window;
    if (win) {
        if (g_server.buf_w != width || g_server.buf_h != height) {
            nw_mmap_cache_clear_locked();
            OH_NativeWindow_NativeWindowHandleOpt(win, SET_BUFFER_GEOMETRY, width, height);
            OH_NativeWindow_NativeWindowHandleOpt(win, SET_FORMAT, NATIVEBUFFER_PIXEL_FMT_RGBA_8888);
            OH_NativeWindow_NativeWindowHandleOpt(win, SET_TIMEOUT, 50);
            int32_t sm_rc = OH_NativeWindow_NativeWindowSetScalingModeV2(win, OH_SCALING_MODE_SCALE_FIT_V2);
            g_server.buf_w = width;
            g_server.buf_h = height;
            LOGI("NativeWindow buffer geometry set to %{public}dx%{public}d (scale_fit rc=%{public}d)",
                 width, height, sm_rc);
        }

        OHNativeWindowBuffer *nw_buf = NULL;
        int fenceFd = -1;
        int32_t rc = OH_NativeWindow_NativeWindowRequestBuffer(win, &nw_buf, &fenceFd);
        if (rc == 0 && nw_buf) {
            wait_and_close_fence(fenceFd);
            BufferHandle *h = OH_NativeWindow_GetBufferHandleFromNative(nw_buf);
            if (h && (h->width != width || h->height != height)) {
                LOGW("present_wl: buffer geometry mismatch (got %{public}dx%{public}d, want %{public}dx%{public}d), re-requesting",
                     h->width, h->height, width, height);
                nw_mmap_cache_clear_locked();
                OH_NativeWindow_NativeWindowAbortBuffer(win, nw_buf);
                OH_NativeWindow_NativeWindowHandleOpt(win, SET_BUFFER_GEOMETRY, width, height);
                OH_NativeWindow_NativeWindowSetScalingModeV2(win, OH_SCALING_MODE_SCALE_FIT_V2);
                nw_buf = NULL;
                fenceFd = -1;
                rc = OH_NativeWindow_NativeWindowRequestBuffer(win, &nw_buf, &fenceFd);
                if (rc == 0 && nw_buf) {
                    wait_and_close_fence(fenceFd);
                    h = OH_NativeWindow_GetBufferHandleFromNative(nw_buf);
                } else {
                    if (fenceFd >= 0) close(fenceFd);
                    h = NULL;
                }
            }
            t1 = now_us();
            if (nw_buf && h) {
                void *dst = h->virAddr;
                bool temp_mapped = false;
                size_t bytes = (h->size > 0) ? (size_t)h->size : (size_t)h->stride * h->height;
                if (g_server.frame_count <= 5) {
                    LOGI("present_wl buf: nw=%{public}p vir=%{public}p fd=%{public}d stride=%{public}d size=%{public}zu",
                         nw_buf, h->virAddr, h->fd, h->stride, bytes);
                }
                if (!dst && h->fd >= 0) {
                    dst = nw_mmap_cache_get_locked(nw_buf, h->fd, bytes, &temp_mapped);
                }
                if (dst && dst != MAP_FAILED) {
                    blit_xrgb_to_rgba_safe(pixels, (uint32_t)width, (uint32_t)height, (uint32_t)stride,
                                           (size_t)height * (size_t)stride,
                                           (uint8_t *)dst, h->width, h->height, h->stride, bytes);
                    if (temp_mapped) {
                        munmap(dst, bytes);
                    }
                }
            }
            t2 = now_us();
            if (nw_buf) {
                Region region = { .rects = NULL, .rectNumber = 0 };
                int32_t flushed = OH_NativeWindow_NativeWindowFlushBuffer(win, nw_buf, -1, region);
                t3 = now_us();
                presented = (flushed == 0);
                if (g_server.frame_count <= 5 || g_server.frame_count % 60 == 0) {
                    LOGI("XComponent flush frame=%{public}u rc=%{public}d", g_server.frame_count, flushed);
                }
            }
        } else {
            if (fenceFd >= 0) close(fenceFd);
        }
    }
    pthread_mutex_unlock(&g_server.window_mutex);
    if (presented) {
        if (wl_stat_t0 == 0) wl_stat_t0 = t0;
        wl_stat_frames++;
        wl_stat_req += (t1 - t0);
        wl_stat_blit += (t2 - t1);
        wl_stat_flush += (t3 - t2);
        if (t3 - wl_stat_t0 >= 2000000ull) {
            LOGI("present_wl: %{public}.1f fps (%{public}u frames) req=%{public}lluus blit=%{public}lluus flush=%{public}lluus",
                 (double)wl_stat_frames * 1e6 / (double)(t3 - wl_stat_t0),
                 wl_stat_frames,
                 (unsigned long long)(wl_stat_req / wl_stat_frames),
                 (unsigned long long)(wl_stat_blit / wl_stat_frames),
                 (unsigned long long)(wl_stat_flush / wl_stat_frames));
            wl_stat_t0 = t3;
            wl_stat_frames = 0;
            wl_stat_req = wl_stat_blit = wl_stat_flush = 0;
        }
    }
    if (format == WL_SHM_FORMAT_XRGB8888 || format == WL_SHM_FORMAT_ARGB8888) {
        capture_ppm(pixels, width, height, stride);
    }
}

static void flush_surface_frame_callbacks(struct hd_surface *surface, uint32_t ts_ms) {
    struct hd_frame_cb *cb, *tmp;
    wl_list_for_each_safe(cb, tmp, &surface->frame_callbacks, link) {
        wl_callback_send_done(cb->resource, ts_ms);
        wl_resource_destroy(cb->resource);
    }
}

static void flush_focused_frame_callbacks(struct wl_resource *focus_res) {
    if (!focus_res) return;
    uint32_t ts_ms = (uint32_t)(now_us() / 1000ull);
    struct hd_surface *s;
    wl_list_for_each(s, &g_server.surfaces, link) {
        struct wl_resource *owner = s->parent_surface ? s->parent_surface : s->resource;
        if (owner == focus_res && !wl_list_empty(&s->frame_callbacks)) {
            flush_surface_frame_callbacks(s, ts_ms);
        }
    }
}

static int bg_frame_timer_cb(void *data) {
    (void)data;
    g_server.bg_frame_timer_armed = false;
    uint32_t ts_ms = (uint32_t)(now_us() / 1000ull);
    struct hd_surface *s;
    wl_list_for_each(s, &g_server.surfaces, link) {
        if (!wl_list_empty(&s->frame_callbacks)) {
            flush_surface_frame_callbacks(s, ts_ms);
        }
    }
    return 0;
}

static void surface_commit(struct wl_client *client, struct wl_resource *resource) {
    (void)client;
    struct hd_surface *surface = wl_resource_get_user_data(resource);
    if (!surface) return;

    if (surface->pending_buffer) {
        surface->current_buffer = surface->pending_buffer;
        surface->pending_buffer = NULL;

        struct wl_shm_buffer *shm = wl_shm_buffer_get(surface->current_buffer);
        if (shm) {
            int width = wl_shm_buffer_get_width(shm);
            int height = wl_shm_buffer_get_height(shm);
            int stride = wl_shm_buffer_get_stride(shm);
            uint32_t format = wl_shm_buffer_get_format(shm);
            const uint8_t *pixels = wl_shm_buffer_get_data(shm);

            wl_shm_buffer_begin_access(shm);

            struct wl_resource *owner = surface->parent_surface ? surface->parent_surface : resource;
            if (!g_server.input_surface && !surface->parent_surface &&
                surface->xdg_surface && surface->xdg_surface->toplevel) {
                seat_set_surface(resource);
            }
            bool is_focused = (g_server.input_surface == owner);
            if (is_focused) {
                present_surface(pixels, width, height, stride, format);
            }
            wl_shm_buffer_end_access(shm);
            wl_buffer_send_release(surface->current_buffer);

            // Fire frame callbacks immediately for the focused window (and its
            // subsurfaces), but throttle hidden background windows (e.g. Steam
            // Big Picture while a game is fullscreen) to 2 Hz so Chromium/Xwayland
            // stops burning CPU and Venus GPU cycles behind the game.
            if (is_focused) {
                flush_surface_frame_callbacks(surface, (uint32_t)(now_us() / 1000ull));
            } else if (!wl_list_empty(&surface->frame_callbacks) &&
                       g_server.bg_frame_timer && !g_server.bg_frame_timer_armed) {
                wl_event_source_timer_update(g_server.bg_frame_timer, 500);
                g_server.bg_frame_timer_armed = true;
            }
        }
    }
}

static void surface_set_buffer_transform(struct wl_client *client, struct wl_resource *resource, int32_t transform) {
    (void)client; (void)resource; (void)transform;
}

static void surface_set_buffer_scale(struct wl_client *client, struct wl_resource *resource, int32_t scale) {
    (void)client; (void)resource; (void)scale;
}

static void surface_damage_buffer(struct wl_client *client, struct wl_resource *resource,
                                  int32_t x, int32_t y, int32_t width, int32_t height) {
    (void)client; (void)resource; (void)x; (void)y; (void)width; (void)height;
}

static const struct wl_surface_interface surface_implementation = {
    .destroy = surface_destroy,
    .attach = surface_attach,
    .damage = surface_damage,
    .frame = surface_frame,
    .set_opaque_region = surface_set_opaque_region,
    .set_input_region = surface_set_input_region,
    .commit = surface_commit,
    .set_buffer_transform = surface_set_buffer_transform,
    .set_buffer_scale = surface_set_buffer_scale,
    .damage_buffer = surface_damage_buffer,
};

static void focus_top_toplevel(void) {
    struct hd_xdg_toplevel *tl;
    wl_list_for_each(tl, &g_server.toplevels, link) {
        if (tl->xdg_surface && tl->xdg_surface->surface && tl->xdg_surface->surface->resource) {
            seat_set_surface(tl->xdg_surface->surface->resource);
            return;
        }
    }
    g_server.input_surface = NULL;
    g_server.pointer_entered = false;
}

static void surface_resource_destroy(struct wl_resource *resource) {
    struct hd_surface *surface = wl_resource_get_user_data(resource);
    if (surface) {
        bool was_focused = (g_server.input_surface == resource);
        if (was_focused) {
            g_server.input_surface = NULL;
            g_server.pointer_entered = false;
        }
        if (surface->xdg_surface) surface->xdg_surface->surface = NULL;
        if (surface->subsurface_res) wl_resource_set_user_data(surface->subsurface_res, NULL);
        struct hd_frame_cb *cb, *tmp;
        wl_list_for_each_safe(cb, tmp, &surface->frame_callbacks, link) {
            wl_resource_destroy(cb->resource);
        }
        wl_list_remove(&surface->link);
        free(surface);
        if (was_focused) focus_top_toplevel();
    }
}

/* === wl_compositor callbacks === */
static void compositor_create_surface(struct wl_client *client, struct wl_resource *resource, uint32_t id) {
    (void)resource;
    struct hd_surface *surface = calloc(1, sizeof(*surface));
    if (!surface) {
        wl_client_post_no_memory(client);
        return;
    }
    wl_list_init(&surface->frame_callbacks);
    wl_list_insert(&g_server.surfaces, &surface->link);
    surface->resource = wl_resource_create(client, &wl_surface_interface, 4, id);
    wl_resource_set_implementation(surface->resource, &surface_implementation, surface, surface_resource_destroy);
}

static void destroy_resource(struct wl_client *client, struct wl_resource *resource) {
    (void)client;
    wl_resource_destroy(resource);
}

static const struct wl_region_interface region_implementation = {
    .destroy = destroy_resource,
    .add = surface_damage,
    .subtract = surface_damage,
};

static void compositor_create_region(struct wl_client *client, struct wl_resource *resource, uint32_t id) {
    (void)resource;
    struct wl_resource *res = wl_resource_create(client, &wl_region_interface, 1, id);
    if (!res) {
        wl_client_post_no_memory(client);
        return;
    }
    // The renderer copies the whole surface. Xwayland still uses region
    // requests for opaque/input hints and must be able to destroy them.
    wl_resource_set_implementation(res, &region_implementation, NULL, NULL);
}

static const struct wl_compositor_interface compositor_implementation = {
    .create_surface = compositor_create_surface,
    .create_region = compositor_create_region,
};

static void compositor_bind(struct wl_client *client, void *data, uint32_t version, uint32_t id) {
    (void)data;
    struct wl_resource *resource = wl_resource_create(client, &wl_compositor_interface, version < 4 ? version : 4, id);
    wl_resource_set_implementation(resource, &compositor_implementation, NULL, NULL);
}

/* === wl_subcompositor callbacks === */
static void subsurface_destroy(struct wl_client *client, struct wl_resource *resource) {
    (void)client;
    wl_resource_destroy(resource);
}
static void subsurface_set_position(struct wl_client *client, struct wl_resource *resource, int32_t x, int32_t y) {
    (void)client; (void)resource; (void)x; (void)y;
}
static void subsurface_place_above(struct wl_client *client, struct wl_resource *resource, struct wl_resource *sibling) {
    (void)client; (void)resource; (void)sibling;
}
static void subsurface_place_below(struct wl_client *client, struct wl_resource *resource, struct wl_resource *sibling) {
    (void)client; (void)resource; (void)sibling;
}
static void subsurface_set_sync(struct wl_client *client, struct wl_resource *resource) {
    (void)client; (void)resource;
}
static void subsurface_set_desync(struct wl_client *client, struct wl_resource *resource) {
    (void)client; (void)resource;
}
static void subsurface_resource_destroy(struct wl_resource *resource) {
    struct hd_surface *child = wl_resource_get_user_data(resource);
    if (child) {
        child->parent_surface = NULL;
        child->subsurface_res = NULL;
    }
}
static const struct wl_subsurface_interface subsurface_implementation = {
    .destroy = subsurface_destroy,
    .set_position = subsurface_set_position,
    .place_above = subsurface_place_above,
    .place_below = subsurface_place_below,
    .set_sync = subsurface_set_sync,
    .set_desync = subsurface_set_desync,
};

static void subcompositor_destroy(struct wl_client *client, struct wl_resource *resource) {
    (void)client;
    wl_resource_destroy(resource);
}

static void subcompositor_get_subsurface(struct wl_client *client, struct wl_resource *resource,
                                         uint32_t id, struct wl_resource *surface, struct wl_resource *parent) {
    (void)resource;
    struct wl_resource *res = wl_resource_create(client, &wl_subsurface_interface, 1, id);
    if (!res) {
        wl_client_post_no_memory(client);
        return;
    }
    struct hd_surface *child = surface ? wl_resource_get_user_data(surface) : NULL;
    if (child) {
        child->parent_surface = parent;
        child->subsurface_res = res;
    }
    wl_resource_set_implementation(res, &subsurface_implementation, child, subsurface_resource_destroy);
}

static const struct wl_subcompositor_interface subcompositor_implementation = {
    .destroy = subcompositor_destroy,
    .get_subsurface = subcompositor_get_subsurface,
};

static void subcompositor_bind(struct wl_client *client, void *data, uint32_t version, uint32_t id) {
    (void)data;
    struct wl_resource *resource = wl_resource_create(client, &wl_subcompositor_interface, version < 1 ? version : 1, id);
    wl_resource_set_implementation(resource, &subcompositor_implementation, NULL, NULL);
}

/* === xdg_wm_base callbacks === */
static void xdg_positioner_destroy(struct wl_client *c, struct wl_resource *r) { (void)c; wl_resource_destroy(r); }
static void xdg_positioner_set_size(struct wl_client *c, struct wl_resource *r, int32_t w, int32_t h) { (void)c; (void)r; (void)w; (void)h; }
static void xdg_positioner_set_anchor_rect(struct wl_client *c, struct wl_resource *r, int32_t x, int32_t y, int32_t w, int32_t h) { (void)c; (void)r; (void)x; (void)y; (void)w; (void)h; }
static void xdg_positioner_set_anchor(struct wl_client *c, struct wl_resource *r, uint32_t a) { (void)c; (void)r; (void)a; }
static void xdg_positioner_set_gravity(struct wl_client *c, struct wl_resource *r, uint32_t g) { (void)c; (void)r; (void)g; }
static void xdg_positioner_set_constraint_adjustment(struct wl_client *c, struct wl_resource *r, uint32_t a) { (void)c; (void)r; (void)a; }
static void xdg_positioner_set_offset(struct wl_client *c, struct wl_resource *r, int32_t x, int32_t y) { (void)c; (void)r; (void)x; (void)y; }
static void xdg_positioner_set_reactive(struct wl_client *c, struct wl_resource *r) { (void)c; (void)r; }
static void xdg_positioner_set_parent_size(struct wl_client *c, struct wl_resource *r, int32_t w, int32_t h) { (void)c; (void)r; (void)w; (void)h; }
static void xdg_positioner_set_parent_configure(struct wl_client *c, struct wl_resource *r, uint32_t s) { (void)c; (void)r; (void)s; }
static const struct xdg_positioner_interface xdg_positioner_implementation = {
    .destroy = xdg_positioner_destroy,
    .set_size = xdg_positioner_set_size,
    .set_anchor_rect = xdg_positioner_set_anchor_rect,
    .set_anchor = xdg_positioner_set_anchor,
    .set_gravity = xdg_positioner_set_gravity,
    .set_constraint_adjustment = xdg_positioner_set_constraint_adjustment,
    .set_offset = xdg_positioner_set_offset,
    .set_reactive = xdg_positioner_set_reactive,
    .set_parent_size = xdg_positioner_set_parent_size,
    .set_parent_configure = xdg_positioner_set_parent_configure,
};

static void xdg_popup_destroy(struct wl_client *c, struct wl_resource *r) { (void)c; wl_resource_destroy(r); }
static void xdg_popup_grab(struct wl_client *c, struct wl_resource *r, struct wl_resource *seat, uint32_t s) { (void)c; (void)r; (void)seat; (void)s; }
static void xdg_popup_reposition(struct wl_client *c, struct wl_resource *r, struct wl_resource *p, uint32_t t) { (void)c; (void)r; (void)p; (void)t; }
static const struct xdg_popup_interface xdg_popup_implementation = {
    .destroy = xdg_popup_destroy,
    .grab = xdg_popup_grab,
    .reposition = xdg_popup_reposition,
};

static void xdg_wm_base_destroy(struct wl_client *client, struct wl_resource *resource) {
    (void)client;
    wl_resource_destroy(resource);
}

static void xdg_wm_base_create_positioner(struct wl_client *client, struct wl_resource *resource, uint32_t id) {
    (void)resource;
    struct wl_resource *res = wl_resource_create(client, &xdg_positioner_interface, 1, id);
    if (!res) {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(res, &xdg_positioner_implementation, NULL, NULL);
}

static void xdg_toplevel_destroy(struct wl_client *client, struct wl_resource *resource) {
    (void)client;
    wl_resource_destroy(resource);
}

static void xdg_toplevel_set_parent(struct wl_client *client, struct wl_resource *resource, struct wl_resource *parent) {
    (void)client; (void)resource; (void)parent;
}

static void xdg_toplevel_set_title(struct wl_client *client, struct wl_resource *resource, const char *title) {
    (void)client;
    struct hd_xdg_toplevel *toplevel = wl_resource_get_user_data(resource);
    if (toplevel) {
        free(toplevel->title);
        toplevel->title = strdup(title ? title : "");
        LOGI("xdg_toplevel title: '%{public}s'", toplevel->title);
    }
}

static void xdg_toplevel_set_app_id(struct wl_client *client, struct wl_resource *resource, const char *app_id) {
    (void)client;
    struct hd_xdg_toplevel *toplevel = wl_resource_get_user_data(resource);
    if (toplevel) {
        free(toplevel->app_id);
        toplevel->app_id = strdup(app_id ? app_id : "");
        LOGI("xdg_toplevel app_id: '%{public}s'", toplevel->app_id);
    }
}

static void xdg_toplevel_show_window_menu(struct wl_client *client, struct wl_resource *resource,
                                          struct wl_resource *seat, uint32_t serial, int32_t x, int32_t y) {
    (void)client; (void)resource; (void)seat; (void)serial; (void)x; (void)y;
}

static void xdg_toplevel_move(struct wl_client *client, struct wl_resource *resource,
                              struct wl_resource *seat, uint32_t serial) {
    (void)client; (void)resource; (void)seat; (void)serial;
}

static void xdg_toplevel_resize(struct wl_client *client, struct wl_resource *resource,
                                struct wl_resource *seat, uint32_t serial, uint32_t edges) {
    (void)client; (void)resource; (void)seat; (void)serial; (void)edges;
}

static void xdg_toplevel_set_max_size(struct wl_client *client, struct wl_resource *resource, int32_t width, int32_t height) {
    (void)client; (void)resource; (void)width; (void)height;
}

static void xdg_toplevel_set_min_size(struct wl_client *client, struct wl_resource *resource, int32_t width, int32_t height) {
    (void)client; (void)resource; (void)width; (void)height;
}

static void xdg_toplevel_set_maximized(struct wl_client *client, struct wl_resource *resource) {
    (void)client; (void)resource;
}

static void xdg_toplevel_unset_maximized(struct wl_client *client, struct wl_resource *resource) {
    (void)client; (void)resource;
}

static void xdg_toplevel_set_fullscreen(struct wl_client *client, struct wl_resource *resource, struct wl_resource *output) {
    (void)client; (void)resource; (void)output;
}

static void xdg_toplevel_unset_fullscreen(struct wl_client *client, struct wl_resource *resource) {
    (void)client; (void)resource;
}

static void xdg_toplevel_set_minimized(struct wl_client *client, struct wl_resource *resource) {
    (void)client; (void)resource;
}

static const struct xdg_toplevel_interface xdg_toplevel_implementation = {
    .destroy = xdg_toplevel_destroy,
    .set_parent = xdg_toplevel_set_parent,
    .set_title = xdg_toplevel_set_title,
    .set_app_id = xdg_toplevel_set_app_id,
    .show_window_menu = xdg_toplevel_show_window_menu,
    .move = xdg_toplevel_move,
    .resize = xdg_toplevel_resize,
    .set_max_size = xdg_toplevel_set_max_size,
    .set_min_size = xdg_toplevel_set_min_size,
    .set_maximized = xdg_toplevel_set_maximized,
    .unset_maximized = xdg_toplevel_unset_maximized,
    .set_fullscreen = xdg_toplevel_set_fullscreen,
    .unset_fullscreen = xdg_toplevel_unset_fullscreen,
    .set_minimized = xdg_toplevel_set_minimized,
};

static void compute_render_size(int win_w, int win_h, int *out_w, int *out_h) {
    if (win_w <= 0 || win_h <= 0) {
        *out_w = 1920;
        *out_h = 1080;
        return;
    }
    int long_edge = (win_w >= win_h) ? win_w : win_h;
    double scale = (long_edge > HD_MAX_RENDER_LONG_EDGE)
                       ? ((double)HD_MAX_RENDER_LONG_EDGE / (double)long_edge)
                       : 1.0;
    int rw = (int)(win_w * scale + 0.5);
    int rh = (int)(win_h * scale + 0.5);
    rw &= ~1;
    rh &= ~1;
    if (rw < 320) rw = 320;
    if (rh < 200) rh = 200;
    *out_w = rw;
    *out_h = rh;
}

static void send_toplevel_configure(struct hd_xdg_toplevel *toplevel, int rw, int rh) {
    if (!toplevel || !toplevel->resource || !toplevel->xdg_surface || !toplevel->xdg_surface->resource) return;
    struct wl_array states;
    wl_array_init(&states);
    uint32_t *st = wl_array_add(&states, sizeof(*st));
    if (st) *st = XDG_TOPLEVEL_STATE_ACTIVATED;
    xdg_toplevel_send_configure(toplevel->resource, rw, rh, &states);
    wl_array_release(&states);
    xdg_surface_send_configure(toplevel->xdg_surface->resource, wl_display_next_serial(g_server.display));
}

static void apply_render_size(int rw, int rh) {
    if (rw <= 0 || rh <= 0) return;
    if (rw == g_server.target_w && rh == g_server.target_h && g_server.has_viewport_configure) {
        return;
    }
    g_server.target_w = rw;
    g_server.target_h = rh;
    g_server.stat_target_w = rw;
    g_server.stat_target_h = rh;
    g_server.has_viewport_configure = true;

    int out_count = 0;
    struct wl_resource *out_res;
    wl_resource_for_each(out_res, &g_server.outputs) {
        wl_output_send_mode(out_res, WL_OUTPUT_MODE_CURRENT | WL_OUTPUT_MODE_PREFERRED, rw, rh, 60000);
        if (wl_resource_get_version(out_res) >= 2) {
            wl_output_send_done(out_res);
        }
        out_count++;
    }

    int tl_count = 0;
    struct hd_xdg_toplevel *tl;
    wl_list_for_each(tl, &g_server.toplevels, link) {
        send_toplevel_configure(tl, rw, rh);
        tl_count++;
    }

    if (g_server.display) {
        wl_display_flush_clients(g_server.display);
    }
    LOGI("Viewport %{public}dx%{public}d -> render %{public}dx%{public}d (cap=%{public}d, toplevels=%{public}d, outputs=%{public}d)",
         g_server.viewport_w, g_server.viewport_h, rw, rh, HD_MAX_RENDER_LONG_EDGE, tl_count, out_count);
}

static int resize_timer_cb(void *data) {
    (void)data;
    if (g_server.pending_target_w > 0 && g_server.pending_target_h > 0) {
        apply_render_size(g_server.pending_target_w, g_server.pending_target_h);
    }
    return 0;
}

static void xdg_toplevel_resource_destroy(struct wl_resource *resource) {
    struct hd_xdg_toplevel *toplevel = wl_resource_get_user_data(resource);
    if (toplevel) {
        struct wl_resource *surf_res =
            (toplevel->xdg_surface && toplevel->xdg_surface->surface) ? toplevel->xdg_surface->surface->resource : NULL;
        bool was_focused = (surf_res && g_server.input_surface == surf_res);
        wl_list_remove(&toplevel->link);
        free(toplevel->title);
        free(toplevel->app_id);
        if (toplevel->xdg_surface) {
            toplevel->xdg_surface->toplevel = NULL;
        }
        free(toplevel);
        if (was_focused) focus_top_toplevel();
    }
}

static void xdg_surface_destroy(struct wl_client *client, struct wl_resource *resource) {
    (void)client;
    wl_resource_destroy(resource);
}

static void xdg_surface_get_toplevel(struct wl_client *client, struct wl_resource *resource, uint32_t id) {
    struct hd_xdg_surface *xdg_surface = wl_resource_get_user_data(resource);
    if (!xdg_surface) return;

    struct hd_xdg_toplevel *toplevel = calloc(1, sizeof(*toplevel));
    if (!toplevel) {
        wl_client_post_no_memory(client);
        return;
    }
    toplevel->xdg_surface = xdg_surface;
    xdg_surface->toplevel = toplevel;
    wl_list_insert(&g_server.toplevels, &toplevel->link);

    toplevel->resource = wl_resource_create(client, &xdg_toplevel_interface, 1, id);
    wl_resource_set_implementation(toplevel->resource, &xdg_toplevel_implementation, toplevel, xdg_toplevel_resource_destroy);

    int cw = g_server.target_w > 0 ? g_server.target_w : 0;
    int ch = g_server.target_h > 0 ? g_server.target_h : 0;
    LOGI("xdg_surface_get_toplevel: initial configure %{public}dx%{public}d", cw, ch);
    send_toplevel_configure(toplevel, cw, ch);
    if (xdg_surface->surface && xdg_surface->surface->resource) {
        seat_set_surface(xdg_surface->surface->resource);
    }
}

static void xdg_surface_get_popup(struct wl_client *client, struct wl_resource *resource,
                                  uint32_t id, struct wl_resource *parent, struct wl_resource *positioner) {
    (void)resource; (void)parent; (void)positioner;
    struct wl_resource *res = wl_resource_create(client, &xdg_popup_interface, 1, id);
    if (!res) {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(res, &xdg_popup_implementation, NULL, NULL);
}

static void xdg_surface_set_window_geometry(struct wl_client *client, struct wl_resource *resource,
                                            int32_t x, int32_t y, int32_t width, int32_t height) {
    (void)client; (void)resource; (void)x; (void)y; (void)width; (void)height;
}

static void xdg_surface_ack_configure(struct wl_client *client, struct wl_resource *resource, uint32_t serial) {
    (void)client; (void)serial;
    struct hd_xdg_surface *xdg_surface = wl_resource_get_user_data(resource);
    if (xdg_surface) {
        xdg_surface->configured = 1;
    }
}

static const struct xdg_surface_interface xdg_surface_implementation = {
    .destroy = xdg_surface_destroy,
    .get_toplevel = xdg_surface_get_toplevel,
    .get_popup = xdg_surface_get_popup,
    .set_window_geometry = xdg_surface_set_window_geometry,
    .ack_configure = xdg_surface_ack_configure,
};

static void xdg_surface_resource_destroy(struct wl_resource *resource) {
    struct hd_xdg_surface *xdg_surface = wl_resource_get_user_data(resource);
    if (xdg_surface) {
        if (xdg_surface->toplevel) xdg_surface->toplevel->xdg_surface = NULL;
        if (xdg_surface->surface) {
            xdg_surface->surface->xdg_surface = NULL;
        }
        free(xdg_surface);
    }
}

static void xdg_wm_base_get_xdg_surface(struct wl_client *client, struct wl_resource *resource,
                                        uint32_t id, struct wl_resource *surface_res) {
    (void)resource;
    struct hd_surface *surface = wl_resource_get_user_data(surface_res);
    if (!surface) return;

    struct hd_xdg_surface *xdg_surface = calloc(1, sizeof(*xdg_surface));
    if (!xdg_surface) {
        wl_client_post_no_memory(client);
        return;
    }
    xdg_surface->surface = surface;
    surface->xdg_surface = xdg_surface;

    xdg_surface->resource = wl_resource_create(client, &xdg_surface_interface, 1, id);
    wl_resource_set_implementation(xdg_surface->resource, &xdg_surface_implementation, xdg_surface, xdg_surface_resource_destroy);
}

static void xdg_wm_base_pong(struct wl_client *client, struct wl_resource *resource, uint32_t serial) {
    (void)client; (void)resource; (void)serial;
}

static const struct xdg_wm_base_interface xdg_wm_base_implementation = {
    .destroy = xdg_wm_base_destroy,
    .create_positioner = xdg_wm_base_create_positioner,
    .get_xdg_surface = xdg_wm_base_get_xdg_surface,
    .pong = xdg_wm_base_pong,
};

static void xdg_wm_base_bind(struct wl_client *client, void *data, uint32_t version, uint32_t id) {
    (void)data;
    struct wl_resource *resource = wl_resource_create(client, &xdg_wm_base_interface, version < 2 ? version : 2, id);
    wl_resource_set_implementation(resource, &xdg_wm_base_implementation, NULL, NULL);
}

/* === wl_seat callbacks === */
enum hd_input_type {
    HD_IN_POINTER_MOVE = 1,
    HD_IN_POINTER_BUTTON,
    HD_IN_POINTER_AXIS,
    HD_IN_KEY,
    HD_IN_POINTER_LEAVE,
    HD_IN_POINTER_MOVE_PX,
    HD_IN_VIEWPORT_RESIZE,
};

struct hd_input_event {
    uint32_t type;
    int32_t a;
    int32_t b;
    double fx;
    double fy;
    double raw_vp_x;
    double raw_vp_y;
    double area_vp_w;
    double area_vp_h;
};

static bool seat_owns_focus(struct wl_resource *resource) {
    return g_server.input_surface &&
           wl_resource_get_client(resource) == wl_resource_get_client(g_server.input_surface);
}

static void pointer_frame(struct wl_resource *pointer) {
    if (wl_resource_get_version(pointer) >= WL_POINTER_FRAME_SINCE_VERSION) {
        wl_pointer_send_frame(pointer);
    }
}

static uint32_t depressed_modifiers(void) {
    // Modifier indices from the bundled US XKB keymap.
    const bool *keys = g_server.keys;
    return ((keys[KEY_LEFTSHIFT] || keys[KEY_RIGHTSHIFT]) << 0) |
           ((keys[KEY_LEFTCTRL] || keys[KEY_RIGHTCTRL]) << 2) |
           ((keys[KEY_LEFTALT] || keys[KEY_RIGHTALT]) << 3) |
           ((keys[KEY_LEFTMETA] || keys[KEY_RIGHTMETA]) << 6);
}

static void keyboard_enter(struct wl_resource *keyboard, uint32_t serial) {
    uint32_t pressed[KEY_CNT];
    size_t count = 0;
    for (uint32_t key = 0; key < KEY_CNT; key++) {
        if (g_server.keys[key]) pressed[count++] = key;
    }
    struct wl_array keys = {count * sizeof(*pressed), sizeof(pressed), pressed};
    wl_keyboard_send_enter(keyboard, serial, g_server.input_surface, &keys);
    wl_keyboard_send_modifiers(keyboard, serial, depressed_modifiers(), 0, g_server.locked_modifiers, 0);
}

static void seat_set_surface(struct wl_resource *surface) {
    if (g_server.input_surface == surface) return;
    struct wl_resource *prev = g_server.input_surface;
    uint32_t serial = wl_display_next_serial(g_server.display);
    if (prev) {
        struct wl_client *prev_client = wl_resource_get_client(prev);
        struct wl_resource *keyboard;
        wl_resource_for_each(keyboard, &g_server.keyboards) {
            if (wl_resource_get_client(keyboard) == prev_client) {
                wl_keyboard_send_leave(keyboard, serial, prev);
            }
        }
        if (g_server.pointer_entered) {
            struct wl_resource *pointer;
            wl_resource_for_each(pointer, &g_server.pointers) {
                if (wl_resource_get_client(pointer) == prev_client) {
                    wl_pointer_send_leave(pointer, serial, prev);
                    pointer_frame(pointer);
                }
            }
        }
    }
    g_server.input_surface = surface;
    g_server.pointer_entered = false;
    if (surface) {
        serial = wl_display_next_serial(g_server.display);
        struct wl_resource *keyboard;
        wl_resource_for_each(keyboard, &g_server.keyboards) {
            if (seat_owns_focus(keyboard)) keyboard_enter(keyboard, serial);
        }
        flush_focused_frame_callbacks(surface);
    }
    LOGI("Wayland seat focused surface=%{public}p (prev=%{public}p)", surface, prev);
}

static void map_pointer_px(double px_x, double px_y,
                           double raw_vp_x, double raw_vp_y,
                           double area_vp_w, double area_vp_h) {
    int sw = g_server.surface_w > 0 ? g_server.surface_w
             : (g_server.target_w > 0 ? g_server.target_w : 1920);
    int sh = g_server.surface_h > 0 ? g_server.surface_h
             : (g_server.target_h > 0 ? g_server.target_h : 1080);
    double vw = g_server.viewport_w > 0 ? (double)g_server.viewport_w : (double)sw;
    double vh = g_server.viewport_h > 0 ? (double)g_server.viewport_h : (double)sh;

    /* Exact inverse of OH_SCALING_MODE_SCALE_FIT_V2 centered display rect. */
    double scale_x = vw / (double)sw;
    double scale_y = vh / (double)sh;
    double scale = (scale_x < scale_y) ? scale_x : scale_y;
    if (scale <= 0.0) scale = 1.0;
    double disp_w = (double)sw * scale;
    double disp_h = (double)sh * scale;
    double off_x = (vw - disp_w) * 0.5;
    double off_y = (vh - disp_h) * 0.5;

    double sx = (px_x - off_x) / scale;
    double sy = (px_y - off_y) / scale;
    if (sx < 0.0) sx = 0.0;
    if (sy < 0.0) sy = 0.0;
    if (sx > (double)(sw - 1)) sx = (double)(sw - 1);
    if (sy > (double)(sh - 1)) sy = (double)(sh - 1);

    g_server.pointer_x = wl_fixed_from_double(sx);
    g_server.pointer_y = wl_fixed_from_double(sy);

    if (atomic_load_explicit(&g_server.input_debug, memory_order_relaxed)) {
        static uint64_t last_dbg_us = 0;
        uint64_t now = now_us();
        if (now - last_dbg_us >= 80000ull) {
            last_dbg_us = now;
            LOGI("[INPUT_DBG] raw_vp=(%{public}.1f,%{public}.1f) area_vp=%{public}.1fx%{public}.1f "
                 "raw_px=(%{public}.1f,%{public}.1f) vp_px=%{public}dx%{public}d surf=%{public}dx%{public}d "
                 "disp=%{public}.1fx%{public}.1f+(%{public}.1f,%{public}.1f) -> wl=(%{public}.1f,%{public}.1f)",
                 raw_vp_x, raw_vp_y, area_vp_w, area_vp_h,
                 px_x, px_y, g_server.viewport_w, g_server.viewport_h, sw, sh,
                 disp_w, disp_h, off_x, off_y, sx, sy);
        }
    }
}

static void dispatch_input(const struct hd_input_event *event) {
    if (event->type == HD_IN_VIEWPORT_RESIZE) {
        int vw = event->a;
        int vh = event->b;
        if (vw <= 0 || vh <= 0) return;
        g_server.viewport_w = vw;
        g_server.viewport_h = vh;
        g_server.stat_viewport_w = vw;
        g_server.stat_viewport_h = vh;
        int rw = 0, rh = 0;
        compute_render_size(vw, vh, &rw, &rh);
        g_server.pending_target_w = rw;
        g_server.pending_target_h = rh;
        if (!g_server.has_viewport_configure || wl_list_empty(&g_server.toplevels)) {
            apply_render_size(rw, rh);
        } else if (g_server.resize_timer) {
            wl_event_source_timer_update(g_server.resize_timer, 80);
        } else {
            apply_render_size(rw, rh);
        }
        return;
    }

    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    uint32_t time = (uint32_t)(now.tv_sec * 1000ULL + now.tv_nsec / 1000000);
    uint32_t serial = wl_display_next_serial(g_server.display);
    if (event->type == HD_IN_KEY) {
        if (event->a <= 0 || event->a >= KEY_CNT) return;
        uint32_t key = (uint32_t)event->a;
        bool pressed = event->b != 0;
        if (g_server.keys[key] == pressed) return;
        uint32_t old_depressed = depressed_modifiers();
        uint32_t old_locked = g_server.locked_modifiers;
        g_server.keys[key] = pressed;
        if (pressed && key == KEY_CAPSLOCK) g_server.locked_modifiers ^= 1u << 1;
        if (pressed && key == KEY_NUMLOCK) g_server.locked_modifiers ^= 1u << 4;
        uint32_t depressed = depressed_modifiers();
        struct wl_resource *keyboard;
        wl_resource_for_each(keyboard, &g_server.keyboards) {
            if (!seat_owns_focus(keyboard)) continue;
            wl_keyboard_send_key(keyboard, serial, time, key,
                                 pressed ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED);
            if (depressed != old_depressed || g_server.locked_modifiers != old_locked) {
                wl_keyboard_send_modifiers(keyboard, serial, depressed, 0, g_server.locked_modifiers, 0);
            }
        }
        return;
    }

    bool input_debug = atomic_load_explicit(&g_server.input_debug, memory_order_relaxed);
    if (!g_server.input_surface) {
        if (event->type == HD_IN_POINTER_AXIS && input_debug) {
            LOGI("[AXIS_DBG] wl skip reason=no_input_surface entered=%{public}d axis=%{public}d raw_b=%{public}d",
                 g_server.pointer_entered ? 1 : 0, event->a, event->b);
        }
        return;
    }
    if (event->type == HD_IN_POINTER_MOVE_PX) {
        map_pointer_px(event->fx, event->fy, event->raw_vp_x, event->raw_vp_y,
                       event->area_vp_w, event->area_vp_h);
    } else if (event->type == HD_IN_POINTER_MOVE) {
        int sw = g_server.surface_w > 0 ? g_server.surface_w
                 : (g_server.target_w > 0 ? g_server.target_w : 1920);
        int sh = g_server.surface_h > 0 ? g_server.surface_h
                 : (g_server.target_h > 0 ? g_server.target_h : 1080);
        double sx = event->a * ((double)(sw - 1) / 10000.0);
        double sy = event->b * ((double)(sh - 1) / 10000.0);
        g_server.pointer_x = wl_fixed_from_double(sx);
        g_server.pointer_y = wl_fixed_from_double(sy);
        if (input_debug) {
            LOGI("[INPUT_DBG] norm=(%{public}d,%{public}d) surf=%{public}dx%{public}d -> wl=(%{public}.1f,%{public}.1f)",
                 event->a, event->b, sw, sh, sx, sy);
        }
    } else if (event->type == HD_IN_POINTER_BUTTON && input_debug) {
        LOGI("[INPUT_DBG] btn=0x%{public}x state=%{public}d wl=(%{public}.1f,%{public}.1f) surf=%{public}dx%{public}d vp_px=%{public}dx%{public}d",
             event->a, event->b,
             wl_fixed_to_double(g_server.pointer_x), wl_fixed_to_double(g_server.pointer_y),
             g_server.surface_w, g_server.surface_h, g_server.viewport_w, g_server.viewport_h);
    }
    bool entered = g_server.pointer_entered;
    int total_pointers = 0;
    int axis_sent = 0;
    struct wl_resource *pointer;
    wl_resource_for_each(pointer, &g_server.pointers) {
        total_pointers++;
        if (!seat_owns_focus(pointer)) continue;
        if (event->type == HD_IN_POINTER_LEAVE) {
            if (entered) {
                wl_pointer_send_leave(pointer, serial, g_server.input_surface);
                pointer_frame(pointer);
            }
            continue;
        }
        struct hd_pointer_motion *motion = wl_resource_get_user_data(pointer);
        if (!entered) {
            motion->valid = false;
            wl_pointer_send_enter(pointer, serial, g_server.input_surface, g_server.pointer_x, g_server.pointer_y);
        }
        switch (event->type) {
            case HD_IN_POINTER_MOVE:
            case HD_IN_POINTER_MOVE_PX:
                if (entered) {
                    if (motion->valid && motion->x == g_server.pointer_x && motion->y == g_server.pointer_y) {
                        continue;
                    }
                    wl_pointer_send_motion(pointer, time, g_server.pointer_x, g_server.pointer_y);
                    *motion = (struct hd_pointer_motion){.valid = true, .x = g_server.pointer_x, .y = g_server.pointer_y};
                }
                break;
            case HD_IN_POINTER_BUTTON:
                wl_pointer_send_button(pointer, serial, time, event->a,
                                       event->b ? WL_POINTER_BUTTON_STATE_PRESSED : WL_POINTER_BUTTON_STATE_RELEASED);
                break;
            case HD_IN_POINTER_AXIS: {
                uint32_t axis = event->a ? WL_POINTER_AXIS_HORIZONTAL_SCROLL : WL_POINTER_AXIS_VERTICAL_SCROLL;
                int ptr_ver = wl_resource_get_version(pointer);
                int sent_discrete = 0;
                int discrete = 0;
                if (ptr_ver >= WL_POINTER_AXIS_DISCRETE_SINCE_VERSION) {
                    int steps = event->b / 1500;
                    discrete = steps ? steps : (event->b > 0 ? 1 : -1);
                    sent_discrete = 1;
                    wl_pointer_send_axis_source(pointer, WL_POINTER_AXIS_SOURCE_WHEEL);
                    wl_pointer_send_axis_discrete(pointer, axis, discrete);
                }
                double value = event->b / 100.0;
                wl_pointer_send_axis(pointer, time, axis, wl_fixed_from_double(value));
                axis_sent++;
                if (input_debug) {
                    LOGI("[AXIS_DBG] wl send ptr=%{public}p ver=%{public}d entered=%{public}d surf=%{public}p "
                         "axis=%{public}u raw_b=%{public}d sent_discrete=%{public}d discrete=%{public}d val=%{public}.2f",
                         (void *)pointer, ptr_ver, entered ? 1 : 0, (void *)g_server.input_surface,
                         axis, event->b, sent_discrete, discrete, value);
                }
                break;
            }
            default:
                break;
        }
        pointer_frame(pointer);
    }
    if (event->type == HD_IN_POINTER_AXIS && axis_sent == 0 && input_debug) {
        LOGI("[AXIS_DBG] wl skip reason=%{public}s total_ptrs=%{public}d entered=%{public}d surf=%{public}p axis=%{public}d raw_b=%{public}d",
             total_pointers == 0 ? "no_wl_pointer" : "no_focused_wl_pointer",
             total_pointers, entered ? 1 : 0, (void *)g_server.input_surface, event->a, event->b);
    }
    g_server.pointer_entered = event->type != HD_IN_POINTER_LEAVE;
}

static int input_ready(int fd, uint32_t mask, void *data) {
    (void)mask; (void)data;
    struct hd_input_event input;
    while (g_server.running && recv(fd, &input, sizeof(input), MSG_DONTWAIT) == sizeof(input)) {
        dispatch_input(&input);
    }
    if (!g_server.running) wl_display_terminate(g_server.display);
    return 0;
}

static int open_seat_keymap(const char *files_dir) {
    char path[PATH_MAX];
    if (!files_dir || snprintf(path, sizeof(path), "%s/.keymap-XXXXXX", files_dir) >= sizeof(path)) return -1;
    int fd = mkostemp(path, O_CLOEXEC);
    if (fd < 0) return -1;
    unlink(path);
    size_t size = sizeof(_tmp_keymap_xkb) + 1;
    if (ftruncate(fd, size) == 0) {
        void *map = mmap(NULL, size, PROT_WRITE, MAP_SHARED, fd, 0);
        if (map != MAP_FAILED) {
            memcpy(map, _tmp_keymap_xkb, sizeof(_tmp_keymap_xkb));
            munmap(map, size);
            return fd;
        }
    }
    close(fd);
    return -1;
}

static void seat_resource_destroy(struct wl_resource *resource) {
    wl_list_remove(wl_resource_get_link(resource));
}

static void seat_pointer_destroy(struct wl_resource *resource) {
    seat_resource_destroy(resource);
    free(wl_resource_get_user_data(resource));
}

static void pointer_set_cursor(struct wl_client *client, struct wl_resource *resource,
                               uint32_t serial, struct wl_resource *surface, int32_t x, int32_t y) {
    (void)client; (void)resource; (void)serial; (void)surface; (void)x; (void)y;
}

static const struct wl_pointer_interface pointer_implementation = {
    .set_cursor = pointer_set_cursor,
    .release = destroy_resource,
};

static const struct wl_keyboard_interface keyboard_implementation = {
    .release = destroy_resource,
};

static const struct wl_touch_interface touch_implementation = {
    .release = destroy_resource,
};

static void seat_get_pointer(struct wl_client *client, struct wl_resource *resource, uint32_t id) {
    struct hd_pointer_motion *motion = calloc(1, sizeof(*motion));
    struct wl_resource *res = motion ? wl_resource_create(client, &wl_pointer_interface,
                                                          wl_resource_get_version(resource), id) : NULL;
    if (!res) {
        free(motion);
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(res, &pointer_implementation, motion, seat_pointer_destroy);
    wl_list_insert(&g_server.pointers, wl_resource_get_link(res));
    if (g_server.pointer_entered && seat_owns_focus(res)) {
        wl_pointer_send_enter(res, wl_display_next_serial(g_server.display), g_server.input_surface,
                              g_server.pointer_x, g_server.pointer_y);
        pointer_frame(res);
    }
}

static void seat_get_keyboard(struct wl_client *client, struct wl_resource *resource, uint32_t id) {
    struct wl_resource *res = wl_resource_create(client, &wl_keyboard_interface, wl_resource_get_version(resource), id);
    if (!res) { wl_client_post_no_memory(client); return; }
    wl_resource_set_implementation(res, &keyboard_implementation, NULL, seat_resource_destroy);
    wl_list_insert(&g_server.keyboards, wl_resource_get_link(res));
    wl_keyboard_send_keymap(res, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, g_server.keymap_fd,
                            sizeof(_tmp_keymap_xkb) + 1);
    if (wl_resource_get_version(res) >= WL_KEYBOARD_REPEAT_INFO_SINCE_VERSION) {
        wl_keyboard_send_repeat_info(res, 30, 350);
    }
    if (seat_owns_focus(res)) keyboard_enter(res, wl_display_next_serial(g_server.display));
}

static void seat_get_touch(struct wl_client *client, struct wl_resource *resource, uint32_t id) {
    struct wl_resource *res = wl_resource_create(client, &wl_touch_interface, wl_resource_get_version(resource), id);
    if (!res) { wl_client_post_no_memory(client); return; }
    wl_resource_set_implementation(res, &touch_implementation, NULL, NULL);
}

static void seat_release(struct wl_client *client, struct wl_resource *resource) {
    (void)client;
    wl_resource_destroy(resource);
}

static const struct wl_seat_interface seat_implementation = {
    .get_pointer = seat_get_pointer,
    .get_keyboard = seat_get_keyboard,
    .get_touch = seat_get_touch,
    .release = seat_release,
};

static void seat_bind(struct wl_client *client, void *data, uint32_t version, uint32_t id) {
    (void)data;
    struct wl_resource *resource = wl_resource_create(client, &wl_seat_interface, version < 5 ? version : 5, id);
    wl_resource_set_implementation(resource, &seat_implementation, NULL, NULL);
    wl_seat_send_capabilities(resource, WL_SEAT_CAPABILITY_POINTER | WL_SEAT_CAPABILITY_KEYBOARD);
    if (version >= 2) {
        wl_seat_send_name(resource, "default");
    }
}

/* === wl_output callbacks === */
static void output_resource_destroy(struct wl_resource *resource) {
    wl_list_remove(wl_resource_get_link(resource));
}

static void output_bind(struct wl_client *client, void *data, uint32_t version, uint32_t id) {
    (void)data;
    struct wl_resource *resource = wl_resource_create(client, &wl_output_interface, version < 2 ? version : 2, id);
    if (!resource) {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(resource, NULL, NULL, output_resource_destroy);
    wl_list_insert(&g_server.outputs, wl_resource_get_link(resource));
    int ow = g_server.target_w > 0 ? g_server.target_w : 1920;
    int oh = g_server.target_h > 0 ? g_server.target_h : 1080;
    wl_output_send_geometry(resource, 0, 0, 300, 200, WL_OUTPUT_SUBPIXEL_NONE, "Huawei", "MateBook", WL_OUTPUT_TRANSFORM_NORMAL);
    wl_output_send_mode(resource, WL_OUTPUT_MODE_CURRENT | WL_OUTPUT_MODE_PREFERRED, ow, oh, 60000);
    if (version >= 2) {
        wl_output_send_scale(resource, 1);
        wl_output_send_done(resource);
    }
}

/* === wp_viewporter callbacks === */
static void viewport_destroy(struct wl_client *client, struct wl_resource *resource) {
    (void)client;
    wl_resource_destroy(resource);
}

static void viewport_set_source(struct wl_client *client, struct wl_resource *resource,
                                wl_fixed_t x, wl_fixed_t y, wl_fixed_t width, wl_fixed_t height) {
    (void)client; (void)resource; (void)x; (void)y; (void)width; (void)height;
}

static void viewport_set_destination(struct wl_client *client, struct wl_resource *resource,
                                     int32_t width, int32_t height) {
    (void)client; (void)resource; (void)width; (void)height;
}

static const struct wp_viewport_interface viewport_implementation = {
    .destroy = viewport_destroy,
    .set_source = viewport_set_source,
    .set_destination = viewport_set_destination,
};

static void viewporter_destroy(struct wl_client *client, struct wl_resource *resource) {
    (void)client;
    wl_resource_destroy(resource);
}

static void viewporter_get_viewport(struct wl_client *client, struct wl_resource *resource,
                                    uint32_t id, struct wl_resource *surface) {
    (void)resource; (void)surface;
    struct wl_resource *res = wl_resource_create(client, &wp_viewport_interface, 1, id);
    wl_resource_set_implementation(res, &viewport_implementation, NULL, NULL);
}

static const struct wp_viewporter_interface viewporter_implementation = {
    .destroy = viewporter_destroy,
    .get_viewport = viewporter_get_viewport,
};

static void viewporter_bind(struct wl_client *client, void *data, uint32_t version, uint32_t id) {
    (void)data;
    struct wl_resource *res = wl_resource_create(client, &wp_viewporter_interface, version, id);
    wl_resource_set_implementation(res, &viewporter_implementation, NULL, NULL);
}

/* === zwp_pointer_constraints_v1 callbacks === */
static void locked_pointer_destroy(struct wl_client *client, struct wl_resource *resource) {
    (void)client;
    wl_resource_destroy(resource);
}

static void locked_pointer_set_cursor_position_hint(struct wl_client *client, struct wl_resource *resource,
                                                    wl_fixed_t surface_x, wl_fixed_t surface_y) {
    (void)client; (void)resource; (void)surface_x; (void)surface_y;
}

static void locked_pointer_set_region(struct wl_client *client, struct wl_resource *resource, struct wl_resource *region) {
    (void)client; (void)resource; (void)region;
}

static const struct zwp_locked_pointer_v1_interface locked_pointer_implementation = {
    .destroy = locked_pointer_destroy,
    .set_cursor_position_hint = locked_pointer_set_cursor_position_hint,
    .set_region = locked_pointer_set_region,
};

static void confined_pointer_destroy(struct wl_client *client, struct wl_resource *resource) {
    (void)client;
    wl_resource_destroy(resource);
}

static void confined_pointer_set_region(struct wl_client *client, struct wl_resource *resource, struct wl_resource *region) {
    (void)client; (void)resource; (void)region;
}

static const struct zwp_confined_pointer_v1_interface confined_pointer_implementation = {
    .destroy = confined_pointer_destroy,
    .set_region = confined_pointer_set_region,
};

static void pointer_constraints_destroy(struct wl_client *client, struct wl_resource *resource) {
    (void)client;
    wl_resource_destroy(resource);
}

static void pointer_constraints_lock_pointer(struct wl_client *client, struct wl_resource *resource,
                                             uint32_t id, struct wl_resource *surface, struct wl_resource *pointer,
                                             struct wl_resource *region, uint32_t lifetime) {
    (void)resource; (void)surface; (void)pointer; (void)region; (void)lifetime;
    struct wl_resource *res = wl_resource_create(client, &zwp_locked_pointer_v1_interface, 1, id);
    wl_resource_set_implementation(res, &locked_pointer_implementation, NULL, NULL);
}

static void pointer_constraints_confine_pointer(struct wl_client *client, struct wl_resource *resource,
                                                uint32_t id, struct wl_resource *surface, struct wl_resource *pointer,
                                                struct wl_resource *region, uint32_t lifetime) {
    (void)resource; (void)surface; (void)pointer; (void)region; (void)lifetime;
    struct wl_resource *res = wl_resource_create(client, &zwp_confined_pointer_v1_interface, 1, id);
    wl_resource_set_implementation(res, &confined_pointer_implementation, NULL, NULL);
}

static const struct zwp_pointer_constraints_v1_interface pointer_constraints_implementation = {
    .destroy = pointer_constraints_destroy,
    .lock_pointer = pointer_constraints_lock_pointer,
    .confine_pointer = pointer_constraints_confine_pointer,
};

static void pointer_constraints_bind(struct wl_client *client, void *data, uint32_t version, uint32_t id) {
    (void)data;
    struct wl_resource *res = wl_resource_create(client, &zwp_pointer_constraints_v1_interface, version, id);
    wl_resource_set_implementation(res, &pointer_constraints_implementation, NULL, NULL);
}

/* === zwp_relative_pointer_manager_v1 callbacks === */
static void relative_pointer_destroy(struct wl_client *client, struct wl_resource *resource) {
    (void)client;
    wl_resource_destroy(resource);
}

static const struct zwp_relative_pointer_v1_interface relative_pointer_implementation = {
    .destroy = relative_pointer_destroy,
};

static void relative_pointer_manager_destroy(struct wl_client *client, struct wl_resource *resource) {
    (void)client;
    wl_resource_destroy(resource);
}

static void relative_pointer_manager_get_relative_pointer(struct wl_client *client, struct wl_resource *resource,
                                                          uint32_t id, struct wl_resource *pointer) {
    (void)resource; (void)pointer;
    struct wl_resource *res = wl_resource_create(client, &zwp_relative_pointer_v1_interface, 1, id);
    wl_resource_set_implementation(res, &relative_pointer_implementation, NULL, NULL);
}

static const struct zwp_relative_pointer_manager_v1_interface relative_pointer_manager_implementation = {
    .destroy = relative_pointer_manager_destroy,
    .get_relative_pointer = relative_pointer_manager_get_relative_pointer,
};

static void relative_pointer_manager_bind(struct wl_client *client, void *data, uint32_t version, uint32_t id) {
    (void)data;
    struct wl_resource *res = wl_resource_create(client, &zwp_relative_pointer_manager_v1_interface, version, id);
    wl_resource_set_implementation(res, &relative_pointer_manager_implementation, NULL, NULL);
}

/* === Abstract Socket Callback === */
static int abs_socket_callback(int fd, uint32_t mask, void *data) {
    (void)mask;
    struct wl_display *display = (struct wl_display *)data;
    int client_fd = accept4(fd, NULL, NULL, SOCK_CLOEXEC);
    if (client_fd < 0) {
        LOGE("abs_socket accept4 failed: %{public}s", strerror(errno));
        return 0;
    }

    struct wl_client *client = wl_client_create(display, client_fd);
    if (!client) {
        LOGE("wl_client_create from abstract socket failed");
        close(client_fd);
    } else {
        g_server.client_count++;
        LOGI("New wl_client connected via abstract socket, total clients: %{public}d", g_server.client_count);
    }
    return 0;
}

/* === TCP Frame Receiver (for HiShell / external processes) === */
static uint64_t now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000ull;
}

static int read_exact(int fd, void *buf, size_t len) {
    uint8_t *p = (uint8_t *)buf;
    size_t got = 0;
    while (got < len) {
        ssize_t n = read(fd, p + got, len - got);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        got += (size_t)n;
    }
    return 0;
}

/*
 * Latest frame, converted to RGBA8888. The receiver thread fills it and ACKs straight away;
 * the presenter thread copies it to the window. Waiting for a free window buffer (VSync) must
 * never delay the socket, otherwise every stage is serialised and 1080p caps out near 30 FPS.
 */
static struct {
    pthread_mutex_t mtx;
    pthread_cond_t cv;
    uint8_t *rgba;
    size_t cap;
    uint32_t w;
    uint32_t h;
    uint64_t seq;
} g_shadow = {
    .mtx = PTHREAD_MUTEX_INITIALIZER,
    .cv = PTHREAD_COND_INITIALIZER,
};

static void raise_thread_qos(const char *name) {
    int rc = OH_QoS_SetThreadQoS(QOS_USER_INTERACTIVE);
    if (rc != 0) LOGW("%{public}s: OH_QoS_SetThreadQoS failed rc=%{public}d", name, rc);
}

static void wait_and_close_fence(int fence_fd) {
    if (fence_fd < 0) return;
    struct pollfd pfd = { .fd = fence_fd, .events = POLLIN };
    while (poll(&pfd, 1, 50) < 0 && errno == EINTR) {
    }
    close(fence_fd);
}

static void apply_window_geometry(OHNativeWindow *win, uint32_t width, uint32_t height) {
    OH_NativeWindow_NativeWindowHandleOpt(win, SET_BUFFER_GEOMETRY, (int)width, (int)height);
    OH_NativeWindow_NativeWindowHandleOpt(win, SET_FORMAT, NATIVEBUFFER_PIXEL_FMT_RGBA_8888);
    OH_NativeWindow_NativeWindowHandleOpt(win, SET_TIMEOUT, 50);
    g_server.buf_w = (int)width;
    g_server.buf_h = (int)height;
}

/* Copies the shadow frame into one window buffer. Returns the shadow seq shown, or 0 on failure. */
static uint64_t present_shadow_locked(OHNativeWindow *win, uint32_t width, uint32_t height, uint64_t timing[3]) {
    if (g_server.buf_w != (int)width || g_server.buf_h != (int)height) {
        apply_window_geometry(win, width, height);
        LOGI("present: updated window geometry to %{public}ux%{public}u", width, height);
    }

    uint64_t t0 = now_us();
    OHNativeWindowBuffer *nw_buf = NULL;
    int fence_fd = -1;
    int32_t rc = OH_NativeWindow_NativeWindowRequestBuffer(win, &nw_buf, &fence_fd);
    if (rc != 0 || !nw_buf) {
        if (fence_fd >= 0) close(fence_fd);
        return 0;
    }
    wait_and_close_fence(fence_fd);
    uint64_t t1 = now_us();

    BufferHandle *h = OH_NativeWindow_GetBufferHandleFromNative(nw_buf);
    if (!h || h->width != (int)width || h->height != (int)height || h->stride <= 0) {
        LOGW("present: buffer geometry mismatch (got %{public}dx%{public}d, want %{public}ux%{public}u)",
             h ? h->width : -1, h ? h->height : -1, width, height);
        OH_NativeWindow_NativeWindowAbortBuffer(win, nw_buf);
        apply_window_geometry(win, width, height);
        return 0;
    }

    size_t bytes = (h->size > 0) ? (size_t)h->size : (size_t)h->stride * (size_t)h->height;
    void *dst = h->virAddr;
    bool mapped = false;
    if (!dst && h->fd >= 0) {
        dst = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, h->fd, 0);
        if (dst == MAP_FAILED) dst = NULL;
        mapped = (dst != NULL);
    }
    if (!dst) {
        OH_NativeWindow_NativeWindowAbortBuffer(win, nw_buf);
        return 0;
    }

    size_t src_stride = (size_t)width * 4u;
    uint32_t copy_h = height;
    uint32_t max_dst_rows = (uint32_t)(bytes / (size_t)h->stride);
    if (max_dst_rows < copy_h) copy_h = max_dst_rows;

    uint64_t shown = 0;
    pthread_mutex_lock(&g_shadow.mtx);
    if (g_shadow.rgba && g_shadow.w == width && g_shadow.h == height) {
        if ((size_t)h->stride == src_stride) {
            memcpy(dst, g_shadow.rgba, (size_t)copy_h * src_stride);
        } else {
            size_t row_bytes = src_stride < (size_t)h->stride ? src_stride : (size_t)h->stride;
            for (uint32_t y = 0; y < copy_h; y++) {
                memcpy((uint8_t *)dst + (size_t)y * (size_t)h->stride,
                       g_shadow.rgba + (size_t)y * src_stride, row_bytes);
            }
        }
        shown = g_shadow.seq;
    }
    pthread_mutex_unlock(&g_shadow.mtx);
    if (mapped) munmap(dst, bytes);
    uint64_t t2 = now_us();

    if (shown == 0) {
        OH_NativeWindow_NativeWindowAbortBuffer(win, nw_buf);
        return 0;
    }
    Region region = { .rects = NULL, .rectNumber = 0 };
    OH_NativeWindow_NativeWindowFlushBuffer(win, nw_buf, -1, region);
    timing[0] = t1 - t0;
    timing[1] = t2 - t1;
    timing[2] = now_us() - t2;
    return shown;
}

static void *present_thread_func(void *arg) {
    (void)arg;
    raise_thread_qos("present");
    uint64_t shown_seq = 0;
    uint64_t stat_t0 = now_us();
    uint32_t stat_frames = 0;
    uint64_t stat_sum[3] = { 0, 0, 0 };

    while (g_server.running) {
        pthread_mutex_lock(&g_shadow.mtx);
        while (g_server.running && g_shadow.seq == shown_seq) {
            pthread_cond_wait(&g_shadow.cv, &g_shadow.mtx);
        }
        uint32_t width = g_shadow.w;
        uint32_t height = g_shadow.h;
        pthread_mutex_unlock(&g_shadow.mtx);
        if (!g_server.running) break;

        uint64_t timing[3] = { 0, 0, 0 };
        uint64_t shown = 0;
        pthread_mutex_lock(&g_server.window_mutex);
        bool have_window = (g_server.window != NULL);
        if (have_window && width > 0 && height > 0) {
            shown = present_shadow_locked(g_server.window, width, height, timing);
        }
        pthread_mutex_unlock(&g_server.window_mutex);
        if (shown == 0) {
            usleep(have_window ? 4000 : 30000); /* retry the same frame */
            continue;
        }
        shown_seq = shown;
        g_server.frame_count++;
        g_server.last_width = (int)width;
        g_server.last_height = (int)height;

        stat_frames++;
        for (int i = 0; i < 3; i++) stat_sum[i] += timing[i];
        uint64_t now = now_us();
        if (now - stat_t0 >= 5000000ull) {
            LOGI("present: %{public}.1f fps req=%{public}lluus copy=%{public}lluus flush=%{public}lluus",
                 (double)stat_frames * 1e6 / (double)(now - stat_t0),
                 (unsigned long long)(stat_sum[0] / stat_frames),
                 (unsigned long long)(stat_sum[1] / stat_frames),
                 (unsigned long long)(stat_sum[2] / stat_frames));
            stat_t0 = now;
            stat_frames = 0;
            stat_sum[0] = stat_sum[1] = stat_sum[2] = 0;
        }
    }
    return NULL;
}

static void *tcp_receiver_thread_func(void *arg) {
    (void)arg;
    raise_thread_qos("tcp_receiver");
    int listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd < 0) {
        LOGE("tcp_receiver socket failed: %{public}s", strerror(errno));
        return NULL;
    }
    int opt = 1;
    setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    /* Inherited by accepted sockets; must be set before listen() for the window scale to match. */
    int rcvbuf = 16 * 1024 * 1024;
    setsockopt(listen_fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf));

    struct sockaddr_in sin;
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_addr.s_addr = inet_addr("127.0.0.1");
    sin.sin_port = htons(8345);

    if (bind(listen_fd, (struct sockaddr *)&sin, sizeof(sin)) < 0) {
        LOGE("tcp_receiver bind failed: %{public}s", strerror(errno));
        close(listen_fd);
        return NULL;
    }
    if (listen(listen_fd, 4) < 0) {
        LOGE("tcp_receiver listen failed: %{public}s", strerror(errno));
        close(listen_fd);
        return NULL;
    }
    pthread_mutex_lock(&g_server.input_mutex);
    g_server.tcp_listen_fd = listen_fd;
    pthread_mutex_unlock(&g_server.input_mutex);
    LOGI("tcp_receiver listening on 127.0.0.1:8345");

    uint8_t *rx_buf = NULL;
    size_t rx_cap = 0;

    while (g_server.running) {
        struct sockaddr_in caddr;
        socklen_t clen = sizeof(caddr);
        int client_fd = accept(listen_fd, (struct sockaddr *)&caddr, &clen);
        if (client_fd < 0) {
            if (!g_server.running) break;
            continue;
        }
        LOGI("tcp_receiver: client connected from %{public}s:%{public}d",
             inet_ntoa(caddr.sin_addr), ntohs(caddr.sin_port));
        pthread_mutex_lock(&g_server.input_mutex);
        g_server.tcp_client_fd = client_fd;
        pthread_mutex_unlock(&g_server.input_mutex);
        int nodelay = 1;
        setsockopt(client_fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
        g_server.client_count++;

        uint32_t rx_count = 0;
        uint64_t stat_t0 = now_us();
        uint32_t stat_frames = 0;
        uint64_t stat_recv = 0, stat_conv = 0, stat_bytes = 0;

        while (g_server.running) {
            uint32_t magic = 0;
            if (read_exact(client_fd, &magic, sizeof(magic)) < 0) goto client_done;

            uint64_t t0 = now_us();
            uint32_t width = 0, height = 0, stride = 0, format = 0, y_off = 0, y_rows = 0, data_len = 0;
            if (magic == 0x48444652u) { /* 'HDFR' legacy full-frame */
                uint32_t fields[5];
                if (read_exact(client_fd, fields, sizeof(fields)) < 0) goto client_done;
                width = fields[0];
                height = fields[1];
                stride = fields[2];
                format = fields[3];
                data_len = fields[4];
                y_off = 0;
                y_rows = height;
            } else if (magic == 0x48444632u) { /* 'HDF2' dirty-row band */
                uint32_t fields[7];
                if (read_exact(client_fd, fields, sizeof(fields)) < 0) goto client_done;
                width = fields[0];
                height = fields[1];
                stride = fields[2];
                format = fields[3];
                y_off = fields[4];
                y_rows = fields[5];
                data_len = fields[6];
            } else {
                LOGE("tcp_receiver invalid magic 0x%{public}08x", magic);
                break;
            }
            (void)format;
            if (width == 0 || height == 0 || stride == 0 || width > 16384 || height > 16384 ||
                data_len > 64u * 1024u * 1024u) {
                LOGE("tcp_receiver invalid geometry %{public}ux%{public}u stride=%{public}u len=%{public}u",
                     width, height, stride, data_len);
                break;
            }

            if (data_len > rx_cap) {
                uint8_t *nb = realloc(rx_buf, data_len);
                if (!nb) break;
                rx_buf = nb;
                rx_cap = data_len;
            }
            if (data_len > 0 && read_exact(client_fd, rx_buf, data_len) < 0) goto client_done;
            uint64_t t1 = now_us();

            size_t rgba_stride = (size_t)width * 4u;
            size_t full_rgba_bytes = (size_t)height * rgba_stride;
            pthread_mutex_lock(&g_shadow.mtx);
            if (width != g_shadow.w || height != g_shadow.h || full_rgba_bytes > g_shadow.cap) {
                if (full_rgba_bytes > g_shadow.cap) {
                    uint8_t *nb = realloc(g_shadow.rgba, full_rgba_bytes);
                    if (!nb) {
                        pthread_mutex_unlock(&g_shadow.mtx);
                        break;
                    }
                    g_shadow.rgba = nb;
                    g_shadow.cap = full_rgba_bytes;
                }
                memset(g_shadow.rgba, 0, full_rgba_bytes);
                g_shadow.w = width;
                g_shadow.h = height;
            }
            if (y_off < height && y_rows > 0) {
                uint32_t clamped_rows = y_rows;
                if (clamped_rows > height - y_off) clamped_rows = height - y_off;
                blit_xrgb_to_rgba_safe(rx_buf, width, clamped_rows, stride, data_len,
                                       g_shadow.rgba + (size_t)y_off * rgba_stride,
                                       (int)width, (int)clamped_rows, (int)rgba_stride,
                                       (size_t)clamped_rows * rgba_stride);
            }
            g_shadow.seq++;
            pthread_cond_signal(&g_shadow.cv);
            pthread_mutex_unlock(&g_shadow.mtx);
            uint64_t t2 = now_us();

            uint32_t ack = ++rx_count;
            if (write(client_fd, &ack, sizeof(ack)) != (ssize_t)sizeof(ack)) goto client_done;

            stat_frames++;
            stat_recv += t1 - t0;
            stat_conv += t2 - t1;
            stat_bytes += data_len;
            if (t2 - stat_t0 >= 5000000ull) {
                LOGI("tcp_rx: %{public}.1f fps recv=%{public}lluus conv=%{public}lluus avg=%{public}lluKB",
                     (double)stat_frames * 1e6 / (double)(t2 - stat_t0),
                     (unsigned long long)(stat_recv / stat_frames),
                     (unsigned long long)(stat_conv / stat_frames),
                     (unsigned long long)(stat_bytes / stat_frames / 1024));
                stat_t0 = t2;
                stat_frames = 0;
                stat_recv = stat_conv = stat_bytes = 0;
            }
        }

client_done:
        LOGI("tcp_receiver: client disconnected");
        pthread_mutex_lock(&g_server.input_mutex);
        close(client_fd);
        g_server.tcp_client_fd = -1;
        pthread_mutex_unlock(&g_server.input_mutex);
        if (g_server.client_count > 0) g_server.client_count--;
    }

    free(rx_buf);
    pthread_mutex_lock(&g_server.input_mutex);
    close(listen_fd);
    g_server.tcp_listen_fd = -1;
    pthread_mutex_unlock(&g_server.input_mutex);
    return NULL;
}

static void *compositor_thread_func(void *arg) {
    (void)arg;
    raise_thread_qos("compositor");
    LOGI("hd_compositor thread starting event loop");
    wl_display_run(g_server.display);
    LOGI("hd_compositor thread exited event loop");
    return NULL;
}

/* === Public API === */
static void destroy_display(void) {
    if (g_server.abs_source) {
        wl_event_source_remove(g_server.abs_source);
        g_server.abs_source = NULL;
    }
    if (g_server.input_source) {
        wl_event_source_remove(g_server.input_source);
        g_server.input_source = NULL;
    }
    if (g_server.resize_timer) {
        wl_event_source_remove(g_server.resize_timer);
        g_server.resize_timer = NULL;
    }
    if (g_server.bg_frame_timer) {
        wl_event_source_remove(g_server.bg_frame_timer);
        g_server.bg_frame_timer = NULL;
    }
    g_server.bg_frame_timer_armed = false;
    int *fds[] = {&g_server.abs_fd, &g_server.input_read_fd, &g_server.input_write_fd, &g_server.keymap_fd};
    for (size_t i = 0; i < sizeof(fds) / sizeof(*fds); i++) {
        if (*fds[i] >= 0) close(*fds[i]);
        *fds[i] = -1;
    }
    wl_display_destroy_clients(g_server.display);
    wl_display_destroy(g_server.display);
    g_server.display = NULL;
    g_server.socket_path[0] = '\0';
    g_server.abstract_name[0] = '\0';
}

int hd_compositor_start(const char *files_dir, const char *socket_name, const char *abstract_name,
                        bool external_frames) {
    if (g_server.running) return 0;

    signal(SIGPIPE, SIG_IGN);
    wl_list_init(&g_server.pointers);
    wl_list_init(&g_server.keyboards);
    wl_list_init(&g_server.toplevels);
    wl_list_init(&g_server.outputs);
    wl_list_init(&g_server.surfaces);
    g_server.bg_frame_timer_armed = false;
    g_server.input_surface = NULL;
    g_server.pointer_entered = false;
    g_server.pointer_x = 0;
    g_server.pointer_y = 0;
    memset(g_server.keys, 0, sizeof(g_server.keys));
    g_server.locked_modifiers = 0;
    g_server.frame_count = 0;
    g_server.last_width = 0;
    g_server.last_height = 0;
    g_server.surface_w = 0;
    g_server.surface_h = 0;
    g_server.viewport_w = atomic_load(&g_server.stat_viewport_w);
    g_server.viewport_h = atomic_load(&g_server.stat_viewport_h);
    g_server.target_w = 0;
    g_server.target_h = 0;
    g_server.pending_target_w = 0;
    g_server.pending_target_h = 0;
    g_server.has_viewport_configure = false;
    if (g_server.viewport_w > 0 && g_server.viewport_h > 0) {
        compute_render_size(g_server.viewport_w, g_server.viewport_h, &g_server.target_w, &g_server.target_h);
        g_server.stat_target_w = g_server.target_w;
        g_server.stat_target_h = g_server.target_h;
        g_server.has_viewport_configure = true;
    }

    LOGI("System font check: /system/fonts/HarmonyOS_Sans_SC.ttf R_OK=%{public}d",
         access("/system/fonts/HarmonyOS_Sans_SC.ttf", R_OK) == 0 ? 1 : 0);

    g_server.display = wl_display_create();
    if (!g_server.display) return -errno;
    g_server.loop = wl_display_get_event_loop(g_server.display);

    int fds[2];
    g_server.keymap_fd = open_seat_keymap(files_dir);
    if (g_server.keymap_fd < 0 || socketpair(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, fds) < 0) {
        int error = errno;
        destroy_display();
        return -error;
    }
    g_server.input_read_fd = fds[0];
    g_server.input_write_fd = fds[1];
    g_server.input_source = wl_event_loop_add_fd(g_server.loop, fds[0], WL_EVENT_READABLE, input_ready, NULL);
    g_server.resize_timer = wl_event_loop_add_timer(g_server.loop, resize_timer_cb, NULL);
    g_server.bg_frame_timer = wl_event_loop_add_timer(g_server.loop, bg_frame_timer_cb, NULL);
    if (!g_server.input_source) {
        int error = errno;
        destroy_display();
        return -error;
    }

    if (files_dir && socket_name) {
        setenv("XDG_RUNTIME_DIR", files_dir, 1);
        if (wl_display_add_socket(g_server.display, socket_name) < 0) {
            int error = errno;
            LOGE("wl_display_add_socket(%{public}s) failed: %{public}s", socket_name, strerror(error));
            destroy_display();
            return -error;
        }
        snprintf(g_server.socket_path, sizeof(g_server.socket_path), "%s/%s", files_dir, socket_name);
        LOGI("Filesystem socket listening at %{public}s", g_server.socket_path);
    }

    if (abstract_name && strlen(abstract_name) > 0) {
        int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        if (fd >= 0) {
            struct sockaddr_un sun;
            memset(&sun, 0, sizeof(sun));
            sun.sun_family = AF_UNIX;
            sun.sun_path[0] = '\0';
            strncpy(&sun.sun_path[1], abstract_name, sizeof(sun.sun_path) - 2);
            socklen_t addr_len = offsetof(struct sockaddr_un, sun_path) + 1 + strlen(abstract_name);

            if (bind(fd, (struct sockaddr *)&sun, addr_len) == 0 && listen(fd, 16) == 0) {
                g_server.abs_fd = fd;
                g_server.abs_source = wl_event_loop_add_fd(g_server.loop, fd, WL_EVENT_READABLE,
                                                           abs_socket_callback, g_server.display);
                strncpy(g_server.abstract_name, abstract_name, sizeof(g_server.abstract_name) - 1);
                LOGI("Abstract socket listening on \\0%{public}s", abstract_name);
            } else {
                LOGE("Failed to bind/listen abstract socket: %{public}s", strerror(errno));
                close(fd);
            }
        }
    }

    // Register globals
    wl_global_create(g_server.display, &wl_compositor_interface, 4, NULL, compositor_bind);
    wl_global_create(g_server.display, &wl_subcompositor_interface, 1, NULL, subcompositor_bind);
    wl_display_init_shm(g_server.display);
    wl_display_add_shm_format(g_server.display, WL_SHM_FORMAT_ARGB8888);
    wl_display_add_shm_format(g_server.display, WL_SHM_FORMAT_XRGB8888);
    wl_global_create(g_server.display, &xdg_wm_base_interface, 2, NULL, xdg_wm_base_bind);
    wl_global_create(g_server.display, &wl_seat_interface, 5, NULL, seat_bind);
    wl_global_create(g_server.display, &wl_output_interface, 2, NULL, output_bind);
    wl_global_create(g_server.display, &wp_viewporter_interface, 1, NULL, viewporter_bind);
    wl_global_create(g_server.display, &zwp_pointer_constraints_v1_interface, 1, NULL, pointer_constraints_bind);
    wl_global_create(g_server.display, &zwp_relative_pointer_manager_v1_interface, 1, NULL, relative_pointer_manager_bind);

    g_server.running = true;
    int rc = pthread_create(&g_server.thread, NULL, compositor_thread_func, NULL);
    if (rc != 0) {
        g_server.running = false;
        destroy_display();
        return -rc;
    }

    if (external_frames) {
        g_server.present_started = pthread_create(&g_server.present_thread, NULL, present_thread_func, NULL) == 0;
        g_server.tcp_started = pthread_create(&g_server.tcp_thread, NULL, tcp_receiver_thread_func, NULL) == 0;
    }
    LOGI("hd_compositor started successfully");
    return 0;
}

void hd_compositor_stop(void) {
    if (!g_server.running) return;

    pthread_mutex_lock(&g_server.input_mutex);
    g_server.running = false;
    const struct hd_input_event wake = {0};
    send(g_server.input_write_fd, &wake, sizeof(wake), MSG_NOSIGNAL);
    if (g_server.tcp_listen_fd >= 0) shutdown(g_server.tcp_listen_fd, SHUT_RDWR);
    if (g_server.tcp_client_fd >= 0) shutdown(g_server.tcp_client_fd, SHUT_RDWR);
    pthread_mutex_unlock(&g_server.input_mutex);

    pthread_mutex_lock(&g_shadow.mtx);
    pthread_cond_broadcast(&g_shadow.cv);
    pthread_mutex_unlock(&g_shadow.mtx);
    if (g_server.tcp_started) pthread_join(g_server.tcp_thread, NULL);
    if (g_server.present_started) pthread_join(g_server.present_thread, NULL);
    g_server.tcp_started = false;
    g_server.present_started = false;

    pthread_join(g_server.thread, NULL);
    pthread_mutex_lock(&g_server.window_mutex);
    nw_mmap_cache_clear_locked();
    pthread_mutex_unlock(&g_server.window_mutex);
    destroy_display();
    pthread_mutex_lock(&capture_mutex);
    capture_until = 0;
    pthread_mutex_unlock(&capture_mutex);
    LOGI("hd_compositor stopped");
}

void hd_compositor_set_window(OHNativeWindow *window) {
    pthread_mutex_lock(&g_server.window_mutex);
    nw_mmap_cache_clear_locked();
    g_server.window = window;
    g_server.buf_w = 0;
    g_server.buf_h = 0;
    LOGI("hd_compositor_set_window: %{public}p", window);
    pthread_mutex_unlock(&g_server.window_mutex);
    if (window) {
        /* A fresh window has no content: show the last frame again instead of waiting for new damage. */
        pthread_mutex_lock(&g_shadow.mtx);
        if (g_shadow.rgba) {
            g_shadow.seq++;
            pthread_cond_signal(&g_shadow.cv);
        }
        pthread_mutex_unlock(&g_shadow.mtx);
    }
}

void hd_compositor_get_stats(hd_compositor_stats_t *stats) {
    if (!stats) return;
    stats->running = g_server.running ? 1 : 0;
    stats->frame_count = g_server.frame_count;
    stats->last_width = g_server.last_width;
    stats->last_height = g_server.last_height;
    stats->viewport_width = g_server.stat_viewport_w;
    stats->viewport_height = g_server.stat_viewport_h;
    stats->target_width = g_server.stat_target_w;
    stats->target_height = g_server.stat_target_h;
    stats->client_count = g_server.client_count;
    strncpy(stats->socket_path, g_server.socket_path, sizeof(stats->socket_path) - 1);
    strncpy(stats->abstract_name, g_server.abstract_name, sizeof(stats->abstract_name) - 1);
}

static void queue_event(const struct hd_input_event *event) {
    pthread_mutex_lock(&g_server.input_mutex);
    if (g_server.running && send(g_server.input_write_fd, event, sizeof(*event), MSG_NOSIGNAL) < 0) {
        LOGW("Wayland input queue send failed: %{public}s", strerror(errno));
    }
    pthread_mutex_unlock(&g_server.input_mutex);
}

void hd_compositor_set_viewport(int pixel_w, int pixel_h) {
    if (pixel_w <= 0 || pixel_h <= 0) return;
    g_server.stat_viewport_w = pixel_w;
    g_server.stat_viewport_h = pixel_h;
    struct hd_input_event event;
    memset(&event, 0, sizeof(event));
    event.type = HD_IN_VIEWPORT_RESIZE;
    event.a = pixel_w;
    event.b = pixel_h;
    queue_event(&event);
}

void hd_compositor_send_pointer_move(double px_x, double px_y,
                                     double raw_vp_x, double raw_vp_y,
                                     double area_vp_w, double area_vp_h) {
    struct hd_input_event event;
    memset(&event, 0, sizeof(event));
    event.type = HD_IN_POINTER_MOVE_PX;
    event.fx = px_x;
    event.fy = px_y;
    event.raw_vp_x = raw_vp_x;
    event.raw_vp_y = raw_vp_y;
    event.area_vp_w = area_vp_w;
    event.area_vp_h = area_vp_h;
    queue_event(&event);
}

void hd_compositor_set_input_debug(bool enabled) {
    atomic_store(&g_server.input_debug, enabled);
    LOGI("Pointer input debug logging %{public}s", enabled ? "ENABLED" : "DISABLED");
}

void hd_compositor_send_input(uint32_t type, int32_t a, int32_t b) {
    if (type == HD_IN_POINTER_AXIS &&
        atomic_load_explicit(&g_server.input_debug, memory_order_relaxed)) {
        LOGI("[AXIS_DBG] native recv HD_IN_POINTER_AXIS axis=%{public}d val=%{public}d running=%{public}d",
             a, b, g_server.running ? 1 : 0);
    }
    struct hd_input_event event;
    memset(&event, 0, sizeof(event));
    event.type = type;
    event.a = a;
    event.b = b;
    queue_event(&event);
}
