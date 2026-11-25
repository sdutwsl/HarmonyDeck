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
    pthread_t input_thread;
    bool running;

    int abs_fd;
    int tcp_listen_fd;
    int input_listen_fd;
    struct wl_event_source *abs_source;

    pthread_mutex_t window_mutex;
    pthread_mutex_t input_mutex;
    int input_fd;
    OHNativeWindow *window;
    int buf_w;
    int buf_h;

    uint32_t frame_count;
    int last_width;
    int last_height;
    int client_count;
    char socket_path[256];
    char abstract_name[64];
    uint32_t serial;
};

struct hd_surface {
    struct wl_resource *resource;
    struct wl_resource *pending_buffer;
    struct wl_resource *current_buffer;
    struct wl_list frame_callbacks;
    struct hd_xdg_surface *xdg_surface;
};

struct hd_frame_cb {
    struct wl_resource *resource;
    struct wl_list link;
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
    char *title;
    char *app_id;
};

static struct hd_server g_server = {
    .display = NULL,
    .loop = NULL,
    .running = false,
    .abs_fd = -1,
    .tcp_listen_fd = -1,
    .input_listen_fd = -1,
    .abs_source = NULL,
    .input_fd = -1,
    .window = NULL,
    .buf_w = 0,
    .buf_h = 0,
    .frame_count = 0,
    .last_width = 0,
    .last_height = 0,
    .client_count = 0,
    .serial = 1,
};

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
    const uint8x16_t alpha_ff = vdupq_n_u8(0xFF);
