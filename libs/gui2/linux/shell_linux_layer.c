// How the panel sits on a Wayland desktop: a wlr-layer-shell overlay where the compositor has one,
// a click-away surface under it, and the compositor's (possibly fractional) output scale.
#define _GNU_SOURCE
#include "shell_linux_internal.h"
#include "fractional-scale-v1-client-protocol.h"
#include "viewporter-client-protocol.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#include <fcntl.h>
#include <math.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>

static uint32_t min_u32(uint32_t a, uint32_t b) { return a < b ? a : b; }

bool sb_sh_layer_bind_global(LinuxShell *s, struct wl_registry *reg, uint32_t name, const char *iface, uint32_t ver) {
    if (strcmp(iface, zwlr_layer_shell_v1_interface.name) == 0) s->layer_shell = wl_registry_bind(reg, name, &zwlr_layer_shell_v1_interface, min_u32(ver, 4u));
    else if (strcmp(iface, wp_viewporter_interface.name) == 0) s->viewporter = wl_registry_bind(reg, name, &wp_viewporter_interface, 1u);
    else if (strcmp(iface, wp_fractional_scale_manager_v1_interface.name) == 0) s->frac_mgr = wl_registry_bind(reg, name, &wp_fractional_scale_manager_v1_interface, 1u);
    else if (strcmp(iface, wl_shm_interface.name) == 0) s->wl_shm = wl_registry_bind(reg, name, &wl_shm_interface, 1u);
    else return false;
    return true;
}

// ---- Output scale ----

static void panel_logical_size(const LinuxShell *s, int32_t *w, int32_t *h) {
    float ui = s->ui_scale > 0.0f ? s->ui_scale : 1.0f;
    *w = (int32_t)fmaxf(16.0f, roundf((float)s->w_pt * ui));
    *h = (int32_t)fmaxf(16.0f, roundf((float)s->h_pt * ui));
}

static void preferred_scale(void *d, struct wp_fractional_scale_v1 *f, uint32_t scale_120) {
    (void)f; LinuxShell *s = (LinuxShell *)d;
    if (scale_120 == 0u || s->scale_forced) return;
    float base = fminf(fmaxf((float)scale_120 / 120.0f, 0.5f), 4.0f);
    if (fabsf(base - s->base_scale) < 0.0005f) return;
    s->base_scale = base;
    s->scale = base * (s->ui_scale > 0.0f ? s->ui_scale : 1.0f);
    if (!s->gpu) return;
    gui2_linux_gpu_resize(s->gpu, s->w_pt, s->h_pt, s->scale);
    sb_sh_push_ev(s, (HostEvent){ .kind = GUI2_EV_RESIZE, .a = (int32_t)(s->w_pt * 16u), .b = (int32_t)(s->h_pt * 16u), .t_ns = sb_sh_mono_ns() });
}
static const struct wp_fractional_scale_v1_listener frac_l = { .preferred_scale = preferred_scale };

// The integer scale the buffer has to be a multiple of: 1 when a viewport sizes the surface instead.
uint32_t sb_sh_layer_buffer_scale(const LinuxShell *s) {
    if (s->viewporter || !s->wl_surf || wl_surface_get_version(s->wl_surf) < 3) return 1u;
    int sc = (int)roundf(s->base_scale);
    return sc > 1 ? (uint32_t)sc : 1u;
}

void sb_sh_layer_attach_scale(LinuxShell *s) {
    if (!s->viewporter) {
        uint32_t sc = sb_sh_layer_buffer_scale(s);
        if (sc > 1u) wl_surface_set_buffer_scale(s->wl_surf, (int32_t)sc);
        return;
    }
    s->viewport = wp_viewporter_get_viewport(s->viewporter, s->wl_surf);
    if (s->frac_mgr) {
        s->frac = wp_fractional_scale_manager_v1_get_fractional_scale(s->frac_mgr, s->wl_surf);
        wp_fractional_scale_v1_add_listener(s->frac, &frac_l, s);
    }
    sb_sh_layer_sync_size(s);
}

void sb_sh_layer_sync_size(LinuxShell *s) {
    int32_t w, h;
    panel_logical_size(s, &w, &h);
    if (s->viewport) wp_viewport_set_destination(s->viewport, w, h);
    if (s->layer_surf) zwlr_layer_surface_v1_set_size(s->layer_surf, (uint32_t)w, (uint32_t)h);
}

// ---- Panel ----

static void panel_configure(void *d, struct zwlr_layer_surface_v1 *ls, uint32_t serial, uint32_t w, uint32_t h) {
    LinuxShell *s = (LinuxShell *)d;
    zwlr_layer_surface_v1_ack_configure(ls, serial);
    sb_sh_apply_logical_size(s, (int32_t)w, (int32_t)h);
    s->configured = true;
}
// The output went away, or the compositor dismissed the overlay.
static void panel_closed(void *d, struct zwlr_layer_surface_v1 *ls) {
    (void)ls; LinuxShell *s = (LinuxShell *)d;
    sb_sh_push_ev(s, (HostEvent){ .kind = GUI2_EV_BLUR, .t_ns = sb_sh_mono_ns() });
}
static const struct zwlr_layer_surface_v1_listener panel_l = { .configure = panel_configure, .closed = panel_closed };

// ---- Click-away ----
// The panel holds the keyboard exclusively, so a click elsewhere never takes its focus. A transparent
// surface across the rest of the output takes that click and hides the panel.

