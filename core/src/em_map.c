#include "em_map.h"

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "em_geo.h"
#include "em_style.h"
#include "em_text.h"

#define MAXZ 19
#define MAX_PACKS 64
#define MAX_REQ 256
#define MAX_PLACED 512

typedef struct {
    uint64_t key;  // 0 = empty
    uint16_t *px;
    em_labels_t labels;
    uint32_t used;  // frame stamp
    bool ok;
} tile_t;

typedef struct {
    uint64_t key;
    float prio;
} req_t;

struct em_map {
    int w, h;
    em_pmtiles_t *packs[MAX_PACKS];
    int npacks;
    bool night;
    tile_t *tiles;
    int cap, count;
    int32_t *hash;
    uint32_t hmask;
    uint32_t frame;
    req_t req[MAX_REQ];
    int nreq;
    uint64_t busy[8];  // keys being rendered
    bool complete;
    pthread_mutex_t lock;
    // per-frame label placement
    float placed[MAX_PLACED][4];
    int nplaced;
    em_raster_t *raster;  // screen-sized, for labels and overlays
    int detail;           // 0 = everything, 1 = driving (no business icons)
};

void em_map_set_detail(em_map_t *m, int level) { m->detail = level; }

static inline uint64_t tkey(int z, uint32_t x, uint32_t y, bool night) {
    return ((uint64_t)(z + 1) << 56) | ((uint64_t)x << 28) | (uint64_t)y | ((uint64_t)night << 55);
}
static inline int key_z(uint64_t k) { return (int)((k >> 56) & 0x7f) - 1; }
static inline uint32_t key_x(uint64_t k) { return (uint32_t)((k >> 28) & 0x7ffffff); }
static inline uint32_t key_y(uint64_t k) { return (uint32_t)(k & 0xfffffff); }

static inline uint32_t khash(uint64_t k) {
    k ^= k >> 31;
    k *= 0x7fb5d329728ea185ULL;
    k ^= k >> 27;
    return (uint32_t)k;
}

em_map_t *em_map_new(int w, int h, int cache_tiles) {
    em_map_t *m = calloc(1, sizeof *m);
    if (!m) return NULL;
    m->w = w;
    m->h = h;
    m->cap = cache_tiles < 16 ? 16 : cache_tiles;
    m->tiles = calloc(m->cap, sizeof(tile_t));
    uint32_t hs = 1;
    while (hs < (uint32_t)m->cap * 4) hs <<= 1;
    m->hmask = hs - 1;
    m->hash = malloc(sizeof(int32_t) * hs);
    for (uint32_t i = 0; i < hs; i++) m->hash[i] = -1;
    pthread_mutex_init(&m->lock, NULL);
    m->raster = em_raster_new(w, h);
    return m;
}

em_raster_t *em_map_raster(em_map_t *m) { return m->raster; }

void em_map_flush(em_map_t *m) {
    pthread_mutex_lock(&m->lock);
    for (int i = 0; i < m->cap; i++) {
        free(m->tiles[i].px);
        em_labels_free(&m->tiles[i].labels);
        memset(&m->tiles[i], 0, sizeof(tile_t));
    }
    for (uint32_t i = 0; i <= m->hmask; i++) m->hash[i] = -1;
    m->count = 0;
    m->nreq = 0;
    pthread_mutex_unlock(&m->lock);
}

void em_map_free(em_map_t *m) {
    if (!m) return;
    em_map_flush(m);
    free(m->tiles);
    free(m->hash);
    em_raster_free(m->raster);
    pthread_mutex_destroy(&m->lock);
    free(m);
}

void em_map_set_packs(em_map_t *m, em_pmtiles_t *const *packs, int n) {
    pthread_mutex_lock(&m->lock);
    m->npacks = n < MAX_PACKS ? n : MAX_PACKS;
    for (int i = 0; i < m->npacks; i++) m->packs[i] = packs[i];
    pthread_mutex_unlock(&m->lock);
    em_map_flush(m);
}

void em_map_set_night(em_map_t *m, bool night) { m->night = night; }
bool em_map_night(const em_map_t *m) { return m->night; }

static int find_tile(em_map_t *m, uint64_t key) {
    uint32_t h = khash(key) & m->hmask;
    while (m->hash[h] >= 0) {
        if (m->tiles[m->hash[h]].key == key) return m->hash[h];
        h = (h + 1) & m->hmask;
    }
    return -1;
}

