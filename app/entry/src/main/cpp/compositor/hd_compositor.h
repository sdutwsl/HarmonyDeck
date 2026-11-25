#ifndef HD_COMPOSITOR_H
#define HD_COMPOSITOR_H

#include <stdint.h>
#include <stdbool.h>
#include <native_window/external_window.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int running;
    uint32_t frame_count;
    int last_width;
    int last_height;
    int client_count;
    char socket_path[256];
    char abstract_name[64];
} hd_compositor_stats_t;

/**
 * Start the Wayland compositor background thread.
 * @param files_dir Directory for Unix socket (e.g. app filesDir), or NULL.
 * @param socket_name Socket filename in files_dir, e.g. "wayland-0".
 * @param abstract_name Abstract Unix socket name, e.g. "harmonydeck-wayland", or NULL.
 * @return 0 on success, negative error code on failure.
 */
int hd_compositor_start(const char *files_dir, const char *socket_name, const char *abstract_name);

/**
 * Stop the Wayland compositor.
 */
void hd_compositor_stop(void);

/**
 * Set or update the active native window (from XComponent).
 * @param window The OHNativeWindow pointer, or NULL to detach.
 */
void hd_compositor_set_window(OHNativeWindow *window);

/**
 * Get current compositor statistics.
 */
void hd_compositor_get_stats(hd_compositor_stats_t *stats);

/**
 * Forward a pointer/keyboard input event to the standalone Wayland compositor (TCP 127.0.0.1:8346).
 * type: 1=pointer_move (norm 0..10000), 2=pointer_button (linux btn, state), 3=axis, 4=key (evdev, state)
 */
void hd_compositor_send_input(uint32_t type, int32_t a, int32_t b);

#ifdef __cplusplus
}
#endif

#endif /* HD_COMPOSITOR_H */
