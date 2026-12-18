// Mapbox Vector Tile decoder (protobuf), zero-copy over the tile buffer.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const uint8_t *p;
    uint32_t n;
} em_slice_t;

enum { EM_MVT_STRING = 1, EM_MVT_NUMBER, EM_MVT_BOOL };

typedef struct {
    uint8_t type;
    em_slice_t s;
    double num;
} em_mvt_value_t;

#define EM_MVT_MAX_LAYERS 24

typedef struct {
    em_slice_t name;
    uint32_t extent;
    em_slice_t raw;  // the layer message
    uint32_t nkeys, nvals;
    em_slice_t *keys;
    em_mvt_value_t *vals;
} em_mvt_layer_t;

typedef struct {
    int nlayers;
    em_mvt_layer_t layers[EM_MVT_MAX_LAYERS];
} em_mvt_tile_t;

typedef struct {
    uint8_t type;  // 1 point, 2 line, 3 polygon
    em_slice_t tags;
    em_slice_t geom;
} em_mvt_feature_t;

typedef struct {
    const em_mvt_layer_t *layer;
    const uint8_t *p, *end;
} em_mvt_iter_t;

// Parses the tile's layers (keys and values are allocated; free with em_mvt_free).
bool em_mvt_parse(const uint8_t *buf, size_t len, em_mvt_tile_t *t);
void em_mvt_free(em_mvt_tile_t *t);
const em_mvt_layer_t *em_mvt_layer(const em_mvt_tile_t *t, const char *name);
// Index of a key in a layer, or -1.
int em_mvt_key(const em_mvt_layer_t *l, const char *key);

void em_mvt_iter(const em_mvt_layer_t *l, em_mvt_iter_t *it);
bool em_mvt_next(em_mvt_iter_t *it, em_mvt_feature_t *f);

// Value of key index `k` in a feature, or NULL.
const em_mvt_value_t *em_mvt_get(const em_mvt_layer_t *l, const em_mvt_feature_t *f, int k);
bool em_mvt_str_eq(const em_mvt_value_t *v, const char *s);
// Copies a string value into buf (NUL-terminated); "" if absent.
void em_mvt_str(const em_mvt_value_t *v, char *buf, int len);
double em_mvt_num(const em_mvt_value_t *v, double def);

// Geometry decoded into points (x = gx * scale + ox, y likewise).
typedef struct {
    float *x, *y;
    uint32_t n, cap;
    uint32_t *part_start;  // first point of each ring / line
    uint32_t nparts, partcap;
} em_geom_t;

void em_geom_reset(em_geom_t *g);
void em_geom_free(em_geom_t *g);
bool em_mvt_geometry(const em_mvt_feature_t *f, float scale, float ox, float oy, em_geom_t *g);

#ifdef __cplusplus
}
#endif
