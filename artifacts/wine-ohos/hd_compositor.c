#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <dlfcn.h>
#include <errno.h>
#include <time.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <wayland-server.h>
#include "xdg-shell-server-protocol.h"
#include "viewporter-server-protocol.h"
#include "pointer-constraints-unstable-v1-server-protocol.h"
#include "relative-pointer-unstable-v1-server-protocol.h"
#include "keymap_xkb.h"

#define HD_INPUT_MAGIC 0x4844494Eu /* 'HDIN' */
enum hd_input_type {
    HD_IN_POINTER_MOVE   = 1, /* a = x_norm_10000 (0..10000), b = y_norm_10000 (0..10000) */
    HD_IN_POINTER_BUTTON = 2, /* a = linux_btn (0x110=L, 0x111=R, 0x112=M), b = state (1=down, 0=up) */
    HD_IN_POINTER_AXIS   = 3, /* a = axis (0=vert, 1=horiz), b = value_x100 (signed) */
    HD_IN_KEY            = 4, /* a = linux_evdev_keycode, b = state (1=down, 0=up) */
};

struct __attribute__((packed)) hd_input_event {
    uint32_t magic;
    uint32_t type;
    int32_t  a;
    int32_t  b;
};

#define MAX_SEAT_RES 16

struct hd_server {
    struct wl_display *display;
    struct wl_event_loop *loop;
    const char *socket_name;
    const char *dump_ppm_path;
    int tcp_fd;
    char tcp_sink_host[64];
    int tcp_sink_port;
    time_t last_tcp_retry;
    pthread_t tcp_thread;
    int tcp_thread_started;
    pthread_mutex_t frame_mtx;
    pthread_cond_t frame_cv;
    uint8_t *staged_buf;
    size_t staged_cap;
    uint32_t staged_w;
    uint32_t staged_h;
    uint32_t staged_stride;
    uint32_t staged_fmt;
    uint32_t staged_dirty_y0;
    uint32_t staged_dirty_y1;
    uint64_t staged_seq;
    int staged_force_full;
    int sender_stop;
    int input_port;
    char input_sink_host[64];
    int input_sink_port;
    int input_listen_fd;
    int input_client_fd;
    struct wl_event_source *input_listen_src;
    struct wl_event_source *input_client_src;
    struct wl_event_source *input_retry_timer;
    uint8_t input_buf[sizeof(struct hd_input_event)];
    size_t input_buf_len;
    int max_frames;
    int timeout_sec;
    int frame_count;
    uint32_t stat_t0;
    uint32_t stat_commits;
    uint32_t stat_max_gap;
    uint32_t stat_last_commit;
    uint32_t stat_gap_hist[4]; /* <=20ms, <=37ms, <=55ms, more */
    uint32_t stat_sent;      /* frame_mtx */
    uint32_t stat_send_ms;   /* frame_mtx */
    uint64_t stat_send_bytes; /* frame_mtx */
    uint32_t serial;

    struct wl_resource *active_surface;
    int active_w;
    int active_h;
    int has_toplevel;
    struct wl_resource *pointers[MAX_SEAT_RES];
    int pointer_count;
    struct wl_resource *keyboards[MAX_SEAT_RES];
    int keyboard_count;
    struct wl_resource *ptr_focus_surface;
    struct wl_resource *kbd_focus_surface;
    double ptr_x;
    double ptr_y;
    uint32_t mods_depressed;
    uint32_t mods_locked;
};

struct hd_surface {
    struct wl_resource *resource;
    struct wl_resource *pending_buffer;
    struct wl_resource *current_buffer;
    struct wl_list frame_callbacks;
    struct hd_xdg_surface *xdg_surface;
    int is_cursor;
    int has_damage;
    int dmg_y0;
    int dmg_y1;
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
    .tcp_sink_host = "",
    .tcp_sink_port = 0,
    .last_tcp_retry = 0,
    .input_port = 0,
    .input_sink_host = "",
    .input_sink_port = 0,
    .input_listen_fd = -1,
    .input_client_fd = -1,
    .max_frames = 1,
    .timeout_sec = 25,
    .frame_count = 0,
    .serial = 1,
    .active_w = 1280,
    .active_h = 720,
};

static uint32_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)((uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u);
}

/* OHOS thread QoS (user-interactive) keeps the frame path on the performance cores. */
static void raise_thread_qos(const char *name) {
    static int (*set_qos)(int);
    static int tried;
    if (!tried) {
        void *lib = dlopen("libqos.so", RTLD_NOW);
        if (lib) set_qos = (int (*)(int))dlsym(lib, "OH_QoS_SetThreadQoS");
        tried = 1;
    }
    int rc = set_qos ? set_qos(5 /* QOS_USER_INTERACTIVE */) : -1;
    fprintf(stderr, "HD_COMPOSITOR: %s thread QoS rc=%d\n", name, rc);
}

