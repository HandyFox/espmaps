// PMTiles v3 archive reader (the map packs: Protomaps vector tiles).
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct em_pmtiles em_pmtiles_t;

typedef struct {
    uint8_t min_zoom, max_zoom;
    double min_lat, min_lon, max_lat, max_lon;
    uint8_t tile_type;         // 1 = MVT
    uint8_t tile_compression;  // 2 = gzip
} em_pmtiles_info_t;

em_pmtiles_t *em_pmtiles_open(const char *path);
void em_pmtiles_close(em_pmtiles_t *p);
const em_pmtiles_info_t *em_pmtiles_info(const em_pmtiles_t *p);

// Reads and decompresses tile z/x/y. Returns a malloc'ed buffer (caller
// frees) or NULL when the archive has no such tile.
uint8_t *em_pmtiles_get(em_pmtiles_t *p, int z, uint32_t x, uint32_t y, size_t *len);

// Tile id as defined by the PMTiles spec (Hilbert order per zoom).
uint64_t em_pmtiles_tile_id(int z, uint32_t x, uint32_t y);

#ifdef __cplusplus
}
#endif
