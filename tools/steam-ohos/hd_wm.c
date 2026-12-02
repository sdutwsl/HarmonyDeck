/*
 * hd-wm: Minimal EWMH X11 window manager for HarmonyDeck's rootful Xwayland session.
 *
 * Responsibilities:
 *   - Acquire SubstructureRedirect on the X11 root window and advertise EWMH
 *     (_NET_SUPPORTING_WM_CHECK, _NET_SUPPORTED incl. _NET_WM_STATE_FULLSCREEN, etc.).
 *   - Map normal top-level windows (e.g. Steam Big Picture / SDL / CEF / games)
 *     borderless and sized to fill the entire root window (0,0 + root_w x root_h).
 *   - Center transient / dialog windows at their requested size (clamped to root).
 *   - Leave override-redirect windows (menus, dropdowns, tooltips) untouched.
 *   - Listen for RandR screen changes and root ConfigureNotify when Xwayland resizes
 *     via Wayland xdg_toplevel.configure, and immediately resize all fullscreen
 *     managed windows to match the new root window dimensions.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/Xrandr.h>

#define MAX_CLIENTS 128

typedef enum {
    CLIENT_FULLSCREEN = 0,
    CLIENT_DIALOG = 1,
} client_mode_t;

typedef struct {
    Window win;
    client_mode_t mode;
    bool is_dialog_default;
    int req_w;
    int req_h;
    int cur_x;
    int cur_y;
    int cur_w;
    int cur_h;
    char name[128];
} wm_client_t;

static Display *g_dpy = NULL;
static int g_screen = 0;
static Window g_root = None;
static Window g_wm_check = None;
static int g_root_w = 0;
static int g_root_h = 0;
static int g_rr_event_base = -1;
static int g_rr_error_base = -1;
static bool g_has_randr = false;
static volatile sig_atomic_t g_running = 1;
static bool g_wm_access_error = false;
static FILE *g_logf = NULL;

static wm_client_t g_clients[MAX_CLIENTS];
static int g_client_count = 0;
static Window g_active_win = None;

/* Atoms */
static Atom A_UTF8_STRING;
static Atom A_WM_STATE;
static Atom A_WM_PROTOCOLS;
static Atom A_WM_DELETE_WINDOW;
static Atom A_NET_SUPPORTED;
static Atom A_NET_SUPPORTING_WM_CHECK;
static Atom A_NET_WM_NAME;
static Atom A_NET_WM_STATE;
static Atom A_NET_WM_STATE_FULLSCREEN;
static Atom A_NET_WM_STATE_MAXIMIZED_HORZ;
static Atom A_NET_WM_STATE_MAXIMIZED_VERT;
static Atom A_NET_WM_STATE_FOCUSED;
static Atom A_NET_ACTIVE_WINDOW;
static Atom A_NET_CLIENT_LIST;
static Atom A_NET_CLIENT_LIST_STACKING;
static Atom A_NET_DESKTOP_GEOMETRY;
static Atom A_NET_WORKAREA;
static Atom A_NET_CURRENT_DESKTOP;
static Atom A_NET_NUMBER_OF_DESKTOPS;
static Atom A_NET_WM_WINDOW_TYPE;
static Atom A_NET_WM_WINDOW_TYPE_NORMAL;
static Atom A_NET_WM_WINDOW_TYPE_DIALOG;
static Atom A_NET_WM_WINDOW_TYPE_UTILITY;
static Atom A_NET_WM_WINDOW_TYPE_SPLASH;
static Atom A_NET_WM_WINDOW_TYPE_POPUP_MENU;
static Atom A_NET_WM_WINDOW_TYPE_DROPDOWN_MENU;
static Atom A_NET_WM_WINDOW_TYPE_MENU;
static Atom A_NET_WM_WINDOW_TYPE_TOOLTIP;
static Atom A_NET_WM_WINDOW_TYPE_NOTIFICATION;
static Atom A_NET_WM_ALLOWED_ACTIONS;
static Atom A_NET_WM_ACTION_FULLSCREEN;
static Atom A_NET_WM_ACTION_RESIZE;
static Atom A_NET_WM_ACTION_MOVE;
static Atom A_NET_WM_ACTION_CLOSE;
static Atom A_NET_MOVERESIZE_WINDOW;