static void hash_del(em_map_t *m, uint64_t key) {
    uint32_t h = khash(key) & m->hmask;
    while (m->hash[h] >= 0 && m->tiles[m->hash[h]].key != key) h = (h + 1) & m->hmask;
    if (m->hash[h] < 0) return;
    m->hash[h] = -1;
    uint32_t j = (h + 1) & m->hmask;
    while (m->hash[j] >= 0) {
        int32_t s = m->hash[j];
        m->hash[j] = -1;
        uint32_t k = khash(m->tiles[s].key) & m->hmask;
        while (m->hash[k] >= 0) k = (k + 1) & m->hmask;
        m->hash[k] = s;
        j = (j + 1) & m->hmask;
    }
}

// ------------------------------------------------------------------ transforms

static inline double world_px(double zoom) { return 256.0 * pow(2.0, zoom); }

void em_map_to_screen(const em_camera_t *c, int w, int h, double wx, double wy, float *sx, float *sy) {
    double W = world_px(c->zoom);
    double dx = (wx - c->x) * W, dy = (wy - c->y) * W;
    double b = c->bearing * EM_DEG2RAD, cb = cos(b), sb = sin(b);
    *sx = (float)(dx * cb + dy * sb + c->anchor_x * w);
    *sy = (float)(-dx * sb + dy * cb + c->anchor_y * h);
}

void em_map_from_screen(const em_camera_t *c, int w, int h, float sx, float sy, double *wx, double *wy) {
    double W = world_px(c->zoom);
    double b = c->bearing * EM_DEG2RAD, cb = cos(b), sb = sin(b);
    double px = sx - c->anchor_x * w, py = sy - c->anchor_y * h;
    double dx = px * cb - py * sb, dy = px * sb + py * cb;
    *wx = c->x + dx / W;
    *wy = c->y + dy / W;
}

double em_map_meters_per_px(const em_camera_t *c) {
    double lat = em_merc_lat(c->y);
    return 2 * EM_PI * 6378137.0 * cos(lat * EM_DEG2RAD) / world_px(c->zoom);
}

// ------------------------------------------------------------------ requests

static bool is_busy(em_map_t *m, uint64_t k) {
    for (int i = 0; i < 8; i++)
        if (m->busy[i] == k) return true;
    return false;
}

static void request(em_map_t *m, uint64_t key, float prio) {
    for (int i = 0; i < m->nreq; i++) {
        if (m->req[i].key == key) {
            if (prio < m->req[i].prio) m->req[i].prio = prio;
            return;
        }
    }
    if (is_busy(m, key)) return;
    if (m->nreq < MAX_REQ) {
        m->req[m->nreq].key = key;
        m->req[m->nreq].prio = prio;
        m->nreq++;
    }
}

int em_map_pending(em_map_t *m) {
    pthread_mutex_lock(&m->lock);
    int n = m->nreq;
    for (int i = 0; i < 8; i++)
        if (m->busy[i]) n++;
    pthread_mutex_unlock(&m->lock);
    return n;
}

bool em_map_complete(const em_map_t *m) { return m->complete; }