/* One line every 2 s of activity: how fast the client commits and how fast the HAP takes frames. */
static void note_commit_stats(void) {
    uint32_t now = now_ms();
    if (g_server.stat_last_commit) {
        uint32_t gap = now - g_server.stat_last_commit;
        if (gap > g_server.stat_max_gap) g_server.stat_max_gap = gap;
        g_server.stat_gap_hist[gap <= 20 ? 0 : gap <= 37 ? 1 : gap <= 55 ? 2 : 3]++;
    }
    g_server.stat_last_commit = now;
    g_server.stat_commits++;
    if (!g_server.stat_t0) {
        g_server.stat_t0 = now;
        return;
    }
    uint32_t dt = now - g_server.stat_t0;
    if (dt < 2000) return;
    pthread_mutex_lock(&g_server.frame_mtx);
    uint32_t sent = g_server.stat_sent;
    uint32_t send_ms = g_server.stat_send_ms;
    uint64_t bytes = g_server.stat_send_bytes;
    g_server.stat_sent = 0;
    g_server.stat_send_ms = 0;
    g_server.stat_send_bytes = 0;
    pthread_mutex_unlock(&g_server.frame_mtx);
    fprintf(stderr, "HD_COMPOSITOR_STATS: commit=%.1ffps sent=%.1ffps send+ack=%.1fms avg=%lluKB max_gap=%ums gaps[20/37/55/+]=%u/%u/%u/%u dt=%ums\n",
            g_server.stat_commits * 1000.0 / dt, sent * 1000.0 / dt, sent ? (double)send_ms / sent : 0.0,
            (unsigned long long)(sent ? bytes / sent / 1024 : 0), g_server.stat_max_gap,
            g_server.stat_gap_hist[0], g_server.stat_gap_hist[1], g_server.stat_gap_hist[2], g_server.stat_gap_hist[3], dt);
    memset(g_server.stat_gap_hist, 0, sizeof(g_server.stat_gap_hist));
    g_server.stat_t0 = now;
    g_server.stat_commits = 0;
    g_server.stat_max_gap = 0;
}

static int write_all(int fd, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(fd, p + sent, len - sent, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        sent += (size_t)n;
    }
    return 0;
}

