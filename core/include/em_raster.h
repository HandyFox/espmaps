// Anti-aliased 2D rasterizer for RGB565 buffers: filled polygons (non-zero
// winding) and thick lines with round joins, using signed-area accumulation.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint16_t *px;
    int w, h, stride;  // stride in pixels
} em_canvas_t;

typedef struct em_raster em_raster_t;

static inline uint16_t em_rgb(uint8_t r, uint8_t g, uint8_t b) {
    return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}
static inline uint16_t em_hex(uint32_t rgb) { return em_rgb((rgb >> 16) & 0xff, (rgb >> 8) & 0xff, rgb & 0xff); }

// Blends `c` over `d` with alpha 0..255.
static inline uint16_t em_blend565(uint16_t d, uint16_t c, uint32_t a) {
    if (a >= 252) return c;
    if (a < 4) return d;
    uint32_t a5 = (a + 4) >> 3;
    uint32_t fg = (c | ((uint32_t)c << 16)) & 0x07E0F81F;
    uint32_t bg = (d | ((uint32_t)d << 16)) & 0x07E0F81F;
    uint32_t r = ((((fg - bg) * a5) >> 5) + bg) & 0x07E0F81F;
    return (uint16_t)(r | (r >> 16));
}

em_raster_t *em_raster_new(int maxw, int maxh);
void em_raster_free(em_raster_t *r);
// Starts a shape on a w x h area (<= the size given at creation).
void em_raster_begin(em_raster_t *r, int w, int h);
// Adds a closed ring.
void em_raster_poly(em_raster_t *r, const float *x, const float *y, int n);
// Adds a thick polyline (round joins and caps).
void em_raster_stroke(em_raster_t *r, const float *x, const float *y, int n, float width);
// Adds a circle.
void em_raster_circle(em_raster_t *r, float cx, float cy, float radius);
// Paints the accumulated shape onto the canvas at (ox, oy) and clears it.
void em_raster_fill(em_raster_t *r, em_canvas_t *c, int ox, int oy, uint16_t color, uint8_t alpha);
// True when nothing has been added since begin.
bool em_raster_empty(const em_raster_t *r);

void em_canvas_fill(em_canvas_t *c, uint16_t color);
void em_canvas_rect(em_canvas_t *c, int x, int y, int w, int h, uint16_t color, uint8_t alpha);
// Draws an 8-bit coverage mask (glyph) in a color.
void em_canvas_mask(em_canvas_t *c, int x, int y, const uint8_t *mask, int mw, int mh, int mstride, uint16_t color,
                    uint8_t alpha);

// Splits a polyline into dashes (on, off lengths in pixels); calls back per dash.
typedef void (*em_dash_cb)(void *ctx, const float *x, const float *y, int n);
void em_dash(const float *x, const float *y, int n, float on, float off, em_dash_cb cb, void *ctx);

#ifdef __cplusplus
}
#endif
