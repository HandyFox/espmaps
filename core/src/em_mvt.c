#include "em_mvt.h"

#include <stdlib.h>
#include <string.h>

static inline uint64_t pb_varint(const uint8_t **pp, const uint8_t *end) {
    uint64_t v = 0;
    int s = 0;
    const uint8_t *p = *pp;
    while (p < end) {
        uint8_t b = *p++;
        v |= (uint64_t)(b & 0x7f) << s;
        if (!(b & 0x80)) break;
        s += 7;
    }
    *pp = p;
    return v;
}

// Skips a field of wire type `wt`. Returns false on malformed data.
static bool pb_skip(const uint8_t **pp, const uint8_t *end, int wt) {
    switch (wt) {
        case 0: pb_varint(pp, end); return *pp <= end;
        case 1: *pp += 8; return *pp <= end;
        case 2: {
            uint64_t n = pb_varint(pp, end);
            *pp += n;
            return *pp <= end;
        }
        case 5: *pp += 4; return *pp <= end;
        default: return false;
    }
}

static bool parse_value(const uint8_t *p, const uint8_t *end, em_mvt_value_t *v) {
    memset(v, 0, sizeof *v);
    while (p < end) {
        uint64_t key = pb_varint(&p, end);
        int field = (int)(key >> 3), wt = (int)(key & 7);
        if (field == 1 && wt == 2) {
            uint64_t n = pb_varint(&p, end);
            if (p + n > end) return false;
            v->type = EM_MVT_STRING;
            v->s.p = p;
            v->s.n = (uint32_t)n;
            p += n;
        } else if (field == 2 && wt == 5) {
            float f;
            memcpy(&f, p, 4);
            p += 4;
            v->type = EM_MVT_NUMBER;
            v->num = f;
        } else if (field == 3 && wt == 1) {
            double d;
            memcpy(&d, p, 8);
            p += 8;
            v->type = EM_MVT_NUMBER;
            v->num = d;
        } else if ((field == 4 || field == 5) && wt == 0) {
            v->type = EM_MVT_NUMBER;
            v->num = field == 4 ? (double)(int64_t)pb_varint(&p, end) : (double)pb_varint(&p, end);
        } else if (field == 6 && wt == 0) {
            uint64_t z = pb_varint(&p, end);
            v->type = EM_MVT_NUMBER;
            v->num = (double)((int64_t)(z >> 1) ^ -(int64_t)(z & 1));
        } else if (field == 7 && wt == 0) {
            v->type = EM_MVT_BOOL;
            v->num = (double)pb_varint(&p, end);
        } else if (!pb_skip(&p, end, wt)) {
            return false;
        }
    }
    return true;
}

static bool parse_layer(const uint8_t *p, const uint8_t *end, em_mvt_layer_t *l) {
    memset(l, 0, sizeof *l);
    l->raw.p = p;
    l->raw.n = (uint32_t)(end - p);
    l->extent = 4096;
    // count keys and values first
    const uint8_t *q = p;
    uint32_t nk = 0, nv = 0;
    while (q < end) {
        uint64_t key = pb_varint(&q, end);
        int field = (int)(key >> 3), wt = (int)(key & 7);
        if (wt == 2 && field == 3) nk++;
        if (wt == 2 && field == 4) nv++;
        if (!pb_skip(&q, end, wt)) return false;
    }
    l->keys = calloc(nk ? nk : 1, sizeof(em_slice_t));
    l->vals = calloc(nv ? nv : 1, sizeof(em_mvt_value_t));
    if (!l->keys || !l->vals) return false;
    q = p;
    while (q < end) {
        uint64_t key = pb_varint(&q, end);
        int field = (int)(key >> 3), wt = (int)(key & 7);
        if (wt == 2) {
            uint64_t n = pb_varint(&q, end);
            if (q + n > end) return false;
            if (field == 1) {
                l->name.p = q;
                l->name.n = (uint32_t)n;
            } else if (field == 3) {
                l->keys[l->nkeys].p = q;
                l->keys[l->nkeys].n = (uint32_t)n;
                l->nkeys++;
            } else if (field == 4) {
                parse_value(q, q + n, &l->vals[l->nvals++]);
            }
            q += n;
        } else if (field == 5 && wt == 0) {
            l->extent = (uint32_t)pb_varint(&q, end);
        } else if (!pb_skip(&q, end, wt)) {
            return false;
        }
    }
    return true;
}

bool em_mvt_parse(const uint8_t *buf, size_t len, em_mvt_tile_t *t) {
    memset(t, 0, sizeof *t);
    const uint8_t *p = buf, *end = buf + len;
    while (p < end) {
        uint64_t key = pb_varint(&p, end);
        int field = (int)(key >> 3), wt = (int)(key & 7);
        if (field == 3 && wt == 2) {
            uint64_t n = pb_varint(&p, end);
            if (p + n > end) break;
            if (t->nlayers < EM_MVT_MAX_LAYERS && parse_layer(p, p + n, &t->layers[t->nlayers])) t->nlayers++;
            p += n;
        } else if (!pb_skip(&p, end, wt)) {
            break;
        }
    }
    return true;
}

void em_mvt_free(em_mvt_tile_t *t) {
    for (int i = 0; i < t->nlayers; i++) {
        free(t->layers[i].keys);
        free(t->layers[i].vals);
    }
    t->nlayers = 0;
}

static bool slice_eq(em_slice_t s, const char *str) {
    size_t n = strlen(str);
    return s.n == n && memcmp(s.p, str, n) == 0;
}

const em_mvt_layer_t *em_mvt_layer(const em_mvt_tile_t *t, const char *name) {
    for (int i = 0; i < t->nlayers; i++)
        if (slice_eq(t->layers[i].name, name)) return &t->layers[i];
    return NULL;
}

