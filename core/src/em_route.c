#include "em_route.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "em_geo.h"
#include "em_io.h"

#define SHORTCUT 0x80000000u
#define P_ID(p) ((p)&0x0FFFFFFFu)        // edge id or middle node
#define P_FLAGS(p) (((p) >> 28) & 7u)     // avoid flags (version 2)
#define NONE 0xFFFFFFFFu
#define SEED 0xFFFFFFFEu
#define NODE_SIZE 24
#define ARC_SIZE 12
#define EDGE_SIZE 28

enum { S_NODES, S_ARCS, S_EDGES, S_GEOM, S_NAME_OFF, S_NAME_BLOB, S_EXITS, S_CELLS, S_CELL_EDGES, S_ADJ, S_COUNT };

typedef struct {
    uint32_t node, dist, parent, payload;
} ent_t;

typedef struct {
    ent_t *e;
    uint32_t cap, count;
} map_t;

typedef struct {
    uint32_t dist, node;
} hitem_t;

typedef struct {
    hitem_t *a;
    uint32_t n, cap;
} heap_t;

typedef struct {
    uint32_t head, w, p;
} arc_t;

struct em_router {
    em_file_t *f;
    int version;
    unsigned avoid;
    uint32_t n_nodes, n_arcs, n_edges, n_names, n_exits, n_cells, n_adj, cell_div;
    uint64_t off[S_COUNT];
    uint64_t off2[4];  // version 2: speed limits, lane edges, lane pairs, cameras
    uint32_t n_lane_edges, n_lane_pairs, n_cameras;
    map_t fm, bm;
    heap_t fh, bh;
    arc_t *arcbuf;
    uint32_t arccap;
    uint32_t settled;
};

// ---------------------------------------------------------------- map/heap

static void map_reset(map_t *m, uint32_t cap) {
    if (m->cap < cap) {
        free(m->e);
        m->e = malloc(sizeof(ent_t) * cap);
        m->cap = cap;
    }
    for (uint32_t i = 0; i < m->cap; i++) m->e[i].node = NONE;
    m->count = 0;
}

static inline uint32_t mhash(uint32_t x) {
    x ^= x >> 16;
    x *= 0x7feb352d;
    x ^= x >> 15;
    x *= 0x846ca68b;
    x ^= x >> 16;
    return x;
}

static ent_t *map_find(map_t *m, uint32_t node) {
    uint32_t mask = m->cap - 1, h = mhash(node) & mask;
    while (m->e[h].node != NONE) {
        if (m->e[h].node == node) return &m->e[h];
        h = (h + 1) & mask;
    }
    return NULL;
}

static ent_t *map_put(map_t *m, uint32_t node);

static void map_grow(map_t *m) {
    map_t n = {0};
    n.cap = m->cap * 2;
    n.e = malloc(sizeof(ent_t) * n.cap);
    for (uint32_t i = 0; i < n.cap; i++) n.e[i].node = NONE;
    for (uint32_t i = 0; i < m->cap; i++) {
        if (m->e[i].node != NONE) {
            ent_t *d = map_put(&n, m->e[i].node);
            *d = m->e[i];
        }
    }
    free(m->e);
    *m = n;
}

static ent_t *map_put(map_t *m, uint32_t node) {
    if ((m->count + 1) * 10 > m->cap * 7) map_grow(m);
    uint32_t mask = m->cap - 1, h = mhash(node) & mask;
    while (m->e[h].node != NONE) {
        if (m->e[h].node == node) return &m->e[h];
        h = (h + 1) & mask;
    }
    m->e[h].node = node;
    m->e[h].dist = NONE;
    m->e[h].parent = NONE;
    m->e[h].payload = NONE;
    m->count++;
    return &m->e[h];
}

static void heap_push(heap_t *h, uint32_t dist, uint32_t node) {
    if (h->n == h->cap) {
        h->cap = h->cap ? h->cap * 2 : 1024;
        h->a = realloc(h->a, sizeof(hitem_t) * h->cap);
    }
    uint32_t i = h->n++;
    while (i > 0) {
        uint32_t p = (i - 1) / 2;
        if (h->a[p].dist <= dist) break;
        h->a[i] = h->a[p];
        i = p;
    }
    h->a[i].dist = dist;
    h->a[i].node = node;
}

static hitem_t heap_pop(heap_t *h) {
    hitem_t top = h->a[0];
    hitem_t last = h->a[--h->n];
    uint32_t i = 0;
    for (;;) {
        uint32_t c = 2 * i + 1;
        if (c >= h->n) break;
        if (c + 1 < h->n && h->a[c + 1].dist < h->a[c].dist) c++;
        if (h->a[c].dist >= last.dist) break;
        h->a[i] = h->a[c];
        i = c;
    }
    if (h->n) h->a[i] = last;
    return top;
}

static inline uint32_t heap_min(const heap_t *h) { return h->n ? h->a[0].dist : NONE; }

// ---------------------------------------------------------------- file access