static int read_all(int fd, void *buf, size_t len) {
    uint8_t *p = (uint8_t *)buf;
    size_t got = 0;
    while (got < len) {
        ssize_t n = recv(fd, p + got, len - got, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        got += (size_t)n;
    }
    return 0;
}

static int ensure_tcp_sink(void) {
    if (g_server.tcp_fd >= 0 || g_server.tcp_sink_port <= 0) return 0;
    time_t now = time(NULL);
    if (now - g_server.last_tcp_retry < 1) return 0;
    g_server.last_tcp_retry = now;

    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return 0;
    struct timeval tv = { .tv_sec = 2, .tv_usec = 0 };
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    struct sockaddr_in sin;
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_addr.s_addr = inet_addr(g_server.tcp_sink_host);
    sin.sin_port = htons((uint16_t)g_server.tcp_sink_port);
    if (connect(s, (struct sockaddr *)&sin, sizeof(sin)) == 0) {
        int nodelay = 1;
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
        int sndbuf = 16 * 1024 * 1024;
        setsockopt(s, SOL_SOCKET, SO_SNDBUF, &sndbuf, sizeof(sndbuf));
        g_server.tcp_fd = s;
        fprintf(stderr, "HD_COMPOSITOR: Connected to TCP sink %s:%d\n",
                g_server.tcp_sink_host, g_server.tcp_sink_port);
        return 1;
    } else {
        close(s);
        return 0;
    }
}

static void *tcp_sender_thread_func(void *arg) {
    (void)arg;
    raise_thread_qos("tcp_sender");
    uint8_t *send_buf = NULL;
    size_t send_cap = 0;
    uint64_t last_sent_seq = 0;
    uint32_t sent_count = 0;
    uint32_t coalesced_total = 0;
    int need_full_sync = 1;

    for (;;) {
        if (g_server.tcp_fd < 0) {
            if (ensure_tcp_sink()) {
                need_full_sync = 1;
            }
        }

        uint32_t w = 0, h = 0, stride = 0, fmt = 0, y0 = 0, y1 = 0;
        size_t payload_len = 0;
        uint32_t coalesced = 0;

        pthread_mutex_lock(&g_server.frame_mtx);
        while (!g_server.sender_stop) {
            int have_work = (g_server.staged_seq > 0) &&
                            (g_server.tcp_fd >= 0) &&
                            (g_server.staged_seq != last_sent_seq || need_full_sync);
            if (have_work) break;
            if (g_server.tcp_fd < 0) {
                struct timespec ts;
                clock_gettime(CLOCK_REALTIME, &ts);
                ts.tv_sec += 1;
                pthread_cond_timedwait(&g_server.frame_cv, &g_server.frame_mtx, &ts);
                break;
            }
            pthread_cond_wait(&g_server.frame_cv, &g_server.frame_mtx);
        }
        if (g_server.sender_stop) {
            pthread_mutex_unlock(&g_server.frame_mtx);
            break;
        }
        if (g_server.tcp_fd < 0 || g_server.staged_seq == 0 ||
            (g_server.staged_seq == last_sent_seq && !need_full_sync)) {
            pthread_mutex_unlock(&g_server.frame_mtx);
            continue;
        }

        w = g_server.staged_w;
        h = g_server.staged_h;
        stride = g_server.staged_stride;
        fmt = g_server.staged_fmt;
        if (need_full_sync || g_server.staged_force_full || g_server.staged_dirty_y0 >= g_server.staged_dirty_y1) {
            y0 = 0;
            y1 = h;
        } else {
            y0 = g_server.staged_dirty_y0;
            y1 = g_server.staged_dirty_y1;
            if (y1 > h) y1 = h;
        }
        payload_len = (size_t)(y1 - y0) * (size_t)stride;
        if (payload_len > send_cap) {
            uint8_t *nb = realloc(send_buf, payload_len);
            if (!nb) {
                pthread_mutex_unlock(&g_server.frame_mtx);
                continue;
            }
            send_buf = nb;
            send_cap = payload_len;
        }
        if (payload_len > 0) {
            memcpy(send_buf, g_server.staged_buf + (size_t)y0 * (size_t)stride, payload_len);
        }
        if (g_server.staged_seq > last_sent_seq + 1) {
            coalesced = (uint32_t)(g_server.staged_seq - last_sent_seq - 1);
        }
        last_sent_seq = g_server.staged_seq;
        g_server.staged_dirty_y0 = h;
        g_server.staged_dirty_y1 = 0;
        g_server.staged_force_full = 0;
        need_full_sync = 0;
        pthread_mutex_unlock(&g_server.frame_mtx);

        if (payload_len == 0) continue;

        uint32_t t0 = now_ms();
        struct __attribute__((packed)) {
            uint32_t magic;
            uint32_t width;
            uint32_t height;
            uint32_t stride;
            uint32_t format;
            uint32_t y_off;
            uint32_t y_rows;
            uint32_t data_len;
        } hdr = {
            .magic = 0x48444632u, /* 'HDF2' */
            .width = w,
            .height = h,
            .stride = stride,
            .format = fmt,
            .y_off = y0,
            .y_rows = y1 - y0,
            .data_len = (uint32_t)payload_len,
        };
        uint32_t ack = 0;
        if (write_all(g_server.tcp_fd, &hdr, sizeof(hdr)) < 0 ||
            write_all(g_server.tcp_fd, send_buf, payload_len) < 0 ||
            read_all(g_server.tcp_fd, &ack, sizeof(ack)) < 0) {
            fprintf(stderr, "HD_COMPOSITOR_WARN: TCP sink disconnected, will retry\n");
            close(g_server.tcp_fd);
            g_server.tcp_fd = -1;
            need_full_sync = 1;
        } else {
            sent_count++;
            coalesced_total += coalesced;
            pthread_mutex_lock(&g_server.frame_mtx);
            g_server.stat_sent++;
            g_server.stat_send_ms += now_ms() - t0;
            g_server.stat_send_bytes += payload_len;
            pthread_mutex_unlock(&g_server.frame_mtx);
            if (sent_count <= 5 || sent_count % 60 == 0) {
                uint32_t dt = now_ms() - t0;
                fprintf(stderr, "HD_COMPOSITOR: Sent frame #%u (rows %u..%u/%u, %zuKB) ack=%u (%ums, coalesced=%u)\n",
                        sent_count, y0, y1, h, payload_len / 1024, ack, dt, coalesced_total);
                coalesced_total = 0;
            }
        }
    }

    free(send_buf);
    return NULL;
}

static void ensure_pointer_focus(void) {
    struct wl_resource *target = g_server.active_surface;
    if (g_server.ptr_focus_surface == target) return;

    if (g_server.ptr_focus_surface) {
        struct wl_client *old_c = wl_resource_get_client(g_server.ptr_focus_surface);
        uint32_t serial = ++g_server.serial;
        for (int i = 0; i < g_server.pointer_count; i++) {
            if (wl_resource_get_client(g_server.pointers[i]) == old_c) {
                wl_pointer_send_leave(g_server.pointers[i], serial, g_server.ptr_focus_surface);
                if (wl_resource_get_version(g_server.pointers[i]) >= WL_POINTER_FRAME_SINCE_VERSION)
                    wl_pointer_send_frame(g_server.pointers[i]);
            }
        }
    }
    g_server.ptr_focus_surface = NULL;
    if (target) {
        struct wl_client *new_c = wl_resource_get_client(target);
        uint32_t serial = ++g_server.serial;
        int sent = 0;
        for (int i = 0; i < g_server.pointer_count; i++) {
            if (wl_resource_get_client(g_server.pointers[i]) == new_c) {
                wl_pointer_send_enter(g_server.pointers[i], serial, target,
                                      wl_fixed_from_double(g_server.ptr_x),
                                      wl_fixed_from_double(g_server.ptr_y));
                if (wl_resource_get_version(g_server.pointers[i]) >= WL_POINTER_FRAME_SINCE_VERSION)
                    wl_pointer_send_frame(g_server.pointers[i]);
                sent++;
            }
        }
        if (sent > 0) g_server.ptr_focus_surface = target;
    }
}

static void send_modifiers_to_focus(void) {
    if (!g_server.kbd_focus_surface) return;
    struct wl_client *c = wl_resource_get_client(g_server.kbd_focus_surface);
    uint32_t serial = ++g_server.serial;
    for (int i = 0; i < g_server.keyboard_count; i++) {
        if (wl_resource_get_client(g_server.keyboards[i]) == c) {
            wl_keyboard_send_modifiers(g_server.keyboards[i], serial,
                                       g_server.mods_depressed, 0, g_server.mods_locked, 0);
        }
    }
}

static void ensure_keyboard_focus(void) {
    struct wl_resource *target = g_server.active_surface;
    if (g_server.kbd_focus_surface == target && target != NULL) return;

    if (g_server.kbd_focus_surface) {
        struct wl_client *old_c = wl_resource_get_client(g_server.kbd_focus_surface);
        uint32_t serial = ++g_server.serial;
        for (int i = 0; i < g_server.keyboard_count; i++) {
            if (wl_resource_get_client(g_server.keyboards[i]) == old_c) {
                wl_keyboard_send_leave(g_server.keyboards[i], serial, g_server.kbd_focus_surface);
            }
        }
    }
    g_server.kbd_focus_surface = NULL;
    if (target) {
        struct wl_client *new_c = wl_resource_get_client(target);
        uint32_t serial = ++g_server.serial;
        struct wl_array keys;
        wl_array_init(&keys);
        int sent = 0;
        for (int i = 0; i < g_server.keyboard_count; i++) {
            if (wl_resource_get_client(g_server.keyboards[i]) == new_c) {
                wl_keyboard_send_enter(g_server.keyboards[i], serial, target, &keys);
                sent++;
            }
        }
        wl_array_release(&keys);
        if (sent > 0) {
            g_server.kbd_focus_surface = target;
            send_modifiers_to_focus();
        }
    }
}

static void dispatch_input_event(const struct hd_input_event *ev) {
    if (!g_server.active_surface) return;
    uint32_t ts = now_ms();
    struct wl_client *c = wl_resource_get_client(g_server.active_surface);

    if (ev->type == HD_IN_POINTER_MOVE) {
        double nx = (double)ev->a / 10000.0;
        double ny = (double)ev->b / 10000.0;
        if (nx < 0.0) nx = 0.0; if (nx > 1.0) nx = 1.0;
        if (ny < 0.0) ny = 0.0; if (ny > 1.0) ny = 1.0;
        g_server.ptr_x = nx * (double)(g_server.active_w > 0 ? g_server.active_w : 1280);
        g_server.ptr_y = ny * (double)(g_server.active_h > 0 ? g_server.active_h : 720);
        ensure_pointer_focus();
        for (int i = 0; i < g_server.pointer_count; i++) {
            if (wl_resource_get_client(g_server.pointers[i]) == c) {
                wl_pointer_send_motion(g_server.pointers[i], ts,
                                       wl_fixed_from_double(g_server.ptr_x),
                                       wl_fixed_from_double(g_server.ptr_y));
                if (wl_resource_get_version(g_server.pointers[i]) >= WL_POINTER_FRAME_SINCE_VERSION)
                    wl_pointer_send_frame(g_server.pointers[i]);
            }
        }
    } else if (ev->type == HD_IN_POINTER_BUTTON) {
        ensure_pointer_focus();
        ensure_keyboard_focus();
        uint32_t serial = ++g_server.serial;
        uint32_t btn = (uint32_t)ev->a;
        uint32_t state = ev->b ? WL_POINTER_BUTTON_STATE_PRESSED : WL_POINTER_BUTTON_STATE_RELEASED;
        fprintf(stderr, "HD_COMPOSITOR_INPUT: BTN 0x%x state=%u at (%.1f,%.1f)\n",
                btn, state, g_server.ptr_x, g_server.ptr_y);
        for (int i = 0; i < g_server.pointer_count; i++) {
            if (wl_resource_get_client(g_server.pointers[i]) == c) {
                wl_pointer_send_button(g_server.pointers[i], serial, ts, btn, state);
                if (wl_resource_get_version(g_server.pointers[i]) >= WL_POINTER_FRAME_SINCE_VERSION)
                    wl_pointer_send_frame(g_server.pointers[i]);
            }
        }
    } else if (ev->type == HD_IN_POINTER_AXIS) {
        ensure_pointer_focus();
        uint32_t axis = ev->a ? WL_POINTER_AXIS_HORIZONTAL_SCROLL : WL_POINTER_AXIS_VERTICAL_SCROLL;
        wl_fixed_t val = wl_fixed_from_double((double)ev->b / 100.0);
        for (int i = 0; i < g_server.pointer_count; i++) {
            if (wl_resource_get_client(g_server.pointers[i]) == c) {
                wl_pointer_send_axis(g_server.pointers[i], ts, axis, val);
                if (wl_resource_get_version(g_server.pointers[i]) >= WL_POINTER_FRAME_SINCE_VERSION)
                    wl_pointer_send_frame(g_server.pointers[i]);
            }
        }
    } else if (ev->type == HD_IN_KEY) {
        ensure_keyboard_focus();
        uint32_t key = (uint32_t)ev->a;
        uint32_t state = ev->b ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED;
        uint32_t serial = ++g_server.serial;
        fprintf(stderr, "HD_COMPOSITOR_INPUT: KEY evdev=%u state=%u kbd_focus=%p\n",
                key, state, (void *)g_server.kbd_focus_surface);
        for (int i = 0; i < g_server.keyboard_count; i++) {
            if (wl_resource_get_client(g_server.keyboards[i]) == c) {
                wl_keyboard_send_key(g_server.keyboards[i], serial, ts, key, state);
            }
        }
        uint32_t old_dep = g_server.mods_depressed;
        uint32_t old_lock = g_server.mods_locked;
        uint32_t bit = 0;
        if (key == 42 || key == 54) bit = 1u << 0;       /* Shift */
        else if (key == 29 || key == 97) bit = 1u << 2;  /* Ctrl */
        else if (key == 56 || key == 100) bit = 1u << 3; /* Alt */
        else if (key == 125 || key == 126) bit = 1u << 6;/* Super */
        if (bit) {
            if (ev->b) g_server.mods_depressed |= bit;
            else       g_server.mods_depressed &= ~bit;
        }
        if (key == 58 && ev->b) { /* CapsLock toggle */
            g_server.mods_locked ^= (1u << 1);
        }
        if (g_server.mods_depressed != old_dep || g_server.mods_locked != old_lock) {
            send_modifiers_to_focus();
        }
    }
    wl_display_flush_clients(g_server.display);
}

static int on_input_client_readable(int fd, uint32_t mask, void *data) {
    (void)data;
    if (mask & (WL_EVENT_ERROR | WL_EVENT_HANGUP)) goto disconnect;
    for (;;) {
        size_t need = sizeof(struct hd_input_event) - g_server.input_buf_len;
        ssize_t n = recv(fd, g_server.input_buf + g_server.input_buf_len, need, MSG_DONTWAIT);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) return 0;
            if (errno == EINTR) continue;
            goto disconnect;
        }
        if (n == 0) goto disconnect;
        g_server.input_buf_len += (size_t)n;
        if (g_server.input_buf_len == sizeof(struct hd_input_event)) {
            struct hd_input_event ev;
            memcpy(&ev, g_server.input_buf, sizeof(ev));
            g_server.input_buf_len = 0;
            if (ev.magic == HD_INPUT_MAGIC) {
                dispatch_input_event(&ev);
            }
        }
    }
