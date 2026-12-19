#include "em_search.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "em_geo.h"
#include "em_io.h"
#include "em_normalize.h"

#define MAXQ 12           // query tokens parsed
#define MAXW 8            // query words used to gather candidates
#define MAX_CANDS 150000  // keeps memory under ~8 MB on the device
#define POST_SIZE 10
#define WIDE 120          // candidates read in full, by text x importance x distance (300 km)
#define CLOSE 40          // ... and by closeness (4 km), for category searches
#define STREETS 12        // ... best streets (house numbers are looked up on them)
#define AREAS 12          // ... best cities, ZIP codes, counties (distance matters little)
#define FULL 12           // ... best matches of every query word, near or far
#define MAX_POST_EXACT 60000
#define MAX_POST_ALT 15000
#define PREFIX_SCAN 4000
#define PREFIX_KEEP 24
#define FUZZY_SCAN 80000

struct em_search_pack {
    em_file_t *f;
    uint32_t n_rec, n_tok, n_post;
    int32_t bbox[4];
    uint64_t off[5];
};

static bool is_area(int k);

// ------------------------------------------------------------------ pack

em_search_pack_t *em_search_open(const char *path) {
    em_file_t *f = em_file_open(path);
    if (!f) return NULL;
    uint8_t h[128];
    if (!em_file_read(f, 0, h, sizeof h) || memcmp(h, "EMSX", 4) != 0 || em_u32(h + 4) != 1) {
        em_file_close(f);
        return NULL;
    }
    em_search_pack_t *p = calloc(1, sizeof *p);
    p->f = f;
    p->n_rec = em_u32(h + 8);
    p->n_tok = em_u32(h + 12);
    p->n_post = em_u32(h + 16);
    for (int i = 0; i < 4; i++) p->bbox[i] = em_i32(h + 24 + 4 * i);
    for (int i = 0; i < 5; i++) p->off[i] = em_u64(h + 40 + 8 * i);
    return p;
}

void em_search_close(em_search_pack_t *p) {
    if (!p) return;
    em_file_close(p->f);
    free(p);
}

void em_search_bbox(const em_search_pack_t *p, double out[4]) {
    for (int i = 0; i < 4; i++) out[i] = p->bbox[i] * 1e-7;
}

uint32_t em_search_record_count(const em_search_pack_t *p) { return p->n_rec; }

typedef struct {
    uint32_t str_off, str_len, post_first, post_count;
} tok_t;

static bool tok_entry(em_search_pack_t *p, uint32_t i, tok_t *t) {
    uint8_t b[24];
    if (i >= p->n_tok || !em_file_read(p->f, p->off[0] + 12ull * i, b, 24)) return false;
    t->str_off = em_u32(b);
    t->post_first = em_u32(b + 4);
    t->post_count = em_u32(b + 8);
    t->str_len = em_u32(b + 12) - t->str_off;
    return true;
}

static bool tok_str(em_search_pack_t *p, const tok_t *t, char *buf, int len) {
    int n = t->str_len < (uint32_t)len - 1 ? (int)t->str_len : len - 1;
    if (!em_file_read(p->f, p->off[1] + t->str_off, buf, n)) return false;
    buf[n] = 0;
    return true;
}