em_router_t *em_router_open(const char *path) {
    em_file_t *f = em_file_open(path);
    if (!f) return NULL;
    uint8_t h[256];
    uint32_t ver = 0;
    if (!em_file_read(f, 0, h, sizeof h) || memcmp(h, "EMRT", 4) != 0 || ((ver = em_u32(h + 4)) != 1 && ver != 2)) {
        fprintf(stderr, "em_router: %s is not a routing file this version can read\n", path);
        em_file_close(f);
        return NULL;
    }
    em_router_t *r = calloc(1, sizeof(*r));
    r->f = f;
    r->version = (int)ver;
    if (ver >= 2) {
        for (int i = 0; i < 4; i++) r->off2[i] = em_u64(h + 160 + 8 * i);
        r->n_lane_edges = em_u32(h + 192);
        r->n_lane_pairs = em_u32(h + 196);
        r->n_cameras = em_u32(h + 200);
    }
    r->n_nodes = em_u32(h + 8);
    r->n_arcs = em_u32(h + 12);
    r->n_edges = em_u32(h + 16);
    r->n_names = em_u32(h + 20);
    r->n_exits = em_u32(h + 24);
    r->n_cells = em_u32(h + 28);
    r->n_adj = em_u32(h + 32);
    r->cell_div = em_u32(h + 36);
    for (int i = 0; i < S_COUNT; i++) r->off[i] = em_u64(h + 48 + 8 * i);
    return r;
}

void em_router_close(em_router_t *r) {
    if (!r) return;
    em_file_close(r->f);
    free(r->fm.e);
    free(r->bm.e);
    free(r->fh.a);
    free(r->bh.a);
    free(r->arcbuf);
    free(r);
}

uint32_t em_router_node_count(const em_router_t *r) { return r->n_nodes; }
uint32_t em_router_edge_count(const em_router_t *r) { return r->n_edges; }
uint32_t em_router_last_settled(const em_router_t *r) { return r->settled; }
int em_router_version(const em_router_t *r) { return r->version; }
void em_router_set_avoid(em_router_t *r, unsigned mask) { r->avoid = mask & 7u; }

int em_router_speed_limit(em_router_t *r, uint32_t edge, bool reverse) {
    if (r->version < 2 || edge >= r->n_edges) return 0;
    uint8_t b;
    if (!em_file_read(r->f, r->off2[0] + 2ull * edge + (reverse ? 1 : 0), &b, 1)) return 0;
    return b;
}

bool em_router_node(em_router_t *r, uint32_t id, em_node_t *o) {
    uint8_t b[NODE_SIZE];
    if (id >= r->n_nodes || !em_file_read(r->f, r->off[S_NODES] + (uint64_t)id * NODE_SIZE, b, NODE_SIZE)) return false;
    o->lat = em_i32(b);
    o->lon = em_i32(b + 4);
    o->first_arc = em_u32(b + 8);
    o->first_adj = em_u32(b + 12);
    o->n_fwd = em_u16(b + 16);
    o->n_bwd = em_u16(b + 18);
    o->n_adj = em_u16(b + 20);
    return true;
}

bool em_router_edge(em_router_t *r, uint32_t id, em_edge_t *o) {
    uint8_t b[EDGE_SIZE];
    if (id >= r->n_edges || !em_file_read(r->f, r->off[S_EDGES] + (uint64_t)id * EDGE_SIZE, b, EDGE_SIZE)) return false;
    o->from = em_u32(b);
    o->to = em_u32(b + 4);
    o->len_dm = em_u32(b + 8);
    o->time_ds = em_u32(b + 12);
    o->name = em_u32(b + 16);
    o->geom_off = em_u32(b + 20);
    o->n_geom = em_u16(b + 24);
    o->cls = b[26];
    o->flags = b[27];
    return true;
}

int em_router_node_edges(em_router_t *r, uint32_t node, uint32_t *out, int max) {
    em_node_t n;
    if (!em_router_node(r, node, &n)) return 0;
    int k = n.n_adj < max ? n.n_adj : max;
    uint8_t buf[4 * 64];
    int done = 0;
    while (done < k) {
        int c = k - done > 64 ? 64 : k - done;
        if (!em_file_read(r->f, r->off[S_ADJ] + 4ull * (n.first_adj + done), buf, 4 * c)) break;
        for (int i = 0; i < c; i++) out[done + i] = em_u32(buf + 4 * i);
        done += c;
    }
    return done;
}

static bool read_arcs(em_router_t *r, const em_node_t *n, arc_t **out) {
    uint32_t cnt = (uint32_t)n->n_fwd + n->n_bwd;
    if (cnt > r->arccap) {
        r->arccap = cnt + 64;
        r->arcbuf = realloc(r->arcbuf, sizeof(arc_t) * r->arccap);
    }
    uint8_t buf[ARC_SIZE * 32];
    uint32_t done = 0;
    while (done < cnt) {
        uint32_t c = cnt - done > 32 ? 32 : cnt - done;
        if (!em_file_read(r->f, r->off[S_ARCS] + (uint64_t)(n->first_arc + done) * ARC_SIZE, buf, ARC_SIZE * c))
            return false;
        for (uint32_t i = 0; i < c; i++) {
            r->arcbuf[done + i].head = em_u32(buf + ARC_SIZE * i);
            r->arcbuf[done + i].w = em_u32(buf + ARC_SIZE * i + 4);
            r->arcbuf[done + i].p = em_u32(buf + ARC_SIZE * i + 8);
        }
        done += c;
    }
    *out = r->arcbuf;
    return true;
}