#endif
    for (uint32_t y = 0; y < copy_h; y++) {
        const uint8_t *srow = src + (size_t)y * (size_t)src_stride;
        uint8_t *drow = dst + (size_t)y * (size_t)dst_stride;
        uint32_t x = 0;
#if defined(__ARM_NEON) || defined(__aarch64__)
        for (; x + 16 <= copy_w; x += 16) {
            uint8x16x4_t bgra = vld4q_u8(srow + (size_t)x * 4);
            uint8x16x4_t rgba;
            rgba.val[0] = bgra.val[2];
            rgba.val[1] = bgra.val[1];
            rgba.val[2] = bgra.val[0];
            rgba.val[3] = alpha_ff;
            vst4q_u8(drow + (size_t)x * 4, rgba);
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

static void surface_frame(struct wl_client *client, struct wl_resource *resource, uint32_t callback_id) {
    struct hd_surface *surface = wl_resource_get_user_data(resource);
    if (!surface) return;
    struct hd_frame_cb *cb = calloc(1, sizeof(*cb));
    if (!cb) return;
    cb->resource = wl_resource_create(client, &wl_callback_interface, 1, callback_id);
    wl_list_insert(&surface->frame_callbacks, &cb->link);
}

static void surface_set_opaque_region(struct wl_client *client, struct wl_resource *resource, struct wl_resource *region) {
    (void)client; (void)resource; (void)region;
}

static void surface_set_input_region(struct wl_client *client, struct wl_resource *resource, struct wl_resource *region) {
    (void)client; (void)resource; (void)region;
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

            g_server.frame_count++;
            g_server.last_width = width;
            g_server.last_height = height;

            if (g_server.frame_count <= 5 || g_server.frame_count % 60 == 0) {
                LOGI("Frame #%{public}u: %{public}dx%{public}d stride=%{public}d fmt=0x%{public}08x",
                     g_server.frame_count, width, height, stride, format);
            }

            pthread_mutex_lock(&g_server.window_mutex);
            OHNativeWindow *win = g_server.window;
            if (win) {
                if (g_server.buf_w != width || g_server.buf_h != height) {
                    OH_NativeWindow_NativeWindowHandleOpt(win, SET_BUFFER_GEOMETRY, width, height);
                    OH_NativeWindow_NativeWindowHandleOpt(win, SET_FORMAT, NATIVEBUFFER_PIXEL_FMT_RGBA_8888);
                    g_server.buf_w = width;
                    g_server.buf_h = height;
                    LOGI("NativeWindow buffer geometry set to %{public}dx%{public}d", width, height);
                }

                OHNativeWindowBuffer *nw_buf = NULL;
                int fenceFd = -1;
                int32_t rc = OH_NativeWindow_NativeWindowRequestBuffer(win, &nw_buf, &fenceFd);
                if (rc == 0 && nw_buf) {
                    BufferHandle *h = OH_NativeWindow_GetBufferHandleFromNative(nw_buf);
                    if (h) {
                        void *dst = h->virAddr;
                        bool mapped = false;
                        size_t bytes = (h->size > 0) ? (size_t)h->size : (size_t)h->stride * h->height;
                        if (!dst && h->fd >= 0) {
                            dst = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, h->fd, 0);
                            mapped = (dst != MAP_FAILED);
                        }
                        if (dst && dst != MAP_FAILED) {
                            blit_xrgb_to_rgba_safe(pixels, (uint32_t)width, (uint32_t)height, (uint32_t)stride,
                                                   (size_t)height * (size_t)stride,
                                                   (uint8_t *)dst, h->width, h->height, h->stride, bytes);
                            if (mapped) {
                                munmap(dst, bytes);
                            }
                        }
                    }
                    Region region = { .rects = NULL, .rectNumber = 0 };
                    OH_NativeWindow_NativeWindowFlushBuffer(win, nw_buf, fenceFd, region);
                } else {
                    if (fenceFd >= 0) close(fenceFd);
                }
            }
            pthread_mutex_unlock(&g_server.window_mutex);

            wl_shm_buffer_end_access(shm);
            wl_buffer_send_release(surface->current_buffer);

            // Respond to all frame callbacks
            struct hd_frame_cb *cb, *tmp;
            wl_list_for_each_safe(cb, tmp, &surface->frame_callbacks, link) {
                wl_callback_send_done(cb->resource, 16);
                wl_resource_destroy(cb->resource);
                free(cb);
            }
            wl_list_init(&surface->frame_callbacks);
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

static void surface_resource_destroy(struct wl_resource *resource) {
    struct hd_surface *surface = wl_resource_get_user_data(resource);
    if (surface) {
        struct hd_frame_cb *cb, *tmp;
        wl_list_for_each_safe(cb, tmp, &surface->frame_callbacks, link) {
            wl_resource_destroy(cb->resource);
            free(cb);
        }
        free(surface);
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
    surface->resource = wl_resource_create(client, &wl_surface_interface, 4, id);
    wl_resource_set_implementation(surface->resource, &surface_implementation, surface, surface_resource_destroy);
}

static void compositor_create_region(struct wl_client *client, struct wl_resource *resource, uint32_t id) {
    (void)resource;
    struct wl_resource *res = wl_resource_create(client, &wl_region_interface, 1, id);
    wl_resource_set_implementation(res, NULL, NULL, NULL);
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
static void subcompositor_destroy(struct wl_client *client, struct wl_resource *resource) {
    (void)client;
    wl_resource_destroy(resource);
}

static void subcompositor_get_subsurface(struct wl_client *client, struct wl_resource *resource,
                                         uint32_t id, struct wl_resource *surface, struct wl_resource *parent) {
    (void)resource; (void)surface; (void)parent;
    struct wl_resource *res = wl_resource_create(client, &wl_subsurface_interface, 1, id);
    wl_resource_set_implementation(res, NULL, NULL, NULL);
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
static void xdg_wm_base_destroy(struct wl_client *client, struct wl_resource *resource) {
    (void)client;
    wl_resource_destroy(resource);
}

static void xdg_wm_base_create_positioner(struct wl_client *client, struct wl_resource *resource, uint32_t id) {
    (void)resource;
    struct wl_resource *res = wl_resource_create(client, &xdg_positioner_interface, 1, id);
    wl_resource_set_implementation(res, NULL, NULL, NULL);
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

static void xdg_toplevel_resource_destroy(struct wl_resource *resource) {
    struct hd_xdg_toplevel *toplevel = wl_resource_get_user_data(resource);
    if (toplevel) {
        free(toplevel->title);
        free(toplevel->app_id);
        if (toplevel->xdg_surface) {
            toplevel->xdg_surface->toplevel = NULL;
        }
        free(toplevel);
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

    toplevel->resource = wl_resource_create(client, &xdg_toplevel_interface, 1, id);
    wl_resource_set_implementation(toplevel->resource, &xdg_toplevel_implementation, toplevel, xdg_toplevel_resource_destroy);

    struct wl_array states;
    wl_array_init(&states);
    xdg_toplevel_send_configure(toplevel->resource, 0, 0, &states);
    wl_array_release(&states);
    xdg_surface_send_configure(xdg_surface->resource, ++g_server.serial);
}

static void xdg_surface_get_popup(struct wl_client *client, struct wl_resource *resource,
                                  uint32_t id, struct wl_resource *parent, struct wl_resource *positioner) {
    (void)resource; (void)parent; (void)positioner;
    struct wl_resource *res = wl_resource_create(client, &xdg_popup_interface, 1, id);
    wl_resource_set_implementation(res, NULL, NULL, NULL);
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
static void seat_get_pointer(struct wl_client *client, struct wl_resource *resource, uint32_t id) {
    (void)resource;
    struct wl_resource *res = wl_resource_create(client, &wl_pointer_interface, 1, id);
    wl_resource_set_implementation(res, NULL, NULL, NULL);
}

static void seat_get_keyboard(struct wl_client *client, struct wl_resource *resource, uint32_t id) {
    (void)resource;
    struct wl_resource *res = wl_resource_create(client, &wl_keyboard_interface, 1, id);
    wl_resource_set_implementation(res, NULL, NULL, NULL);
}

static void seat_get_touch(struct wl_client *client, struct wl_resource *resource, uint32_t id) {
    (void)resource;
    struct wl_resource *res = wl_resource_create(client, &wl_touch_interface, 1, id);
    wl_resource_set_implementation(res, NULL, NULL, NULL);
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
static void output_bind(struct wl_client *client, void *data, uint32_t version, uint32_t id) {
    (void)data;
    struct wl_resource *resource = wl_resource_create(client, &wl_output_interface, version < 2 ? version : 2, id);
    wl_resource_set_implementation(resource, NULL, NULL, NULL);
    wl_output_send_geometry(resource, 0, 0, 300, 200, WL_OUTPUT_SUBPIXEL_NONE, "Huawei", "MateBook", WL_OUTPUT_TRANSFORM_NORMAL);
    wl_output_send_mode(resource, WL_OUTPUT_MODE_CURRENT | WL_OUTPUT_MODE_PREFERRED, 2880, 1920, 60000);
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
    g_server.tcp_listen_fd = listen_fd;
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
        close(client_fd);
        if (g_server.client_count > 0) g_server.client_count--;
    }

    free(rx_buf);
    close(listen_fd);
    g_server.tcp_listen_fd = -1;
    return NULL;
}

/* === TCP Input Server (listens on 127.0.0.1:8346; standalone hd_compositor connects in) === */
static void *input_server_thread_func(void *arg) {
    (void)arg;
    int listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd < 0) {
        LOGE("input_server socket failed: %{public}s", strerror(errno));
        return NULL;
    }
    int opt = 1;
    setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in sin;
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_addr.s_addr = inet_addr("127.0.0.1");
    sin.sin_port = htons(8346);

    if (bind(listen_fd, (struct sockaddr *)&sin, sizeof(sin)) < 0 || listen(listen_fd, 4) < 0) {
        LOGE("input_server bind/listen 8346 failed: %{public}s", strerror(errno));
        close(listen_fd);
        return NULL;
    }
    g_server.input_listen_fd = listen_fd;
    LOGI("input_server listening on 127.0.0.1:8346");

    while (g_server.running) {
        struct sockaddr_in caddr;
        socklen_t clen = sizeof(caddr);
        int cfd = accept(listen_fd, (struct sockaddr *)&caddr, &clen);
        if (cfd < 0) {
            if (!g_server.running) break;
            continue;
        }
        int nodelay = 1;
        setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
        LOGI("input_server: compositor connected from %{public}s:%{public}d (fd=%{public}d)",
             inet_ntoa(caddr.sin_addr), ntohs(caddr.sin_port), cfd);

        pthread_mutex_lock(&g_server.input_mutex);
        if (g_server.input_fd >= 0) {
            close(g_server.input_fd);
        }
        g_server.input_fd = cfd;
        pthread_mutex_unlock(&g_server.input_mutex);
    }

    close(listen_fd);
    g_server.input_listen_fd = -1;
    return NULL;
}

/* === Compositor Background Thread === */
static void *compositor_thread_func(void *arg) {
    (void)arg;
    LOGI("hd_compositor thread starting event loop");
    wl_display_run(g_server.display);
    LOGI("hd_compositor thread exited event loop");
    return NULL;
}

/* === Public API === */
int hd_compositor_start(const char *files_dir, const char *socket_name, const char *abstract_name) {
    if (g_server.running) {
        LOGW("hd_compositor already running");
        return 0;
    }

    signal(SIGPIPE, SIG_IGN);
    pthread_mutex_init(&g_server.window_mutex, NULL);
    pthread_mutex_init(&g_server.input_mutex, NULL);
    g_server.input_fd = -1;

    g_server.display = wl_display_create();
    if (!g_server.display) {
        LOGE("wl_display_create failed");
        return -1;
    }

    g_server.loop = wl_display_get_event_loop(g_server.display);
    if (!g_server.loop) {
        LOGE("wl_display_get_event_loop failed");
        wl_display_destroy(g_server.display);
        g_server.display = NULL;
        return -1;
    }

    if (files_dir && socket_name) {
        setenv("XDG_RUNTIME_DIR", files_dir, 1);
        if (wl_display_add_socket(g_server.display, socket_name) < 0) {
            LOGW("wl_display_add_socket(%{public}s) failed: %{public}s", socket_name, strerror(errno));
        } else {
            snprintf(g_server.socket_path, sizeof(g_server.socket_path), "%s/%s", files_dir, socket_name);
            chmod(g_server.socket_path, 0777);
            LOGI("Filesystem socket listening at %{public}s", g_server.socket_path);
        }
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
        LOGE("pthread_create failed: %{public}s", strerror(rc));
        g_server.running = false;
        return -1;
    }

    pthread_create(&g_server.present_thread, NULL, present_thread_func, NULL);
    pthread_create(&g_server.tcp_thread, NULL, tcp_receiver_thread_func, NULL);
    pthread_create(&g_server.input_thread, NULL, input_server_thread_func, NULL);

    LOGI("hd_compositor started successfully");
    return 0;
}

void hd_compositor_stop(void) {
    if (!g_server.running) return;

    LOGI("hd_compositor stopping");
    g_server.running = false;

    if (g_server.display) {
        wl_display_terminate(g_server.display);
    }

    if (g_server.tcp_listen_fd >= 0) {
        shutdown(g_server.tcp_listen_fd, SHUT_RDWR);
        close(g_server.tcp_listen_fd);
        g_server.tcp_listen_fd = -1;
    }
    if (g_server.input_listen_fd >= 0) {
        shutdown(g_server.input_listen_fd, SHUT_RDWR);
        close(g_server.input_listen_fd);
        g_server.input_listen_fd = -1;
    }
    pthread_join(g_server.tcp_thread, NULL);
    pthread_mutex_lock(&g_shadow.mtx);
    pthread_cond_broadcast(&g_shadow.cv);
    pthread_mutex_unlock(&g_shadow.mtx);
    pthread_join(g_server.present_thread, NULL);
    pthread_join(g_server.input_thread, NULL);

    pthread_join(g_server.thread, NULL);

    if (g_server.abs_source) {
        wl_event_source_remove(g_server.abs_source);
        g_server.abs_source = NULL;
    }
    if (g_server.abs_fd >= 0) {
        close(g_server.abs_fd);
        g_server.abs_fd = -1;
    }

    if (g_server.display) {
        wl_display_destroy(g_server.display);
        g_server.display = NULL;
    }

    pthread_mutex_lock(&g_server.input_mutex);
    if (g_server.input_fd >= 0) {
        close(g_server.input_fd);
        g_server.input_fd = -1;
    }
    pthread_mutex_unlock(&g_server.input_mutex);
    pthread_mutex_destroy(&g_server.input_mutex);
    pthread_mutex_destroy(&g_server.window_mutex);
    LOGI("hd_compositor stopped");
}

void hd_compositor_set_window(OHNativeWindow *window) {
    pthread_mutex_lock(&g_server.window_mutex);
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
    stats->client_count = g_server.client_count;
    strncpy(stats->socket_path, g_server.socket_path, sizeof(stats->socket_path) - 1);
    strncpy(stats->abstract_name, g_server.abstract_name, sizeof(stats->abstract_name) - 1);
}

struct __attribute__((packed)) hd_input_pkt {
    uint32_t magic;
    uint32_t type;
    int32_t  a;
    int32_t  b;
};

void hd_compositor_send_input(uint32_t type, int32_t a, int32_t b) {
    if (!g_server.running) return;
    struct hd_input_pkt pkt = {
        .magic = 0x4844494Eu,
        .type = type,
        .a = a,
        .b = b,
    };

    pthread_mutex_lock(&g_server.input_mutex);
    if (g_server.input_fd >= 0) {
        ssize_t n = send(g_server.input_fd, &pkt, sizeof(pkt), MSG_NOSIGNAL | MSG_DONTWAIT);
        if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
            LOGW("input_server: send failed (%{public}s), closing client", strerror(errno));
            close(g_server.input_fd);
            g_server.input_fd = -1;
        }
    }
    pthread_mutex_unlock(&g_server.input_mutex);
}
