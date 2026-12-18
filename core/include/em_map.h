// The map view: a camera (position, zoom, rotation), a cache of rendered
// tiles, composition of the screen image, and label placement.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "em_pmtiles.h"
#include "em_raster.h"
#include "em_tile.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    double x, y;      // Web Mercator, 0..1
    double zoom;      // 0..20
    double bearing;   // degrees: compass direction shown at the top of the screen
    float anchor_x, anchor_y;  // where (x, y) sits on screen, as fractions (0.5, 0.5 = center)
} em_camera_t;

typedef struct em_map em_map_t;

typedef void (*em_overlay_fn)(void *ctx, em_canvas_t *screen, const em_camera_t *cam);

em_map_t *em_map_new(int screen_w, int screen_h, int cache_tiles);
void em_map_free(em_map_t *m);
void em_map_set_packs(em_map_t *m, em_pmtiles_t *const *packs, int n);
void em_map_set_night(em_map_t *m, bool night);
// Label detail: 0 = everything, 1 = driving (places, roads and shields; no business icons).
void em_map_set_detail(em_map_t *m, int level);
bool em_map_night(const em_map_t *m);

// Composes the view: tiles, `under` (route lines), labels, then `over` (markers).
void em_map_draw(em_map_t *m, const em_camera_t *cam, em_canvas_t *screen, em_overlay_fn under, em_overlay_fn over,
                 void *ctx);

// Renders one queued tile (call from worker threads). Returns false if none was waiting.
bool em_map_work(em_map_t *m, em_tile_ctx_t *tctx);
int em_map_pending(em_map_t *m);
// True when every tile of the last drawn view was ready.
bool em_map_complete(const em_map_t *m);
// Drops all cached tiles (after changing data or style).
void em_map_flush(em_map_t *m);

void em_map_to_screen(const em_camera_t *c, int w, int h, double wx, double wy, float *sx, float *sy);
void em_map_from_screen(const em_camera_t *c, int w, int h, float sx, float sy, double *wx, double *wy);
// Screen-sized rasterizer for drawing overlays (UI thread only).
em_raster_t *em_map_raster(em_map_t *m);
// Meters per screen pixel at the camera.
double em_map_meters_per_px(const em_camera_t *c);

#ifdef __cplusplus
}
#endif
