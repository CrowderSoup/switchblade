// Internal shared definitions for the Switchblade Linux shell (libs/gui2/linux/shell_linux*.c).
// Non-inline internal symbols use the sb_sh_* prefix to avoid collisions across libgui2linux.a.
#pragma once

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "gui2_linux.h"
#include "os_linux_internal.h"
#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>
#include <xcb/xcb.h>

struct wl_display;
struct wl_registry;
struct wl_compositor;
struct xdg_wm_base;
struct wl_seat;
struct wl_keyboard;
struct wl_pointer;
struct wl_output;
struct wl_surface;
struct xdg_surface;
struct xdg_toplevel;
struct wl_buffer;
struct wl_shm;
struct wp_fractional_scale_manager_v1;
struct wp_fractional_scale_v1;
struct wp_viewport;
struct wp_viewporter;
struct zwlr_layer_shell_v1;
struct zwlr_layer_surface_v1;
struct xkb_context;
struct xkb_keymap;
struct xkb_state;

#define INBOX_CAP 256u

typedef struct LinuxShell {
    Gui2LinuxSurfaceKind kind;
    Gui2LinuxGpu        *gpu;
    uint32_t             w_pt, h_pt;
    float                min_w_pt, min_h_pt;
    float                base_scale;
    float                ui_scale;
    float                scale;
    bool                 headless;
    bool                 headless_daemon;
    bool                 light_mode;
    // `single_instance` owns the shared live daemon socket; `daemon_mode` keeps the windowed
    // shell alive across hide/close (and honors `start_hidden`), including isolated `--resident` runs.
    bool                 single_instance;
    bool                 daemon_mode;
    bool                 start_hidden;
    bool                 visible;
    bool                 closed;
    bool                 configured;
    bool                 animating;
    uint64_t             shown_at_ns;

    // Single-instance Unix daemon socket + thread-safe wake pipe
    int              daemon_fd;
    char             sock_path[256];
    int              wake_r, wake_w;
    pthread_mutex_t  inbox_mu;

    // Parsed /proc/self/cmdline options
    char        png_path[512];
    char        headless_query[256];
    char        headless_actions_query[256];
    int         headless_downs;
    int         headless_ticks;
    bool        has_headless_ticks;
    bool        headless_pin;
    bool        headless_actions;
    int         script_step;

    // Wayland
    struct wl_display    *wl_dpy;
    struct wl_registry   *wl_reg;
    struct wl_compositor *wl_comp;
    struct xdg_wm_base   *xdg_base;
    struct wl_seat       *wl_seat;
    struct wl_keyboard   *wl_kbd;
    struct wl_pointer    *wl_ptr;
    struct wl_output     *wl_out;
    struct wl_surface    *wl_surf;
    struct xdg_surface   *xdg_surf;
    struct xdg_toplevel  *xdg_top;
    struct xkb_context   *xkb_ctx;
    struct xkb_keymap    *xkb_map;
    struct xkb_state     *xkb_st;
    double                ptr_x, ptr_y;
    int32_t               wl_out_scale;
    // SWITCHBLADE_SCALE is set, so the compositor's own scale is ignored.
    bool                  scale_forced;

    // Overlay panel, its click-away surface, and fractional scaling (shell_linux_layer.c)
    struct zwlr_layer_shell_v1            *layer_shell;
    struct zwlr_layer_surface_v1          *layer_surf;
    struct wp_viewporter                  *viewporter;
    struct wp_viewport                    *viewport;
    struct wp_fractional_scale_manager_v1 *frac_mgr;
    struct wp_fractional_scale_v1         *frac;
    struct wl_shm                         *wl_shm;
    struct wl_buffer                      *dismiss_buf;
    struct wl_surface                     *dismiss_surf;
    struct wp_viewport                    *dismiss_viewport;
    struct zwlr_layer_surface_v1          *dismiss_layer;
    bool                                   ptr_on_dismiss;

    // Wayland key repeat state
    int32_t               rep_rate_hz;
    int32_t               rep_delay_ms;
    bool                  rep_active;
    uint32_t              rep_kc_xkb;
    uint64_t              rep_next_ns;

    // XCB
    xcb_connection_t *xcb_conn;
    xcb_window_t      xcb_root;
    xcb_window_t      xcb_win;
    xcb_colormap_t    xcb_cmap;
    xcb_atom_t        xcb_wm_protocols;
    xcb_atom_t        xcb_wm_delete;
    xcb_atom_t        xcb_net_active;

    SwitchbladeGlassKnobs knobs;
    bool       has_knobs;

    HostEvent inbox[INBOX_CAP];
    uint32_t  head, tail;
} LinuxShell;

static inline uint64_t sb_sh_mono_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000uLL + (uint64_t)ts.tv_nsec;
}

// Core shell helpers (shell_linux.c)
void     sb_sh_push_ev(LinuxShell *s, HostEvent ev);
void     sb_sh_wake(LinuxShell *s);
uint32_t sb_sh_xkb_mods(struct xkb_state *st);
uint32_t sb_sh_normalize_mods(uint32_t m);
void     sb_sh_push_xkb_key(LinuxShell *s, uint32_t kc_xkb, uint32_t override_mods, bool use_override);
void     sb_sh_xkb_cleanup(LinuxShell *s);

// Single-instance daemon socket + CLI parsing (shell_linux_daemon.c)
bool sb_sh_resolve_daemon_sock_path(char *out, size_t out_sz, bool create_dir);
bool sb_sh_send_daemon_cmd(const char *sock_path, const char *cmd);
int  sb_sh_bind_daemon_socket(const char *sock_path);
void sb_sh_parse_argv(LinuxShell *s, int argc, const char *const *argv, const char *env_ctl, bool *want_quit);
void sb_sh_parse_cmdline(LinuxShell *s, bool *want_quit);
void sb_sh_handle_daemon_clients(LinuxShell *s);

// Wayland overlay role, click-away and output scale (shell_linux_layer.c)
bool sb_sh_layer_bind_global(LinuxShell *s, struct wl_registry *reg, uint32_t name, const char *iface, uint32_t ver);
bool sb_sh_layer_wanted(const LinuxShell *s);
bool sb_sh_layer_create(LinuxShell *s);
uint32_t sb_sh_layer_buffer_scale(const LinuxShell *s);
void sb_sh_layer_attach_scale(LinuxShell *s);
void sb_sh_layer_sync_size(LinuxShell *s);
void sb_sh_layer_destroy(LinuxShell *s);
void sb_sh_layer_cleanup(LinuxShell *s);

// Wayland and XCB display backends (shell_linux_display.c)
void sb_sh_apply_logical_size(LinuxShell *s, int32_t w, int32_t h);
bool sb_sh_try_wayland(LinuxShell *s);
bool sb_sh_try_xcb(LinuxShell *s);
void sb_sh_display_cleanup(LinuxShell *s);
bool sb_sh_display_show(LinuxShell *s);
void sb_sh_display_hide(LinuxShell *s);
void sb_sh_display_apply_scale(LinuxShell *s);
void sb_sh_display_flush_present(LinuxShell *s);
void sb_sh_display_pump(LinuxShell *s);
int  sb_sh_display_fd(LinuxShell *s);
bool sb_sh_wayland_prepare_read(LinuxShell *s);
void sb_sh_wayland_cancel_read(LinuxShell *s);
void sb_sh_display_finish_poll(LinuxShell *s, bool wl_prepared, int poll_r, short revents);
