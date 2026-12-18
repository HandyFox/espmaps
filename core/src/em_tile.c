#include "em_tile.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "em_geo.h"
#include "em_icons.h"
#include "em_mvt.h"
#include "em_style.h"
#include "em_text.h"

struct em_tile_ctx {
    em_raster_t *r;
    em_geom_t g;
    // decoded road geometry, kept for the casing and fill passes
    float *ax, *ay;
    uint32_t an, acap;
};

em_tile_ctx_t *em_tile_ctx_new(void) {
    em_tile_ctx_t *c = calloc(1, sizeof *c);
    if (!c) return NULL;
    c->r = em_raster_new(EM_TILE, EM_TILE);
    if (!c->r) {
        free(c);
        return NULL;
    }
    return c;
}

void em_tile_ctx_free(em_tile_ctx_t *c) {
    if (!c) return;
    em_raster_free(c->r);
    em_geom_free(&c->g);
    free(c->ax);
    free(c->ay);
    free(c);
}

void em_labels_clear(em_labels_t *l) {
    for (int i = 0; i < l->n; i++) {
        free(l->a[i].px);
        free(l->a[i].py);
    }
    l->n = 0;
}

void em_labels_free(em_labels_t *l) {
    em_labels_clear(l);
    free(l->a);
    l->a = NULL;
    l->cap = 0;
}

static em_label_t *label_new(em_labels_t *l) {
    if (!l) return NULL;
    if (l->n == l->cap) {
        int nc = l->cap ? l->cap * 2 : 64;
        em_label_t *na = realloc(l->a, sizeof(em_label_t) * nc);
        if (!na) return NULL;
        l->a = na;
        l->cap = nc;
    }
    em_label_t *x = &l->a[l->n++];
    memset(x, 0, sizeof *x);
    return x;
}

// ------------------------------------------------------------------ helpers

typedef struct {
    const em_mvt_layer_t *l;
    int k_kind, k_detail, k_name, k_min_zoom, k_sort, k_link, k_bridge, k_tunnel, k_pop, k_shield, k_network, k_ref;
} lkeys_t;

static void keys_for(const em_mvt_layer_t *l, lkeys_t *k) {
    k->l = l;
    k->k_kind = em_mvt_key(l, "kind");
    k->k_detail = em_mvt_key(l, "kind_detail");
    k->k_name = em_mvt_key(l, "name");
    k->k_min_zoom = em_mvt_key(l, "min_zoom");
    k->k_sort = em_mvt_key(l, "sort_rank");
    k->k_link = em_mvt_key(l, "is_link");
    k->k_bridge = em_mvt_key(l, "is_bridge");
    k->k_tunnel = em_mvt_key(l, "is_tunnel");
    k->k_pop = em_mvt_key(l, "population_rank");
    k->k_shield = em_mvt_key(l, "shield_text");
    k->k_network = em_mvt_key(l, "network");
    k->k_ref = em_mvt_key(l, "ref");
}

static bool kind_is(const lkeys_t *k, const em_mvt_feature_t *f, const char *s) {
    return em_mvt_str_eq(em_mvt_get(k->l, f, k->k_kind), s);
}

static void fill_parts(em_raster_t *r, const em_geom_t *g) {
    for (uint32_t p = 0; p < g->nparts; p++) {
        uint32_t s = g->part_start[p], e = g->part_start[p + 1];
        if (e - s >= 3) em_raster_poly(r, g->x + s, g->y + s, (int)(e - s));
    }
}

static void stroke_parts(em_raster_t *r, const em_geom_t *g, float w) {
    for (uint32_t p = 0; p < g->nparts; p++) {
        uint32_t s = g->part_start[p], e = g->part_start[p + 1];
        if (e - s >= 2) em_raster_stroke(r, g->x + s, g->y + s, (int)(e - s), w);
    }
}

typedef struct {
    em_raster_t *r;
    float w;
} dash_ctx_t;

static void dash_cb(void *ctx, const float *x, const float *y, int n) {
    dash_ctx_t *d = ctx;
    em_raster_stroke(d->r, x, y, n, d->w);
}

static void dash_parts(em_raster_t *r, const em_geom_t *g, float w, float on, float off) {
    dash_ctx_t d = {r, w};
    for (uint32_t p = 0; p < g->nparts; p++) {
        uint32_t s = g->part_start[p], e = g->part_start[p + 1];
        if (e - s >= 2) em_dash(g->x + s, g->y + s, (int)(e - s), on, off, dash_cb, &d);
    }
}