// First token >= key.
static uint32_t lower_bound(em_search_pack_t *p, const char *key) {
    uint32_t lo = 0, hi = p->n_tok;
    char buf[EM_TOK_MAX + 8];
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        tok_t t;
        if (!tok_entry(p, mid, &t) || !tok_str(p, &t, buf, sizeof buf)) return p->n_tok;
        if (strcmp(buf, key) < 0) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

static bool find_token(em_search_pack_t *p, const char *key, tok_t *out) {
    uint32_t i = lower_bound(p, key);
    char buf[EM_TOK_MAX + 8];
    if (i < p->n_tok && tok_entry(p, i, out) && tok_str(p, out, buf, sizeof buf) && strcmp(buf, key) == 0) return true;
    return false;
}

// ------------------------------------------------------------------ query parsing

typedef struct {
    char tok[MAXQ][EM_TOK_MAX];
    int n;
    int meaningful[MAXQ];
    int nm;
    char house_number[16];
    bool ends_with_space;
    char joined[256];
} pq_t;

static void parse_query(const char *q, pq_t *pq) {
    memset(pq, 0, sizeof *pq);
    char norm[512];
    em_normalize(q, norm, sizeof norm);
    pq->n = em_split(norm, pq->tok, MAXQ);
    for (int i = 0; i < pq->n; i++)
        if (!em_is_stop_word(pq->tok[i])) pq->meaningful[pq->nm++] = i;
    if (pq->nm == 0)
        for (int i = 0; i < pq->n; i++) pq->meaningful[pq->nm++] = i;
    if (pq->n > 1 && em_is_house_number(pq->tok[0])) snprintf(pq->house_number, sizeof pq->house_number, "%s", pq->tok[0]);
    size_t ql = strlen(q);
    pq->ends_with_space = ql > 0 && q[ql - 1] == ' ';
    int jl = 0;
    for (int k = 0; k < pq->nm; k++) {
        jl += snprintf(pq->joined + jl, sizeof pq->joined - jl, "%s%s", k ? " " : "", pq->tok[pq->meaningful[k]]);
        if (jl >= (int)sizeof pq->joined) break;
    }
}

static bool parse_coordinates(const char *q, double *lat, double *lon) {
    char buf[128];
    snprintf(buf, sizeof buf, "%s", q);
    for (char *c = buf; *c; c++)
        if (*c == ',') *c = ' ';
    char a[64], b[64], extra[8];
    int n = sscanf(buf, "%63s %63s %7s", a, b, extra);
    if (n != 2 || !strchr(a, '.') || !strchr(b, '.')) return false;
    char *e1, *e2;
    *lat = strtod(a, &e1);
    *lon = strtod(b, &e2);
    if (*e1 || *e2) return false;
    return *lat >= -90 && *lat <= 90 && *lon >= -180 && *lon <= 180;
}

// ------------------------------------------------------------------ candidates

typedef struct {
    uint32_t rec;
    uint16_t qlat, qlon;
    uint8_t imp, kind;
    float w[MAXW];
} cand_t;

typedef struct {
    cand_t *c;
    uint32_t n, cap;
    int32_t *hash;
    uint32_t hmask;
} cset_t;

static void cset_init(cset_t *s) {
    s->cap = 4096;
    s->n = 0;
    s->c = malloc(sizeof(cand_t) * s->cap);
    s->hmask = 8191;
    s->hash = malloc(sizeof(int32_t) * (s->hmask + 1));
    memset(s->hash, 0xff, sizeof(int32_t) * (s->hmask + 1));
}

static void cset_free(cset_t *s) {
    free(s->c);
    free(s->hash);
}

static inline uint32_t h32(uint32_t x) {
    x ^= x >> 16;
    x *= 0x45d9f3b;
    x ^= x >> 16;
    return x;
}

static cand_t *cset_get(cset_t *s, uint32_t rec) {
    uint32_t h = h32(rec) & s->hmask;
    while (s->hash[h] >= 0) {
        if (s->c[s->hash[h]].rec == rec) return &s->c[s->hash[h]];
        h = (h + 1) & s->hmask;
    }
    if (s->n >= MAX_CANDS) return NULL;  // enough candidates
    if (s->n == s->cap) {
        s->cap *= 2;
        s->c = realloc(s->c, sizeof(cand_t) * s->cap);
    }
    if ((s->n + 1) * 2 > s->hmask) {
        uint32_t nm = s->hmask * 2 + 1;
        int32_t *nh = malloc(sizeof(int32_t) * (nm + 1));
        memset(nh, 0xff, sizeof(int32_t) * (nm + 1));
        for (uint32_t i = 0; i < s->n; i++) {
            uint32_t k = h32(s->c[i].rec) & nm;
            while (nh[k] >= 0) k = (k + 1) & nm;
            nh[k] = (int32_t)i;
        }
        free(s->hash);
        s->hash = nh;
        s->hmask = nm;
        h = h32(rec) & s->hmask;
        while (s->hash[h] >= 0) h = (h + 1) & s->hmask;
    }
    cand_t *c = &s->c[s->n];
    memset(c, 0, sizeof *c);
    c->rec = rec;
    s->hash[h] = (int32_t)s->n;
    s->n++;
    return c;
}

// Adds the postings of token `t` for query token `qi` with weight `w`
// (doubled... x1.5 when the word is in the name).
static void add_postings(em_search_pack_t *p, const tok_t *t, int qi, float w, uint32_t max, cset_t *s) {
    uint32_t n = t->post_count < max ? t->post_count : max;
    if (!n) return;
    float idf = logf(1.0f + (float)p->n_rec / (float)t->post_count);
    const uint32_t CH = 2048;
    uint8_t *buf = malloc(CH * POST_SIZE);
    for (uint32_t done = 0; done < n; done += CH) {
        uint32_t c = n - done < CH ? n - done : CH;
        uint64_t off = p->off[2] + (uint64_t)(t->post_first + done) * POST_SIZE;
        bool ok = c * POST_SIZE > 32768 ? em_file_read_direct(p->f, off, buf, c * POST_SIZE)
                                        : em_file_read(p->f, off, buf, c * POST_SIZE);
        if (!ok) break;
        for (uint32_t i = 0; i < c; i++) {
            const uint8_t *e = buf + i * POST_SIZE;
            cand_t *cd = cset_get(s, em_u32(e));
            if (!cd) break;
            cd->qlat = em_u16(e + 4);
            cd->qlon = em_u16(e + 6);
            cd->imp = e[8];
            cd->kind = e[9] & 0x0f;
            float ww = w * idf * ((e[9] & 0x10) ? 1.5f : 1.0f);
            if (ww > cd->w[qi]) cd->w[qi] = ww;
        }
    }
    free(buf);
}

typedef struct {
    uint32_t idx;
    uint32_t count;
} pick_t;

static int cmp_pick_count(const void *a, const void *b) {
    const pick_t *x = a, *y = b;
    return x->count < y->count ? 1 : x->count > y->count ? -1 : 0;
}

static void gather(em_search_pack_t *p, const pq_t *pq, cset_t *s) {
    int last = pq->n - 1;
    char buf[EM_TOK_MAX + 8];
    for (int k = 0; k < pq->nm && k < MAXW; k++) {
        int qi = pq->meaningful[k];
        const char *tok = pq->tok[qi];
        bool open = qi == last && !pq->ends_with_space;
        int tl = (int)strlen(tok);
        tok_t t;
        bool exact = find_token(p, tok, &t);
        if (exact) add_postings(p, &t, k, 2.0f, MAX_POST_EXACT, s);
        // Word still being typed: its completions.
        if (open && tl >= 1) {
            uint32_t i0 = lower_bound(p, tok);
            pick_t *picks = malloc(sizeof(pick_t) * PREFIX_SCAN);  // large: keep it off the task stack
            int np = 0;
            for (uint32_t i = i0; picks && i < p->n_tok && np < PREFIX_SCAN; i++) {
                if (!tok_entry(p, i, &t) || !tok_str(p, &t, buf, sizeof buf)) break;
                if (strncmp(buf, tok, tl) != 0) break;
                if ((int)t.str_len == tl) continue;  // the exact word, done above
                picks[np].idx = i;
                picks[np].count = t.post_count;
                np++;
            }
            qsort(picks, np, sizeof(pick_t), cmp_pick_count);
            int keep = tl >= 3 ? PREFIX_KEEP : PREFIX_KEEP / 2;
            for (int j = 0; j < np && j < keep; j++) {
                if (tok_entry(p, picks[j].idx, &t)) add_postings(p, &t, k, 1.0f, MAX_POST_ALT, s);
            }
            free(picks);
        }
        // Typos: words within the allowed edit distance, same first letter.
        int dist = em_fuzzy_distance(tok);
        if (dist > 0 && (!exact || t.post_count < 3)) {
            char lo[2] = {tok[0], 0}, hi[2] = {(char)(tok[0] + 1), 0};
            uint32_t i0 = lower_bound(p, lo), i1 = lower_bound(p, hi);
            if (i1 > i0 + FUZZY_SCAN) i1 = i0 + FUZZY_SCAN;
            // Bulk read the entries and strings of the range.
            uint32_t cnt = i1 - i0;
            uint8_t *ents = cnt ? malloc(12ull * (cnt + 1)) : NULL;
            if (ents && em_file_read_direct(p->f, p->off[0] + 12ull * i0, ents, 12ull * (cnt + 1))) {
                uint32_t s0 = em_u32(ents), s1 = em_u32(ents + 12ull * cnt);
                char *strs = malloc(s1 - s0 + 1);
                if (strs && em_file_read_direct(p->f, p->off[1] + s0, strs, s1 - s0)) {
                    int added = 0;
                    for (uint32_t i = 0; i < cnt && added < 24; i++) {
                        uint32_t a = em_u32(ents + 12ull * i) - s0, b = em_u32(ents + 12ull * (i + 1)) - s0;
                        int l = (int)(b - a);
                        if (l <= 0 || l >= EM_TOK_MAX) continue;
                        bool cand_len = abs(l - tl) <= dist;
                        bool cand_prefix = open && tl >= 5 && l > tl;
                        if (!cand_len && !cand_prefix) continue;
                        memcpy(buf, strs + a, l);
                        buf[l] = 0;
                        float w = 0;
                        if (cand_len && em_levenshtein(tok, buf, dist) <= dist && strcmp(tok, buf) != 0) w = 0.6f;
                        else if (cand_prefix) {
                            char pre[EM_TOK_MAX];
                            memcpy(pre, buf, tl);
                            pre[tl] = 0;
                            if (strcmp(pre, tok) != 0 && em_levenshtein(tok, pre, 1) <= 1) w = 0.4f;
                        }
                        if (w > 0) {
                            tok_t ft = {.str_off = a + s0,
                                        .str_len = (uint32_t)l,
                                        .post_first = em_u32(ents + 12ull * i + 4),
                                        .post_count = em_u32(ents + 12ull * i + 8)};
                            add_postings(p, &ft, k, w, MAX_POST_ALT, s);
                            added++;
                        }
                    }
                }
                free(strs);
            }
            free(ents);
        }
        // Category words people use ("gas" -> gas station).
        const char *const *syn = em_category_synonyms(tok);
        for (; syn && *syn; syn++) {
            char words[64];
            snprintf(words, sizeof words, "%s", *syn);
            char *save = NULL;
            for (char *w = strtok_r(words, " ", &save); w; w = strtok_r(NULL, " ", &save)) {
                if (strcmp(w, tok) == 0) continue;
                if (find_token(p, w, &t)) add_postings(p, &t, k, 0.8f, MAX_POST_EXACT, s);
            }
        }
    }
}

// ------------------------------------------------------------------ records

typedef struct {
    em_hit_t h;
    char norm[512];
    float imp;
    // Street address list (raw, parsed on demand)
    uint8_t *addr_raw;
    uint32_t addr_len;
    uint32_t n_addr;
    char street_name[96];
} xhit_t;

static void get_str(const uint8_t **pp, const uint8_t *end, char *out, int len) {
    uint64_t n = em_varint(pp, end);
    if (*pp + n > end) n = end - *pp;
    int c = n < (uint64_t)len - 1 ? (int)n : len - 1;
    memcpy(out, *pp, c);
    out[c] = 0;
    *pp += n;
}

static bool read_record(em_search_pack_t *p, uint32_t rec, xhit_t *x) {
    memset(x, 0, sizeof *x);
    uint8_t ob[8];
    if (rec >= p->n_rec || !em_file_read(p->f, p->off[3] + 4ull * rec, ob, 8)) return false;
    uint32_t a = em_u32(ob), b = em_u32(ob + 4);
    uint32_t len = b - a;
    uint8_t *buf = malloc(len + 1);
    if (!buf) return false;
    if (!(len > 65536 ? em_file_read_direct(p->f, p->off[4] + a, buf, len) : em_file_read(p->f, p->off[4] + a, buf, len))) {
        free(buf);
        return false;
    }
    const uint8_t *q = buf, *end = buf + len;
    x->h.kind = q[0];
    x->imp = q[1] / 255.0f;
    x->h.importance = x->imp;
    x->h.lat = em_i32(q + 2) * 1e-7;
    x->h.lon = em_i32(q + 6) * 1e-7;
    q += 10;
    char zip[16];
    get_str(&q, end, x->h.name, sizeof x->h.name);
    get_str(&q, end, x->h.label, sizeof x->h.label);
    get_str(&q, end, x->h.category, sizeof x->h.category);
    get_str(&q, end, x->norm, sizeof x->norm);
    get_str(&q, end, x->h.phone, sizeof x->h.phone);
    get_str(&q, end, x->h.website, sizeof x->h.website);
    get_str(&q, end, zip, sizeof zip);
    get_str(&q, end, x->h.number, sizeof x->h.number);
    x->n_addr = (uint32_t)em_varint(&q, end);
    if (x->n_addr) {
        x->addr_len = (uint32_t)(end - q);
        x->addr_raw = malloc(x->addr_len);
        memcpy(x->addr_raw, q, x->addr_len);
    }
    x->h.id = rec;
    free(buf);
    return true;
}

static uint64_t leading_number(const char *s) {
    while (*s == ' ') s++;
    if (!isdigit((unsigned char)*s)) return UINT64_MAX;
    return strtoull(s, NULL, 10);
}

// Finds `num` among a street's addresses: exact match, or an estimate from
// neighboring numbers. Returns 0 none, 1 exact, 2 estimate.
static int street_address(const xhit_t *st, const char *num, double *lat, double *lon) {
    uint64_t n = leading_number(num);
    if (n == UINT64_MAX || !st->n_addr) return 0;
    const uint8_t *q = st->addr_raw, *end = st->addr_raw + st->addr_len;
    int64_t pla = llround(st->h.lat * 1e6), plo = llround(st->h.lon * 1e6);
    // below/above, preferring the same side of the street
    uint64_t bn[2] = {0, 0}, an[2] = {UINT64_MAX, UINT64_MAX};
    double bl[2][2] = {{0}}, al[2][2] = {{0}};
    bool hb[2] = {0}, ha[2] = {0};
    int same = 0;
    char nb[24], norm_num[24], norm_q[24];
    em_normalize(num, norm_q, sizeof norm_q);
    for (uint32_t i = 0; i < st->n_addr && q < end; i++) {
        get_str(&q, end, nb, sizeof nb);
        pla += em_unzigzag(em_varint(&q, end));
        plo += em_unzigzag(em_varint(&q, end));
        double la = pla * 1e-6, lo = plo * 1e-6;
        em_normalize(nb, norm_num, sizeof norm_num);
        if (strcmp(norm_num, norm_q) == 0) {
            *lat = la;
            *lon = lo;
            return 1;
        }
        uint64_t hn = leading_number(nb);
        if (hn == UINT64_MAX) continue;
        int side = (hn % 2) == (n % 2) ? 0 : 1;
        if (side == 0) same++;
        for (int sdx = 0; sdx < 2; sdx++) {
            if (sdx == 0 && side != 0) continue;
            if (hn < n && (!hb[sdx] || hn > bn[sdx])) {
                hb[sdx] = true;
                bn[sdx] = hn;
                bl[sdx][0] = la;
                bl[sdx][1] = lo;
            }
            if (hn > n && (!ha[sdx] || hn < an[sdx])) {
                ha[sdx] = true;
                an[sdx] = hn;
                al[sdx][0] = la;
                al[sdx][1] = lo;
            }
        }
    }
    // Same side of the street when it has at least two listed numbers.
    int sdx = same >= 2 ? 0 : 1;
    if (hb[sdx] && ha[sdx]) {
        double t = (double)(n - bn[sdx]) / (double)(an[sdx] - bn[sdx]);
        *lat = bl[sdx][0] + (al[sdx][0] - bl[sdx][0]) * t;
        *lon = bl[sdx][1] + (al[sdx][1] - bl[sdx][1]) * t;
        return 2;
    }
    if (hb[sdx] && n - bn[sdx] <= 200) {
        *lat = bl[sdx][0];
        *lon = bl[sdx][1];
        return 2;
    }
    if (ha[sdx] && an[sdx] - n <= 200) {
        *lat = al[sdx][0];
        *lon = al[sdx][1];
        return 2;
    }
    return 0;
}

// ------------------------------------------------------------------ ranking

#define DOCMAX 96

static float token_match(const char *tok, bool open, char doc[][EM_TOK_MAX], int nd) {
    int dist = em_fuzzy_distance(tok);
    int tl = (int)strlen(tok);
    float best = 0;
    for (int i = 0; i < nd; i++) {
        const char *d = doc[i];
        if (strcmp(d, tok) == 0) return 1.0f;
        int dl = (int)strlen(d);
        if (open && tl >= 1 && strncmp(d, tok, tl) == 0) {
            if (best < 0.97f) best = 0.97f;
            continue;
        }
        if (dist > 0 && abs(dl - tl) <= dist) {
            int e = em_levenshtein(tok, d, dist);
            if (e <= dist) {
                float v = (e == 1 && tl >= 7) ? 0.88f : 0.8f;
                if (v > best) best = v;
            }
        }
        if (open && tl >= 5 && dl > tl) {
            char pre[EM_TOK_MAX];
            memcpy(pre, d, tl);
            pre[tl] = 0;
            if (em_levenshtein(tok, pre, 1) <= 1 && best < 0.7f) best = 0.7f;
        }
    }
    if (best < 0.9f) {
        const char *const *syn = em_category_synonyms(tok);
        for (; syn && *syn; syn++) {
            char words[64];
            snprintf(words, sizeof words, "%s", *syn);
            bool all = true;
            char *save = NULL;
            for (char *w = strtok_r(words, " ", &save); w; w = strtok_r(NULL, " ", &save)) {
                bool found = false;
                for (int i = 0; i < nd; i++)
                    if (strcmp(doc[i], w) == 0) found = true;
                if (!found) all = false;
            }
            if (all) best = best > 0.9f ? best : 0.9f;
        }
    }
    return best;
}

static float kind_weight(int k) {
    switch (k) {
        case EM_K_STATE: return 1.4f;
        case EM_K_CITY: case EM_K_TOWN: return 1.25f;
        case EM_K_VILLAGE: return 1.15f;
        case EM_K_COUNTY: return 1.05f;
        case EM_K_ZIP: return 1.1f;
        case EM_K_PLACE: case EM_K_ADDRESS: return 1.0f;
        case EM_K_STREET: return 0.85f;
        case EM_K_NEIGHBORHOOD: return 0.95f;
        default: return 0.9f;
    }
}

static bool is_area(int k) {
    return k == EM_K_STATE || k == EM_K_CITY || k == EM_K_TOWN || k == EM_K_VILLAGE || k == EM_K_COUNTY ||
           k == EM_K_ZIP || k == EM_K_NEIGHBORHOOD;
}

static int cat_tokens(const char *category, char out[][EM_TOK_MAX], int max) {
    char tmp[96], norm[256];
    snprintf(tmp, sizeof tmp, "%s", category);
    for (char *c = tmp; *c; c++)
        if (*c == '_' || *c == '-') *c = ' ';
    em_normalize(tmp, norm, sizeof norm);
    return em_split(norm, out, max);
}

static const char *GENERIC[] = {"and", "of", "the", "shop", "store", "service", "services", "center", "other", NULL};
static bool is_generic(const char *t) {
    for (int i = 0; GENERIC[i]; i++)
        if (strcmp(GENERIC[i], t) == 0) return true;
    return false;
}

static bool matches_cat(const pq_t *pq, const xhit_t *x) {
    char ct[12][EM_TOK_MAX];
    int n = cat_tokens(x->h.category, ct, 12);
    if (!n) return false;
    for (int k = 0; k < pq->nm; k++)
        if (token_match(pq->tok[pq->meaningful[k]], false, ct, n) < 0.8f) return false;
    return true;
}

static bool is_dir(const char *t) {
    static const char *D[] = {"north", "south", "east", "west", "northeast", "northwest", "southeast", "southwest", NULL};
    for (int i = 0; D[i]; i++)
        if (strcmp(D[i], t) == 0) return true;
    return false;
}

// Town of a result, as reflectmaps reads it from the label.
static void town_of(const xhit_t *x, char *out, int len) {
    out[0] = 0;
    const char *lab = x->h.label;
    if (x->h.kind == EM_K_ADDRESS || x->h.kind == EM_K_STREET) {
        const char *c = strstr(lab, ", ");
        int n = c ? (int)(c - lab) : (int)strlen(lab);
        if (n > len - 1) n = len - 1;
        memcpy(out, lab, n);
        out[n] = 0;
        return;
    }
    // second part from the end
    const char *parts[16];
    int np = 0;
    parts[np++] = lab;
    for (const char *c = lab; *c && np < 16; c++)
        if (c[0] == ',' && c[1] == ' ') parts[np++] = c + 2;
    if (np < 2) return;
    const char *s = parts[np - 2];
    const char *e = strstr(s, ", ");
    int n = e ? (int)(e - s) : (int)strlen(s);
    if (n > len - 1) n = len - 1;
    memcpy(out, s, n);
    out[n] = 0;
}

static void rerank(xhit_t *hits, int n, const pq_t *pq, const em_query_opts_t *o) {
    int last = pq->n - 1;
    int ncat = 0;
    bool *mc = calloc(n ? n : 1, sizeof(bool));
    for (int i = 0; i < n; i++) {
        mc[i] = matches_cat(pq, &hits[i]);
        ncat += mc[i];
    }
    bool category_query = !pq->house_number[0] && ncat >= 3;
    // family of category words shared by the matching places
    char family[64][EM_TOK_MAX];
    int nfam = 0;
    if (category_query) {
        for (int i = 0; i < n && nfam < 64; i++) {
            if (!mc[i]) continue;
            char ct[12][EM_TOK_MAX];
            int c = cat_tokens(hits[i].h.category, ct, 12);
            for (int j = 0; j < c && nfam < 64; j++) {
                if (is_generic(ct[j])) continue;
                bool inq = false;
                for (int k = 0; k < pq->n; k++)
                    if (strcmp(pq->tok[k], ct[j]) == 0) inq = true;
                bool dup = false;
                for (int k = 0; k < nfam; k++)
                    if (strcmp(family[k], ct[j]) == 0) dup = true;
                if (!inq && !dup) strcpy(family[nfam++], ct[j]);
            }
        }
    }
    static char doc[DOCMAX][EM_TOK_MAX];
    static char namet[32][EM_TOK_MAX];
    char qt[MAXQ][EM_TOK_MAX];
    for (int k = 0; k < pq->nm; k++) strcpy(qt[k], pq->tok[pq->meaningful[k]]);
    for (int i = 0; i < n; i++) {
        xhit_t *h = &hits[i];
        int nd = em_split(h->norm, doc, DOCMAX);
        char name_norm[256];
        em_normalize(h->h.name, name_norm, sizeof name_norm);
        int nn = em_split(name_norm, namet, 32);
        float cov = 0, name_cov = 0;
        for (int k = 0; k < pq->nm; k++) {
            int qi = pq->meaningful[k];
            bool open = qi == last && !pq->ends_with_space;
            cov += token_match(pq->tok[qi], open, doc, nd);
            name_cov += token_match(pq->tok[qi], open, namet, nn);
        }
        cov /= pq->nm;
        name_cov /= pq->nm;
        // completeness
        float comp = 0;
        int nmean = 0;
        for (int j = 0; j < nn; j++) {
            if (em_is_stop_word(namet[j])) continue;
            nmean++;
            float m = token_match(namet[j], false, qt, pq->nm);
            if (!pq->ends_with_space && pq->n > 0 && strncmp(namet[j], pq->tok[last], strlen(pq->tok[last])) == 0 &&
                m < 0.97f)
                m = 0.97f;
            comp += m;
        }
        comp = nmean ? comp / nmean : 0;
        float cov4 = cov * cov * cov * cov;
        float text = cov4 * (0.55f + 0.45f * name_cov) + 0.35f * comp * cov;
        if (strcmp(name_norm, pq->joined) == 0) text += 0.6f;
        else if (strncmp(name_norm, pq->joined, strlen(pq->joined)) == 0) text += 0.25f;

        float num_factor = 1.0f;
        if (pq->house_number[0]) {
            switch (h->h.kind) {
                case EM_K_ADDRESS:
                    if (strcmp(h->h.number, pq->house_number) == 0) {
                        num_factor = 1.0f + 1.2f * cov4;
                        if (h->h.approximate) num_factor *= 0.85f;
                    } else num_factor = 0.35f;
                    break;
                case EM_K_STREET:
                    num_factor = 0.9f;
                    h->h.approximate = true;
                    break;
                case EM_K_PLACE: num_factor = 0.8f; break;
                default: num_factor = 0.6f;
            }
        }
        bool matches_category = mc[i];
        bool category_intent = !is_area(h->h.kind) && (matches_category || (name_cov < 0.5f && cov >= 0.75f));
        bool related = false;
        if (nfam) {
            char ct[12][EM_TOK_MAX];
            int c = cat_tokens(h->h.category, ct, 12);
            for (int j = 0; j < c && !related; j++) {
                if (is_generic(ct[j])) continue;
                for (int k = 0; k < nfam; k++)
                    if (strcmp(family[k], ct[j]) == 0) related = true;
            }
        }
        bool off_category = category_query && !matches_category && !related && strcmp(name_norm, pq->joined) != 0;
        if (category_query && matches_category) text = cov4 + 0.35f * cov;
        float dist_factor = 1.0f;
        if (o && o->has_near) {
            double d = em_haversine_m(o->near_lat, o->near_lon, h->h.lat, h->h.lon) / 1000.0;
            h->h.distance_km = (float)d;
            float scale = category_intent ? 4.0f
                          : is_area(h->h.kind) ? 400.0f
                          : (h->h.kind == EM_K_ADDRESS || h->h.kind == EM_K_STREET) ? 60.0f
                                                                                    : 40.0f;
            char town[96], tnorm[128];
            town_of(h, town, sizeof town);
            em_normalize(town, tnorm, sizeof tnorm);
            char tt[8][EM_TOK_MAX];
            int ntt = em_split(tnorm, tt, 8);
            bool names_town = ntt > 0 && pq->nm > ntt;
            for (int j = 0; j < ntt && names_town; j++) {
                bool f = false;
                for (int k = 0; k < pq->n; k++)
                    if (strcmp(pq->tok[k], tt[j]) == 0) f = true;
                if (!f) names_town = false;
            }
            if (!category_intent && (names_town || (cov >= 0.97f && pq->nm >= 2 && h->h.kind == EM_K_PLACE))) scale *= 8;
            dist_factor = 1.0f / powf(1.0f + (float)d / scale, 0.8f);
        }
        if (h->h.kind == EM_K_ADDRESS || h->h.kind == EM_K_STREET) {
            bool qdir = false, ddir = false, match = false;
            for (int k = 0; k < pq->n; k++)
                if (is_dir(pq->tok[k])) qdir = true;
            if (qdir) {
                for (int j = 0; j < nn; j++) {
                    if (!is_dir(namet[j])) continue;
                    ddir = true;
                    for (int k = 0; k < pq->n; k++)
                        if (strcmp(pq->tok[k], namet[j]) == 0) match = true;
                }
                if (ddir && !match) num_factor *= 0.5f;
            }
        }
        float imp = is_area(h->h.kind) ? 0.3f + 1.2f * h->imp * h->imp : 0.6f + 0.6f * h->imp;
        float score = text * num_factor * dist_factor * kind_weight(h->h.kind) * imp;
        if (off_category) score *= 0.4f;
        if (h->h.kind == EM_K_PLACE && !isdigit((unsigned char)h->h.label[0])) score *= 0.8f;
        if (cov < 0.6f) score = 0;
        h->h.score = score;
        h->h.complete = cov >= 0.97f;
    }
    free(mc);
}

static int cmp_score(const void *a, const void *b) {
    const xhit_t *x = a, *y = b;
    return x->h.score < y->h.score ? 1 : x->h.score > y->h.score ? -1 : 0;
}

// ------------------------------------------------------------------ top-k helpers

typedef struct {
    float s;
    int16_t pack;
    uint32_t rec;
} top_t;

// Keeps the k best in a min-heap.
static void top_push(top_t *h, int *n, int k, top_t v) {
    if (*n < k) {
        int i = (*n)++;
        while (i > 0) {
            int p = (i - 1) / 2;
            if (h[p].s <= v.s) break;
            h[i] = h[p];
            i = p;
        }
        h[i] = v;
        return;
    }
    if (v.s <= h[0].s) return;
    int i = 0;
    for (;;) {
        int c = 2 * i + 1;
        if (c >= *n) break;
        if (c + 1 < *n && h[c + 1].s < h[c].s) c++;
        if (h[c].s >= v.s) break;
        h[i] = h[c];
        i = c;
    }
    h[i] = v;
}

// ------------------------------------------------------------------ search

static void add_hit(xhit_t **arr, int *n, int *cap, const xhit_t *x) {
    if (*n == *cap) {
        *cap = *cap ? *cap * 2 : 64;
        *arr = realloc(*arr, sizeof(xhit_t) * *cap);
    }
    (*arr)[(*n)++] = *x;
}

static void address_hit(const xhit_t *st, const char *num, double lat, double lon, bool approx, xhit_t *out) {
    *out = *st;
    out->addr_raw = NULL;
    out->n_addr = 0;
    out->h.kind = EM_K_ADDRESS;
    snprintf(out->h.name, sizeof out->h.name, "%.15s %.78s", num, st->h.name);
    snprintf(out->h.number, sizeof out->h.number, "%s", num);
    out->h.lat = lat;
    out->h.lon = lon;
    out->h.approximate = approx;
    char nn[32];
    em_normalize(num, nn, sizeof nn);
    snprintf(out->norm, sizeof out->norm, "%.31s %.470s", nn, st->norm);
}

int em_search(em_search_pack_t **packs, int npacks, const char *query, const em_query_opts_t *opts, em_hit_t *out, int max) {
    int limit = opts && opts->limit > 0 ? opts->limit : 10;
    if (limit > max) limit = max;
    if (limit <= 0) return 0;
    double clat, clon;
    if (parse_coordinates(query, &clat, &clon)) {
        memset(&out[0], 0, sizeof out[0]);
        out[0].kind = EM_K_COORDS;
        snprintf(out[0].name, sizeof out[0].name, "%.5f, %.5f", clat, clon);
        snprintf(out[0].label, sizeof out[0].label, "Coordinates");
        out[0].lat = clat;
        out[0].lon = clon;
        out[0].score = 1;
        out[0].complete = true;
        out[0].pack = -1;
        return 1;
    }
    pq_t pq;
    parse_query(query, &pq);
    if (pq.n == 0) return 0;

    top_t wide[WIDE], close[CLOSE], streets[STREETS], areas[AREAS], full[FULL];
    int nw = 0, nc = 0, ns = 0, nar = 0, nfu = 0;
    int nwords = pq.nm < MAXW ? pq.nm : MAXW;
    for (int pi = 0; pi < npacks; pi++) {
        em_search_pack_t *p = packs[pi];
        if (!p) continue;
        cset_t s;
        cset_init(&s);
        gather(p, &pq, &s);
        double la0 = p->bbox[0] * 1e-7, lo0 = p->bbox[1] * 1e-7;
        double dla = (p->bbox[2] - p->bbox[0]) * 1e-7 / 65535.0, dlo = (p->bbox[3] - p->bbox[1]) * 1e-7 / 65535.0;
        for (uint32_t i = 0; i < s.n; i++) {
            cand_t *c = &s.c[i];
            float text = 0;
            for (int k = 0; k < MAXW; k++) text += c->w[k];
            float imp = c->imp / 255.0f;
            float base = text * (0.4f + imp);
            float d = 0;
            if (opts && opts->has_near) {
                double lat = la0 + c->qlat * dla, lon = lo0 + c->qlon * dlo;
                // fast equirectangular distance (km)
                double x = (lon - opts->near_lon) * cos(opts->near_lat * EM_DEG2RAD), y = lat - opts->near_lat;
                d = (float)(sqrt(x * x + y * y) * 111.195);
            }
            top_push(wide, &nw, WIDE, (top_t){base / (1.0f + d / 300.0f), (int16_t)pi, c->rec});
            if (opts && opts->has_near) top_push(close, &nc, CLOSE, (top_t){base / (1.0f + d / 4.0f), (int16_t)pi, c->rec});
            if (c->kind == EM_K_STREET) top_push(streets, &ns, STREETS, (top_t){text / (1.0f + d / 60.0f), (int16_t)pi, c->rec});
            if (is_area(c->kind))
                top_push(areas, &nar, AREAS, (top_t){text * (0.3f + 1.2f * imp * imp) / (1.0f + d / 1500.0f), (int16_t)pi, c->rec});
            bool all_words = nwords > 0;
            for (int k = 0; k < nwords && all_words; k++)
                if (c->w[k] <= 0) all_words = false;
            if (all_words) top_push(full, &nfu, FULL, (top_t){base / (1.0f + d / 3000.0f), (int16_t)pi, c->rec});
        }
        cset_free(&s);
    }

    // Read the candidates.
    xhit_t *hits = NULL;
    int nh = 0, cap = 0;
    top_t all[WIDE + CLOSE + STREETS + AREAS + FULL];
    int na = 0;
    const top_t *lists[5] = {wide, close, streets, areas, full};
    int counts[5] = {nw, nc, ns, nar, nfu};
    for (int l = 0; l < 5; l++) {
        for (int i = 0; i < counts[l]; i++) {
            bool dup = false;
            for (int j = 0; j < na && !dup; j++)
                if (all[j].pack == lists[l][i].pack && all[j].rec == lists[l][i].rec) dup = true;
            if (!dup) all[na++] = lists[l][i];
        }
    }
    for (int i = 0; i < na; i++) {
        xhit_t x;
        if (!read_record(packs[all[i].pack], all[i].rec, &x)) continue;
        x.h.pack = all[i].pack;
        add_hit(&hits, &nh, &cap, &x);
    }
    // House numbers on matched streets: the exact address when listed.
    if (pq.house_number[0]) {
        int base = nh;
        for (int i = 0; i < base; i++) {
            if (hits[i].h.kind != EM_K_STREET || !hits[i].n_addr) continue;
            double la, lo;
            if (street_address(&hits[i], pq.house_number, &la, &lo) == 1) {
                xhit_t a;
                address_hit(&hits[i], pq.house_number, la, lo, false, &a);
                add_hit(&hits, &nh, &cap, &a);
            }
        }
        // ... otherwise estimated from neighbors, for the best streets.
        xhit_t *tmp = malloc(sizeof(xhit_t) * (nh ? nh : 1));
        memcpy(tmp, hits, sizeof(xhit_t) * nh);
        rerank(tmp, nh, &pq, opts);
        qsort(tmp, nh, sizeof(xhit_t), cmp_score);
        int done = 0;
        for (int i = 0; i < nh && done < 3; i++) {
            if (tmp[i].h.kind != EM_K_STREET || tmp[i].h.score <= 0) continue;
            done++;
            bool have_exact = false;
            for (int j = base; j < nh; j++)
                if (hits[j].h.id == tmp[i].h.id && hits[j].h.pack == tmp[i].h.pack) have_exact = true;
            if (have_exact) continue;
            double la, lo;
            if (street_address(&tmp[i], pq.house_number, &la, &lo) == 2) {
                xhit_t a;
                address_hit(&tmp[i], pq.house_number, la, lo, true, &a);
                add_hit(&hits, &nh, &cap, &a);
            }
        }
        free(tmp);
    }
    rerank(hits, nh, &pq, opts);
    qsort(hits, nh, sizeof(xhit_t), cmp_score);

    // Drop near-duplicates (one venue listed several times).
    int no = 0;
    for (int i = 0; i < nh && no < limit; i++) {
        xhit_t *h = &hits[i];
        if (h->h.score <= 0) break;
        char nh_norm[256];
        em_normalize(h->h.name, nh_norm, sizeof nh_norm);
        bool dup = false;
        for (int j = 0; j < no && !dup; j++) {
            char on[256];
            em_normalize(out[j].name, on, sizeof on);
            if (strcmp(on, nh_norm) != 0) {
                if (out[j].id == h->h.id && out[j].pack == h->h.pack && out[j].kind == h->h.kind) dup = true;
                continue;
            }
            double d = em_haversine_m(out[j].lat, out[j].lon, h->h.lat, h->h.lon) / 1000.0;
            bool place_like = h->h.kind != EM_K_ADDRESS && h->h.kind != EM_K_STREET;
            if ((d < 0.15 && strcasecmp(out[j].label, h->h.label) == 0) || (place_like && d < 0.6)) dup = true;
        }
        if (!dup) out[no++] = h->h;
    }
    for (int i = 0; i < nh; i++) free(hits[i].addr_raw);
    free(hits);
    return no;
}

const char *em_kind_label(uint8_t k) {
    switch (k) {
        case EM_K_PLACE: return "Place";
        case EM_K_STREET: return "Street";
        case EM_K_ADDRESS: return "Address";
        case EM_K_CITY: return "City";
        case EM_K_TOWN: return "Town";
        case EM_K_VILLAGE: return "Village";
        case EM_K_COUNTY: return "County";
        case EM_K_STATE: return "State";
        case EM_K_ZIP: return "ZIP code";
        case EM_K_NEIGHBORHOOD: return "Neighborhood";
        case EM_K_COORDS: return "Coordinates";
        default: return "";
    }
}

void em_category_title(const char *category, char *out, int len) {
    snprintf(out, len, "%s", category);
    for (char *c = out; *c; c++)
        if (*c == '_' || *c == '-') *c = ' ';
    if (out[0]) out[0] = (char)toupper((unsigned char)out[0]);
}