int em_mvt_key(const em_mvt_layer_t *l, const char *key) {
    if (!l) return -1;
    for (uint32_t i = 0; i < l->nkeys; i++)
        if (slice_eq(l->keys[i], key)) return (int)i;
    return -1;
}

void em_mvt_iter(const em_mvt_layer_t *l, em_mvt_iter_t *it) {
    it->layer = l;
    it->p = l ? l->raw.p : NULL;
    it->end = l ? l->raw.p + l->raw.n : NULL;
}

bool em_mvt_next(em_mvt_iter_t *it, em_mvt_feature_t *f) {
    while (it->p && it->p < it->end) {
        uint64_t key = pb_varint(&it->p, it->end);
        int field = (int)(key >> 3), wt = (int)(key & 7);
        if (field == 2 && wt == 2) {
            uint64_t n = pb_varint(&it->p, it->end);
            const uint8_t *q = it->p, *e = it->p + n;
            it->p = e;
            if (e > it->end) return false;
            memset(f, 0, sizeof *f);
            while (q < e) {
                uint64_t k2 = pb_varint(&q, e);
                int f2 = (int)(k2 >> 3), w2 = (int)(k2 & 7);
                if (w2 == 2) {
                    uint64_t m = pb_varint(&q, e);
                    if (f2 == 2) {
                        f->tags.p = q;
                        f->tags.n = (uint32_t)m;
                    } else if (f2 == 4) {
                        f->geom.p = q;
                        f->geom.n = (uint32_t)m;
                    }
                    q += m;
                } else if (f2 == 3 && w2 == 0) {
                    f->type = (uint8_t)pb_varint(&q, e);
                } else if (!pb_skip(&q, e, w2)) {
                    break;
                }
            }
            return true;
        }
        if (!pb_skip(&it->p, it->end, wt)) return false;
    }
    return false;
}

const em_mvt_value_t *em_mvt_get(const em_mvt_layer_t *l, const em_mvt_feature_t *f, int k) {
    if (k < 0) return NULL;
    const uint8_t *p = f->tags.p, *end = f->tags.p + f->tags.n;
    while (p < end) {
        uint32_t ki = (uint32_t)pb_varint(&p, end);
        uint32_t vi = (uint32_t)pb_varint(&p, end);
        if ((int)ki == k) return vi < l->nvals ? &l->vals[vi] : NULL;
    }
    return NULL;
}

bool em_mvt_str_eq(const em_mvt_value_t *v, const char *s) {
    return v && v->type == EM_MVT_STRING && slice_eq(v->s, s);
}

void em_mvt_str(const em_mvt_value_t *v, char *buf, int len) {
    buf[0] = 0;
    if (!v || v->type != EM_MVT_STRING || len <= 0) return;
    int n = v->s.n < (uint32_t)len - 1 ? (int)v->s.n : len - 1;
    memcpy(buf, v->s.p, n);
    buf[n] = 0;
}

double em_mvt_num(const em_mvt_value_t *v, double def) {
    if (!v || v->type == EM_MVT_STRING) return def;
    return v->num;
}

void em_geom_reset(em_geom_t *g) {
    g->n = 0;
    g->nparts = 0;
}

void em_geom_free(em_geom_t *g) {
    free(g->x);
    free(g->y);
    free(g->part_start);
    memset(g, 0, sizeof *g);
}

static bool gpush(em_geom_t *g, float x, float y) {
    if (g->n == g->cap) {
        uint32_t nc = g->cap ? g->cap * 2 : 256;
        float *nx = realloc(g->x, sizeof(float) * nc), *ny = realloc(g->y, sizeof(float) * nc);
        if (!nx || !ny) return false;
        g->x = nx;
        g->y = ny;
        g->cap = nc;
    }
    g->x[g->n] = x;
    g->y[g->n] = y;
    g->n++;
    return true;
}

static bool gpart(em_geom_t *g) {
    if (g->nparts == g->partcap) {
        uint32_t nc = g->partcap ? g->partcap * 2 : 32;
        uint32_t *np = realloc(g->part_start, sizeof(uint32_t) * (nc + 1));
        if (!np) return false;
        g->part_start = np;
        g->partcap = nc;
    }
    g->part_start[g->nparts++] = g->n;
    return true;
}

bool em_mvt_geometry(const em_mvt_feature_t *f, float scale, float ox, float oy, em_geom_t *g) {
    em_geom_reset(g);
    const uint8_t *p = f->geom.p, *end = f->geom.p + f->geom.n;
    int32_t cx = 0, cy = 0;
    while (p < end) {
        uint32_t cmd = (uint32_t)pb_varint(&p, end);
        uint32_t id = cmd & 7, count = cmd >> 3;
        if (id == 1 || id == 2) {
            for (uint32_t i = 0; i < count && p < end; i++) {
                uint32_t zx = (uint32_t)pb_varint(&p, end), zy = (uint32_t)pb_varint(&p, end);
                cx += (int32_t)((zx >> 1) ^ (~(zx & 1) + 1));
                cy += (int32_t)((zy >> 1) ^ (~(zy & 1) + 1));
                if (id == 1 && !gpart(g)) return false;
                if (!gpush(g, cx * scale + ox, cy * scale + oy)) return false;
            }
        } else if (id == 7) {
            // close path: repeat the ring's first point
            if (g->nparts) {
                uint32_t s = g->part_start[g->nparts - 1];
                if (!gpush(g, g->x[s], g->y[s])) return false;
            }
        } else {
            return false;
        }
    }
    if (g->part_start) g->part_start[g->nparts] = g->n;
    return true;
}