static bool geom_visible(const em_geom_t *g, float margin) {
    for (uint32_t i = 0; i < g->n; i++)
        if (g->x[i] > -margin && g->x[i] < EM_TILE + margin && g->y[i] > -margin && g->y[i] < EM_TILE + margin) return true;
    // a large polygon can cover the tile without vertices inside
    float minx = 1e9f, maxx = -1e9f, miny = 1e9f, maxy = -1e9f;
    for (uint32_t i = 0; i < g->n; i++) {
        minx = fminf(minx, g->x[i]);
        maxx = fmaxf(maxx, g->x[i]);
        miny = fminf(miny, g->y[i]);
        maxy = fmaxf(maxy, g->y[i]);
    }
    return g->n && maxx > -margin && minx < EM_TILE + margin && maxy > -margin && miny < EM_TILE + margin;
}

// ------------------------------------------------------------------ classification

static int road_cat(const lkeys_t *k, const em_mvt_feature_t *f, bool *link) {
    const em_mvt_value_t *kind = em_mvt_get(k->l, f, k->k_kind);
    const em_mvt_value_t *det = em_mvt_get(k->l, f, k->k_detail);
    *link = em_mvt_num(em_mvt_get(k->l, f, k->k_link), 0) != 0;
    if (em_mvt_str_eq(kind, "highway")) return EM_RD_MOTORWAY;
    if (em_mvt_str_eq(kind, "major_road")) {
        if (em_mvt_str_eq(det, "trunk") || em_mvt_str_eq(det, "trunk_link")) return EM_RD_TRUNK;
        if (em_mvt_str_eq(det, "primary") || em_mvt_str_eq(det, "primary_link")) return EM_RD_PRIMARY;
        if (em_mvt_str_eq(det, "secondary") || em_mvt_str_eq(det, "secondary_link")) return EM_RD_SECONDARY;
        return EM_RD_TERTIARY;
    }
    if (em_mvt_str_eq(kind, "minor_road")) {
        if (em_mvt_str_eq(det, "service") || em_mvt_str_eq(det, "driveway") || em_mvt_str_eq(det, "parking_aisle") ||
            em_mvt_str_eq(det, "alley"))
            return EM_RD_SERVICE;
        return EM_RD_MINOR;
    }
    if (em_mvt_str_eq(kind, "other")) return EM_RD_SERVICE;
    if (em_mvt_str_eq(kind, "path")) {
        if (em_mvt_str_eq(det, "sidewalk") || em_mvt_str_eq(det, "crossing") || em_mvt_str_eq(det, "corridor"))
            return -1;  // Google doesn't draw these
        return EM_RD_PATH;
    }
    return -1;
}

typedef struct {
    const char *kind;
    const char *icon;
    int cat;  // 0 food 1 shop 2 health 3 lodging 4 transit 5 park 6 civic 7 attraction 8 auto
} poi_map_t;