bool em_map_work(em_map_t *m, em_tile_ctx_t *tctx) {
    pthread_mutex_lock(&m->lock);
    if (m->nreq == 0) {
        pthread_mutex_unlock(&m->lock);
        return false;
    }
    int best = 0;
    for (int i = 1; i < m->nreq; i++)
        if (m->req[i].prio < m->req[best].prio) best = i;
    uint64_t key = m->req[best].key;
    m->req[best] = m->req[--m->nreq];
    int slot = -1;
    for (int i = 0; i < 8; i++)
        if (!m->busy[i]) {
            slot = i;
            break;
        }
    if (slot < 0 || find_tile(m, key) >= 0) {
        pthread_mutex_unlock(&m->lock);
        return true;
    }
    m->busy[slot] = key;
    em_pmtiles_t *packs[MAX_PACKS];
    int np = m->npacks;
    memcpy(packs, m->packs, sizeof(em_pmtiles_t *) * np);
    pthread_mutex_unlock(&m->lock);

    uint16_t *px = malloc(EM_TILE * EM_TILE * 2);
    em_labels_t labels = {0};
    bool ok = false;
    if (px) {
        em_canvas_t c = {px, EM_TILE, EM_TILE, EM_TILE};
        ok = em_tile_render(tctx, packs, np, key_z(key), key_x(key), key_y(key), (key >> 55) & 1, &c, &labels);
    }

    pthread_mutex_lock(&m->lock);
    m->busy[slot] = 0;
    if (!px) {
        pthread_mutex_unlock(&m->lock);
        return true;
    }
    // evict the least recently used tile when full
    int dst = -1;
    if (m->count < m->cap) {
        for (int i = 0; i < m->cap; i++)
            if (!m->tiles[i].key) {
                dst = i;
                break;
            }
        m->count++;
    } else {
        uint32_t oldest = UINT32_MAX;
        for (int i = 0; i < m->cap; i++) {
            if (m->tiles[i].used < oldest) {
                oldest = m->tiles[i].used;
                dst = i;
            }
        }
        hash_del(m, m->tiles[dst].key);
        free(m->tiles[dst].px);
        em_labels_free(&m->tiles[dst].labels);
    }
    tile_t *t = &m->tiles[dst];
    t->key = key;
    t->px = px;
    t->labels = labels;
    t->used = m->frame;
    t->ok = ok;
    uint32_t h = khash(key) & m->hmask;
    while (m->hash[h] >= 0) h = (h + 1) & m->hmask;
    m->hash[h] = dst;
    pthread_mutex_unlock(&m->lock);
    return true;
}

// ------------------------------------------------------------------ composition

// Finds a tile covering global pixel (gx, gy) at zoom z, or an ancestor.
// Returns the tile's pixels and the zoom difference `d` used.
static const uint16_t *lookup(em_map_t *m, int z, int64_t gx, int64_t gy, int *d, int64_t *tx0, int64_t *ty0) {
    for (int dd = 0; dd <= 5 && z - dd >= 0; dd++) {
        int64_t px = gx >> dd, py = gy >> dd;
        int64_t tx = px >> 8, ty = py >> 8;
        int64_t n = 1ll << (z - dd);
        if (tx < 0 || ty < 0 || tx >= n || ty >= n) return NULL;
        int i = find_tile(m, tkey(z - dd, (uint32_t)tx, (uint32_t)ty, m->night));
        if (i >= 0) {
            m->tiles[i].used = m->frame;
            *d = dd;
            *tx0 = tx << 8;
            *ty0 = ty << 8;
            return m->tiles[i].px;
        }
    }
    return NULL;
}

static bool box_free(em_map_t *m, float x0, float y0, float x1, float y1) {
    for (int i = 0; i < m->nplaced; i++) {
        float *b = m->placed[i];
        if (x0 < b[2] && x1 > b[0] && y0 < b[3] && y1 > b[1]) return false;
    }
    return true;
}

static void box_add(em_map_t *m, float x0, float y0, float x1, float y1) {
    if (m->nplaced >= MAX_PLACED) return;
    float *b = m->placed[m->nplaced++];
    b[0] = x0;
    b[1] = y0;
    b[2] = x1;
    b[3] = y1;
}

typedef struct {
    const em_label_t *l;
    double ox, oy;  // tile origin, global px at the tile zoom
} cand_t;

static int cmp_rank(const void *a, const void *b) {
    const cand_t *x = a, *y = b;
    return x->l->rank - y->l->rank;
}

