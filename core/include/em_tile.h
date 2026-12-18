// Renders one 256x256 map tile from vector data, and collects its labels
// (drawn later, upright, across tiles).
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "em_pmtiles.h"
#include "em_raster.h"

#ifdef __cplusplus
extern "C" {
#endif

#define EM_TILE 256

enum { EM_LBL_POINT = 0, EM_LBL_LINE, EM_LBL_SHIELD };
enum { EM_SHIELD_INTERSTATE = 0, EM_SHIELD_US, EM_SHIELD_STATE };

typedef struct {
    uint8_t type;
    uint8_t font;
    uint8_t shield;      // shield style for EM_LBL_SHIELD
    uint8_t has_icon;
    int16_t rank;        // lower = placed first
    float size;
    uint16_t color, halo;
    uint16_t icon_bg;
    float x, y;          // anchor, tile pixels (point and shield labels)
    uint16_t npts;
    float *px, *py;      // path, tile pixels (line labels)
    char text[44];
    char icon[5];        // UTF-8 Material icon
} em_label_t;

typedef struct {
    em_label_t *a;
    int n, cap;
} em_labels_t;

void em_labels_clear(em_labels_t *l);
void em_labels_free(em_labels_t *l);

typedef struct em_tile_ctx em_tile_ctx_t;

em_tile_ctx_t *em_tile_ctx_new(void);
void em_tile_ctx_free(em_tile_ctx_t *c);

// Renders display tile z/x/y into `out` (256x256). Labels go to `labels`
// (may be NULL). Uses the first pack holding the tile, overzooming when the
// zoom is beyond the data. Returns false if no pack has data for it.
bool em_tile_render(em_tile_ctx_t *ctx, em_pmtiles_t *const *packs, int npacks, int z, uint32_t x, uint32_t y,
                    bool night, em_canvas_t *out, em_labels_t *labels);

#ifdef __cplusplus
}
#endif