static const poi_map_t POIS[] = {
    {"restaurant", ICON_RESTAURANT, 0},     {"fast_food", ICON_FASTFOOD, 0},
    {"food_court", ICON_RESTAURANT, 0},     {"cafe", ICON_LOCAL_CAFE, 0},
    {"bar", ICON_LOCAL_BAR, 0},             {"pub", ICON_SPORTS_BAR, 0},
    {"biergarten", ICON_SPORTS_BAR, 0},     {"ice_cream", ICON_ICECREAM, 0},
    {"bakery", ICON_BAKERY_DINING, 0},      {"supermarket", ICON_LOCAL_GROCERY_STORE, 1},
    {"grocery", ICON_LOCAL_GROCERY_STORE, 1}, {"convenience", ICON_LOCAL_CONVENIENCE_STORE, 1},
    {"department_store", ICON_LOCAL_MALL, 1}, {"mall", ICON_LOCAL_MALL, 1},
    {"clothes", ICON_SHOPPING_BAG, 1},      {"shoes", ICON_SHOPPING_BAG, 1},
    {"books", ICON_SHOPPING_BAG, 1},        {"electronics", ICON_STORE, 1},
    {"hardware", ICON_BUILD, 1},            {"doityourself", ICON_BUILD, 1},
    {"alcohol", ICON_LIQUOR, 1},            {"gift", ICON_STORE, 1},
    {"florist", ICON_LOCAL_FLORIST, 1},     {"jewelry", ICON_DIAMOND, 1},
    {"hospital", ICON_LOCAL_HOSPITAL, 2},   {"clinic", ICON_MEDICAL_SERVICES, 2},
    {"doctors", ICON_MEDICAL_SERVICES, 2},  {"dentist", ICON_MEDICAL_SERVICES, 2},
    {"pharmacy", ICON_LOCAL_PHARMACY, 2},   {"chemist", ICON_LOCAL_PHARMACY, 2},
    {"hotel", ICON_HOTEL, 3},               {"motel", ICON_HOTEL, 3},
    {"hostel", ICON_HOTEL, 3},              {"guest_house", ICON_HOTEL, 3},
    {"station", ICON_TRAIN, 4},             {"train_station", ICON_TRAIN, 4},
    {"subway_entrance", ICON_TRAIN, 4},     {"bus_station", ICON_DIRECTIONS_BUS, 4},
    {"aerodrome", ICON_FLIGHT, 4},          {"airport", ICON_FLIGHT, 4},
    {"ferry_terminal", ICON_DIRECTIONS_BUS, 4},
    {"park", ICON_PARK, 5},                 {"nature_reserve", ICON_PARK, 5},
    {"national_park", ICON_PARK, 5},        {"garden", ICON_LOCAL_FLORIST, 5},
    {"playground", ICON_PARK, 5},           {"golf_course", ICON_GOLF_COURSE, 5},
    {"beach", ICON_BEACH_ACCESS, 5},        {"peak", ICON_TERRAIN, 5},
    {"school", ICON_SCHOOL, 6},             {"kindergarten", ICON_SCHOOL, 6},
    {"college", ICON_SCHOOL, 6},            {"university", ICON_SCHOOL, 6},
    {"library", ICON_LOCAL_LIBRARY, 6},     {"place_of_worship", ICON_CHURCH, 6},
    {"post_office", ICON_LOCAL_POST_OFFICE, 6}, {"townhall", ICON_ACCOUNT_BALANCE, 6},
    {"courthouse", ICON_ACCOUNT_BALANCE, 6}, {"embassy", ICON_ACCOUNT_BALANCE, 6},
    {"police", ICON_LOCAL_POLICE, 6},       {"fire_station", ICON_LOCAL_FIRE_DEPARTMENT, 6},
    {"community_centre", ICON_ACCOUNT_BALANCE, 6}, {"bank", ICON_LOCAL_ATM, 6},
    {"museum", ICON_MUSEUM, 7},             {"attraction", ICON_ATTRACTIONS, 7},
    {"memorial", ICON_ATTRACTIONS, 7},      {"monument", ICON_ATTRACTIONS, 7},
    {"zoo", ICON_PETS, 7},                  {"theme_park", ICON_ATTRACTIONS, 7},
    {"theatre", ICON_THEATER_COMEDY, 7},    {"cinema", ICON_MOVIE, 7},
    {"stadium", ICON_STADIUM, 7},           {"sports_centre", ICON_FITNESS_CENTER, 7},
    {"fitness_centre", ICON_FITNESS_CENTER, 7}, {"castle", ICON_CASTLE, 7},
    {"fuel", ICON_LOCAL_GAS_STATION, 8},    {"parking", ICON_LOCAL_PARKING, 8},
    {"charging_station", ICON_EV_STATION, 8}, {"car_repair", ICON_CAR_REPAIR, 8},
    {NULL, NULL, 0},
};

static uint16_t poi_color(const em_palette_t *p, int cat) {
    switch (cat) {
        case 0: return p->poi_food;
        case 1: return p->poi_shop;
        case 2: return p->poi_health;
        case 3: return p->poi_lodging;
        case 4: return p->poi_transit;
        case 5: return p->poi_park;
        case 6: return p->poi_civic;
        case 7: return p->poi_attraction;
        default: return p->poi_auto;
    }
}

// ------------------------------------------------------------------ rendering

static void line_label(em_labels_t *labels, const em_geom_t *g, const char *name, int rank, float size, uint16_t color,
                       uint16_t halo, int font) {
    for (uint32_t p = 0; p < g->nparts; p++) {
        uint32_t s = g->part_start[p], e = g->part_start[p + 1];
        // keep the run of points inside the tile (with a margin)
        uint32_t i = s;
        while (i < e) {
            while (i < e && (g->x[i] < -24 || g->x[i] > EM_TILE + 24 || g->y[i] < -24 || g->y[i] > EM_TILE + 24)) i++;
            uint32_t j = i;
            while (j < e && !(g->x[j] < -24 || g->x[j] > EM_TILE + 24 || g->y[j] < -24 || g->y[j] > EM_TILE + 24)) j++;
            if (j - i >= 2) {
                float len = 0;
                for (uint32_t k = i; k + 1 < j; k++) len += hypotf(g->x[k + 1] - g->x[k], g->y[k + 1] - g->y[k]);
                if (len >= 40) {
                    em_label_t *L = label_new(labels);
                    if (!L) return;
                    L->type = EM_LBL_LINE;
                    L->rank = (int16_t)rank;
                    L->size = size;
                    L->color = color;
                    L->halo = halo;
                    L->font = (uint8_t)font;
                    snprintf(L->text, sizeof L->text, "%s", name);
                    uint32_t cnt = j - i;
                    uint32_t step = cnt > 48 ? (cnt + 47) / 48 : 1;
                    uint32_t m = (cnt + step - 1) / step + 1;
                    L->px = malloc(sizeof(float) * m);
                    L->py = malloc(sizeof(float) * m);
                    if (!L->px || !L->py) {
                        labels->n--;
                        free(L->px);
                        free(L->py);
                        return;
                    }
                    uint32_t q = 0;
                    for (uint32_t k = i; k < j; k += step) {
                        L->px[q] = g->x[k];
                        L->py[q] = g->y[k];
                        q++;
                    }
                    if (L->px[q - 1] != g->x[j - 1]) {
                        L->px[q] = g->x[j - 1];
                        L->py[q] = g->y[j - 1];
                        q++;
                    }
                    L->npts = (uint16_t)q;
                }
            }
            i = j;
        }
    }
}