static void draw_shield(em_canvas_t *c, em_raster_t *r, float cx, float cy, int style, const char *text, bool night) {
    float size = 11;
    em_text_metrics_t tm = em_text_measure(EM_FONT_BOLD, size, text);
    float w = fmaxf(tm.width + 8, 20), h = 17;
    float x0 = cx - w / 2, y0 = cy - h / 2;
    uint16_t bg, fg, border;
    if (style == EM_SHIELD_INTERSTATE) {
        bg = em_hex(0x1D4E9E);
        fg = em_hex(0xFFFFFF);
        border = em_hex(0xFFFFFF);
    } else {
        bg = em_hex(0xFFFFFF);
        fg = em_hex(0x202124);
        border = em_hex(0x5F6368);
    }
    (void)night;
    // rounded rectangle: union of rects and corner circles
    float rad = style == EM_SHIELD_STATE ? h / 2 : 3.5f;
    em_raster_begin(r, c->w, c->h);
    float bx[4] = {x0 - 1, x0 + w + 1, x0 + w + 1, x0 - 1}, by[4] = {y0 - 1, y0 - 1, y0 + h + 1, y0 + h + 1};
    (void)bx;
    (void)by;
#define RRECT(X0, Y0, X1, Y1, RD)                                                    \
    do {                                                                             \
        float rx_[4] = {(X0) + (RD), (X1) - (RD), (X1) - (RD), (X0) + (RD)};          \
        float ry_[4] = {(Y0), (Y0), (Y1), (Y1)};                                     \
        em_raster_poly(r, rx_, ry_, 4);                                              \
        float sx_[4] = {(X0), (X1), (X1), (X0)};                                     \
        float sy_[4] = {(Y0) + (RD), (Y0) + (RD), (Y1) - (RD), (Y1) - (RD)};          \
        em_raster_poly(r, sx_, sy_, 4);                                              \
        em_raster_circle(r, (X0) + (RD), (Y0) + (RD), (RD));                          \
        em_raster_circle(r, (X1) - (RD), (Y0) + (RD), (RD));                          \
        em_raster_circle(r, (X1) - (RD), (Y1) - (RD), (RD));                          \
        em_raster_circle(r, (X0) + (RD), (Y1) - (RD), (RD));                          \
    } while (0)
    RRECT(x0 - 1.2f, y0 - 1.2f, x0 + w + 1.2f, y0 + h + 1.2f, rad + 1.2f);
    em_raster_fill(r, c, 0, 0, border, 255);
    em_raster_begin(r, c->w, c->h);
    RRECT(x0, y0, x0 + w, y0 + h, rad);
    em_raster_fill(r, c, 0, 0, bg, 255);
    if (style == EM_SHIELD_INTERSTATE) {
        em_raster_begin(r, c->w, c->h);
        RRECT(x0, y0, x0 + w, y0 + 5, 2.5f);
        em_raster_fill(r, c, 0, 0, em_hex(0xC8102E), 255);
    }
#undef RRECT
    em_text_draw(c, EM_FONT_BOLD, size, cx - tm.width / 2, cy + tm.ascent / 2 - 1 + (style == EM_SHIELD_INTERSTATE ? 1.5f : 0),
                 text, fg, 0, 0);
}