static void wm_log(const char *fmt, ...) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    struct tm tm_now;
    localtime_r(&ts.tv_sec, &tm_now);
    char prefix[48];
    snprintf(prefix, sizeof(prefix), "[%02d:%02d:%02d.%03ld] [HD_WM] ",
             tm_now.tm_hour, tm_now.tm_min, tm_now.tm_sec, ts.tv_nsec / 1000000L);

    va_list ap;
    va_start(ap, fmt);
    fputs(prefix, stdout);
    vfprintf(stdout, fmt, ap);
    fputc('\n', stdout);
    fflush(stdout);
    va_end(ap);

    if (g_logf) {
        va_start(ap, fmt);
        fputs(prefix, g_logf);
        vfprintf(g_logf, fmt, ap);
        fputc('\n', g_logf);
        fflush(g_logf);
        va_end(ap);
    }
}

static void on_signal(int sig) {
    (void)sig;
    g_running = 0;
}

static int x_error_handler(Display *dpy, XErrorEvent *ev) {
    if (ev->error_code == BadAccess && ev->request_code == 2 /* X_ChangeWindowAttributes */) {
        g_wm_access_error = true;
    }
    if (ev->error_code != BadWindow && ev->error_code != BadDrawable && ev->error_code != BadMatch) {
        char buf[128] = {0};
        XGetErrorText(dpy, ev->error_code, buf, sizeof(buf));
        wm_log("X11 error: code=%d (%s) req=%d minor=%d res=0x%lx",
               ev->error_code, buf, ev->request_code, ev->minor_code, ev->resourceid);
    }
    return 0;
}

static int x_io_error_handler(Display *dpy) {
    (void)dpy;
    wm_log("X11 display connection closed, exiting");
    _exit(0);
    return 0;
}

static void init_atoms(void) {
#define INTERN(var, name) var = XInternAtom(g_dpy, name, False)
    INTERN(A_UTF8_STRING, "UTF8_STRING");
    INTERN(A_WM_STATE, "WM_STATE");
    INTERN(A_WM_PROTOCOLS, "WM_PROTOCOLS");
    INTERN(A_WM_DELETE_WINDOW, "WM_DELETE_WINDOW");
    INTERN(A_NET_SUPPORTED, "_NET_SUPPORTED");
    INTERN(A_NET_SUPPORTING_WM_CHECK, "_NET_SUPPORTING_WM_CHECK");
    INTERN(A_NET_WM_NAME, "_NET_WM_NAME");
    INTERN(A_NET_WM_STATE, "_NET_WM_STATE");
    INTERN(A_NET_WM_STATE_FULLSCREEN, "_NET_WM_STATE_FULLSCREEN");
    INTERN(A_NET_WM_STATE_MAXIMIZED_HORZ, "_NET_WM_STATE_MAXIMIZED_HORZ");
    INTERN(A_NET_WM_STATE_MAXIMIZED_VERT, "_NET_WM_STATE_MAXIMIZED_VERT");
    INTERN(A_NET_WM_STATE_FOCUSED, "_NET_WM_STATE_FOCUSED");
    INTERN(A_NET_ACTIVE_WINDOW, "_NET_ACTIVE_WINDOW");
    INTERN(A_NET_CLIENT_LIST, "_NET_CLIENT_LIST");
    INTERN(A_NET_CLIENT_LIST_STACKING, "_NET_CLIENT_LIST_STACKING");
    INTERN(A_NET_DESKTOP_GEOMETRY, "_NET_DESKTOP_GEOMETRY");
    INTERN(A_NET_WORKAREA, "_NET_WORKAREA");
    INTERN(A_NET_CURRENT_DESKTOP, "_NET_CURRENT_DESKTOP");
    INTERN(A_NET_NUMBER_OF_DESKTOPS, "_NET_NUMBER_OF_DESKTOPS");
    INTERN(A_NET_WM_WINDOW_TYPE, "_NET_WM_WINDOW_TYPE");
    INTERN(A_NET_WM_WINDOW_TYPE_NORMAL, "_NET_WM_WINDOW_TYPE_NORMAL");
    INTERN(A_NET_WM_WINDOW_TYPE_DIALOG, "_NET_WM_WINDOW_TYPE_DIALOG");
    INTERN(A_NET_WM_WINDOW_TYPE_UTILITY, "_NET_WM_WINDOW_TYPE_UTILITY");
    INTERN(A_NET_WM_WINDOW_TYPE_SPLASH, "_NET_WM_WINDOW_TYPE_SPLASH");
    INTERN(A_NET_WM_WINDOW_TYPE_POPUP_MENU, "_NET_WM_WINDOW_TYPE_POPUP_MENU");
    INTERN(A_NET_WM_WINDOW_TYPE_DROPDOWN_MENU, "_NET_WM_WINDOW_TYPE_DROPDOWN_MENU");
    INTERN(A_NET_WM_WINDOW_TYPE_MENU, "_NET_WM_WINDOW_TYPE_MENU");
    INTERN(A_NET_WM_WINDOW_TYPE_TOOLTIP, "_NET_WM_WINDOW_TYPE_TOOLTIP");
    INTERN(A_NET_WM_WINDOW_TYPE_NOTIFICATION, "_NET_WM_WINDOW_TYPE_NOTIFICATION");
    INTERN(A_NET_WM_ALLOWED_ACTIONS, "_NET_WM_ALLOWED_ACTIONS");
    INTERN(A_NET_WM_ACTION_FULLSCREEN, "_NET_WM_ACTION_FULLSCREEN");
    INTERN(A_NET_WM_ACTION_RESIZE, "_NET_WM_ACTION_RESIZE");
    INTERN(A_NET_WM_ACTION_MOVE, "_NET_WM_ACTION_MOVE");
    INTERN(A_NET_WM_ACTION_CLOSE, "_NET_WM_ACTION_CLOSE");
    INTERN(A_NET_MOVERESIZE_WINDOW, "_NET_MOVERESIZE_WINDOW");
#undef INTERN
}