static struct wl_buffer *transparent_pixel(LinuxShell *s) {
    int fd = memfd_create("switchblade-dismiss", MFD_CLOEXEC);
    if (fd < 0) return NULL;
    struct wl_buffer *buf = NULL;
    // A new file reads as zeros: one fully transparent ARGB pixel.
    if (ftruncate(fd, 4) == 0) {
        struct wl_shm_pool *pool = wl_shm_create_pool(s->wl_shm, fd, 4);
        buf = wl_shm_pool_create_buffer(pool, 0, 1, 1, 4, WL_SHM_FORMAT_ARGB8888);
        wl_shm_pool_destroy(pool);
    }
    close(fd);
    return buf;
}

static void dismiss_configure(void *d, struct zwlr_layer_surface_v1 *ls, uint32_t serial, uint32_t w, uint32_t h) {
    LinuxShell *s = (LinuxShell *)d;
    zwlr_layer_surface_v1_ack_configure(ls, serial);
    if (w == 0u || h == 0u) return;
    if (!s->dismiss_buf) s->dismiss_buf = transparent_pixel(s);
    if (!s->dismiss_buf) return;
    wp_viewport_set_destination(s->dismiss_viewport, (int32_t)w, (int32_t)h);
    wl_surface_attach(s->dismiss_surf, s->dismiss_buf, 0, 0);
    wl_surface_damage(s->dismiss_surf, 0, 0, INT32_MAX, INT32_MAX);
    wl_surface_commit(s->dismiss_surf);
}
static void dismiss_closed(void *d, struct zwlr_layer_surface_v1 *ls) { (void)d; (void)ls; }
static const struct zwlr_layer_surface_v1_listener dismiss_l = { .configure = dismiss_configure, .closed = dismiss_closed };

static void dismiss_create(LinuxShell *s) {
    if (!s->viewporter || !s->wl_shm) return;
    s->dismiss_surf = wl_compositor_create_surface(s->wl_comp);
    if (!s->dismiss_surf) return;
    s->dismiss_viewport = wp_viewporter_get_viewport(s->viewporter, s->dismiss_surf);
    s->dismiss_layer = zwlr_layer_shell_v1_get_layer_surface(s->layer_shell, s->dismiss_surf, NULL, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "switchblade-dismiss");
    zwlr_layer_surface_v1_add_listener(s->dismiss_layer, &dismiss_l, s);
    zwlr_layer_surface_v1_set_anchor(s->dismiss_layer, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
    zwlr_layer_surface_v1_set_exclusive_zone(s->dismiss_layer, -1);
    wl_surface_commit(s->dismiss_surf);
}

// ---- Lifecycle ----

// Only the resident launcher is an overlay: a one-shot or --demo window has no hotkey to bring it
// back, so it stays an ordinary window that can't hold the keyboard.
bool sb_sh_layer_wanted(const LinuxShell *s) {
    return s->layer_shell && s->daemon_mode;
}

// Gives `wl_surf` the overlay role, centered on the output the compositor has focused.
bool sb_sh_layer_create(LinuxShell *s) {
    dismiss_create(s); // First, so it stacks under the panel.
    s->layer_surf = zwlr_layer_shell_v1_get_layer_surface(s->layer_shell, s->wl_surf, NULL, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "switchblade");
    if (!s->layer_surf) return false;
    zwlr_layer_surface_v1_add_listener(s->layer_surf, &panel_l, s);
    zwlr_layer_surface_v1_set_exclusive_zone(s->layer_surf, -1);
    zwlr_layer_surface_v1_set_keyboard_interactivity(s->layer_surf, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE);
    sb_sh_layer_sync_size(s);
    return true;
}

// Everything tied to the current `wl_surf`; the caller destroys the surface itself afterwards.
void sb_sh_layer_destroy(LinuxShell *s) {
    s->ptr_on_dismiss = false;
    if (s->frac) { wp_fractional_scale_v1_destroy(s->frac); s->frac = NULL; }
    if (s->viewport) { wp_viewport_destroy(s->viewport); s->viewport = NULL; }
    if (s->layer_surf) { zwlr_layer_surface_v1_destroy(s->layer_surf); s->layer_surf = NULL; }
    if (s->dismiss_viewport) { wp_viewport_destroy(s->dismiss_viewport); s->dismiss_viewport = NULL; }
    if (s->dismiss_layer) { zwlr_layer_surface_v1_destroy(s->dismiss_layer); s->dismiss_layer = NULL; }
    if (s->dismiss_surf) { wl_surface_destroy(s->dismiss_surf); s->dismiss_surf = NULL; }
}

void sb_sh_layer_cleanup(LinuxShell *s) {
    sb_sh_layer_destroy(s);
    if (s->dismiss_buf) { wl_buffer_destroy(s->dismiss_buf); s->dismiss_buf = NULL; }
    if (s->wl_shm) { wl_shm_destroy(s->wl_shm); s->wl_shm = NULL; }
    if (s->frac_mgr) { wp_fractional_scale_manager_v1_destroy(s->frac_mgr); s->frac_mgr = NULL; }
    if (s->viewporter) { wp_viewporter_destroy(s->viewporter); s->viewporter = NULL; }
    if (s->layer_shell) {
        if (zwlr_layer_shell_v1_get_version(s->layer_shell) >= ZWLR_LAYER_SHELL_V1_DESTROY_SINCE_VERSION) zwlr_layer_shell_v1_destroy(s->layer_shell);
        else wl_proxy_destroy((struct wl_proxy *)s->layer_shell);
        s->layer_shell = NULL;
    }
}
