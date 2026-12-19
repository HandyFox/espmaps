// Offline search: places, addresses, streets, cities and ZIP codes, with
// autocomplete, typo tolerance and ranking by distance (a port of
// reflectmaps' search ranking to the compact .emsx index).
#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    EM_K_PLACE = 0,
    EM_K_STREET,
    EM_K_ADDRESS,
    EM_K_CITY,
    EM_K_TOWN,
    EM_K_VILLAGE,
    EM_K_COUNTY,
    EM_K_STATE,
    EM_K_ZIP,
    EM_K_NEIGHBORHOOD,
    EM_K_OTHER,
    EM_K_COORDS = 15,
};

typedef struct em_search_pack em_search_pack_t;

typedef struct {
    char name[96];
    char label[128];
    char category[48];
    char phone[32];
    char website[96];
    char number[16];
    uint8_t kind;
    bool approximate;  // estimated position (house number not in the data)
    bool complete;     // every query word matched
    double lat, lon;
    float distance_km;  // from the reference point (if given)
    float score;
    float importance;
    uint32_t id;  // record id within its pack
    int16_t pack;
} em_hit_t;

typedef struct {
    bool has_near;
    double near_lat, near_lon;  // map center or GPS position
    int limit;                  // results wanted (default 10)
} em_query_opts_t;

em_search_pack_t *em_search_open(const char *path);
void em_search_close(em_search_pack_t *p);
// Bounding box of the pack's records: min_lat, min_lon, max_lat, max_lon.
void em_search_bbox(const em_search_pack_t *p, double out[4]);
uint32_t em_search_record_count(const em_search_pack_t *p);

// Searches the given packs. Returns the number of hits written to `out`.
int em_search(em_search_pack_t **packs, int npacks, const char *query, const em_query_opts_t *opts, em_hit_t *out,
              int max);

// Human-readable kind ("City", "Address", ...).
const char *em_kind_label(uint8_t kind);
// Category key to words ("gas_station" -> "Gas station").
void em_category_title(const char *category, char *out, int len);

#ifdef __cplusplus
}
#endif