static void draw_labels(em_map_t *m, const em_camera_t *cam, em_canvas_t *screen, int z, double scale) {
    const em_palette_t *P = em_style_palette(m->night);
    em_raster_t *R = m->raster;
    // gather candidates from visible tiles at zoom z
    cand_t *cands = NULL;
    int nc = 0, ccap = 0;
    double W = 256.0 * (double)(1u << z);
    double cx = cam->x * W, cy = cam->y * W;
    double b = cam->bearing * EM_DEG2RAD, cb = cos(b), sb = sin(b);
    double ax = cam->anchor_x * m->w, ay = cam->anchor_y * m->h;
    for (int i = 0; i < m->cap; i++) {
        tile_t *t = &m->tiles[i];
        if (!t->key || t->used != m->frame || key_z(t->key) != z || ((t->key >> 55) & 1) != m->night) continue;
        for (int j = 0; j < t->labels.n; j++) {
            if (nc == ccap) {
                ccap = ccap ? ccap * 2 : 512;
                cands = realloc(cands, sizeof(cand_t) * ccap);
            }
            cands[nc].l = &t->labels.a[j];
            cands[nc].ox = (double)key_x(t->key) * 256;
            cands[nc].oy = (double)key_y(t->key) * 256;
            nc++;
        }
    }
    qsort(cands, nc, sizeof(cand_t), cmp_rank);
    m->nplaced = 0;
    // keep the UI edges clear a little
    typedef struct {
        char text[44];
        float x, y;
    } done_t;
    static done_t done[MAX_PLACED];
    int ndone = 0;
#define TO_SCREEN(GX, GY, SX, SY)                                \
    do {                                                         \
        double dx_ = ((GX)-cx) * scale, dy_ = ((GY)-cy) * scale; \
        SX = (float)(dx_ * cb + dy_ * sb + ax);                  \
        SY = (float)(-dx_ * sb + dy_ * cb + ay);                 \
    } while (0)
    for (int i = 0; i < nc; i++) {
        const em_label_t *L = cands[i].l;
        if (L->type == EM_LBL_LINE) {
            float sxp[64], syp[64];
            int n = L->npts < 64 ? L->npts : 64;
            float minx = 1e9f, maxx = -1e9f, miny = 1e9f, maxy = -1e9f;
            for (int k = 0; k < n; k++) {
                TO_SCREEN(cands[i].ox + L->px[k], cands[i].oy + L->py[k], sxp[k], syp[k]);
                minx = fminf(minx, sxp[k]);
                maxx = fmaxf(maxx, sxp[k]);
                miny = fminf(miny, syp[k]);
                maxy = fmaxf(maxy, syp[k]);
            }
            if (maxx < 0 || minx > m->w || maxy < 0 || miny > m->h) continue;
            float len = 0;
            for (int k = 0; k + 1 < n; k++) len += hypotf(sxp[k + 1] - sxp[k], syp[k + 1] - syp[k]);
            em_text_metrics_t tm = em_text_measure(L->font, L->size, L->text);
            if (len < tm.width + 16) continue;
            // middle of the path
            float half = len / 2, acc = 0, mx = sxp[0], my = syp[0];
            for (int k = 0; k + 1 < n; k++) {
                float sl = hypotf(sxp[k + 1] - sxp[k], syp[k + 1] - syp[k]);
                if (acc + sl >= half) {
                    float tt = sl > 0 ? (half - acc) / sl : 0;
                    mx = sxp[k] + (sxp[k + 1] - sxp[k]) * tt;
                    my = syp[k] + (syp[k + 1] - syp[k]) * tt;
                    break;
                }
                acc += sl;
            }
            if (mx < 10 || mx > m->w - 10 || my < 10 || my > m->h - 10) continue;
            bool dup = false;
            for (int k = 0; k < ndone && !dup; k++)
                if (strcmp(done[k].text, L->text) == 0 && hypotf(done[k].x - mx, done[k].y - my) < 280) dup = true;
            if (dup) continue;
            float r = tm.width / 2 + 4;
            float bx0 = mx - r, bx1 = mx + r, by0 = my - r * 0.5f - 6, by1 = my + r * 0.5f + 6;
            // approximate the text box by the path's bounding box near the middle
            float lminx = 1e9f, lmaxx = -1e9f, lminy = 1e9f, lmaxy = -1e9f;
            for (int k = 0; k < n; k++) {
                if (hypotf(sxp[k] - mx, syp[k] - my) <= r + 6) {
                    lminx = fminf(lminx, sxp[k]);
                    lmaxx = fmaxf(lmaxx, sxp[k]);
                    lminy = fminf(lminy, syp[k]);
                    lmaxy = fmaxf(lmaxy, syp[k]);
                }
            }
            if (lminx < 1e8f) {
                bx0 = fminf(lminx, mx - 4) - 6;
                bx1 = fmaxf(lmaxx, mx + 4) + 6;
                by0 = fminf(lminy, my - 4) - 7;
                by1 = fmaxf(lmaxy, my + 4) + 7;
                // a mostly straight path: the box spans the text's length
                if (bx1 - bx0 < tm.width && by1 - by0 < tm.width) {
                    bx0 = mx - r;
                    bx1 = mx + r;
                }
            }
            if (!box_free(m, bx0, by0, bx1, by1)) continue;
            if (!em_text_along(screen, L->font, L->size, sxp, syp, n, half, L->text, L->color, L->halo, 1.6f)) continue;
            box_add(m, bx0, by0, bx1, by1);
            if (ndone < MAX_PLACED) {
                snprintf(done[ndone].text, sizeof done[ndone].text, "%s", L->text);
                done[ndone].x = mx;
                done[ndone].y = my;
                ndone++;
            }
            continue;
        }
        float sx, sy;
        TO_SCREEN(cands[i].ox + L->x, cands[i].oy + L->y, sx, sy);
        if (sx < -50 || sx > m->w + 50 || sy < -20 || sy > m->h + 20) continue;
        if (L->type == EM_LBL_SHIELD) {
            bool dup = false;
            for (int k = 0; k < ndone && !dup; k++)
                if (strcmp(done[k].text, L->text) == 0 && hypotf(done[k].x - sx, done[k].y - sy) < 320) dup = true;
            if (dup) continue;
            em_text_metrics_t tm = em_text_measure(EM_FONT_BOLD, 11, L->text);
            float w = fmaxf(tm.width + 8, 20) / 2 + 2, h = 11;
            if (!box_free(m, sx - w, sy - h, sx + w, sy + h)) continue;
            if (sx - w < 0 || sx + w > m->w || sy - h < 0 || sy + h > m->h) continue;
            draw_shield(screen, R, sx, sy, L->shield, L->text, m->night);
            box_add(m, sx - w, sy - h, sx + w, sy + h);
            if (ndone < MAX_PLACED) {
                snprintf(done[ndone].text, sizeof done[ndone].text, "%s", L->text);
                done[ndone].x = sx;
                done[ndone].y = sy;
                ndone++;
            }
            continue;
        }
        if (L->has_icon && m->detail >= 1 && L->rank > 190) continue;  // driving: keep the map calm
        em_text_metrics_t tm = em_text_measure(L->font, L->size, L->text);
        float th = tm.ascent + tm.descent;
        if (L->has_icon) {
            float ir = 8.5f;
            float x0 = sx - ir, x1 = sx + ir + 4 + tm.width, y0 = sy - ir - 1, y1 = sy + ir + 1;
            if (x0 < 0 || x1 > m->w || y0 < 0 || y1 > m->h) continue;
            bool with_text = box_free(m, x0, y0, x1, y1);
            if (!with_text && !box_free(m, x0, y0, sx + ir, y1)) continue;
            em_raster_begin(R, m->w, m->h);
            em_raster_circle(R, sx, sy, ir + 1.2f);
            em_raster_fill(R, screen, 0, 0, P->halo, 255);
            em_raster_begin(R, m->w, m->h);
            em_raster_circle(R, sx, sy, ir);
            em_raster_fill(R, screen, 0, 0, L->icon_bg, 255);
            if (em_font_ready(EM_FONT_ICONS)) {
                em_text_metrics_t im = em_text_measure(EM_FONT_ICONS, 13, L->icon);
                em_text_draw(screen, EM_FONT_ICONS, 13, sx - im.width / 2, sy + 6.5f, L->icon, em_hex(0xFFFFFF), 0, 0);
            }
            if (with_text) {
                em_text_draw(screen, L->font, L->size, sx + ir + 4, sy + tm.ascent / 2 - 1, L->text, L->color, L->halo,
                             1.6f);
                box_add(m, x0, y0, x1, y1);
            } else {
                box_add(m, x0, y0, sx + ir, y1);
            }
            continue;
        }
        float x0 = sx - tm.width / 2 - 2, x1 = sx + tm.width / 2 + 2, y0 = sy - th / 2 - 2, y1 = sy + th / 2 + 2;
        if (x0 < 0 || x1 > m->w || y0 < 0 || y1 > m->h) continue;
        if (!box_free(m, x0, y0, x1, y1)) continue;
        em_text_draw(screen, L->font, L->size, sx - tm.width / 2, sy + tm.ascent / 2 - 1, L->text, L->color, L->halo, 1.8f);
        box_add(m, x0, y0, x1, y1);
    }
#undef TO_SCREEN
    free(cands);
}

