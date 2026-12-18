// Text for map labels: TrueType glyphs (stb_truetype) cached per size, with
// halos, and text drawn along curved paths.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "em_raster.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { EM_FONT_REGULAR = 0, EM_FONT_MEDIUM, EM_FONT_BOLD, EM_FONT_ITALIC, EM_FONT_ICONS, EM_FONT_COUNT };

// Registers a font (the data must stay valid). Returns false if unreadable.
bool em_font_add(int slot, const uint8_t *ttf, size_t len);
bool em_font_ready(int slot);

typedef struct {
    float width, ascent, descent;
} em_text_metrics_t;

em_text_metrics_t em_text_measure(int font, float size, const char *utf8);

// Draws text with its baseline starting at (x, y). halo_px 0 = none.
void em_text_draw(em_canvas_t *c, int font, float size, float x, float y, const char *utf8, uint16_t color,
                  uint16_t halo, float halo_px);

// Draws text centered on (cx, cy) rotated by `angle` radians.
void em_text_draw_rotated(em_canvas_t *c, int font, float size, float cx, float cy, float angle, const char *utf8,
                          uint16_t color, uint16_t halo, float halo_px);

// Draws text along a polyline, centered at arc length `center`. Returns
// false (drawing nothing) if the path bends too sharply.
bool em_text_along(em_canvas_t *c, int font, float size, const float *px, const float *py, int n, float center,
                   const char *utf8, uint16_t color, uint16_t halo, float halo_px);

// Next code point of a UTF-8 string (advances *s).
uint32_t em_utf8_next(const char **s);

#ifdef __cplusplus
}
#endif