int em_router_edge_shape(em_router_t *r, uint32_t id, int32_t *lat, int32_t *lon, int max) {
    em_edge_t e;
    em_node_t a, b;
    if (max < 2 || !em_router_edge(r, id, &e) || !em_router_node(r, e.from, &a) || !em_router_node(r, e.to, &b)) return 0;
    int k = 0;
    lat[k] = a.lat;
    lon[k] = a.lon;
    k++;
    if (e.n_geom) {
        size_t maxb = (size_t)e.n_geom * 20;
        uint64_t off = r->off[S_GEOM] + e.geom_off;
        if (off + maxb > em_file_size(r->f)) maxb = (size_t)(em_file_size(r->f) - off);
        uint8_t stackbuf[512];
        uint8_t *buf = maxb <= sizeof stackbuf ? stackbuf : malloc(maxb);
        if (!buf || !em_file_read(r->f, off, buf, maxb)) {
            if (buf && buf != stackbuf) free(buf);
            return 0;
        }
        const uint8_t *p = buf, *pe = buf + maxb;
        int64_t plat = (int64_t)llround(a.lat / 10.0), plon = (int64_t)llround(a.lon / 10.0);
        for (int i = 0; i < e.n_geom; i++) {
            plat += em_unzigzag(em_varint(&p, pe));
            plon += em_unzigzag(em_varint(&p, pe));
            if (k < max - 1) {
                lat[k] = (int32_t)(plat * 10);
                lon[k] = (int32_t)(plon * 10);
                k++;
            }
        }
        if (buf != stackbuf) free(buf);
    }
    lat[k] = b.lat;
    lon[k] = b.lon;
    k++;
    return k;
}

static void read_name(em_router_t *r, uint32_t name, char *buf, int len) {
    buf[0] = 0;
    if (name >= r->n_names || len <= 1) return;
    uint8_t o[8];
    if (!em_file_read(r->f, r->off[S_NAME_OFF] + 4ull * name, o, 8)) return;
    uint32_t a = em_u32(o), b = em_u32(o + 4);
    uint32_t n = b > a ? b - a : 0;  // includes the terminating NUL
    if (n > (uint32_t)len - 1) n = len - 1;
    if (n && em_file_read(r->f, r->off[S_NAME_BLOB] + a, buf, n)) buf[n] = 0;
    else buf[0] = 0;
}

void em_router_name(em_router_t *r, uint32_t name, char *street, int sl, char *ref, int rl, char *dest, int dl) {
    char all[384];
    read_name(r, name, all, sizeof all);
    char *parts[3] = {all, NULL, NULL};
    char *p = all;
    for (int i = 1; i < 3; i++) {
        p = parts[i - 1] ? strchr(parts[i - 1], 0x1f) : NULL;
        if (p) {
            *p = 0;
            parts[i] = p + 1;
        }
    }
    if (street && sl > 0) snprintf(street, sl, "%s", parts[0] ? parts[0] : "");
    if (ref && rl > 0) snprintf(ref, rl, "%s", parts[1] ? parts[1] : "");
    if (dest && dl > 0) snprintf(dest, dl, "%s", parts[2] ? parts[2] : "");
}

void em_router_exit(em_router_t *r, uint32_t node, char *out, int len) {
    out[0] = 0;
    uint32_t lo = 0, hi = r->n_exits;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        uint8_t b[8];
        if (!em_file_read(r->f, r->off[S_EXITS] + 8ull * mid, b, 8)) return;
        uint32_t n = em_u32(b);
        if (n == node) {
            read_name(r, em_u32(b + 4), out, len);
            return;
        }
        if (n < node) lo = mid + 1;
        else hi = mid;
    }
}

void em_router_lanes(em_router_t *r, uint32_t edge, bool reverse, char *out, int len) {
    out[0] = 0;
    if (r->version < 2 || !r->n_lane_edges) return;
    uint32_t lo = 0, hi = r->n_lane_edges;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        uint8_t b[8];
        if (!em_file_read(r->f, r->off2[1] + 8ull * mid, b, 8)) return;
        uint32_t e = em_u32(b);
        if (e == edge) {
            uint32_t pair = em_u32(b + 4);
            uint8_t pb[8];
            if (pair >= r->n_lane_pairs || !em_file_read(r->f, r->off2[2] + 8ull * pair, pb, 8)) return;
            uint32_t name = em_u32(pb + (reverse ? 4 : 0));
            if (name) read_name(r, name, out, len);
            return;
        }
        if (e < edge) lo = mid + 1;
        else hi = mid;
    }
}

int em_router_cameras(em_router_t *r, em_road_camera_t **out) {
    *out = NULL;
    if (r->version < 2 || !r->n_cameras) return 0;
    em_road_camera_t *c = malloc(sizeof(em_road_camera_t) * r->n_cameras);
    uint8_t *buf = malloc(12ull * r->n_cameras);
    if (!c || !buf || !em_file_read(r->f, r->off2[3], buf, 12ull * r->n_cameras)) {
        free(c);
        free(buf);
        return 0;
    }
    for (uint32_t i = 0; i < r->n_cameras; i++) {
        c[i].lat = em_i32(buf + 12 * i);
        c[i].lon = em_i32(buf + 12 * i + 4);
        c[i].kind = buf[12 * i + 8];
        c[i].limit_mph = buf[12 * i + 9];
    }
    free(buf);
    *out = c;
    return (int)r->n_cameras;
}

// ---------------------------------------------------------------- snapping

static uint32_t cell_key(int32_t lat, int32_t lon, uint32_t div) {
    uint32_t row = (uint32_t)((((int64_t)lat + 900000000) * div) / 10000000);
    uint32_t col = (uint32_t)((((int64_t)lon + 1800000000) * div) / 10000000);
    return row * (360 * div) + col;
}

// Edge ids in a grid cell: [*first, *end) in the cell-edges section.
static bool cell_range(em_router_t *r, uint32_t key, uint32_t *first, uint32_t *end) {
    uint32_t lo = 0, hi = r->n_cells;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        uint8_t b[8];
        if (!em_file_read(r->f, r->off[S_CELLS] + 8ull * mid, b, 8)) return false;
        uint32_t k = em_u32(b);
        if (k == key) {
            uint8_t nb[8];
            if (!em_file_read(r->f, r->off[S_CELLS] + 8ull * (mid + 1), nb, 8)) return false;
            *first = em_u32(b + 4);
            *end = em_u32(nb + 4);
            return true;
        }
        if (k < key) lo = mid + 1;
        else hi = mid;
    }
    return false;
}

