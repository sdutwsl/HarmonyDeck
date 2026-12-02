#ifndef HD_COMPOSITOR_H
#define HD_COMPOSITOR_H

#include <stdint.h>
#include <stdbool.h>
#include <native_window/external_window.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Default upper bound on the longer edge of the rendered Wayland/Xwayland surface.
 * Window aspect ratio is preserved (e.g. 2880x1920 3:2 -> 1920x1280); windows smaller
 * than this cap render at native 1:1 pixel resolution. */
#define HD_MAX_RENDER_LONG_EDGE 1920

typedef struct {
    int running;
    uint32_t frame_count;
    int last_width;
    int last_height;
    int viewport_width;
    int viewport_height;
    int target_width;
    int target_height;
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
int hd_compositor_start(const char *files_dir, const char *socket_name, const char *abstract_name,
                        bool external_frames);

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
int hd_compositor_capture_ppm(const char *path);

/**
 * Update the XComponent physical pixel viewport size. Computes the matching aspect-ratio
 * render size (capped by HD_MAX_RENDER_LONG_EDGE) and notifies Xwayland via xdg_toplevel.configure.
 */
void hd_compositor_set_viewport(int pixel_w, int pixel_h);

/**
 * Queue a pointer move in XComponent surface-local physical pixels (px_x, px_y).
 * Maps dynamically to the active Wayland surface coordinates accounting for SCALE_FIT_V2
 * scaling and any letterbox/pillarbox margin.
 */
void hd_compositor_send_pointer_move(double px_x, double px_y,
                                     double raw_vp_x, double raw_vp_y,
                                     double area_vp_w, double area_vp_h);

/**
 * Toggle verbose pointer coordinate mapping debug logs (HD_COMP [INPUT_DBG]).
 */
void hd_compositor_set_input_debug(bool enabled);

/**
 * Queue an input event for the in-process Wayland seat.
 * type: 1=pointer_move (norm 0..10000), 2=pointer_button (linux btn, state), 3=axis, 4=key (evdev, state)
 */
void hd_compositor_send_input(uint32_t type, int32_t a, int32_t b);

#ifdef __cplusplus
}
#endif

#endif /* HD_COMPOSITOR_H */