disconnect:
    fprintf(stderr, "HD_COMPOSITOR: Input client disconnected\n");
    if (g_server.input_client_src) {
        wl_event_source_remove(g_server.input_client_src);
        g_server.input_client_src = NULL;
    }
    close(g_server.input_client_fd);
    g_server.input_client_fd = -1;
    g_server.input_buf_len = 0;
    return 0;
}

static int on_input_accept(int fd, uint32_t mask, void *data) {
    (void)mask; (void)data;
    int cfd = accept(fd, NULL, NULL);
    if (cfd < 0) return 0;
    int flags = fcntl(cfd, F_GETFL, 0);
    if (flags >= 0) fcntl(cfd, F_SETFL, flags | O_NONBLOCK);
    if (g_server.input_client_fd >= 0) {
        if (g_server.input_client_src) {
            wl_event_source_remove(g_server.input_client_src);
            g_server.input_client_src = NULL;
        }
        close(g_server.input_client_fd);
    }
    g_server.input_client_fd = cfd;
    g_server.input_buf_len = 0;
    g_server.input_client_src = wl_event_loop_add_fd(g_server.loop, cfd, WL_EVENT_READABLE,
                                                     on_input_client_readable, NULL);
    fprintf(stderr, "HD_COMPOSITOR: Input client connected (fd=%d)\n", cfd);
    return 0;
}