static void update_root_ewmh_geometry(void) {
    unsigned long geom[2] = { (unsigned long)g_root_w, (unsigned long)g_root_h };
    XChangeProperty(g_dpy, g_root, A_NET_DESKTOP_GEOMETRY, XA_CARDINAL, 32,
                    PropModeReplace, (unsigned char *)geom, 2);
    unsigned long workarea[4] = { 0, 0, (unsigned long)g_root_w, (unsigned long)g_root_h };
    XChangeProperty(g_dpy, g_root, A_NET_WORKAREA, XA_CARDINAL, 32,
                    PropModeReplace, (unsigned char *)workarea, 4);
}

static void setup_ewmh(void) {
    g_wm_check = XCreateSimpleWindow(g_dpy, g_root, -16, -16, 1, 1, 0, 0, 0);
    const char *wm_name = "hd-wm";

    XChangeProperty(g_dpy, g_wm_check, A_NET_SUPPORTING_WM_CHECK, XA_WINDOW, 32,
                    PropModeReplace, (unsigned char *)&g_wm_check, 1);
    XChangeProperty(g_dpy, g_wm_check, A_NET_WM_NAME, A_UTF8_STRING, 8,
                    PropModeReplace, (const unsigned char *)wm_name, (int)strlen(wm_name));

    XChangeProperty(g_dpy, g_root, A_NET_SUPPORTING_WM_CHECK, XA_WINDOW, 32,
                    PropModeReplace, (unsigned char *)&g_wm_check, 1);
    XChangeProperty(g_dpy, g_root, A_NET_WM_NAME, A_UTF8_STRING, 8,
                    PropModeReplace, (const unsigned char *)wm_name, (int)strlen(wm_name));

    Atom supported[] = {
        A_NET_SUPPORTED,
        A_NET_SUPPORTING_WM_CHECK,
        A_NET_WM_NAME,
        A_NET_WM_STATE,
        A_NET_WM_STATE_FULLSCREEN,
        A_NET_WM_STATE_MAXIMIZED_HORZ,
        A_NET_WM_STATE_MAXIMIZED_VERT,
        A_NET_WM_STATE_FOCUSED,
        A_NET_ACTIVE_WINDOW,
        A_NET_CLIENT_LIST,
        A_NET_CLIENT_LIST_STACKING,
        A_NET_DESKTOP_GEOMETRY,
        A_NET_WORKAREA,
        A_NET_CURRENT_DESKTOP,
        A_NET_NUMBER_OF_DESKTOPS,
        A_NET_WM_WINDOW_TYPE,
        A_NET_WM_WINDOW_TYPE_NORMAL,
        A_NET_WM_WINDOW_TYPE_DIALOG,
        A_NET_WM_WINDOW_TYPE_UTILITY,
        A_NET_WM_WINDOW_TYPE_SPLASH,
        A_NET_WM_WINDOW_TYPE_POPUP_MENU,
        A_NET_WM_WINDOW_TYPE_DROPDOWN_MENU,
        A_NET_WM_WINDOW_TYPE_MENU,
        A_NET_WM_WINDOW_TYPE_TOOLTIP,
        A_NET_WM_WINDOW_TYPE_NOTIFICATION,
        A_NET_WM_ALLOWED_ACTIONS,
        A_NET_WM_ACTION_FULLSCREEN,
        A_NET_WM_ACTION_RESIZE,
        A_NET_WM_ACTION_MOVE,
        A_NET_WM_ACTION_CLOSE,
        A_NET_MOVERESIZE_WINDOW,
    };
    XChangeProperty(g_dpy, g_root, A_NET_SUPPORTED, XA_ATOM, 32,
                    PropModeReplace, (unsigned char *)supported,
                    (int)(sizeof(supported) / sizeof(supported[0])));

    unsigned long num_desktops = 1;
    unsigned long cur_desktop = 0;
    XChangeProperty(g_dpy, g_root, A_NET_NUMBER_OF_DESKTOPS, XA_CARDINAL, 32,
                    PropModeReplace, (unsigned char *)&num_desktops, 1);
    XChangeProperty(g_dpy, g_root, A_NET_CURRENT_DESKTOP, XA_CARDINAL, 32,
                    PropModeReplace, (unsigned char *)&cur_desktop, 1);
    update_root_ewmh_geometry();
}

