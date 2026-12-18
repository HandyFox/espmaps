#include "em_pmtiles.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "em_inflate.h"
#include "em_io.h"

typedef struct {
    uint64_t tile_id, offset;
    uint32_t length, run_length;
} entry_t;

typedef struct {
    uint64_t offset;  // key: leaf directory offset (0 = unused)
    entry_t *e;
    uint32_t n;
    uint32_t stamp;
} dircache_t;

#define LEAF_CACHE 8

struct em_pmtiles {
    em_file_t *f;
    em_pmtiles_info_t info;
    uint64_t root_off, root_len, meta_off, meta_len, leaf_off, leaf_len, data_off, data_len;
    uint8_t internal_comp;
    entry_t *root;
    uint32_t nroot;
    bool root_failed;
    dircache_t leaves[LEAF_CACHE];
    uint32_t stamp;
    pthread_mutex_t lock;
};

static uint64_t rd64(const uint8_t *p) { return em_u64(p); }

static bool parse_dir(const uint8_t *buf, size_t n, entry_t **out, uint32_t *count) {
    const uint8_t *p = buf, *end = buf + n;
    uint64_t num = em_varint(&p, end);
    if (num > 10000000) return false;
    entry_t *e = calloc(num ? num : 1, sizeof(entry_t));
    if (!e) return false;
    uint64_t last = 0;
    for (uint64_t i = 0; i < num; i++) {
        last += em_varint(&p, end);
        e[i].tile_id = last;
    }
    for (uint64_t i = 0; i < num; i++) e[i].run_length = (uint32_t)em_varint(&p, end);
    for (uint64_t i = 0; i < num; i++) e[i].length = (uint32_t)em_varint(&p, end);
    for (uint64_t i = 0; i < num; i++) {
        uint64_t v = em_varint(&p, end);
        if (v == 0 && i > 0) e[i].offset = e[i - 1].offset + e[i - 1].length;
        else e[i].offset = v - 1;
    }
    if (p > end) {
        free(e);
        return false;
    }
    *out = e;
    *count = (uint32_t)num;
    return true;
}

static bool load_dir(em_pmtiles_t *p, uint64_t off, uint64_t len, entry_t **out, uint32_t *count) {
    uint8_t *raw = malloc(len);
    if (!raw) return false;
    if (!em_file_read_direct(p->f, off, raw, len)) {
        free(raw);
        return false;
    }
    bool ok;
    if (p->internal_comp == 2) {
        size_t dl;
        uint8_t *d = em_inflate(raw, len, &dl, len * 3, 64 << 20);
        free(raw);
        if (!d) return false;
        ok = parse_dir(d, dl, out, count);
        free(d);
    } else {
        ok = parse_dir(raw, len, out, count);
        free(raw);
    }
    return ok;
}

em_pmtiles_t *em_pmtiles_open(const char *path) {
    em_file_t *f = em_file_open(path);
    if (!f) return NULL;
    uint8_t h[127];
    if (!em_file_read_direct(f, 0, h, sizeof h) || memcmp(h, "PMTiles", 7) != 0 || h[7] != 3) {
        em_file_close(f);
        return NULL;
    }
    em_pmtiles_t *p = calloc(1, sizeof *p);
    p->f = f;
    p->root_off = rd64(h + 8);
    p->root_len = rd64(h + 16);
    p->meta_off = rd64(h + 24);
    p->meta_len = rd64(h + 32);
    p->leaf_off = rd64(h + 40);
    p->leaf_len = rd64(h + 48);
    p->data_off = rd64(h + 56);
    p->data_len = rd64(h + 64);
    p->internal_comp = h[97];
    p->info.tile_compression = h[98];
    p->info.tile_type = h[99];
    p->info.min_zoom = h[100];
    p->info.max_zoom = h[101];
    p->info.min_lon = em_i32(h + 102) * 1e-7;
    p->info.min_lat = em_i32(h + 106) * 1e-7;
    p->info.max_lon = em_i32(h + 110) * 1e-7;
    p->info.max_lat = em_i32(h + 114) * 1e-7;
    pthread_mutex_init(&p->lock, NULL);
    // The root directory is read on first use: opening many packs at boot stays fast.
    return p;
}