#define SHAPE_MAX 4096

bool em_router_snap(em_router_t *r, double lat, double lon, const em_snap_opts_t *opts, em_snap_t *out) {
    em_snap_opts_t def = {.heading = -1, .destination = false, .max_m = 250};
    if (!opts) opts = &def;
    double best = 1e18;
    bool found = false;
    static int32_t slat[SHAPE_MAX], slon[SHAPE_MAX];
    double coslat = cos(lat * EM_DEG2RAD);
    const double M = EM_EARTH_R * EM_DEG2RAD;  // meters per degree
    float radius = opts->max_m > 0 ? opts->max_m : 250;
    for (float rad = radius < 300 ? radius : 300;; rad *= 3) {
        if (rad > radius) rad = radius;
        double dlat = rad / M, dlon = rad / (M * (coslat > 0.05 ? coslat : 0.05));
        uint32_t div = r->cell_div;
        uint32_t k0 = cell_key((int32_t)((lat - dlat) * 1e7), (int32_t)((lon - dlon) * 1e7), div);
        uint32_t k1 = cell_key((int32_t)((lat + dlat) * 1e7), (int32_t)((lon + dlon) * 1e7), div);
        uint32_t row0 = k0 / (360 * div), col0 = k0 % (360 * div);
        uint32_t row1 = k1 / (360 * div), col1 = k1 % (360 * div);
        uint32_t seen[512];
        int nseen = 0;
        for (uint32_t row = row0; row <= row1; row++) {
            for (uint32_t col = col0; col <= col1; col++) {
                uint32_t a, b;
                if (!cell_range(r, row * (360 * div) + col, &a, &b)) continue;
                for (uint32_t i = a; i < b; i++) {
                    uint8_t eb[4];
                    if (!em_file_read(r->f, r->off[S_CELL_EDGES] + 4ull * i, eb, 4)) break;
                    uint32_t eid = em_u32(eb);
                    bool dup = false;
                    for (int j = 0; j < nseen; j++)
                        if (seen[j] == eid) {
                            dup = true;
                            break;
                        }
                    if (dup) continue;
                    if (nseen < 512) seen[nseen++] = eid;
                    em_edge_t e;
                    if (!em_router_edge(r, eid, &e)) continue;
                    int n = em_router_edge_shape(r, eid, slat, slon, SHAPE_MAX);
                    if (n < 2) continue;
                    // Total length and best segment.
                    double total = 0, along_best = 0, seg_best_len = 1;
                    double dbest = 1e18, pbx = 0, pby = 0, brg = 0;
                    double cum = 0;
                    for (int s = 0; s + 1 < n; s++) {
                        double ax = (slon[s] * 1e-7 - lon) * coslat * M, ay = (slat[s] * 1e-7 - lat) * M;
                        double bx = (slon[s + 1] * 1e-7 - lon) * coslat * M, by = (slat[s + 1] * 1e-7 - lat) * M;
                        double vx = bx - ax, vy = by - ay;
                        double len2 = vx * vx + vy * vy;
                        double len = sqrt(len2);
                        double tt = len2 > 0 ? -(ax * vx + ay * vy) / len2 : 0;
                        if (tt < 0) tt = 0;
                        if (tt > 1) tt = 1;
                        double px = ax + vx * tt, py = ay + vy * tt;
                        double d = sqrt(px * px + py * py);
                        if (d < dbest) {
                            dbest = d;
                            pbx = px;
                            pby = py;
                            along_best = cum + tt * len;
                            seg_best_len = len;
                            brg = atan2(vx, vy) / EM_DEG2RAD;
                            if (brg < 0) brg += 360;
                        }
                        cum += len;
                    }
                    total = cum;
                    (void)seg_best_len;
                    double cost = dbest;
                    if (opts->destination) {
                        if (e.cls == EM_CLASS_MOTORWAY || e.cls == EM_CLASS_TRUNK) cost += e.flags & EM_F_LINK ? 40 : 80;
                        if (e.flags & EM_F_FERRY) cost += 200;
                        if (e.cls == EM_CLASS_SERVICE) cost += 10;
                    }
                    if (opts->heading >= 0) {
                        double best_ang = 360;
                        if (e.flags & EM_F_FWD) best_ang = fmin(best_ang, fabs(em_angle_diff(opts->heading, brg)));
                        if (e.flags & EM_F_BWD) best_ang = fmin(best_ang, fabs(em_angle_diff(opts->heading, brg + 180)));
                        cost += best_ang > 100 ? 60 : best_ang * 0.35;
                    }
                    if (dbest <= rad && cost < best) {
                        best = cost;
                        found = true;
                        out->edge = eid;
                        out->t = total > 0 ? (float)(along_best / total) : 0;
                        out->lat = lat + pby / M;
                        out->lon = lon + pbx / (M * coslat);
                        out->dist_m = (float)dbest;
                        out->bearing = (float)brg;
                    }
                }
            }
        }
        if (found || rad >= radius) break;
    }
    return found;
}

// ---------------------------------------------------------------- queries