static void point_label(em_labels_t *labels, float x, float y, const char *text, int rank, float size, uint16_t color,
                        uint16_t halo, int font, const char *icon, uint16_t icon_bg) {
    if (x < 0 || x >= EM_TILE || y < 0 || y >= EM_TILE) return;  // each label belongs to one tile
    em_label_t *L = label_new(labels);
    if (!L) return;
    L->type = EM_LBL_POINT;
    L->rank = (int16_t)rank;
    L->x = x;
    L->y = y;
    L->size = size;
    L->color = color;
    L->halo = halo;
    L->font = (uint8_t)font;
    snprintf(L->text, sizeof L->text, "%s", text);
    if (icon) {
        L->has_icon = 1;
        snprintf(L->icon, sizeof L->icon, "%s", icon);
        L->icon_bg = icon_bg;
    }
}

bool em_tile_render(em_tile_ctx_t *ctx, em_pmtiles_t *const *packs, int npacks, int z, uint32_t x, uint32_t y, bool night,
                    em_canvas_t *out, em_labels_t *labels) {
    const em_palette_t *P = em_style_palette(night);
    // Tile bounds for choosing packs.
    double n = (double)(1u << z);
    double lon0 = x / n * 360 - 180, lon1 = (x + 1) / n * 360 - 180;
    double lat1 = em_merc_lat(y / n), lat0 = em_merc_lat((y + 1) / n);
    uint8_t *data = NULL;
    size_t len = 0;
    int sz = -1;
    uint32_t sx = 0, sy = 0;
    for (int tz = z; tz >= 0 && !data; tz--) {
        int d = z - tz;
        uint32_t tx = x >> d, ty = y >> d;
        for (int i = 0; i < npacks && !data; i++) {
            if (!packs[i]) continue;
            const em_pmtiles_info_t *in = em_pmtiles_info(packs[i]);
            if (tz > in->max_zoom || tz < in->min_zoom) continue;
            if (lon1 < in->min_lon || lon0 > in->max_lon || lat1 < in->min_lat || lat0 > in->max_lat) continue;
            data = em_pmtiles_get(packs[i], tz, tx, ty, &len);
            if (data) {
                sz = tz;
                sx = tx;
                sy = ty;
            }
        }
    }
    em_canvas_fill(out, P->land);
    if (!data) return false;
    em_mvt_tile_t t;
    em_mvt_parse(data, len, &t);
    int d = z - sz;
    float k = (float)(1u << d);
    float ox = -((float)(x - (sx << d))) * EM_TILE, oy = -((float)(y - (sy << d))) * EM_TILE;
    em_raster_t *R = ctx->r;
    em_geom_t *G = &ctx->g;
    float zf = (float)z;

    lkeys_t K;
    const em_mvt_layer_t *L;
    em_mvt_iter_t it;
    em_mvt_feature_t f;
#define SCALE_FOR(layer) (EM_TILE * k / (float)((layer)->extent ? (layer)->extent : 4096))

    // Background: ocean where there is no land polygon.
    L = em_mvt_layer(&t, "earth");
    if (L) {
        em_canvas_fill(out, P->water);
        keys_for(L, &K);
        em_raster_begin(R, EM_TILE, EM_TILE);
        em_mvt_iter(L, &it);
        while (em_mvt_next(&it, &f)) {
            if (f.type != 3) continue;
            if (!em_mvt_geometry(&f, SCALE_FOR(L), ox, oy, G)) continue;
            fill_parts(R, G);
        }
        em_raster_fill(R, out, 0, 0, P->land, 255);
    }

    // Land use, in passes so related areas merge cleanly.
    L = em_mvt_layer(&t, "landuse");
    if (L) {
        keys_for(L, &K);
        static const struct {
            const char *kinds;
            int color;  // index below
            int minz;
        } passes[] = {
            {"|commercial|retail|", 0, 12},
            {"|industrial|railway|", 1, 12},
            {"|aerodrome|airfield|", 2, 10},
            {"|wood|forest|scrub|wetland|grassland|", 3, 8},
            {"|grass|meadow|village_green|allotments|farmland|", 4, 12},
            {"|park|nature_reserve|national_park|garden|golf_course|recreation_ground|playground|dog_park|pitch|zoo|", 5, 6},
            {"|cemetery|", 6, 11},
            {"|school|university|college|kindergarten|", 7, 12},
            {"|hospital|", 8, 12},
            {"|sand|beach|bare_rock|", 9, 11},
            {"|pedestrian|platform|pier|", 10, 14},
            {"|runway|", 11, 11},
        };
        uint16_t colors[12] = {P->commercial, P->industrial, P->airport, P->wood,   P->grass, P->park,
                               P->cemetery,   P->school,     P->hospital, P->sand,   P->primary, P->runway};
        for (unsigned pi = 0; pi < sizeof passes / sizeof passes[0]; pi++) {
            if (z < passes[pi].minz) continue;
            em_raster_begin(R, EM_TILE, EM_TILE);
            em_mvt_iter(L, &it);
            while (em_mvt_next(&it, &f)) {
                if (f.type != 3) continue;
                const em_mvt_value_t *kv = em_mvt_get(L, &f, K.k_kind);
                if (!kv || kv->type != EM_MVT_STRING || kv->s.n > 30) continue;
                char needle[40];
                needle[0] = '|';
                memcpy(needle + 1, kv->s.p, kv->s.n);
                needle[kv->s.n + 1] = '|';
                needle[kv->s.n + 2] = 0;
                if (!strstr(passes[pi].kinds, needle)) continue;
                if (!em_mvt_geometry(&f, SCALE_FOR(L), ox, oy, G)) continue;
                fill_parts(R, G);
            }
            em_raster_fill(R, out, 0, 0, colors[passes[pi].color], 255);
        }
    }

    // Water areas and lines.
    L = em_mvt_layer(&t, "water");
    if (L) {
        keys_for(L, &K);
        em_raster_begin(R, EM_TILE, EM_TILE);
        em_mvt_iter(L, &it);
        while (em_mvt_next(&it, &f)) {
            if (f.type == 3) {
                if (em_mvt_geometry(&f, SCALE_FOR(L), ox, oy, G)) fill_parts(R, G);
            } else if (f.type == 2) {
                float w;
                if (kind_is(&K, &f, "river") || kind_is(&K, &f, "canal"))
                    w = zf < 10 ? 0 : zf < 12 ? 1.0f : zf < 14 ? 1.8f : zf < 16 ? 3.5f : 6.0f;
                else
                    w = zf < 14 ? 0 : zf < 16 ? 0.9f : 1.6f;
                if (w > 0 && em_mvt_geometry(&f, SCALE_FOR(L), ox, oy, G)) stroke_parts(R, G, w);
            }
        }
        em_raster_fill(R, out, 0, 0, P->water, 255);
    }

    // Buildings (close in).
    L = em_mvt_layer(&t, "buildings");
    if (L && z >= 16) {
        keys_for(L, &K);
        em_raster_begin(R, EM_TILE, EM_TILE);
        em_mvt_iter(L, &it);
        int nb = 0;
        while (em_mvt_next(&it, &f)) {
            if (f.type != 3) continue;
            if (!em_mvt_geometry(&f, SCALE_FOR(L), ox, oy, G) || !geom_visible(G, 2)) continue;
            fill_parts(R, G);
            nb++;
        }
        if (nb) {
            em_raster_fill(R, out, 0, 0, P->building, 255);
            if (z >= 17) {
                em_raster_begin(R, EM_TILE, EM_TILE);
                em_mvt_iter(L, &it);
                while (em_mvt_next(&it, &f)) {
                    if (f.type != 3) continue;
                    if (!em_mvt_geometry(&f, SCALE_FOR(L), ox, oy, G) || !geom_visible(G, 2)) continue;
                    stroke_parts(R, G, 0.8f);
                }
                em_raster_fill(R, out, 0, 0, P->building_line, 255);
            }
        }
    }

    // Boundaries.
    L = em_mvt_layer(&t, "boundaries");
    if (L) {
        keys_for(L, &K);
        em_raster_begin(R, EM_TILE, EM_TILE);
        em_mvt_iter(L, &it);
        while (em_mvt_next(&it, &f)) {
            if (f.type != 2) continue;
            bool state = kind_is(&K, &f, "region") || kind_is(&K, &f, "country");
            bool county = kind_is(&K, &f, "county");
            if (!state && !(county && z >= 9 && z <= 14)) continue;
            if (!em_mvt_geometry(&f, SCALE_FOR(L), ox, oy, G)) continue;
            dash_parts(R, G, state ? 1.3f : 0.8f, state ? 6 : 4, state ? 3 : 3);
        }
        em_raster_fill(R, out, 0, 0, P->boundary_state, 200);
    }

    // Roads.
    L = em_mvt_layer(&t, "roads");
    if (L) {
        keys_for(L, &K);
        // decode once into the arena
        typedef struct {
            int8_t cat;
            uint8_t link, tunnel, bridge;
            int16_t sort;
            uint32_t pstart, np;  // parts in the parts arena
        } rd_t;
        rd_t *rds = NULL;
        int nr = 0, rcap = 0;
        uint32_t *parts = NULL;  // (start, count) pairs
        uint32_t npart = 0, pcap = 0;
        ctx->an = 0;
        float rail_w = z >= 13 ? (z >= 16 ? 1.6f : 1.0f) : 0;
        em_raster_begin(R, EM_TILE, EM_TILE);
        bool any_rail = false;
        em_mvt_iter(L, &it);
        while (em_mvt_next(&it, &f)) {
            if (f.type != 2) continue;
            if (kind_is(&K, &f, "rail")) {
                const em_mvt_value_t *det = em_mvt_get(L, &f, K.k_detail);
                if (rail_w > 0 && (em_mvt_str_eq(det, "rail") || em_mvt_str_eq(det, "light_rail")) &&
                    em_mvt_num(em_mvt_get(L, &f, K.k_tunnel), 0) == 0 && em_mvt_geometry(&f, SCALE_FOR(L), ox, oy, G)) {
                    stroke_parts(R, G, rail_w);
                    any_rail = true;
                }
                continue;
            }
            bool link;
            int cat = road_cat(&K, &f, &link);
            if (cat < 0) continue;
            float w = em_style_road_width(cat, zf);
            if (w <= 0) continue;
            double mz = em_mvt_num(em_mvt_get(L, &f, K.k_min_zoom), 0);
            if (mz > z + 0.5 && cat >= EM_RD_TERTIARY) continue;
            if (!em_mvt_geometry(&f, SCALE_FOR(L), ox, oy, G) || !geom_visible(G, 30)) continue;
            if (nr == rcap) {
                rcap = rcap ? rcap * 2 : 256;
                rds = realloc(rds, sizeof(rd_t) * rcap);
            }
            rd_t *rd = &rds[nr++];
            rd->cat = (int8_t)cat;
            rd->link = link;
            rd->tunnel = em_mvt_num(em_mvt_get(L, &f, K.k_tunnel), 0) != 0;
            rd->bridge = em_mvt_num(em_mvt_get(L, &f, K.k_bridge), 0) != 0;
            rd->sort = (int16_t)em_mvt_num(em_mvt_get(L, &f, K.k_sort), 0);
            rd->pstart = npart;
            rd->np = G->nparts;
            if (ctx->an + G->n > ctx->acap) {
                uint32_t nc = ctx->acap ? ctx->acap : 4096;
                while (nc < ctx->an + G->n) nc *= 2;
                ctx->ax = realloc(ctx->ax, sizeof(float) * nc);
                ctx->ay = realloc(ctx->ay, sizeof(float) * nc);
                ctx->acap = nc;
            }
            for (uint32_t p = 0; p < G->nparts; p++) {
                if (npart + 1 >= pcap) {
                    pcap = pcap ? pcap * 2 : 512;
                    parts = realloc(parts, sizeof(uint32_t) * 2 * pcap);
                }
                parts[2 * npart] = ctx->an + G->part_start[p];
                parts[2 * npart + 1] = G->part_start[p + 1] - G->part_start[p];
                npart++;
            }
            memcpy(ctx->ax + ctx->an, G->x, sizeof(float) * G->n);
            memcpy(ctx->ay + ctx->an, G->y, sizeof(float) * G->n);
            ctx->an += G->n;
            // labels
            if (labels) {
                char name[64];
                em_mvt_str(em_mvt_get(L, &f, K.k_name), name, sizeof name);
                char shield[16];
                em_mvt_str(em_mvt_get(L, &f, K.k_shield), shield, sizeof shield);
                if (shield[0] && (cat <= EM_RD_PRIMARY) && !link && z >= 8) {
                    char net[24];
                    em_mvt_str(em_mvt_get(L, &f, K.k_network), net, sizeof net);
                    int style = strcmp(net, "US:I") == 0 ? EM_SHIELD_INTERSTATE
                                : strncmp(net, "US:US", 5) == 0 ? EM_SHIELD_US
                                                                : EM_SHIELD_STATE;
                    // one shield near the middle of each visible part
                    for (uint32_t p = 0; p < G->nparts; p++) {
                        uint32_t s = G->part_start[p], e = G->part_start[p + 1];
                        uint32_t mid = (s + e) / 2;
                        float mx = G->x[mid], my = G->y[mid];
                        if (mx < 8 || mx > EM_TILE - 8 || my < 8 || my > EM_TILE - 8) continue;
                        em_label_t *S = label_new(labels);
                        if (!S) break;
                        S->type = EM_LBL_SHIELD;
                        S->shield = (uint8_t)style;
                        S->rank = (int16_t)(120 + style * 10 + cat * 5);
                        S->x = mx;
                        S->y = my;
                        S->size = 11;
                        snprintf(S->text, sizeof S->text, "%s", shield);
                        break;
                    }
                }
                bool show_name = name[0] && ((cat <= EM_RD_TERTIARY && z >= 13) || (cat == EM_RD_MINOR && z >= 15) ||
                                             (cat == EM_RD_SERVICE && z >= 17));
                if (show_name && !(cat == EM_RD_MOTORWAY && shield[0])) {
                    float size = z >= 17 ? 13.0f : 12.0f;
                    line_label(labels, G, name, 300 + cat * 20 + (link ? 50 : 0), size,
                               cat == EM_RD_MOTORWAY ? P->label_motorway : P->label_road, P->halo, EM_FONT_REGULAR);
                }
            }
        }
        if (any_rail) em_raster_fill(R, out, 0, 0, P->rail, 255);
        // casings then fills, minor to major; tunnels faded; bridges last
        uint16_t fillc[EM_RD_COUNT] = {P->motorway, P->trunk, P->primary, P->road, P->road, P->road, P->road, P->path};
        uint16_t casec[EM_RD_COUNT] = {P->motorway_case, P->trunk_case, P->primary_case, P->road_case,
                                       P->road_case,     P->road_case,  P->service_case, P->path};
        for (int layer = 0; layer < 2; layer++) {  // 0 = ground and tunnels, 1 = bridges
            for (int pass = 0; pass < 2; pass++) {  // 0 = casing, 1 = fill
                for (int cat = EM_RD_COUNT - 1; cat >= 0; cat--) {
                    for (int lk = 1; lk >= 0; lk--) {
                        float w = em_style_road_width(cat, zf) * (lk ? 0.65f : 1.0f);
                        if (w <= 0) continue;
                        if (cat == EM_RD_PATH && pass == 0) continue;
                        float cw = w + 2 * fmaxf(0.55f, w * 0.12f);
                        if (pass == 0 && w < 1.2f && cat >= EM_RD_SECONDARY) continue;  // thin roads: no casing
                        for (int tun = 0; tun < 2; tun++) {
                            em_raster_begin(R, EM_TILE, EM_TILE);
                            for (int i = 0; i < nr; i++) {
                                rd_t *rd = &rds[i];
                                if (rd->cat != cat || rd->link != lk || rd->bridge != layer || rd->tunnel != tun) continue;
                                for (uint32_t p = 0; p < rd->np; p++) {
                                    uint32_t s = parts[2 * (rd->pstart + p)], c = parts[2 * (rd->pstart + p) + 1];
                                    if (c < 2) continue;
                                    if (cat == EM_RD_PATH) {
                                        dash_ctx_t dc = {R, w};
                                        em_dash(ctx->ax + s, ctx->ay + s, (int)c, 3, 2, dash_cb, &dc);
                                    } else {
                                        em_raster_stroke(R, ctx->ax + s, ctx->ay + s, (int)c, pass == 0 ? cw : w);
                                    }
                                }
                            }
                            uint16_t col = pass == 0 ? casec[cat] : fillc[cat];
                            em_raster_fill(R, out, 0, 0, col, tun ? 110 : 255);
                        }
                    }
                }
            }
        }
        // ferries
        em_raster_begin(R, EM_TILE, EM_TILE);
        em_mvt_iter(L, &it);
        while (em_mvt_next(&it, &f)) {
            if (f.type == 2 && kind_is(&K, &f, "ferry") && z >= 9 && em_mvt_geometry(&f, SCALE_FOR(L), ox, oy, G))
                dash_parts(R, G, 1.2f, 5, 4);
        }
        em_raster_fill(R, out, 0, 0, P->ferry, 255);
        free(rds);
        free(parts);
    }

    // Labels: places, water and park names, points of interest.
    if (labels) {
        char name[64];
        L = em_mvt_layer(&t, "places");
        if (L) {
            keys_for(L, &K);
            em_mvt_iter(L, &it);
            while (em_mvt_next(&it, &f)) {
                if (f.type != 1) continue;
                double mz = em_mvt_num(em_mvt_get(L, &f, K.k_min_zoom), 0);
                if (mz > z + 0.01) continue;
                em_mvt_str(em_mvt_get(L, &f, K.k_name), name, sizeof name);
                if (!name[0]) continue;
                if (!em_mvt_geometry(&f, SCALE_FOR(L), ox, oy, G) || G->n < 1) continue;
                int pop = (int)em_mvt_num(em_mvt_get(L, &f, K.k_pop), 1);
                if (kind_is(&K, &f, "locality")) {
                    float size = pop >= 12 ? 19 : pop >= 10 ? 17.5f : pop >= 8 ? 16 : pop >= 6 ? 15 : pop >= 4 ? 14 : 13;
                    if (z >= 14) size = fminf(size, 15);
                    point_label(labels, G->x[0], G->y[0], name, 60 - pop * 3, size, pop >= 6 ? P->label_city : P->label_town,
                                P->halo, pop >= 8 ? EM_FONT_BOLD : EM_FONT_MEDIUM, NULL, 0);
                } else if (kind_is(&K, &f, "neighbourhood") || kind_is(&K, &f, "macrohood")) {
                    if (z < 12 || z > 16) continue;
                    point_label(labels, G->x[0], G->y[0], name, kind_is(&K, &f, "macrohood") ? 260 : 420, 12.5f,
                                P->label_hood, P->halo, EM_FONT_MEDIUM, NULL, 0);
                } else if (kind_is(&K, &f, "region") && z >= 4 && z <= 7) {
                    point_label(labels, G->x[0], G->y[0], name, 40, 13, P->label_hood, P->halo, EM_FONT_MEDIUM, NULL, 0);
                }
            }
        }
        L = em_mvt_layer(&t, "water");
        if (L && z >= 10) {
            keys_for(L, &K);
            em_mvt_iter(L, &it);
            while (em_mvt_next(&it, &f)) {
                em_mvt_str(em_mvt_get(L, &f, K.k_name), name, sizeof name);
                if (!name[0]) continue;
                if (f.type == 1) {
                    if (em_mvt_geometry(&f, SCALE_FOR(L), ox, oy, G) && G->n)
                        point_label(labels, G->x[0], G->y[0], name, 340, 13, P->label_water, P->halo, EM_FONT_ITALIC, NULL, 0);
                } else if (f.type == 2 && z >= 12 && (kind_is(&K, &f, "river") || kind_is(&K, &f, "canal"))) {
                    if (em_mvt_geometry(&f, SCALE_FOR(L), ox, oy, G))
                        line_label(labels, G, name, 360, 12.5f, P->label_water, P->halo, EM_FONT_ITALIC);
                }
            }
        }
        L = em_mvt_layer(&t, "pois");
        if (L && z >= 12) {
            keys_for(L, &K);
            em_mvt_iter(L, &it);
            while (em_mvt_next(&it, &f)) {
                if (f.type != 1) continue;
                const em_mvt_value_t *kv = em_mvt_get(L, &f, K.k_kind);
                if (!kv || kv->type != EM_MVT_STRING) continue;
                const poi_map_t *pm = NULL;
                for (const poi_map_t *q = POIS; q->kind; q++) {
                    if (em_mvt_str_eq(kv, q->kind)) {
                        pm = q;
                        break;
                    }
                }
                if (!pm) continue;
                double mz = em_mvt_num(em_mvt_get(L, &f, K.k_min_zoom), 14);
                // Show a few more places than the data's own minimum zoom suggests close in.
                double show = mz - (z >= 17 ? 1.5 : z >= 16 ? 1 : 0);
                if (show > z + 0.01) continue;
                em_mvt_str(em_mvt_get(L, &f, K.k_name), name, sizeof name);
                if (!name[0]) continue;
                if (!em_mvt_geometry(&f, SCALE_FOR(L), ox, oy, G) || G->n < 1) continue;
                uint16_t col = poi_color(P, pm->cat);
                int rank = 200 + (int)(mz * 12) + (pm->cat == 5 ? -40 : 0) + (pm->cat == 4 ? -30 : 0);
                point_label(labels, G->x[0], G->y[0], name, rank, 12, col, P->halo, EM_FONT_MEDIUM, pm->icon, col);
            }
        }
    }
    em_mvt_free(&t);
    free(data);
    return true;
}
