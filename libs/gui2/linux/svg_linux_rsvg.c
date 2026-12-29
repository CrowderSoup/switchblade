// SVG icons that need more than the bundled nanosvg: it skips <use>, filters, masks, clips, styles
// and text, which leaves an icon blank or boxed in black. librsvg draws those where it is installed.
#define _GNU_SOURCE
#include "gui2_linux.h"
#include <cairo.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SVG_SCAN_MAX (1024u * 1024u)

typedef struct RsvgHandle RsvgHandle;
typedef struct { double x, y, width, height; } RsvgRect;

typedef struct {
    bool tried;
    RsvgHandle *(*from_file)(const char *path, void **err);
    int (*render)(RsvgHandle *h, cairo_t *cr, const RsvgRect *viewport, void **err);
    void (*unref)(void *obj);
} RsvgApi;

static RsvgApi g_rsvg;

static bool rsvg_load(void) {
    if (!g_rsvg.tried) {
        g_rsvg.tried = true;
        void *lib = dlopen("librsvg-2.so.2", RTLD_NOW | RTLD_LOCAL);
        if (lib) {
            // g_object_unref resolves through librsvg's own dependency on GObject.
            *(void **)&g_rsvg.from_file = dlsym(lib, "rsvg_handle_new_from_file");
            *(void **)&g_rsvg.render = dlsym(lib, "rsvg_handle_render_document");
            *(void **)&g_rsvg.unref = dlsym(lib, "g_object_unref");
        }
    }
    return g_rsvg.from_file && g_rsvg.render && g_rsvg.unref;
}

// Whether the file at `path` uses an element nanosvg ignores.
static bool svg_needs_rsvg(const char *path) {
    static const char *const elements[] = { "<use", "<filter", "<mask", "<clipPath", "<style", "<text", "<image", "<symbol", "<pattern" };
    FILE *f = fopen(path, "rbe");
    if (!f) return false;
    char *buf = malloc(SVG_SCAN_MAX + 1u);
    size_t n = buf ? fread(buf, 1u, SVG_SCAN_MAX, f) : 0u;
    fclose(f);
    bool found = false;
    if (buf) {
        buf[n] = '\0';
        for (size_t i = 0; i < sizeof(elements) / sizeof(elements[0]) && !found; i++) found = strstr(buf, elements[i]) != NULL;
    }
    free(buf);
    return found;
}

// Straight RGBA, fitted and centered in `px_w` x `px_h`; false leaves the file to nanosvg.
bool gui2_linux_rasterize_svg_rsvg(const char *path, uint32_t px_w, uint32_t px_h, uint8_t *out_rgba) {
    if (!path || !out_rgba || px_w == 0 || px_h == 0 || !svg_needs_rsvg(path) || !rsvg_load()) return false;
    RsvgHandle *h = g_rsvg.from_file(path, NULL);
    if (!h) return false;
    cairo_surface_t *surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, (int)px_w, (int)px_h);
    cairo_t *cr = cairo_create(surf);
    const RsvgRect viewport = { 0.0, 0.0, (double)px_w, (double)px_h };
    bool ok = g_rsvg.render(h, cr, &viewport, NULL) != 0 && cairo_status(cr) == CAIRO_STATUS_SUCCESS;
    cairo_destroy(cr);
    g_rsvg.unref(h);
    cairo_surface_flush(surf);
    const uint8_t *px = cairo_image_surface_get_data(surf);
    size_t stride = (size_t)cairo_image_surface_get_stride(surf);
    if (!px) ok = false;
    for (uint32_t y = 0; ok && y < px_h; y++) {
        for (uint32_t x = 0; x < px_w; x++) {
            uint32_t v;
            memcpy(&v, px + (size_t)y * stride + (size_t)x * 4u, 4u);
            uint32_t a = v >> 24;
            uint8_t *o = out_rgba + ((size_t)y * px_w + x) * 4u;
            for (uint32_t c = 0; c < 3u; c++) {
                uint32_t p = v >> (16u - 8u * c) & 255u;
                o[c] = a ? (uint8_t)((p * 255u + a / 2u) / a) : 0u;
            }
            o[3] = (uint8_t)a;
        }
    }
    cairo_surface_destroy(surf);
    return ok;
}