// full: explore both upward search spaces completely (alternative routes)
// instead of stopping once the best route is certain.
static uint32_t run_query_ex(em_router_t *r, uint32_t *meet, bool full) {
    uint32_t best = NONE;
    *meet = NONE;
    r->settled = 0;
    for (;;) {
        uint32_t mf = heap_min(&r->fh), mb = heap_min(&r->bh);
        uint32_t mn = mf < mb ? mf : mb;
        if (mn == NONE || (!full && mn >= best)) break;
        if (full && r->settled > 200000) break;
        bool fwd = mf <= mb;
        heap_t *h = fwd ? &r->fh : &r->bh;
        map_t *m = fwd ? &r->fm : &r->bm;
        map_t *o = fwd ? &r->bm : &r->fm;
        hitem_t it = heap_pop(h);
        ent_t *e = map_find(m, it.node);
        if (!e || it.dist > e->dist) continue;
        r->settled++;
        ent_t *oe = map_find(o, it.node);
        if (oe && oe->dist != NONE && (uint64_t)it.dist + oe->dist < best) {
            best = it.dist + oe->dist;
            *meet = it.node;
        }
        em_node_t n;
        arc_t *arcs;
        if (!em_router_node(r, it.node, &n) || !read_arcs(r, &n, &arcs)) continue;
        uint32_t a0 = fwd ? 0 : n.n_fwd, a1 = fwd ? n.n_fwd : (uint32_t)n.n_fwd + n.n_bwd;
        // Copy: the arc buffer is reused by nested reads.
        for (uint32_t i = a0; i < a1; i++) {
            arc_t a = arcs[i];
            if (P_FLAGS(a.p) & r->avoid) continue;
            uint32_t nd = it.dist + a.w;
            ent_t *t = map_put(m, a.head);
            if (nd < t->dist) {
                t->dist = nd;
                t->parent = it.node;
                t->payload = a.p;
                heap_push(h, nd, a.head);
            }
        }
    }
    return best;
}

static uint32_t run_query(em_router_t *r, uint32_t *meet) { return run_query_ex(r, meet, false); }

static void start_search(em_router_t *r) {
    map_reset(&r->fm, 4096);
    map_reset(&r->bm, 4096);
    r->fh.n = 0;
    r->bh.n = 0;
}

static void seed(em_router_t *r, bool fwd, uint32_t node, uint32_t dist, uint32_t tag) {
    map_t *m = fwd ? &r->fm : &r->bm;
    ent_t *e = map_put(m, node);
    if (dist < e->dist) {
        e->dist = dist;
        e->parent = NONE;
        e->payload = tag;
        heap_push(fwd ? &r->fh : &r->bh, dist, node);
    }
}

uint32_t em_router_node_time(em_router_t *r, uint32_t s, uint32_t t) {
    start_search(r);
    seed(r, true, s, 0, SEED);
    seed(r, false, t, 0, SEED);
    uint32_t meet;
    return run_query(r, &meet);
}

// Expands hierarchy arc (u -> v, payload p) into original edges, appended to out.
typedef struct {
    em_leg_edge_t *a;
    uint32_t n, cap;
} legvec_t;

static void leg_push(legvec_t *v, uint32_t edge, uint8_t rev) {
    if (v->n == v->cap) {
        v->cap = v->cap ? v->cap * 2 : 256;
        v->a = realloc(v->a, sizeof(em_leg_edge_t) * v->cap);
    }
    v->a[v->n].edge = edge;
    v->a[v->n].reverse = rev;
    v->n++;
}

// Expands hierarchy arc u -> v (payload p, weight w) into original edges.
// A shortcut via m is the pair of m's arcs (m <- u, m -> v) whose weights add
// up to w and whose flags make up p's flags.
static bool unpack(em_router_t *r, uint32_t u, uint32_t v, uint32_t p, uint32_t w, legvec_t *out) {
    typedef struct {
        uint32_t u, v, p, w;
    } item_t;
    item_t stack[512];
    int sp = 0;
    stack[sp++] = (item_t){u, v, p, w};
    while (sp > 0) {
        item_t it = stack[--sp];
        if (!(it.p & SHORTCUT)) {
            em_edge_t e;
            if (!em_router_edge(r, P_ID(it.p), &e)) return false;
            leg_push(out, P_ID(it.p), !(e.from == it.u && e.to == it.v));
            continue;
        }
        uint32_t m = P_ID(it.p);
        em_node_t n;
        arc_t *arcs;
        if (!em_router_node(r, m, &n) || !read_arcs(r, &n, &arcs)) return false;
        uint32_t nf = n.n_fwd, nt = (uint32_t)n.n_fwd + n.n_bwd;
        int b1 = -1, b2 = -1, any1 = -1, any2 = -1;
        for (uint32_t j = nf; j < nt && b1 < 0; j++) {
            if (arcs[j].head != it.u) continue;
            any1 = (int)j;
            for (uint32_t k = 0; k < nf; k++) {
                if (arcs[k].head != it.v) continue;
                any2 = (int)k;
                if ((uint64_t)arcs[j].w + arcs[k].w == it.w &&
                    (P_FLAGS(arcs[j].p) | P_FLAGS(arcs[k].p)) == P_FLAGS(it.p)) {
                    b1 = (int)j;
                    b2 = (int)k;
                    break;
                }
            }
        }
        if (b1 < 0) {  // should not happen; take any matching pair
            b1 = any1;
            b2 = any2;
        }
        if (b1 < 0 || b2 < 0 || sp + 2 > 512) return false;
        arc_t a1 = arcs[b1], a2 = arcs[b2];
        stack[sp++] = (item_t){m, it.v, a2.p, a2.w};
        stack[sp++] = (item_t){it.u, m, a1.p, a1.w};
    }
    return true;
}

typedef struct {
    int32_t *lat, *lon;
    float *dist;
    uint32_t *pe;
    uint32_t n, cap;
} ptvec_t;