static void fetch_window_name(Window w, char *out, size_t out_sz) {
    out[0] = '\0';
    Atom actual_type = None;
    int actual_fmt = 0;
    unsigned long nitems = 0, bytes_after = 0;
    unsigned char *prop = NULL;

    if (XGetWindowProperty(g_dpy, w, A_NET_WM_NAME, 0, 64, False, AnyPropertyType,
                           &actual_type, &actual_fmt, &nitems, &bytes_after, &prop) == Success &&
        prop && nitems > 0) {
        snprintf(out, out_sz, "%.*s", (int)nitems, (const char *)prop);
        XFree(prop);
        return;
    }
    if (prop) {
        XFree(prop);
        prop = NULL;
    }
    char *legacy = NULL;
    if (XFetchName(g_dpy, w, &legacy) && legacy) {
        snprintf(out, out_sz, "%s", legacy);
        XFree(legacy);
        return;
    }
    XClassHint ch = {0};
    if (XGetClassHint(g_dpy, w, &ch)) {
        if (ch.res_name || ch.res_class) {
            snprintf(out, out_sz, "%s/%s",
                     ch.res_name ? ch.res_name : "",
                     ch.res_class ? ch.res_class : "");
        }
        if (ch.res_name) XFree(ch.res_name);
        if (ch.res_class) XFree(ch.res_class);
        if (out[0]) return;
    }
    snprintf(out, out_sz, "win-0x%lx", w);
}

static bool window_has_atom_in_prop(Window w, Atom prop_atom, Atom target) {
    Atom actual_type = None;
    int actual_fmt = 0;
    unsigned long nitems = 0, bytes_after = 0;
    unsigned char *prop = NULL;
    bool found = false;
    if (XGetWindowProperty(g_dpy, w, prop_atom, 0, 32, False, XA_ATOM,
                           &actual_type, &actual_fmt, &nitems, &bytes_after, &prop) == Success &&
        prop && actual_fmt == 32) {
        Atom *atoms = (Atom *)prop;
        for (unsigned long i = 0; i < nitems; i++) {
            if (atoms[i] == target) {
                found = true;
                break;
            }
        }
    }
    if (prop) XFree(prop);
    return found;
}

static bool is_dialog_window_type(Window w) {
    Atom actual_type = None;
    int actual_fmt = 0;
    unsigned long nitems = 0, bytes_after = 0;
    unsigned char *prop = NULL;
    bool dialog = false;
    if (XGetWindowProperty(g_dpy, w, A_NET_WM_WINDOW_TYPE, 0, 16, False, XA_ATOM,
                           &actual_type, &actual_fmt, &nitems, &bytes_after, &prop) == Success &&
        prop && actual_fmt == 32) {
        Atom *atoms = (Atom *)prop;
        for (unsigned long i = 0; i < nitems; i++) {
            Atom a = atoms[i];
            if (a == A_NET_WM_WINDOW_TYPE_DIALOG ||
                a == A_NET_WM_WINDOW_TYPE_UTILITY ||
                a == A_NET_WM_WINDOW_TYPE_SPLASH ||
                a == A_NET_WM_WINDOW_TYPE_POPUP_MENU ||
                a == A_NET_WM_WINDOW_TYPE_DROPDOWN_MENU ||
                a == A_NET_WM_WINDOW_TYPE_MENU ||
                a == A_NET_WM_WINDOW_TYPE_TOOLTIP ||
                a == A_NET_WM_WINDOW_TYPE_NOTIFICATION) {
                dialog = true;
                break;
            }
            if (a == A_NET_WM_WINDOW_TYPE_NORMAL) {
                dialog = false;
                break;
            }
        }
    }
    if (prop) XFree(prop);
    return dialog;
}