static void try_connect_input_sink(void) {
    if (g_server.input_client_fd >= 0 || g_server.input_sink_port <= 0) return;
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return;
    struct timeval tv = { .tv_sec = 1, .tv_usec = 0 };
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    struct sockaddr_in sin;
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_addr.s_addr = inet_addr(g_server.input_sink_host);
    sin.sin_port = htons((uint16_t)g_server.input_sink_port);
    if (connect(s, (struct sockaddr *)&sin, sizeof(sin)) == 0) {
        int nodelay = 1;
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
        int flags = fcntl(s, F_GETFL, 0);
        if (flags >= 0) fcntl(s, F_SETFL, flags | O_NONBLOCK);
        g_server.input_client_fd = s;
        g_server.input_buf_len = 0;
        g_server.input_client_src = wl_event_loop_add_fd(g_server.loop, s, WL_EVENT_READABLE,
                                                         on_input_client_readable, NULL);
        fprintf(stderr, "HD_COMPOSITOR: Connected to HAP input server %s:%d (fd=%d)\n",
                g_server.input_sink_host, g_server.input_sink_port, s);
    } else {
        close(s);
    }
}

static int on_input_retry_timer(void *data) {
    (void)data;
    try_connect_input_sink();
    if (g_server.input_retry_timer) {
        wl_event_source_timer_update(g_server.input_retry_timer, 1000);
    }
    return 0;
}