static void pt_push(ptvec_t *v, int32_t lat, int32_t lon, uint32_t edge_index) {
    if (v->n && v->lat[v->n - 1] == lat && v->lon[v->n - 1] == lon) return;
    if (v->n == v->cap) {
        v->cap = v->cap ? v->cap * 2 : 1024;
        v->lat = realloc(v->lat, 4 * v->cap);
        v->lon = realloc(v->lon, 4 * v->cap);
        v->dist = realloc(v->dist, 4 * v->cap);
        v->pe = realloc(v->pe, 4 * v->cap);
    }
    float d = 0;
    if (v->n) {
        d = v->dist[v->n - 1] + (float)em_haversine_m(v->lat[v->n - 1] * 1e-7, v->lon[v->n - 1] * 1e-7, lat * 1e-7, lon * 1e-7);
    }
    v->lat[v->n] = lat;
    v->lon[v->n] = lon;
    v->dist[v->n] = d;
    v->pe[v->n] = edge_index;
    v->n++;
}

// Appends the part of an edge's shape between fractions t0 and t1 (edge
// orientation; t0 > t1 means traversed backwards).
static void add_shape(em_router_t *r, ptvec_t *pts, uint32_t edge, float t0, float t1, uint32_t idx) {
    static int32_t la[SHAPE_MAX], lo[SHAPE_MAX];
    int n = em_router_edge_shape(r, edge, la, lo, SHAPE_MAX);
    if (n < 2) return;
    static double cum[SHAPE_MAX];
    cum[0] = 0;
    for (int i = 1; i < n; i++)
        cum[i] = cum[i - 1] + em_haversine_m(la[i - 1] * 1e-7, lo[i - 1] * 1e-7, la[i] * 1e-7, lo[i] * 1e-7);
    double total = cum[n - 1];
    double d0 = t0 * total, d1 = t1 * total;
    bool rev = d1 < d0;
    double lo_d = rev ? d1 : d0, hi_d = rev ? d0 : d1;
    // Point at distance d along the shape.
    #define AT(d, OLAT, OLON)                                                     \
        do {                                                                      \
            int s_ = 0;                                                           \
            while (s_ + 2 < n && cum[s_ + 1] < (d)) s_++;                         \
            double sl_ = cum[s_ + 1] - cum[s_];                                   \
            double f_ = sl_ > 0 ? ((d)-cum[s_]) / sl_ : 0;                        \
            if (f_ < 0) f_ = 0;                                                   \
            if (f_ > 1) f_ = 1;                                                   \
            OLAT = (int32_t)llround(la[s_] + (la[s_ + 1] - la[s_]) * f_);         \
            OLON = (int32_t)llround(lo[s_] + (lo[s_ + 1] - lo[s_]) * f_);         \
        } while (0)
    int32_t alat, alon, blat, blon;
    AT(lo_d, alat, alon);
    AT(hi_d, blat, blon);
    #undef AT
    if (!rev) {
        pt_push(pts, alat, alon, idx);
        for (int i = 0; i < n; i++)
            if (cum[i] > lo_d && cum[i] < hi_d) pt_push(pts, la[i], lo[i], idx);
        pt_push(pts, blat, blon, idx);
    } else {
        pt_push(pts, blat, blon, idx);
        for (int i = n - 1; i >= 0; i--)
            if (cum[i] > lo_d && cum[i] < hi_d) pt_push(pts, la[i], lo[i], idx);
        pt_push(pts, alat, alon, idx);
    }
}

#define TAG_A 1  // seed at edge "from" node
#define TAG_B 2  // seed at edge "to" node

static void seed_route(em_router_t *r, const em_snap_t *src, const em_snap_t *dst, const em_edge_t *es,
                       const em_edge_t *et) {
    start_search(r);
    // Forward seeds: leave the start edge at either end.
    if (es->flags & EM_F_FWD) seed(r, true, es->to, (uint32_t)lroundf((1 - src->t) * es->time_ds), TAG_B);
    if (es->flags & EM_F_BWD) seed(r, true, es->from, (uint32_t)lroundf(src->t * es->time_ds), TAG_A);
    // Backward seeds: enter the target edge at either end.
    if (et->flags & EM_F_FWD) seed(r, false, et->from, (uint32_t)lroundf(dst->t * et->time_ds), TAG_A);
    if (et->flags & EM_F_BWD) seed(r, false, et->to, (uint32_t)lroundf((1 - dst->t) * et->time_ds), TAG_B);
}

static void fill_shape(em_router_t *r, const em_snap_t *src, const em_snap_t *dst, legvec_t *legs, em_route_t *out) {
    ptvec_t pts = {0};
    for (uint32_t i = 0; i < legs->n; i++) {
        float t0, t1;
        if (legs->n == 1) {
            t0 = src->t;
            t1 = dst->t;
        } else if (i == 0) {
            t0 = src->t;
            t1 = legs->a[i].reverse ? 0 : 1;
        } else if (i + 1 == legs->n) {
            t0 = legs->a[i].reverse ? 1 : 0;
            t1 = dst->t;
        } else {
            t0 = legs->a[i].reverse ? 1 : 0;
            t1 = legs->a[i].reverse ? 0 : 1;
        }
        add_shape(r, &pts, legs->a[i].edge, t0, t1, i);
    }
    out->n_edges = legs->n;
    out->edges = legs->a;
    out->start_t = src->t;
    out->end_t = dst->t;
    out->n_pts = pts.n;
    out->lat = pts.lat;
    out->lon = pts.lon;
    out->dist = pts.dist;
    out->pt_edge = pts.pe;
    out->total_m = pts.n ? pts.dist[pts.n - 1] : 0;
}