static wm_client_t *find_client(Window w) {
    for (int i = 0; i < g_client_count; i++) {
        if (g_clients[i].win == w) return &g_clients[i];
    }
    return NULL;
}

static void update_client_list_props(void) {
    Window list[MAX_CLIENTS];
    for (int i = 0; i < g_client_count; i++) list[i] = g_clients[i].win;
    XChangeProperty(g_dpy, g_root, A_NET_CLIENT_LIST, XA_WINDOW, 32,
                    PropModeReplace, (unsigned char *)list, g_client_count);
    XChangeProperty(g_dpy, g_root, A_NET_CLIENT_LIST_STACKING, XA_WINDOW, 32,
                    PropModeReplace, (unsigned char *)list, g_client_count);
}

static void set_wm_state(Window w, unsigned long state) {
    unsigned long data[2] = { state, None };
    XChangeProperty(g_dpy, w, A_WM_STATE, A_WM_STATE, 32,
                    PropModeReplace, (unsigned char *)data, 2);
}

static void update_client_net_wm_state(const wm_client_t *c) {
    Atom states[4];
    int n = 0;
    if (c->mode == CLIENT_FULLSCREEN) {
        states[n++] = A_NET_WM_STATE_FULLSCREEN;
    }
    if (c->win == g_active_win) {
        states[n++] = A_NET_WM_STATE_FOCUSED;
    }
    XChangeProperty(g_dpy, c->win, A_NET_WM_STATE, XA_ATOM, 32,
                    PropModeReplace, (unsigned char *)states, n);

    Atom actions[] = {
        A_NET_WM_ACTION_FULLSCREEN,
        A_NET_WM_ACTION_RESIZE,
        A_NET_WM_ACTION_MOVE,
        A_NET_WM_ACTION_CLOSE,
    };
    XChangeProperty(g_dpy, c->win, A_NET_WM_ALLOWED_ACTIONS, XA_ATOM, 32,
                    PropModeReplace, (unsigned char *)actions,
                    (int)(sizeof(actions) / sizeof(actions[0])));
}

static void send_configure_notify(const wm_client_t *c) {
    XConfigureEvent ce;
    memset(&ce, 0, sizeof(ce));
    ce.type = ConfigureNotify;
    ce.display = g_dpy;
    ce.event = c->win;
    ce.window = c->win;
    ce.x = c->cur_x;
    ce.y = c->cur_y;
    ce.width = c->cur_w;
    ce.height = c->cur_h;
    ce.border_width = 0;
    ce.above = None;
    ce.override_redirect = False;
    XSendEvent(g_dpy, c->win, False, StructureNotifyMask, (XEvent *)&ce);
}

static void apply_client_geometry(wm_client_t *c, const char *reason) {
    int x = 0, y = 0, w = g_root_w, h = g_root_h;
    if (c->mode == CLIENT_DIALOG) {
        w = c->req_w > 0 ? c->req_w : g_root_w / 2;
        h = c->req_h > 0 ? c->req_h : g_root_h / 2;
        if (w > g_root_w) w = g_root_w;
        if (h > g_root_h) h = g_root_h;
        if (w < 1) w = 1;
        if (h < 1) h = 1;
        x = (g_root_w - w) / 2;
        y = (g_root_h - h) / 2;
    }

    XWindowChanges wc;
    memset(&wc, 0, sizeof(wc));
    wc.x = x;
    wc.y = y;
    wc.width = w;
    wc.height = h;
    wc.border_width = 0;
    XConfigureWindow(g_dpy, c->win, CWX | CWY | CWWidth | CWHeight | CWBorderWidth, &wc);

    c->cur_x = x;
    c->cur_y = y;
    c->cur_w = w;
    c->cur_h = h;
    update_client_net_wm_state(c);
    send_configure_notify(c);

    wm_log("manage[%s] win=0x%lx name=\"%s\" mode=%s geom=%d,%d+%dx%d root=%dx%d",
           reason, c->win, c->name,
           c->mode == CLIENT_FULLSCREEN ? "fullscreen" : "dialog",
           x, y, w, h, g_root_w, g_root_h);
}