static void dump_ppm(const char *filename, int width, int height, int stride, uint32_t format, const uint8_t *data) {
    (void)format;
    if (width <= 0 || height <= 0) return;

    char tmp_path[1024];
    int n = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp.%d", filename, (int)getpid());
    if (n < 0 || (size_t)n >= sizeof(tmp_path)) {
        fprintf(stderr, "PPM path too long: %s\n", filename);
        return;
    }

    FILE *f = fopen(tmp_path, "wb");
    if (!f) {
        fprintf(stderr, "Failed to open temp PPM file: %s (%s)\n", tmp_path, strerror(errno));
        return;
    }

    size_t row_bytes = (size_t)width * 3;
    uint8_t *rgb_row = malloc(row_bytes);
    if (!rgb_row) {
        fclose(f);
        unlink(tmp_path);
        return;
    }

    int ok = (fprintf(f, "P6\n%d %d\n255\n", width, height) > 0);
    for (int y = 0; ok && y < height; y++) {
        const uint32_t *row = (const uint32_t *)(data + (size_t)y * (size_t)stride);
        for (int x = 0; x < width; x++) {
            uint32_t pixel = row[x];
            // Format is usually ARGB8888 or XRGB8888: 0xAARRGGBB
            rgb_row[x * 3 + 0] = (pixel >> 16) & 0xFF;
            rgb_row[x * 3 + 1] = (pixel >> 8) & 0xFF;
            rgb_row[x * 3 + 2] = pixel & 0xFF;
        }
        if (fwrite(rgb_row, 1, row_bytes, f) != row_bytes) {
            ok = 0;
        }
    }
    free(rgb_row);

    if (fflush(f) != 0 || ferror(f)) ok = 0;
    if (fclose(f) != 0) ok = 0;

    if (!ok) {
        fprintf(stderr, "Failed writing PPM temp file: %s\n", tmp_path);
        unlink(tmp_path);
        return;
    }

    if (rename(tmp_path, filename) != 0) {
        fprintf(stderr, "Failed to atomically rename %s -> %s (%s)\n", tmp_path, filename, strerror(errno));
        unlink(tmp_path);
        return;
    }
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

static void record_surface_damage(struct hd_surface *surface, int32_t y, int32_t height) {
    if (!surface || height <= 0) return;
    int64_t y0 = y < 0 ? 0 : (int64_t)y;
    int64_t y1 = (int64_t)y + (int64_t)height;
    if (y1 <= 0) return;
    if (y1 > 65536) y1 = 65536;
    if (!surface->has_damage) {
        surface->has_damage = 1;
        surface->dmg_y0 = (int)y0;
        surface->dmg_y1 = (int)y1;
    } else {
        if ((int)y0 < surface->dmg_y0) surface->dmg_y0 = (int)y0;
        if ((int)y1 > surface->dmg_y1) surface->dmg_y1 = (int)y1;
    }
}

static void surface_damage(struct wl_client *client, struct wl_resource *resource,
                           int32_t x, int32_t y, int32_t width, int32_t height) {
    (void)client; (void)x; (void)width;
    struct hd_surface *surface = wl_resource_get_user_data(resource);
    record_surface_damage(surface, y, height);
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

            int is_toplevel = (surface->xdg_surface != NULL && surface->xdg_surface->toplevel != NULL);
            if (surface->is_cursor ||
                (g_server.has_toplevel && !is_toplevel) ||
                (!is_toplevel && width <= 128 && height <= 128)) {
                /* Cursor / auxiliary non-toplevel surface: release buffer & frame callbacks only,
                   never overwrite active_surface or push to fullscreen XComponent! */
                wl_buffer_send_release(surface->current_buffer);
                struct hd_frame_cb *cb, *tmp;
                wl_list_for_each_safe(cb, tmp, &surface->frame_callbacks, link) {
                    wl_callback_send_done(cb->resource, now_ms());
                    wl_resource_destroy(cb->resource);
                    free(cb);
                }
                wl_list_init(&surface->frame_callbacks);
                return;
            }

            wl_shm_buffer_begin_access(shm);

            g_server.frame_count++;
            note_commit_stats();
            g_server.active_surface = resource;
            g_server.active_w = width;
            g_server.active_h = height;
            if (!g_server.kbd_focus_surface) {
                ensure_keyboard_focus();
            }
            int log_frame = (g_server.frame_count <= 10 || g_server.frame_count % 60 == 0 || g_server.dump_ppm_path != NULL);
            if (log_frame) {
                uint32_t non_zero = 0;
                const uint32_t *p = (const uint32_t *)pixels;
                int count = (height * stride) / 4;
                for (int i = 0; i < count; i++) {
                    if (p[i] != 0) non_zero++;
                }
                fprintf(stderr, "HD_COMPOSITOR_FRAME: #%d %dx%d stride=%d fmt=0x%08x non_zero_pixels=%u/%d\n",
                        g_server.frame_count, width, height, stride, format, non_zero, count);
            }

            if (g_server.dump_ppm_path) {
                dump_ppm(g_server.dump_ppm_path, width, height, stride, format, pixels);
            }

            if (g_server.tcp_sink_port > 0 && height > 0 && stride > 0) {
                size_t total_bytes = (size_t)height * (size_t)stride;
                pthread_mutex_lock(&g_server.frame_mtx);
                int geom_changed = (g_server.staged_w != (uint32_t)width ||
                                    g_server.staged_h != (uint32_t)height ||
                                    g_server.staged_stride != (uint32_t)stride ||
                                    g_server.staged_fmt != format ||
                                    g_server.staged_buf == NULL);
                if (total_bytes > g_server.staged_cap) {
                    uint8_t *nb = realloc(g_server.staged_buf, total_bytes);
                    if (nb) {
                        g_server.staged_buf = nb;
                        g_server.staged_cap = total_bytes;
                    }
                }
                if (g_server.staged_buf && total_bytes <= g_server.staged_cap) {
                    if (geom_changed) {
                        memcpy(g_server.staged_buf, pixels, total_bytes);
                        g_server.staged_w = (uint32_t)width;
                        g_server.staged_h = (uint32_t)height;
                        g_server.staged_stride = (uint32_t)stride;
                        g_server.staged_fmt = format;
                        g_server.staged_dirty_y0 = 0;
                        g_server.staged_dirty_y1 = (uint32_t)height;
                        g_server.staged_force_full = 1;
                        g_server.staged_seq++;
                        pthread_cond_signal(&g_server.frame_cv);
                    } else {
                        uint32_t sy0 = 0, sy1 = (uint32_t)height;
                        if (surface->has_damage) {
                            if (surface->dmg_y0 > 0) sy0 = (uint32_t)surface->dmg_y0;
                            if (surface->dmg_y1 < height) sy1 = (uint32_t)surface->dmg_y1;
                            if (sy0 > (uint32_t)height) sy0 = (uint32_t)height;
                            if (sy1 > (uint32_t)height) sy1 = (uint32_t)height;
                        }
                        uint32_t dy0 = sy1, dy1 = sy0;
                        for (uint32_t y = sy0; y < sy1; y++) {
                            if (memcmp(pixels + (size_t)y * (size_t)stride,
                                       g_server.staged_buf + (size_t)y * (size_t)stride,
                                       (size_t)stride) != 0) {
                                dy0 = y;
                                break;
                            }
                        }
                        if (dy0 < sy1) {
                            for (uint32_t y = sy1; y > dy0; y--) {
                                if (memcmp(pixels + (size_t)(y - 1) * (size_t)stride,
                                           g_server.staged_buf + (size_t)(y - 1) * (size_t)stride,
                                           (size_t)stride) != 0) {
                                    dy1 = y;
                                    break;
                                }
                            }
                        }
                        if (dy0 < dy1) {
                            memcpy(g_server.staged_buf + (size_t)dy0 * (size_t)stride,
                                   pixels + (size_t)dy0 * (size_t)stride,
                                   (size_t)(dy1 - dy0) * (size_t)stride);
                            if (g_server.staged_dirty_y0 >= g_server.staged_dirty_y1) {
                                g_server.staged_dirty_y0 = dy0;
                                g_server.staged_dirty_y1 = dy1;
                            } else {
                                if (dy0 < g_server.staged_dirty_y0) g_server.staged_dirty_y0 = dy0;
                                if (dy1 > g_server.staged_dirty_y1) g_server.staged_dirty_y1 = dy1;
                            }
                            g_server.staged_seq++;
                            pthread_cond_signal(&g_server.frame_cv);
                        }
                    }
                }
                pthread_mutex_unlock(&g_server.frame_mtx);
            }
            surface->has_damage = 0;
            surface->dmg_y0 = 0;
            surface->dmg_y1 = 0;

            wl_shm_buffer_end_access(shm);
            wl_buffer_send_release(surface->current_buffer);

            // Respond to all frame callbacks
            struct hd_frame_cb *cb, *tmp;
            wl_list_for_each_safe(cb, tmp, &surface->frame_callbacks, link) {
                wl_callback_send_done(cb->resource, now_ms());
                wl_resource_destroy(cb->resource);
                free(cb);
            }
            wl_list_init(&surface->frame_callbacks);
            wl_display_flush_clients(g_server.display);

            if (g_server.max_frames > 0 && g_server.frame_count >= g_server.max_frames) {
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
    (void)client; (void)x; (void)width;
    struct hd_surface *surface = wl_resource_get_user_data(resource);
    record_surface_damage(surface, y, height);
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
    if (g_server.active_surface == resource) g_server.active_surface = NULL;
    if (g_server.ptr_focus_surface == resource) g_server.ptr_focus_surface = NULL;
    if (g_server.kbd_focus_surface == resource) g_server.kbd_focus_surface = NULL;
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
    g_server.has_toplevel = 1;

    struct wl_array states;
    wl_array_init(&states);
    uint32_t *st = wl_array_add(&states, sizeof(uint32_t));
    if (st) *st = XDG_TOPLEVEL_STATE_ACTIVATED;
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
    (void)c; (void)r; (void)serial; (void)hotspot_x; (void)hotspot_y;
    if (surface) {
        struct hd_surface *s = wl_resource_get_user_data(surface);
        if (s) s->is_cursor = 1;
    }
}
static void pointer_release(struct wl_client *c, struct wl_resource *r) { wl_resource_destroy(r); }
static const struct wl_pointer_interface pointer_implementation = {
    pointer_set_cursor,
    pointer_release,
};

static void pointer_resource_destroy(struct wl_resource *r) {
    for (int i = 0; i < g_server.pointer_count; i++) {
        if (g_server.pointers[i] == r) {
            g_server.pointers[i] = g_server.pointers[--g_server.pointer_count];
            break;
        }
    }
}

static void seat_get_pointer(struct wl_client *client, struct wl_resource *resource, uint32_t id) {
    struct wl_resource *res = wl_resource_create(client, &wl_pointer_interface, wl_resource_get_version(resource), id);
    wl_resource_set_implementation(res, &pointer_implementation, NULL, pointer_resource_destroy);
    if (g_server.pointer_count < MAX_SEAT_RES) {
        g_server.pointers[g_server.pointer_count++] = res;
    }
    if (g_server.active_surface && wl_resource_get_client(g_server.active_surface) == client) {
        g_server.ptr_focus_surface = NULL;
        ensure_pointer_focus();
    }
}

static void keyboard_resource_destroy(struct wl_resource *r) {
    for (int i = 0; i < g_server.keyboard_count; i++) {
        if (g_server.keyboards[i] == r) {
            g_server.keyboards[i] = g_server.keyboards[--g_server.keyboard_count];
            break;
        }
    }
}

static void keyboard_release(struct wl_client *c, struct wl_resource *r) { (void)c; wl_resource_destroy(r); }
static const struct wl_keyboard_interface keyboard_implementation = {
    keyboard_release,
};

static int create_keymap_fd(size_t *out_size) {
    size_t sz = (size_t)_tmp_keymap_xkb_len + 1;
    int fd = -1;
#ifdef SYS_memfd_create
    fd = (int)syscall(SYS_memfd_create, "hd_keymap", 1 /* MFD_CLOEXEC */);
#endif
    if (fd < 0) {
        const char *rdir = getenv("XDG_RUNTIME_DIR");
        if (!rdir || !*rdir) rdir = "/tmp";
        char tmpl[512];
        snprintf(tmpl, sizeof(tmpl), "%s/hd_keymap_XXXXXX", rdir);
        fd = mkstemp(tmpl);
        if (fd >= 0) unlink(tmpl);
    }
    if (fd < 0) return -1;
    if (ftruncate(fd, (off_t)sz) < 0) { close(fd); return -1; }
    void *m = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (m == MAP_FAILED) { close(fd); return -1; }
    memcpy(m, _tmp_keymap_xkb, _tmp_keymap_xkb_len);
    ((char *)m)[_tmp_keymap_xkb_len] = '\0';
    munmap(m, sz);
    *out_size = sz;
    return fd;
}

static void seat_get_keyboard(struct wl_client *client, struct wl_resource *resource, uint32_t id) {
    uint32_t ver = wl_resource_get_version(resource);
    struct wl_resource *res = wl_resource_create(client, &wl_keyboard_interface, ver, id);
    wl_resource_set_implementation(res, &keyboard_implementation, NULL, keyboard_resource_destroy);
    if (g_server.keyboard_count < MAX_SEAT_RES) {
        g_server.keyboards[g_server.keyboard_count++] = res;
    }
    size_t ksz = 0;
    int kfd = create_keymap_fd(&ksz);
    if (kfd >= 0) {
        wl_keyboard_send_keymap(res, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, kfd, (uint32_t)ksz);
        close(kfd);
    } else {
        wl_keyboard_send_keymap(res, WL_KEYBOARD_KEYMAP_FORMAT_NO_KEYMAP, 0, 0);
    }
    if (ver >= WL_KEYBOARD_REPEAT_INFO_SINCE_VERSION) {
        wl_keyboard_send_repeat_info(res, 35, 350);
    }
    if (g_server.active_surface && wl_resource_get_client(g_server.active_surface) == client) {
        g_server.kbd_focus_surface = NULL;
        ensure_keyboard_focus();
    }
}

static void seat_get_touch(struct wl_client *c, struct wl_resource *r, uint32_t id) { (void)c; (void)r; (void)id; }
static void seat_release(struct wl_client *c, struct wl_resource *r) { (void)c; wl_resource_destroy(r); }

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
    wl_seat_send_capabilities(res, WL_SEAT_CAPABILITY_POINTER | WL_SEAT_CAPABILITY_KEYBOARD);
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
/* kill -USR1 <pid>: dump the latest frame to /data/storage/el2/base/files/steam/tmp/hd_dump.ppm (atomic rename). */
static int on_dump_signal(int signo, void *data) {
    (void)signo;
    (void)data;
    pthread_mutex_lock(&g_server.frame_mtx);
    if (g_server.staged_buf && g_server.staged_w && g_server.staged_h) {
        dump_ppm("/data/storage/el2/base/files/steam/tmp/hd_dump.ppm", (int)g_server.staged_w, (int)g_server.staged_h,
                 (int)g_server.staged_stride, g_server.staged_fmt, g_server.staged_buf);
    }
    pthread_mutex_unlock(&g_server.frame_mtx);
    return 0;
}

static void on_timeout(int sig) {
    (void)sig;
    fprintf(stderr, "HD_COMPOSITOR_TIMEOUT: Exceeded timeout without receiving target frames!\n");
    if (g_server.display) wl_display_terminate(g_server.display);
}

int main(int argc, char **argv) {
    signal(SIGPIPE, SIG_IGN);
    pthread_mutex_init(&g_server.frame_mtx, NULL);
    pthread_cond_init(&g_server.frame_cv, NULL);
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--socket") && i + 1 < argc) {
            g_server.socket_name = argv[++i];
        } else if (!strcmp(argv[i], "--dump-ppm") && i + 1 < argc) {
            g_server.dump_ppm_path = argv[++i];
        } else if (!strcmp(argv[i], "--max-frames") && i + 1 < argc) {
            g_server.max_frames = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--timeout") && i + 1 < argc) {
            g_server.timeout_sec = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--input-port") && i + 1 < argc) {
            g_server.input_port = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--input-sink") && i + 1 < argc) {
            const char *sink = argv[++i];
            snprintf(g_server.input_sink_host, sizeof(g_server.input_sink_host), "127.0.0.1");
            g_server.input_sink_port = 8346;
            const char *colon = strchr(sink, ':');
            if (colon) {
                size_t hlen = (size_t)(colon - sink);
                if (hlen < sizeof(g_server.input_sink_host)) {
                    memcpy(g_server.input_sink_host, sink, hlen);
                    g_server.input_sink_host[hlen] = '\0';
                }
                g_server.input_sink_port = atoi(colon + 1);
            }
        } else if (!strcmp(argv[i], "--tcp-sink") && i + 1 < argc) {
            const char *sink = argv[++i];
            snprintf(g_server.tcp_sink_host, sizeof(g_server.tcp_sink_host), "127.0.0.1");
            g_server.tcp_sink_port = 8345;
            const char *colon = strchr(sink, ':');
            if (colon) {
                size_t hlen = (size_t)(colon - sink);
                if (hlen < sizeof(g_server.tcp_sink_host)) {
                    memcpy(g_server.tcp_sink_host, sink, hlen);
                    g_server.tcp_sink_host[hlen] = '\0';
                }
                g_server.tcp_sink_port = atoi(colon + 1);
            }
        }
    }

    /* Block before any thread starts so SIGUSR1 only ever reaches the event loop's signalfd. */
    sigset_t usr1;
    sigemptyset(&usr1);
    sigaddset(&usr1, SIGUSR1);
    pthread_sigmask(SIG_BLOCK, &usr1, NULL);

    if (g_server.tcp_sink_port > 0) {
        if (pthread_create(&g_server.tcp_thread, NULL, tcp_sender_thread_func, NULL) == 0) {
            g_server.tcp_thread_started = 1;
        }
    }

    if (g_server.timeout_sec > 0) {
        signal(SIGALRM, on_timeout);
        alarm((unsigned int)g_server.timeout_sec);
    }

    g_server.display = wl_display_create();
    if (!g_server.display) {
        fprintf(stderr, "Failed to create Wayland display\n");
        return 1;
    }
    g_server.loop = wl_display_get_event_loop(g_server.display);
    if (!wl_event_loop_add_signal(g_server.loop, SIGUSR1, on_dump_signal, NULL)) {
        fprintf(stderr, "HD_COMPOSITOR_WARN: SIGUSR1 frame dump unavailable\n");
    }

    if (g_server.input_port > 0) {
        int lfd = socket(AF_INET, SOCK_STREAM, 0);
        if (lfd >= 0) {
            int opt = 1;
            setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
            int flags = fcntl(lfd, F_GETFL, 0);
            if (flags >= 0) fcntl(lfd, F_SETFL, flags | O_NONBLOCK);
            struct sockaddr_in sin;
            memset(&sin, 0, sizeof(sin));
            sin.sin_family = AF_INET;
            sin.sin_addr.s_addr = inet_addr("127.0.0.1");
            sin.sin_port = htons((uint16_t)g_server.input_port);
            if (bind(lfd, (struct sockaddr *)&sin, sizeof(sin)) == 0 && listen(lfd, 4) == 0) {
                g_server.input_listen_fd = lfd;
                g_server.input_listen_src = wl_event_loop_add_fd(g_server.loop, lfd, WL_EVENT_READABLE,
                                                                 on_input_accept, NULL);
                fprintf(stderr, "HD_COMPOSITOR: Input TCP server listening on 127.0.0.1:%d\n", g_server.input_port);
            } else {
                fprintf(stderr, "HD_COMPOSITOR_WARN: Input TCP bind(%d) failed: %s\n", g_server.input_port, strerror(errno));
                close(lfd);
            }
        }
    }

    if (g_server.input_sink_port > 0) {
        try_connect_input_sink();
        g_server.input_retry_timer = wl_event_loop_add_timer(g_server.loop, on_input_retry_timer, NULL);
        if (g_server.input_retry_timer) {
            wl_event_source_timer_update(g_server.input_retry_timer, 1000);
        }
    }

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

    raise_thread_qos("main");
    wl_display_run(g_server.display);

    if (g_server.tcp_thread_started) {
        pthread_mutex_lock(&g_server.frame_mtx);
        g_server.sender_stop = 1;
        pthread_cond_broadcast(&g_server.frame_cv);
        pthread_mutex_unlock(&g_server.frame_mtx);
        pthread_join(g_server.tcp_thread, NULL);
        g_server.tcp_thread_started = 0;
    }
    free(g_server.staged_buf);
    g_server.staged_buf = NULL;

    if (g_server.tcp_fd >= 0) {
        close(g_server.tcp_fd);
        g_server.tcp_fd = -1;
    }

    wl_display_destroy(g_server.display);
    pthread_cond_destroy(&g_server.frame_cv);
    pthread_mutex_destroy(&g_server.frame_mtx);
    return (g_server.frame_count >= g_server.max_frames) ? 0 : 2;
}