void em_map_draw(em_map_t *m, const em_camera_t *cam, em_canvas_t *screen, em_overlay_fn under, em_overlay_fn over,
                 void *ctx) {
    const em_palette_t *P = em_style_palette(m->night);
    double zoom = cam->zoom;
    if (zoom < 0) zoom = 0;
    if (zoom > MAXZ + 1.5) zoom = MAXZ + 1.5;
    int z = (int)floor(zoom + 0.5);
    if (z > MAXZ) z = MAXZ;
    double scale = pow(2.0, zoom - z);  // screen px per tile px
    double W = 256.0 * (double)(1u << z);
    double cx = cam->x * W, cy = cam->y * W;
    double b = cam->bearing * EM_DEG2RAD, cb = cos(b), sb = sin(b);
    double ax = cam->anchor_x * m->w, ay = cam->anchor_y * m->h;

    pthread_mutex_lock(&m->lock);
    m->frame++;
    // requests: visible tiles at z (bounding box of the rotated screen), nearest first
    double gxs[4], gys[4];
    float corners[4][2] = {{0, 0}, {(float)m->w, 0}, {0, (float)m->h}, {(float)m->w, (float)m->h}};
    double minx = 1e18, maxx = -1e18, miny = 1e18, maxy = -1e18;
    for (int i = 0; i < 4; i++) {
        double px = corners[i][0] - ax, py = corners[i][1] - ay;
        gxs[i] = cx + (px * cb - py * sb) / scale;
        gys[i] = cy + (px * sb + py * cb) / scale;
        minx = fmin(minx, gxs[i]);
        maxx = fmax(maxx, gxs[i]);
        miny = fmin(miny, gys[i]);
        maxy = fmax(maxy, gys[i]);
    }
    int64_t n = 1ll << z;
    int64_t tx0 = (int64_t)floor(minx / 256), tx1 = (int64_t)floor(maxx / 256);
    int64_t ty0 = (int64_t)floor(miny / 256), ty1 = (int64_t)floor(maxy / 256);
    if (tx0 < 0) tx0 = 0;
    if (ty0 < 0) ty0 = 0;
    if (tx1 >= n) tx1 = n - 1;
    if (ty1 >= n) ty1 = n - 1;
    m->nreq = 0;
    m->complete = true;
    for (int64_t ty = ty0; ty <= ty1; ty++) {
        for (int64_t tx = tx0; tx <= tx1; tx++) {
            uint64_t k = tkey(z, (uint32_t)tx, (uint32_t)ty, m->night);
            int i = find_tile(m, k);
            if (i >= 0) {
                m->tiles[i].used = m->frame;
                continue;
            }
            // is this tile on screen at all? (bounding box over-covers when rotated)
            double tcx = tx * 256.0 + 128 - cx, tcy = ty * 256.0 + 128 - cy;
            double sxp = (tcx * cb + tcy * sb) * scale + ax, syp = (-tcx * sb + tcy * cb) * scale + ay;
            double rad = 182 * scale;
            if (sxp < -rad || sxp > m->w + rad || syp < -rad || syp > m->h + rad) continue;
            m->complete = false;
            float prio = (float)hypot(sxp - ax, syp - ay);
            request(m, k, prio);
        }
    }

    // compose
    double du = cb / scale, dv = sb / scale;      // per screen x
    double ru = -sb / scale, rv = cb / scale;     // per screen y
    double u0 = cx + (-ax) * du + (-ay) * ru, v0 = cy + (-ax) * dv + (-ay) * rv;
    const int64_t FP = 1 << 16;
    int64_t idu = (int64_t)llround(du * FP), idv = (int64_t)llround(dv * FP);
    bool axis = fabs(sb) < 1e-9 && fabs(scale - 1.0) < 1e-9 && cb > 0;
    for (int y = 0; y < m->h; y++) {
        uint16_t *row = screen->px + (size_t)y * screen->stride;
        double us = u0 + y * ru, vs = v0 + y * rv;
        int64_t u = (int64_t)llround(us * FP), v = (int64_t)llround(vs * FP);
        int x = 0;
        while (x < m->w) {
            int64_t gx = u >> 16, gy = v >> 16;
            int d;
            int64_t ox, oy;
            const uint16_t *t = lookup(m, z, gx, gy, &d, &ox, &oy);
            if (!t) {
                row[x] = P->land;
                x++;
                u += idu;
                v += idv;
                continue;
            }
            if (axis && d == 0) {
                // straight copy until the tile edge
                int64_t lx = gx - ox, ly = gy - oy;
                int run = (int)(256 - lx);
                if (run > m->w - x) run = m->w - x;
                memcpy(row + x, t + ly * 256 + lx, run * 2);
                x += run;
                u += idu * run;
                v += idv * run;
                continue;
            }
            // sample until we leave this tile
            int64_t span = 256ll << d;
            int64_t ex0 = ox << d, ey0 = oy << d;
            while (x < m->w) {
                int64_t px = u >> 16, py = v >> 16;
                if (px < ex0 || py < ey0 || px >= ex0 + span || py >= ey0 + span) break;
                int64_t lx = (px >> d) - ox, ly = (py >> d) - oy;
                row[x] = t[ly * 256 + lx];
                x++;
                u += idu;
                v += idv;
            }
        }
    }
    if (under) under(ctx, screen, cam);
    draw_labels(m, cam, screen, z, scale);
    pthread_mutex_unlock(&m->lock);
    if (over) over(ctx, screen, cam);
}