static void focus_client(wm_client_t *c) {
    Window prev = g_active_win;
    g_active_win = c ? c->win : None;

    if (prev != None && prev != g_active_win) {
        wm_client_t *old_c = find_client(prev);
        if (old_c) update_client_net_wm_state(old_c);
    }

    if (c) {
        XRaiseWindow(g_dpy, c->win);
        bool accepts_input = true;
        XWMHints *hints = XGetWMHints(g_dpy, c->win);
        if (hints) {
            if ((hints->flags & InputHint) && !hints->input) {
                accepts_input = false;
            }
            XFree(hints);
        }
        if (accepts_input) {
            XSetInputFocus(g_dpy, c->win, RevertToPointerRoot, CurrentTime);
        }
        update_client_net_wm_state(c);
    } else {
        XSetInputFocus(g_dpy, g_root, RevertToPointerRoot, CurrentTime);
    }

    XChangeProperty(g_dpy, g_root, A_NET_ACTIVE_WINDOW, XA_WINDOW, 32,
                    PropModeReplace, (unsigned char *)&g_active_win, 1);
}

static void manage_window(Window w, bool do_map, const char *reason) {
    if (w == None || w == g_root || w == g_wm_check) return;

    XWindowAttributes attr;
    if (!XGetWindowAttributes(g_dpy, w, &attr)) return;
    if (attr.override_redirect) {
        if (do_map) XMapWindow(g_dpy, w);
        return;
    }
    if (attr.class == InputOnly) {
        if (do_map) XMapWindow(g_dpy, w);
        return;
    }

    wm_client_t *c = find_client(w);
    if (!c) {
        if (g_client_count >= MAX_CLIENTS) {
            wm_log("client table full, mapping win=0x%lx unmanaged", w);
            if (do_map) XMapWindow(g_dpy, w);
            return;
        }
        c = &g_clients[g_client_count++];
        memset(c, 0, sizeof(*c));
        c->win = w;
        c->req_w = attr.width > 0 ? attr.width : 640;
        c->req_h = attr.height > 0 ? attr.height : 480;
        fetch_window_name(w, c->name, sizeof(c->name));

        Window transient = None;
        bool has_transient = (XGetTransientForHint(g_dpy, w, &transient) != 0 &&
                              transient != None && transient != g_root);
        bool dialog_type = is_dialog_window_type(w);
        bool wants_fs = window_has_atom_in_prop(w, A_NET_WM_STATE, A_NET_WM_STATE_FULLSCREEN);

        c->is_dialog_default = (has_transient || dialog_type);
        c->mode = (c->is_dialog_default && !wants_fs) ? CLIENT_DIALOG : CLIENT_FULLSCREEN;

        XSelectInput(g_dpy, w, PropertyChangeMask);
        update_client_list_props();
    } else {
        fetch_window_name(w, c->name, sizeof(c->name));
    }

    set_wm_state(w, NormalState);
    apply_client_geometry(c, reason);
    if (do_map) {
        XMapWindow(g_dpy, w);
    }
    focus_client(c);
}

static void unmanage_window(Window w, const char *reason) {
    int idx = -1;
    for (int i = 0; i < g_client_count; i++) {
        if (g_clients[i].win == w) {
            idx = i;
            break;
        }
    }
    if (idx < 0) return;

    wm_log("unmanage[%s] win=0x%lx name=\"%s\"", reason, w, g_clients[idx].name);
    for (int i = idx; i + 1 < g_client_count; i++) {
        g_clients[i] = g_clients[i + 1];
    }
    g_client_count--;
    update_client_list_props();

    if (g_active_win == w) {
        wm_client_t *next = g_client_count > 0 ? &g_clients[g_client_count - 1] : NULL;
        focus_client(next);
    }
}

static void sync_root_geometry(const char *trigger) {
    XWindowAttributes rattr;
    if (!XGetWindowAttributes(g_dpy, g_root, &rattr)) return;
    int nw = rattr.width;
    int nh = rattr.height;
    if (nw <= 0 || nh <= 0) return;
    if (nw == g_root_w && nh == g_root_h) return;

    int ow = g_root_w, oh = g_root_h;
    g_root_w = nw;
    g_root_h = nh;
    wm_log("root resize: %dx%d -> %dx%d (trigger=%s, clients=%d)",
           ow, oh, g_root_w, g_root_h, trigger, g_client_count);
    update_root_ewmh_geometry();

    for (int i = 0; i < g_client_count; i++) {
        apply_client_geometry(&g_clients[i], "root-resize");
    }
    XFlush(g_dpy);
}

