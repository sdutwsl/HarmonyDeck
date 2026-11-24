#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <signal.h>
#include <errno.h>
#include <time.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <wayland-server.h>
#include "xdg-shell-server-protocol.h"
#include "viewporter-server-protocol.h"
#include "pointer-constraints-unstable-v1-server-protocol.h"
#include "relative-pointer-unstable-v1-server-protocol.h"

struct hd_server {
    struct wl_display *display;
    struct wl_event_loop *loop;
    const char *socket_name;
    const char *dump_ppm_path;
    int tcp_fd;
    int max_frames;
    int timeout_sec;
    int frame_count;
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
    .socket_name = "wayland-0",
    .dump_ppm_path = NULL,
    .tcp_fd = -1,
    .max_frames = 1,
    .timeout_sec = 25,
    .frame_count = 0,
    .serial = 1,
};

static void dump_ppm(const char *filename, int width, int height, int stride, uint32_t format, const uint8_t *data) {
    FILE *f = fopen(filename, "wb");
    if (!f) {
        fprintf(stderr, "Failed to open PPM file: %s\n", filename);
        return;
    }
    fprintf(f, "P6\n%d %d\n255\n", width, height);
    for (int y = 0; y < height; y++) {
        const uint32_t *row = (const uint32_t *)(data + y * stride);
        for (int x = 0; x < width; x++) {
            uint32_t pixel = row[x];
            // Format is usually ARGB8888 or XRGB8888: 0xAARRGGBB
            uint8_t r = (pixel >> 16) & 0xFF;
            uint8_t g = (pixel >> 8) & 0xFF;
            uint8_t b = pixel & 0xFF;
            fputc(r, f);
            fputc(g, f);
            fputc(b, f);
        }
    }
    fclose(f);
    fprintf(stderr, "HD_COMPOSITOR: Dumped %dx%d PPM to %s\n", width, height, filename);
}

/* === wl_surface callbacks === */
static void surface_destroy(struct wl_client *client, struct wl_resource *resource) {
    wl_resource_destroy(resource);
}

static void surface_attach(struct wl_client *client, struct wl_resource *resource,
                           struct wl_resource *buffer, int32_t x, int32_t y) {
    struct hd_surface *surface = wl_resource_get_user_data(resource);
    surface->pending_buffer = buffer;
}

static void surface_damage(struct wl_client *client, struct wl_resource *resource,
                           int32_t x, int32_t y, int32_t width, int32_t height) {
    (void)client; (void)resource; (void)x; (void)y; (void)width; (void)height;
}