void em_pmtiles_close(em_pmtiles_t *p) {
    if (!p) return;
    free(p->root);
    for (int i = 0; i < LEAF_CACHE; i++) free(p->leaves[i].e);
    em_file_close(p->f);
    pthread_mutex_destroy(&p->lock);
    free(p);
}

const em_pmtiles_info_t *em_pmtiles_info(const em_pmtiles_t *p) { return &p->info; }

static void rotate(uint32_t n, uint32_t *x, uint32_t *y, uint32_t rx, uint32_t ry) {
    if (ry == 0) {
        if (rx == 1) {
            *x = n - 1 - *x;
            *y = n - 1 - *y;
        }
        uint32_t t = *x;
        *x = *y;
        *y = t;
    }
}

uint64_t em_pmtiles_tile_id(int z, uint32_t x, uint32_t y) {
    uint64_t acc = 0;
    for (int t = 0; t < z; t++) acc += (1ull << t) * (1ull << t);
    uint32_t n = 1u << z;
    uint64_t d = 0;
    for (uint32_t s = n / 2; s > 0; s /= 2) {
        uint32_t rx = (x & s) > 0, ry = (y & s) > 0;
        d += (uint64_t)s * s * ((3 * rx) ^ ry);
        rotate(n, &x, &y, rx, ry);
    }
    return acc + d;
}

// Entry covering tile_id (exact tile or a leaf pointer), or NULL.
static const entry_t *find(const entry_t *e, uint32_t n, uint64_t id) {
    int64_t lo = 0, hi = (int64_t)n - 1;
    while (lo <= hi) {
        int64_t mid = (lo + hi) / 2;
        if (e[mid].tile_id < id) lo = mid + 1;
        else if (e[mid].tile_id > id) hi = mid - 1;
        else return &e[mid];
    }
    if (hi >= 0) {
        const entry_t *c = &e[hi];
        if (c->run_length == 0) return c;  // leaf directory
        if (id - c->tile_id < c->run_length) return c;
    }
    return NULL;
}

uint8_t *em_pmtiles_get(em_pmtiles_t *p, int z, uint32_t x, uint32_t y, size_t *len) {
    if (z < p->info.min_zoom || z > p->info.max_zoom) return NULL;
    uint64_t id = em_pmtiles_tile_id(z, x, y);
    uint64_t toff = 0;
    uint32_t tlen = 0;
    pthread_mutex_lock(&p->lock);
    if (!p->root && !p->root_failed) {
        if (!load_dir(p, p->root_off, p->root_len, &p->root, &p->nroot)) p->root_failed = true;
    }
    if (!p->root) {
        pthread_mutex_unlock(&p->lock);
        return NULL;
    }
    const entry_t *dir = p->root;
    uint32_t ndir = p->nroot;
    bool found = false;
    for (int depth = 0; depth < 4; depth++) {
        const entry_t *e = find(dir, ndir, id);
        if (!e) break;
        if (e->run_length > 0) {
            toff = e->offset;
            tlen = e->length;
            found = true;
            break;
        }
        // leaf directory
        uint64_t loff = p->leaf_off + e->offset;
        uint32_t llen = e->length;
        dircache_t *hit = NULL, *victim = &p->leaves[0];
        for (int i = 0; i < LEAF_CACHE; i++) {
            if (p->leaves[i].offset == loff + 1) hit = &p->leaves[i];
            if (p->leaves[i].stamp < victim->stamp) victim = &p->leaves[i];
        }
        if (!hit) {
            entry_t *ne;
            uint32_t nn;
            if (!load_dir(p, loff, llen, &ne, &nn)) break;
            free(victim->e);
            victim->e = ne;
            victim->n = nn;
            victim->offset = loff + 1;
            hit = victim;
        }
        hit->stamp = ++p->stamp;
        dir = hit->e;
        ndir = hit->n;
    }
    pthread_mutex_unlock(&p->lock);
    if (!found || tlen == 0) return NULL;
    uint8_t *raw = malloc(tlen);
    if (!raw) return NULL;
    if (!em_file_read_direct(p->f, p->data_off + toff, raw, tlen)) {
        free(raw);
        return NULL;
    }
    if (p->info.tile_compression == 2) {
        size_t dl;
        uint8_t *d = em_inflate(raw, tlen, &dl, (size_t)tlen * 3, 8 << 20);
        free(raw);
        if (!d) return NULL;
        *len = dl;
        return d;
    }
    *len = tlen;
    return raw;
}