static void handle_configure_request(const XConfigureRequestEvent *ev) {
    wm_client_t *c = find_client(ev->window);
    if (!c) {
        /* Unmanaged or not-yet-mapped window: honor requested attributes for now. */
        XWindowChanges wc;
        memset(&wc, 0, sizeof(wc));
        wc.x = ev->x;
        wc.y = ev->y;
        wc.width = ev->width;
        wc.height = ev->height;
        wc.border_width = ev->border_width;
        wc.sibling = ev->above;
        wc.stack_mode = ev->detail;
        XConfigureWindow(g_dpy, ev->window, ev->value_mask, &wc);
        return;
    }

    if (c->mode == CLIENT_FULLSCREEN) {
        wm_log("ConfigureRequest(fullscreen) win=0x%lx name=\"%s\" req=%d,%d+%dx%d -> keep 0,0+%dx%d",
               c->win, c->name, ev->x, ev->y, ev->width, ev->height, g_root_w, g_root_h);
        apply_client_geometry(c, "configure-req-fs");
    } else {
        if (ev->value_mask & CWWidth) c->req_w = ev->width;
        if (ev->value_mask & CWHeight) c->req_h = ev->height;
        apply_client_geometry(c, "configure-req-dlg");
    }
}

static void handle_client_message(const XClientMessageEvent *ev) {
    if (ev->message_type == A_NET_WM_STATE && ev->format == 32) {
        wm_client_t *c = find_client(ev->window);
        if (!c) return;
        long action = ev->data.l[0]; /* 0=REMOVE, 1=ADD, 2=TOGGLE */
        Atom p1 = (Atom)ev->data.l[1];
        Atom p2 = (Atom)ev->data.l[2];
        bool touches_fs = (p1 == A_NET_WM_STATE_FULLSCREEN || p2 == A_NET_WM_STATE_FULLSCREEN ||
                           p1 == A_NET_WM_STATE_MAXIMIZED_HORZ || p2 == A_NET_WM_STATE_MAXIMIZED_HORZ ||
                           p1 == A_NET_WM_STATE_MAXIMIZED_VERT || p2 == A_NET_WM_STATE_MAXIMIZED_VERT);
        if (touches_fs) {
            client_mode_t next = c->mode;
            if (!c->is_dialog_default) {
                /* Normal top-level windows always fill the root window. */
                next = CLIENT_FULLSCREEN;
            } else if (action == 1) {
                next = CLIENT_FULLSCREEN;
            } else if (action == 0) {
                next = CLIENT_DIALOG;
            } else if (action == 2) {
                next = (c->mode == CLIENT_FULLSCREEN) ? CLIENT_DIALOG : CLIENT_FULLSCREEN;
            }
            c->mode = next;
            wm_log("ClientMessage _NET_WM_STATE win=0x%lx name=\"%s\" action=%ld -> mode=%s",
                   c->win, c->name, action, next == CLIENT_FULLSCREEN ? "fullscreen" : "dialog");
            apply_client_geometry(c, "net-wm-state");
        }
    } else if (ev->message_type == A_NET_ACTIVE_WINDOW) {
        wm_client_t *c = find_client(ev->window);
        if (c) {
            wm_log("ClientMessage _NET_ACTIVE_WINDOW win=0x%lx name=\"%s\"", c->win, c->name);
            focus_client(c);
        }
    } else if (ev->message_type == A_NET_MOVERESIZE_WINDOW) {
        wm_client_t *c = find_client(ev->window);
        if (c) {
            if (c->mode == CLIENT_DIALOG) {
                if (ev->data.l[3] > 0) c->req_w = (int)ev->data.l[3];
                if (ev->data.l[4] > 0) c->req_h = (int)ev->data.l[4];
            }
            apply_client_geometry(c, "net-moveresize");
        }
    }
}

static void scan_existing_windows(void) {
    Window root_ret = None, parent_ret = None;
    Window *children = NULL;
    unsigned int nchildren = 0;
    if (!XQueryTree(g_dpy, g_root, &root_ret, &parent_ret, &children, &nchildren)) return;
    for (unsigned int i = 0; i < nchildren; i++) {
        XWindowAttributes attr;
        if (XGetWindowAttributes(g_dpy, children[i], &attr) &&
            attr.map_state == IsViewable && !attr.override_redirect) {
            manage_window(children[i], false, "scan-existing");
        }
    }
    if (children) XFree(children);
}

static void write_ready_marker(const char *path) {
    if (!path || !path[0]) return;
    char tmp[1024];
    if (snprintf(tmp, sizeof(tmp), "%s.tmp.%d", path, (int)getpid()) >= (int)sizeof(tmp)) return;
    FILE *f = fopen(tmp, "wb");
    if (!f) {
        wm_log("failed to create ready marker %s: %s", tmp, strerror(errno));
        return;
    }
    fprintf(f, "pid=%d root=%dx%d\n", (int)getpid(), g_root_w, g_root_h);
    fclose(f);
    if (rename(tmp, path) != 0) {
        unlink(tmp);
        wm_log("failed to rename ready marker %s: %s", path, strerror(errno));
    } else {
        wm_log("ready marker written: %s", path);
    }
}