static void surface_frame(struct wl_client *client, struct wl_resource *resource, uint32_t callback_id) {
    struct hd_surface *surface = wl_resource_get_user_data(resource);
    struct hd_frame_cb *cb = calloc(1, sizeof(*cb));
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

            uint32_t non_zero = 0;
            const uint32_t *p = (const uint32_t *)pixels;
            int count = (height * stride) / 4;
            for (int i = 0; i < count; i++) {
                if (p[i] != 0) non_zero++;
            }

            g_server.frame_count++;
            fprintf(stderr, "HD_COMPOSITOR_FRAME: #%d %dx%d stride=%d fmt=0x%08x non_zero_pixels=%u/%d\n",
                    g_server.frame_count, width, height, stride, format, non_zero, count);

            if (g_server.dump_ppm_path) {
                dump_ppm(g_server.dump_ppm_path, width, height, stride, format, pixels);
            }

            if (g_server.tcp_fd >= 0) {
                struct __attribute__((packed)) {
                    uint32_t magic;
                    uint32_t width;
                    uint32_t height;
                    uint32_t stride;
                    uint32_t format;
                    uint32_t data_len;
                } hdr = {
                    .magic = 0x48444652,
                    .width = width,
                    .height = height,
                    .stride = stride,
                    .format = format,
                    .data_len = height * stride,
                };
                write(g_server.tcp_fd, &hdr, sizeof(hdr));
                write(g_server.tcp_fd, pixels, hdr.data_len);
                uint32_t ack = 0;
                read(g_server.tcp_fd, &ack, sizeof(ack));
                fprintf(stderr, "HD_COMPOSITOR: Sent frame #%d to TCP sink, ack=%u\n", g_server.frame_count, ack);
            }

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

            if (g_server.frame_count >= g_server.max_frames) {
                fprintf(stderr, "HD_COMPOSITOR_SUCCESS: Reached target %d frames, terminating display loop.\n",
                        g_server.frame_count);
                wl_display_terminate(g_server.display);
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

static void surface_offset(struct wl_client *client, struct wl_resource *resource, int32_t x, int32_t y) {
    (void)client; (void)resource; (void)x; (void)y;
}

static const struct wl_surface_interface surface_implementation = {
    surface_destroy,
    surface_attach,
    surface_damage,
    surface_frame,
    surface_set_opaque_region,
    surface_set_input_region,
    surface_commit,
    surface_set_buffer_transform,
    surface_set_buffer_scale,
    surface_damage_buffer,
    surface_offset,
};

static void surface_resource_destroy(struct wl_resource *resource) {
    struct hd_surface *surface = wl_resource_get_user_data(resource);
    struct hd_frame_cb *cb, *tmp;
    wl_list_for_each_safe(cb, tmp, &surface->frame_callbacks, link) {
        wl_resource_destroy(cb->resource);
        free(cb);
    }
    free(surface);
}

/* === wl_compositor callbacks === */
static void compositor_create_surface(struct wl_client *client, struct wl_resource *resource, uint32_t id) {
    struct hd_surface *surface = calloc(1, sizeof(*surface));
    wl_list_init(&surface->frame_callbacks);
    surface->resource = wl_resource_create(client, &wl_surface_interface, wl_resource_get_version(resource), id);
    wl_resource_set_implementation(surface->resource, &surface_implementation, surface, surface_resource_destroy);
}

static void region_destroy(struct wl_client *client, struct wl_resource *resource) {
    wl_resource_destroy(resource);
}
static void region_add(struct wl_client *c, struct wl_resource *r, int32_t x, int32_t y, int32_t w, int32_t h) {
    (void)c; (void)r; (void)x; (void)y; (void)w; (void)h;
}
static void region_subtract(struct wl_client *c, struct wl_resource *r, int32_t x, int32_t y, int32_t w, int32_t h) {
    (void)c; (void)r; (void)x; (void)y; (void)w; (void)h;
}
static const struct wl_region_interface region_implementation = {
    region_destroy,
    region_add,
    region_subtract,
};

static void compositor_create_region(struct wl_client *client, struct wl_resource *resource, uint32_t id) {
    struct wl_resource *region = wl_resource_create(client, &wl_region_interface, 1, id);
    wl_resource_set_implementation(region, &region_implementation, NULL, NULL);
}

static const struct wl_compositor_interface compositor_implementation = {
    compositor_create_surface,
    compositor_create_region,
};

static void compositor_bind(struct wl_client *client, void *data, uint32_t version, uint32_t id) {
    (void)data;
    struct wl_resource *res = wl_resource_create(client, &wl_compositor_interface, version, id);
    wl_resource_set_implementation(res, &compositor_implementation, NULL, NULL);
}

/* === wl_subcompositor callbacks === */
static void subsurface_destroy(struct wl_client *c, struct wl_resource *r) { wl_resource_destroy(r); }
static void subsurface_set_position(struct wl_client *c, struct wl_resource *r, int32_t x, int32_t y) {
    (void)c; (void)r; (void)x; (void)y;
}
static void subsurface_place_above(struct wl_client *c, struct wl_resource *r, struct wl_resource *sibling) {
    (void)c; (void)r; (void)sibling;
}
static void subsurface_place_below(struct wl_client *c, struct wl_resource *r, struct wl_resource *sibling) {
    (void)c; (void)r; (void)sibling;
}
static void subsurface_set_sync(struct wl_client *c, struct wl_resource *r) { (void)c; (void)r; }
static void subsurface_set_desync(struct wl_client *c, struct wl_resource *r) { (void)c; (void)r; }

static const struct wl_subsurface_interface subsurface_implementation = {
    subsurface_destroy,
    subsurface_set_position,
    subsurface_place_above,
    subsurface_place_below,
    subsurface_set_sync,
    subsurface_set_desync,
};

static void subcompositor_destroy(struct wl_client *c, struct wl_resource *r) { wl_resource_destroy(r); }
static void subcompositor_get_subsurface(struct wl_client *c, struct wl_resource *r, uint32_t id,
                                         struct wl_resource *surface, struct wl_resource *parent) {
    (void)parent;
    struct wl_resource *subres = wl_resource_create(c, &wl_subsurface_interface, wl_resource_get_version(r), id);
    wl_resource_set_implementation(subres, &subsurface_implementation, surface, NULL);
}

static const struct wl_subcompositor_interface subcompositor_implementation = {
    subcompositor_destroy,
    subcompositor_get_subsurface,
};

static void subcompositor_bind(struct wl_client *client, void *data, uint32_t version, uint32_t id) {
    (void)data;
    struct wl_resource *res = wl_resource_create(client, &wl_subcompositor_interface, version, id);
    wl_resource_set_implementation(res, &subcompositor_implementation, NULL, NULL);
}

/* === xdg_toplevel callbacks === */
static void xdg_toplevel_destroy(struct wl_client *c, struct wl_resource *r) { wl_resource_destroy(r); }
static void xdg_toplevel_set_parent(struct wl_client *c, struct wl_resource *r, struct wl_resource *parent) { (void)c; (void)r; (void)parent; }
static void xdg_toplevel_set_title(struct wl_client *c, struct wl_resource *r, const char *title) {
    (void)c;
    struct hd_xdg_toplevel *tl = wl_resource_get_user_data(r);
    free(tl->title);
    tl->title = strdup(title);
    fprintf(stderr, "HD_COMPOSITOR_TOPLEVEL: title = '%s'\n", title);
}
static void xdg_toplevel_set_app_id(struct wl_client *c, struct wl_resource *r, const char *app_id) {
    (void)c;
    struct hd_xdg_toplevel *tl = wl_resource_get_user_data(r);
    free(tl->app_id);
    tl->app_id = strdup(app_id);
    fprintf(stderr, "HD_COMPOSITOR_TOPLEVEL: app_id = '%s'\n", app_id);
}
static void xdg_toplevel_show_window_menu(struct wl_client *c, struct wl_resource *r, struct wl_resource *seat, uint32_t serial, int32_t x, int32_t y) {
    (void)c; (void)r; (void)seat; (void)serial; (void)x; (void)y;
}
static void xdg_toplevel_move(struct wl_client *c, struct wl_resource *r, struct wl_resource *seat, uint32_t serial) {
    (void)c; (void)r; (void)seat; (void)serial;
}
static void xdg_toplevel_resize(struct wl_client *c, struct wl_resource *r, struct wl_resource *seat, uint32_t serial, uint32_t edges) {
    (void)c; (void)r; (void)seat; (void)serial; (void)edges;
}
static void xdg_toplevel_set_max_size(struct wl_client *c, struct wl_resource *r, int32_t width, int32_t height) {
    (void)c; (void)r; (void)width; (void)height;
}
static void xdg_toplevel_set_min_size(struct wl_client *c, struct wl_resource *r, int32_t width, int32_t height) {
    (void)c; (void)r; (void)width; (void)height;
}
static void xdg_toplevel_set_maximized(struct wl_client *c, struct wl_resource *r) { (void)c; (void)r; }
static void xdg_toplevel_unset_maximized(struct wl_client *c, struct wl_resource *r) { (void)c; (void)r; }
static void xdg_toplevel_set_fullscreen(struct wl_client *c, struct wl_resource *r, struct wl_resource *output) {
    (void)c; (void)r; (void)output;
}
static void xdg_toplevel_unset_fullscreen(struct wl_client *c, struct wl_resource *r) { (void)c; (void)r; }
static void xdg_toplevel_set_minimized(struct wl_client *c, struct wl_resource *r) { (void)c; (void)r; }

static const struct xdg_toplevel_interface xdg_toplevel_implementation = {
    xdg_toplevel_destroy,
    xdg_toplevel_set_parent,
    xdg_toplevel_set_title,
    xdg_toplevel_set_app_id,
    xdg_toplevel_show_window_menu,
    xdg_toplevel_move,
    xdg_toplevel_resize,
    xdg_toplevel_set_max_size,
    xdg_toplevel_set_min_size,
    xdg_toplevel_set_maximized,
    xdg_toplevel_unset_maximized,
    xdg_toplevel_set_fullscreen,
    xdg_toplevel_unset_fullscreen,
    xdg_toplevel_set_minimized,
};

static void xdg_toplevel_resource_destroy(struct wl_resource *resource) {
    struct hd_xdg_toplevel *tl = wl_resource_get_user_data(resource);
    free(tl->title);
    free(tl->app_id);
    free(tl);
}

/* === xdg_surface callbacks === */
static void xdg_surface_destroy(struct wl_client *c, struct wl_resource *r) { wl_resource_destroy(r); }

static void xdg_surface_get_toplevel(struct wl_client *client, struct wl_resource *resource, uint32_t id) {
    struct hd_xdg_surface *xdg_surface = wl_resource_get_user_data(resource);
    struct hd_xdg_toplevel *toplevel = calloc(1, sizeof(*toplevel));
    toplevel->xdg_surface = xdg_surface;
    toplevel->resource = wl_resource_create(client, &xdg_toplevel_interface, wl_resource_get_version(resource), id);
    wl_resource_set_implementation(toplevel->resource, &xdg_toplevel_implementation, toplevel, xdg_toplevel_resource_destroy);
    xdg_surface->toplevel = toplevel;

    struct wl_array states;
    wl_array_init(&states);
    xdg_toplevel_send_configure(toplevel->resource, 0, 0, &states);
    wl_array_release(&states);

    uint32_t serial = ++g_server.serial;
    xdg_surface_send_configure(xdg_surface->resource, serial);
}

static void xdg_surface_get_popup(struct wl_client *c, struct wl_resource *r, uint32_t id,
                                  struct wl_resource *parent, struct wl_resource *positioner) {
    (void)c; (void)r; (void)id; (void)parent; (void)positioner;
}

static void xdg_surface_set_window_geometry(struct wl_client *c, struct wl_resource *r,
                                            int32_t x, int32_t y, int32_t width, int32_t height) {
    (void)c; (void)r; (void)x; (void)y; (void)width; (void)height;
}

static void xdg_surface_ack_configure(struct wl_client *c, struct wl_resource *r, uint32_t serial) {
    (void)c; (void)serial;
    struct hd_xdg_surface *xdg_surface = wl_resource_get_user_data(r);
    xdg_surface->configured = 1;
}

static const struct xdg_surface_interface xdg_surface_implementation = {
    xdg_surface_destroy,
    xdg_surface_get_toplevel,
    xdg_surface_get_popup,
    xdg_surface_set_window_geometry,
    xdg_surface_ack_configure,
};

static void xdg_surface_resource_destroy(struct wl_resource *resource) {
    struct hd_xdg_surface *s = wl_resource_get_user_data(resource);
    free(s);
}

/* === xdg_wm_base callbacks === */
static void wm_base_destroy(struct wl_client *c, struct wl_resource *r) { wl_resource_destroy(r); }

static void wm_base_create_positioner(struct wl_client *c, struct wl_resource *r, uint32_t id) {
    (void)r;
    struct wl_resource *pos = wl_resource_create(c, &xdg_positioner_interface, 1, id);
    wl_resource_set_implementation(pos, NULL, NULL, NULL);
}

static void wm_base_get_xdg_surface(struct wl_client *client, struct wl_resource *resource,
                                    uint32_t id, struct wl_resource *surface_res) {
    struct hd_surface *surface = wl_resource_get_user_data(surface_res);
    struct hd_xdg_surface *xdg_surface = calloc(1, sizeof(*xdg_surface));
    xdg_surface->surface = surface;
    xdg_surface->resource = wl_resource_create(client, &xdg_surface_interface, wl_resource_get_version(resource), id);
    wl_resource_set_implementation(xdg_surface->resource, &xdg_surface_implementation, xdg_surface, xdg_surface_resource_destroy);
    surface->xdg_surface = xdg_surface;
}

static void wm_base_pong(struct wl_client *c, struct wl_resource *r, uint32_t serial) {
    (void)c; (void)r; (void)serial;
}

static const struct xdg_wm_base_interface wm_base_implementation = {
    wm_base_destroy,
    wm_base_create_positioner,
    wm_base_get_xdg_surface,
    wm_base_pong,
};

static void wm_base_bind(struct wl_client *client, void *data, uint32_t version, uint32_t id) {
    (void)data;
    struct wl_resource *res = wl_resource_create(client, &xdg_wm_base_interface, version, id);
    wl_resource_set_implementation(res, &wm_base_implementation, NULL, NULL);
}

/* === wl_output callbacks === */
static void output_release(struct wl_client *c, struct wl_resource *r) {
    (void)c;
    wl_resource_destroy(r);
}
static const struct wl_output_interface output_implementation = {
    output_release,
};

static void output_bind(struct wl_client *client, void *data, uint32_t version, uint32_t id) {
    (void)data;
    struct wl_resource *res = wl_resource_create(client, &wl_output_interface, version, id);
    wl_resource_set_implementation(res, &output_implementation, NULL, NULL);

    wl_output_send_geometry(res, 0, 0, 300, 200, WL_OUTPUT_SUBPIXEL_NONE, "Huawei", "MateBook Pro", WL_OUTPUT_TRANSFORM_NORMAL);
    wl_output_send_mode(res, WL_OUTPUT_MODE_CURRENT | WL_OUTPUT_MODE_PREFERRED, 1920, 1080, 60000);
    if (version >= 2) wl_output_send_scale(res, 1);
    if (version >= 4) {
        wl_output_send_name(res, "eDP-1");
        wl_output_send_description(res, "Huawei MateBook Pro Display");
    }
    if (version >= 2) wl_output_send_done(res);
}

/* === wl_seat callbacks === */
static void pointer_set_cursor(struct wl_client *c, struct wl_resource *r, uint32_t serial,
                               struct wl_resource *surface, int32_t hotspot_x, int32_t hotspot_y) {
    (void)c; (void)r; (void)serial; (void)surface; (void)hotspot_x; (void)hotspot_y;
}
static void pointer_release(struct wl_client *c, struct wl_resource *r) { wl_resource_destroy(r); }
static const struct wl_pointer_interface pointer_implementation = {
    pointer_set_cursor,
    pointer_release,
};

static void seat_get_pointer(struct wl_client *client, struct wl_resource *resource, uint32_t id) {
    struct wl_resource *res = wl_resource_create(client, &wl_pointer_interface, wl_resource_get_version(resource), id);
    wl_resource_set_implementation(res, &pointer_implementation, NULL, NULL);
}

static void keyboard_release(struct wl_client *c, struct wl_resource *r) { wl_resource_destroy(r); }
static const struct wl_keyboard_interface keyboard_implementation = {
    keyboard_release,
};

static void seat_get_keyboard(struct wl_client *client, struct wl_resource *resource, uint32_t id) {
    struct wl_resource *res = wl_resource_create(client, &wl_keyboard_interface, wl_resource_get_version(resource), id);
    wl_resource_set_implementation(res, &keyboard_implementation, NULL, NULL);
}

static void seat_get_touch(struct wl_client *c, struct wl_resource *r, uint32_t id) { (void)c; (void)r; (void)id; }
static void seat_release(struct wl_client *c, struct wl_resource *r) { wl_resource_destroy(r); }

static const struct wl_seat_interface seat_implementation = {
    seat_get_pointer,
    seat_get_keyboard,
    seat_get_touch,
    seat_release,
};

static void seat_bind(struct wl_client *client, void *data, uint32_t version, uint32_t id) {
    (void)data;
    struct wl_resource *res = wl_resource_create(client, &wl_seat_interface, version, id);
    wl_resource_set_implementation(res, &seat_implementation, NULL, NULL);
    wl_seat_send_capabilities(res, WL_SEAT_CAPABILITY_POINTER);
    if (version >= 2) wl_seat_send_name(res, "seat0");
}

/* === wp_viewporter callbacks === */
static void viewport_destroy(struct wl_client *c, struct wl_resource *r) { wl_resource_destroy(r); }
static void viewport_set_source(struct wl_client *c, struct wl_resource *r, wl_fixed_t x, wl_fixed_t y, wl_fixed_t w, wl_fixed_t h) {
    (void)c; (void)r; (void)x; (void)y; (void)w; (void)h;
}
static void viewport_set_destination(struct wl_client *c, struct wl_resource *r, int32_t w, int32_t h) {
    (void)c; (void)r; (void)w; (void)h;
}
static const struct wp_viewport_interface viewport_implementation = {
    viewport_destroy,
    viewport_set_source,
    viewport_set_destination,
};

static void viewporter_destroy(struct wl_client *c, struct wl_resource *r) { wl_resource_destroy(r); }
static void viewporter_get_viewport(struct wl_client *c, struct wl_resource *r, uint32_t id, struct wl_resource *surface) {
    (void)surface;
    struct wl_resource *res = wl_resource_create(c, &wp_viewport_interface, wl_resource_get_version(r), id);
    wl_resource_set_implementation(res, &viewport_implementation, NULL, NULL);
}
static const struct wp_viewporter_interface viewporter_implementation = {
    viewporter_destroy,
    viewporter_get_viewport,
};
static void viewporter_bind(struct wl_client *client, void *data, uint32_t version, uint32_t id) {
    (void)data;
    struct wl_resource *res = wl_resource_create(client, &wp_viewporter_interface, version, id);
    wl_resource_set_implementation(res, &viewporter_implementation, NULL, NULL);
}

/* === zwp_pointer_constraints_v1 callbacks === */
static void locked_pointer_destroy(struct wl_client *c, struct wl_resource *r) { (void)c; wl_resource_destroy(r); }
static void locked_pointer_set_cursor_position_hint(struct wl_client *c, struct wl_resource *r, wl_fixed_t x, wl_fixed_t y) {
    (void)c; (void)r; (void)x; (void)y;
}
static void locked_pointer_set_region(struct wl_client *c, struct wl_resource *r, struct wl_resource *region) {
    (void)c; (void)r; (void)region;
}
static const struct zwp_locked_pointer_v1_interface locked_pointer_implementation = {
    locked_pointer_destroy,
    locked_pointer_set_cursor_position_hint,
    locked_pointer_set_region,
};

static void confined_pointer_destroy(struct wl_client *c, struct wl_resource *r) { (void)c; wl_resource_destroy(r); }
static void confined_pointer_set_region(struct wl_client *c, struct wl_resource *r, struct wl_resource *region) {
    (void)c; (void)r; (void)region;
}
static const struct zwp_confined_pointer_v1_interface confined_pointer_implementation = {
    confined_pointer_destroy,
    confined_pointer_set_region,
};

static void pointer_constraints_destroy(struct wl_client *c, struct wl_resource *r) { (void)c; wl_resource_destroy(r); }
static void pointer_constraints_lock_pointer(struct wl_client *c, struct wl_resource *r, uint32_t id,
                                             struct wl_resource *surface, struct wl_resource *pointer,
                                             struct wl_resource *region, uint32_t lifetime) {
    (void)surface; (void)pointer; (void)region; (void)lifetime;
    struct wl_resource *res = wl_resource_create(c, &zwp_locked_pointer_v1_interface, wl_resource_get_version(r), id);
    if (!res) { wl_client_post_no_memory(c); return; }
    wl_resource_set_implementation(res, &locked_pointer_implementation, NULL, NULL);
    zwp_locked_pointer_v1_send_locked(res);
}
static void pointer_constraints_confine_pointer(struct wl_client *c, struct wl_resource *r, uint32_t id,
                                                struct wl_resource *surface, struct wl_resource *pointer,
                                                struct wl_resource *region, uint32_t lifetime) {
    (void)surface; (void)pointer; (void)region; (void)lifetime;
    struct wl_resource *res = wl_resource_create(c, &zwp_confined_pointer_v1_interface, wl_resource_get_version(r), id);
    if (!res) { wl_client_post_no_memory(c); return; }
    wl_resource_set_implementation(res, &confined_pointer_implementation, NULL, NULL);
    zwp_confined_pointer_v1_send_confined(res);
}
static const struct zwp_pointer_constraints_v1_interface pointer_constraints_implementation = {
    pointer_constraints_destroy,
    pointer_constraints_lock_pointer,
    pointer_constraints_confine_pointer,
};
static void pointer_constraints_bind(struct wl_client *client, void *data, uint32_t version, uint32_t id) {
    (void)data;
    struct wl_resource *res = wl_resource_create(client, &zwp_pointer_constraints_v1_interface, version, id);
    if (!res) { wl_client_post_no_memory(client); return; }
    wl_resource_set_implementation(res, &pointer_constraints_implementation, NULL, NULL);
}

/* === zwp_relative_pointer_manager_v1 callbacks === */
static void relative_pointer_destroy(struct wl_client *c, struct wl_resource *r) { (void)c; wl_resource_destroy(r); }
static const struct zwp_relative_pointer_v1_interface relative_pointer_implementation = {
    relative_pointer_destroy,
};

static void relative_pointer_manager_destroy(struct wl_client *c, struct wl_resource *r) { (void)c; wl_resource_destroy(r); }
static void relative_pointer_manager_get_relative_pointer(struct wl_client *c, struct wl_resource *r, uint32_t id,
                                                          struct wl_resource *pointer) {
    (void)pointer;
    struct wl_resource *res = wl_resource_create(c, &zwp_relative_pointer_v1_interface, wl_resource_get_version(r), id);
    if (!res) { wl_client_post_no_memory(c); return; }
    wl_resource_set_implementation(res, &relative_pointer_implementation, NULL, NULL);
}
static const struct zwp_relative_pointer_manager_v1_interface relative_pointer_manager_implementation = {
    relative_pointer_manager_destroy,
    relative_pointer_manager_get_relative_pointer,
};
static void relative_pointer_manager_bind(struct wl_client *client, void *data, uint32_t version, uint32_t id) {
    (void)data;
    struct wl_resource *res = wl_resource_create(client, &zwp_relative_pointer_manager_v1_interface, version, id);
    if (!res) { wl_client_post_no_memory(client); return; }
    wl_resource_set_implementation(res, &relative_pointer_manager_implementation, NULL, NULL);
}

/* === Signal and timeout handling === */
static void on_timeout(int sig) {
    (void)sig;
    fprintf(stderr, "HD_COMPOSITOR_TIMEOUT: Exceeded timeout without receiving target frames!\n");
    if (g_server.display) wl_display_terminate(g_server.display);
}

int main(int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--socket") && i + 1 < argc) {
            g_server.socket_name = argv[++i];
        } else if (!strcmp(argv[i], "--dump-ppm") && i + 1 < argc) {
            g_server.dump_ppm_path = argv[++i];
        } else if (!strcmp(argv[i], "--max-frames") && i + 1 < argc) {
            g_server.max_frames = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--timeout") && i + 1 < argc) {
            g_server.timeout_sec = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--tcp-sink") && i + 1 < argc) {
            const char *sink = argv[++i];
            char host[64] = "127.0.0.1";
            int port = 8345;
            const char *colon = strchr(sink, ':');
            if (colon) {
                int hlen = colon - sink;
                if (hlen < sizeof(host)) {
                    strncpy(host, sink, hlen);
                    host[hlen] = '\0';
                }
                port = atoi(colon + 1);
            }
            int s = socket(AF_INET, SOCK_STREAM, 0);
            if (s >= 0) {
                struct sockaddr_in sin;
                memset(&sin, 0, sizeof(sin));
                sin.sin_family = AF_INET;
                sin.sin_addr.s_addr = inet_addr(host);
                sin.sin_port = htons(port);
                if (connect(s, (struct sockaddr *)&sin, sizeof(sin)) == 0) {
                    g_server.tcp_fd = s;
                    fprintf(stderr, "HD_COMPOSITOR: Connected to TCP sink %s:%d\n", host, port);
                } else {
                    fprintf(stderr, "HD_COMPOSITOR_WARN: Failed to connect to TCP sink %s:%d: %s\n",
                            host, port, strerror(errno));
                    close(s);
                }
            }
        }
    }

    signal(SIGALRM, on_timeout);
    alarm(g_server.timeout_sec);

    g_server.display = wl_display_create();
    if (!g_server.display) {
        fprintf(stderr, "Failed to create Wayland display\n");
        return 1;
    }
    g_server.loop = wl_display_get_event_loop(g_server.display);

    if (wl_display_init_shm(g_server.display) < 0) {
        fprintf(stderr, "Failed to initialize wl_shm\n");
        return 1;
    }

    if (!wl_global_create(g_server.display, &wl_compositor_interface, 4, NULL, compositor_bind)) {
        fprintf(stderr, "Failed to create wl_compositor global\n");
        return 1;
    }
    if (!wl_global_create(g_server.display, &wl_subcompositor_interface, 1, NULL, subcompositor_bind)) {
        fprintf(stderr, "Failed to create wl_subcompositor global\n");
        return 1;
    }
    if (!wl_global_create(g_server.display, &xdg_wm_base_interface, 2, NULL, wm_base_bind)) {
        fprintf(stderr, "Failed to create xdg_wm_base global\n");
        return 1;
    }
    if (!wl_global_create(g_server.display, &wl_output_interface, 3, NULL, output_bind)) {
        fprintf(stderr, "Failed to create wl_output global\n");
        return 1;
    }
    if (!wl_global_create(g_server.display, &wl_seat_interface, 5, NULL, seat_bind)) {
        fprintf(stderr, "Failed to create wl_seat global\n");
        return 1;
    }
    if (!wl_global_create(g_server.display, &wp_viewporter_interface, 1, NULL, viewporter_bind)) {
        fprintf(stderr, "Failed to create wp_viewporter global\n");
        return 1;
    }
    if (!wl_global_create(g_server.display, &zwp_pointer_constraints_v1_interface, 1, NULL, pointer_constraints_bind)) {
        fprintf(stderr, "Failed to create zwp_pointer_constraints_v1 global\n");
        return 1;
    }
    if (!wl_global_create(g_server.display, &zwp_relative_pointer_manager_v1_interface, 1, NULL, relative_pointer_manager_bind)) {
        fprintf(stderr, "Failed to create zwp_relative_pointer_manager_v1 global\n");
        return 1;
    }

    if (wl_display_add_socket(g_server.display, g_server.socket_name) < 0) {
        fprintf(stderr, "Failed to bind socket %s\n", g_server.socket_name);
        return 1;
    }

    fprintf(stderr, "HD_COMPOSITOR_READY: listening on %s (timeout=%ds, max_frames=%d)\n",
            g_server.socket_name, g_server.timeout_sec, g_server.max_frames);
    fflush(stderr);

    wl_display_run(g_server.display);

    if (g_server.tcp_fd >= 0) {
        close(g_server.tcp_fd);
        g_server.tcp_fd = -1;
    }

    wl_display_destroy(g_server.display);
    return (g_server.frame_count >= g_server.max_frames) ? 0 : 2;
}