// Builds the route that meets at `meet` from the current search trees.
static bool make_route(em_router_t *r, const em_snap_t *src, const em_snap_t *dst, uint32_t meet, uint32_t cost,
                       em_route_t *out) {
    typedef struct {
        uint32_t u, v, p, w;
    } harc_t;
    harc_t *ha = NULL;
    uint32_t nha = 0, cap = 0;
    uint32_t x = meet, ftag = 0, btag = 0;
    // Hierarchy arcs from the start seed to the meeting node...
    for (;;) {
        ent_t *e = map_find(&r->fm, x);
        if (!e) break;
        if (e->parent == NONE) {
            ftag = e->payload;
            break;
        }
        ent_t *pe = map_find(&r->fm, e->parent);
        if (nha == cap) {
            cap = cap ? cap * 2 : 64;
            ha = realloc(ha, sizeof(harc_t) * cap);
        }
        ha[nha++] = (harc_t){e->parent, x, e->payload, pe ? e->dist - pe->dist : 0};
        x = e->parent;
    }
    for (uint32_t i = 0; i < nha / 2; i++) {
        harc_t t = ha[i];
        ha[i] = ha[nha - 1 - i];
        ha[nha - 1 - i] = t;
    }
    // ...then from the meeting node to the target seed.
    x = meet;
    for (;;) {
        ent_t *e = map_find(&r->bm, x);
        if (!e) break;
        if (e->parent == NONE) {
            btag = e->payload;
            break;
        }
        ent_t *pe = map_find(&r->bm, e->parent);
        if (nha == cap) {
            cap = cap ? cap * 2 : 64;
            ha = realloc(ha, sizeof(harc_t) * cap);
        }
        ha[nha++] = (harc_t){x, e->parent, e->payload, pe ? e->dist - pe->dist : 0};
        x = e->parent;
    }
    if (!ftag || !btag) {
        free(ha);
        return false;
    }
    legvec_t legs = {0};
    bool src_rev = ftag == TAG_A;  // left via "from": drove the edge backwards
    bool dst_rev = btag == TAG_B;  // entered via "to": drove the edge backwards
    leg_push(&legs, src->edge, src_rev);
    for (uint32_t i = 0; i < nha; i++) {
        if (!unpack(r, ha[i].u, ha[i].v, ha[i].p, ha[i].w, &legs)) {
            free(ha);
            free(legs.a);
            return false;
        }
    }
    free(ha);
    leg_push(&legs, dst->edge, dst_rev);
    fill_shape(r, src, dst, &legs, out);
    out->total_s = cost / 10.0;
    return true;
}

bool em_router_route(em_router_t *r, const em_snap_t *src, const em_snap_t *dst, em_route_t *out) {
    memset(out, 0, sizeof *out);
    em_edge_t es, et;
    if (!em_router_edge(r, src->edge, &es) || !em_router_edge(r, dst->edge, &et)) return false;
    seed_route(r, src, dst, &es, &et);
    uint32_t meet;
    uint32_t best = run_query(r, &meet);
    // Start and end on the same edge, driving along it.
    uint32_t direct = NONE;
    if (src->edge == dst->edge) {
        if ((es.flags & EM_F_FWD) && dst->t >= src->t) direct = (uint32_t)lroundf((dst->t - src->t) * es.time_ds);
        if ((es.flags & EM_F_BWD) && dst->t <= src->t) direct = (uint32_t)lroundf((src->t - dst->t) * es.time_ds);
    }
    if (direct != NONE && direct <= best) {
        legvec_t legs = {0};
        leg_push(&legs, src->edge, dst->t < src->t);
        fill_shape(r, src, dst, &legs, out);
        out->total_s = direct / 10.0;
        return true;
    }
    if (best == NONE || meet == NONE) return false;
    return make_route(r, src, dst, meet, best, out);
}

// Appends route b to a (b starts where a ends).
static void route_append(em_route_t *a, em_route_t *b) {
    uint32_t e0 = a->n_edges, p0 = a->n_pts;
    a->edges = realloc(a->edges, sizeof(em_leg_edge_t) * (a->n_edges + b->n_edges));
    memcpy(a->edges + e0, b->edges, sizeof(em_leg_edge_t) * b->n_edges);
    a->n_edges += b->n_edges;
    uint32_t n = a->n_pts + b->n_pts;
    a->lat = realloc(a->lat, 4 * n);
    a->lon = realloc(a->lon, 4 * n);
    a->dist = realloc(a->dist, 4 * n);
    a->pt_edge = realloc(a->pt_edge, 4 * n);
    float d0 = p0 ? a->dist[p0 - 1] : 0;
    for (uint32_t i = 0; i < b->n_pts; i++) {
        a->lat[p0 + i] = b->lat[i];
        a->lon[p0 + i] = b->lon[i];
        a->dist[p0 + i] = d0 + b->dist[i];
        a->pt_edge[p0 + i] = e0 + b->pt_edge[i];
    }
    a->n_pts = n;
    a->total_m += b->total_m;
    a->total_s += b->total_s;
    a->end_t = b->end_t;
    if (a->n_via < EM_MAX_STOPS) {
        a->via_pt[a->n_via] = p0;
        a->via_edge[a->n_via] = e0;
        a->n_via++;
    }
    em_route_free(b);
}

bool em_router_route_via(em_router_t *r, const em_snap_t *stops, int n, em_route_t *out) {
    memset(out, 0, sizeof *out);
    if (n < 2 || n > EM_MAX_STOPS + 2) return false;
    if (!em_router_route(r, &stops[0], &stops[1], out)) return false;
    for (int i = 2; i < n; i++) {
        em_route_t leg;
        if (!em_router_route(r, &stops[i - 1], &stops[i], &leg)) {
            em_route_free(out);
            return false;
        }
        route_append(out, &leg);
    }
    return true;
}

// ---------------------------------------------------------------- alternatives