int main(void) {
    signal(SIGTERM, on_signal);
    signal(SIGINT, on_signal);
    signal(SIGPIPE, SIG_IGN);

    const char *log_path = getenv("HD_WM_LOG");
    if (log_path && log_path[0]) {
        g_logf = fopen(log_path, "wb");
        if (g_logf) setvbuf(g_logf, NULL, _IOLBF, 0);
    }

    wm_log("starting pid=%d DISPLAY=%s", (int)getpid(),
           getenv("DISPLAY") ? getenv("DISPLAY") : "(null)");

    for (int attempt = 0; attempt < 50 && g_running; attempt++) {
        g_dpy = XOpenDisplay(NULL);
        if (g_dpy) break;
        usleep(100000);
    }
    if (!g_dpy) {
        wm_log("FATAL: XOpenDisplay failed");
        return 1;
    }

    XSetErrorHandler(x_error_handler);
    XSetIOErrorHandler(x_io_error_handler);

    g_screen = DefaultScreen(g_dpy);
    g_root = RootWindow(g_dpy, g_screen);

    XWindowAttributes rattr;
    if (XGetWindowAttributes(g_dpy, g_root, &rattr)) {
        g_root_w = rattr.width;
        g_root_h = rattr.height;
    } else {
        g_root_w = DisplayWidth(g_dpy, g_screen);
        g_root_h = DisplayHeight(g_dpy, g_screen);
    }

    g_wm_access_error = false;
    XSelectInput(g_dpy, g_root,
                 SubstructureRedirectMask | SubstructureNotifyMask |
                 StructureNotifyMask | PropertyChangeMask);
    XSync(g_dpy, False);
    if (g_wm_access_error) {
        wm_log("FATAL: another window manager is already running (BadAccess on SubstructureRedirect)");
        XCloseDisplay(g_dpy);
        return 2;
    }

    if (XRRQueryExtension(g_dpy, &g_rr_event_base, &g_rr_error_base)) {
        g_has_randr = true;
        XRRSelectInput(g_dpy, g_root,
                       RRScreenChangeNotifyMask | RRCrtcChangeNotifyMask | RROutputChangeNotifyMask);
    }

    init_atoms();
    setup_ewmh();
    scan_existing_windows();
    XSync(g_dpy, False);

    wm_log("initialized: root=%dx%d randr=%d (event_base=%d) check_win=0x%lx",
           g_root_w, g_root_h, g_has_randr ? 1 : 0, g_rr_event_base, g_wm_check);

    write_ready_marker(getenv("HD_WM_READY_FILE"));

    XEvent ev;
    while (g_running) {
        XNextEvent(g_dpy, &ev);

        if (g_has_randr && ev.type == g_rr_event_base + RRScreenChangeNotify) {
            XRRUpdateConfiguration(&ev);
            sync_root_geometry("RRScreenChangeNotify");
            continue;
        }
        if (g_has_randr && ev.type == g_rr_event_base + RRNotify) {
            XRRUpdateConfiguration(&ev);
            sync_root_geometry("RRNotify");
            continue;
        }

        switch (ev.type) {
            case MapRequest:
                manage_window(ev.xmaprequest.window, true, "MapRequest");
                break;

            case ConfigureRequest:
                handle_configure_request(&ev.xconfigurerequest);
                break;

            case ConfigureNotify:
                if (ev.xconfigure.window == g_root) {
                    sync_root_geometry("RootConfigureNotify");
                }
                break;

            case ClientMessage:
                handle_client_message(&ev.xclient);
                break;

            case UnmapNotify:
                if (ev.xunmap.event == g_root) {
                    unmanage_window(ev.xunmap.window, "UnmapNotify");
                }
                break;

            case DestroyNotify:
                unmanage_window(ev.xdestroywindow.window, "DestroyNotify");
                break;

            case PropertyNotify: {
                wm_client_t *c = find_client(ev.xproperty.window);
                if (c && (ev.xproperty.atom == A_NET_WM_NAME || ev.xproperty.atom == XA_WM_NAME)) {
                    fetch_window_name(c->win, c->name, sizeof(c->name));
                }
                break;
            }

            default:
                break;
        }
    }

    wm_log("shutting down cleanly");
    if (g_wm_check != None) XDestroyWindow(g_dpy, g_wm_check);
    XCloseDisplay(g_dpy);
    if (g_logf) fclose(g_logf);
    return 0;
}