typedef struct {
    uint32_t *k;
    uint32_t cap;
} eset_t;

static void eset_init(eset_t *s, uint32_t n) {
    s->cap = 64;
    while (s->cap < n * 2) s->cap *= 2;
    s->k = malloc(4 * s->cap);
    memset(s->k, 0xFF, 4 * s->cap);
}

// Returns false if already present.
static bool eset_add(eset_t *s, uint32_t key) {
    uint32_t m = s->cap - 1, h = mhash(key) & m;
    while (s->k[h] != NONE) {
        if (s->k[h] == key) return false;
        h = (h + 1) & m;
    }
    s->k[h] = key;
    return true;
}

static bool eset_has(const eset_t *s, uint32_t key) {
    uint32_t m = s->cap - 1, h = mhash(key) & m;
    while (s->k[h] != NONE) {
        if (s->k[h] == key) return true;
        h = (h + 1) & m;
    }
    return false;
}

// Share of route `a`'s length on edges of set `s`.
static double shared_share(em_router_t *r, const em_route_t *a, const eset_t *s) {
    double total = 0, shared = 0;
    for (uint32_t i = 0; i < a->n_edges; i++) {
        em_edge_t e;
        if (!em_router_edge(r, a->edges[i].edge, &e)) continue;
        total += e.len_dm;
        if (eset_has(s, a->edges[i].edge)) shared += e.len_dm;
    }
    return total > 0 ? shared / total : 1;
}

typedef struct {
    uint32_t node, cost;
} cand_t;

static int cand_cmp(const void *a, const void *b) {
    uint32_t x = ((const cand_t *)a)->cost, y = ((const cand_t *)b)->cost;
    return x < y ? -1 : x > y;
}

int em_router_alternatives(em_router_t *r, const em_snap_t *src, const em_snap_t *dst, const em_route_t *main,
                           em_route_t *out, int max) {
    if (max <= 0 || !main->n_edges) return 0;
    em_edge_t es, et;
    if (!em_router_edge(r, src->edge, &es) || !em_router_edge(r, dst->edge, &et)) return 0;
    seed_route(r, src, dst, &es, &et);
    uint32_t meet;
    uint32_t best = run_query_ex(r, &meet, true);
    if (best == NONE) return 0;
    // Via nodes: reached from both sides, at most 30% slower in total.
    uint32_t limit = (uint32_t)(best * 1.3);
    cand_t *c = NULL;
    uint32_t nc = 0, cc = 0;
    for (uint32_t i = 0; i < r->fm.cap; i++) {
        ent_t *e = &r->fm.e[i];
        if (e->node == NONE || e->dist == NONE) continue;
        ent_t *o = map_find(&r->bm, e->node);
        if (!o || o->dist == NONE) continue;
        uint64_t sum = (uint64_t)e->dist + o->dist;
        if (sum > limit) continue;
        if (nc == cc) {
            cc = cc ? cc * 2 : 256;
            c = realloc(c, sizeof(cand_t) * cc);
        }
        c[nc++] = (cand_t){e->node, (uint32_t)sum};
    }
    qsort(c, nc, sizeof(cand_t), cand_cmp);
    // Hierarchy nodes on the best route's search path give the same route.
    eset_t onmain;
    eset_init(&onmain, 256);
    for (int side = 0; side < 2; side++) {
        uint32_t x = meet;
        map_t *m = side ? &r->bm : &r->fm;
        while (x != NONE) {
            eset_add(&onmain, x);
            ent_t *e = map_find(m, x);
            x = e ? e->parent : NONE;
        }
    }
    eset_t main_edges;
    eset_init(&main_edges, main->n_edges);
    for (uint32_t i = 0; i < main->n_edges; i++) eset_add(&main_edges, main->edges[i].edge);
    eset_t tried;
    eset_init(&tried, 64);
    int found = 0, attempts = 0;
    for (uint32_t i = 0; i < nc && found < max && attempts < 10; i++) {
        if (eset_has(&onmain, c[i].node)) continue;
        // Candidates sharing the first hierarchy step on both sides with one
        // already tried usually give the same route: skip them.
        ent_t *fe = map_find(&r->fm, c[i].node), *be = map_find(&r->bm, c[i].node);
        uint32_t sig = mhash((fe ? fe->parent : 0) * 2654435761u ^ (be ? be->parent : 0));
        if (!eset_add(&tried, sig)) continue;
        attempts++;
        em_route_t alt;
        memset(&alt, 0, sizeof alt);
        if (!make_route(r, src, dst, c[i].node, c[i].cost, &alt)) continue;
        // No loops: each edge once.
        eset_t seen;
        eset_init(&seen, alt.n_edges);
        bool loop = false;
        for (uint32_t k = 0; k < alt.n_edges && !loop; k++) loop = !eset_add(&seen, alt.edges[k].edge);
        free(seen.k);
        bool ok = !loop && shared_share(r, &alt, &main_edges) < 0.7;
        for (int k = 0; k < found && ok; k++) {
            eset_t other;
            eset_init(&other, out[k].n_edges);
            for (uint32_t q = 0; q < out[k].n_edges; q++) eset_add(&other, out[k].edges[q].edge);
            ok = shared_share(r, &alt, &other) < 0.7;
            free(other.k);
        }
        if (ok) out[found++] = alt;
        else em_route_free(&alt);
    }
    free(c);
    free(onmain.k);
    free(main_edges.k);
    free(tried.k);
    return found;
}

void em_route_free(em_route_t *rt) {
    free(rt->edges);
    free(rt->lat);
    free(rt->lon);
    free(rt->dist);
    free(rt->pt_edge);
    memset(rt, 0, sizeof *rt);
}
