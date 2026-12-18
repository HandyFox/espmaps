#include "em_text.h"

#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "stb_truetype.h"
#pragma GCC diagnostic pop

typedef struct {
    bool ok;
    stbtt_fontinfo info;
    float ascent_unit, descent_unit;
} font_t;

static font_t g_fonts[EM_FONT_COUNT];

typedef struct glyph {
    uint32_t key_cp;
    uint16_t key_size;  // size * 4
    uint8_t key_font, key_halo;  // halo radius * 4
    int16_t w, h, xoff, yoff;     // bitmap box relative to the pen (baseline)
    float advance;
    uint8_t *mask;  // glyph coverage
    uint8_t *halo;  // dilated coverage (same box), or NULL
    struct glyph *next;
} glyph_t;

#define GHASH 2048
#define GMAX 6000
static glyph_t *g_table[GHASH];
static int g_count;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

bool em_font_add(int slot, const uint8_t *ttf, size_t len) {
    if (slot < 0 || slot >= EM_FONT_COUNT) return false;
    font_t *f = &g_fonts[slot];
    if (!stbtt_InitFont(&f->info, ttf, stbtt_GetFontOffsetForIndex(ttf, 0))) return false;
    int a, d, lg;
    stbtt_GetFontVMetrics(&f->info, &a, &d, &lg);
    f->ascent_unit = (float)a;
    f->descent_unit = (float)d;
    f->ok = true;
    (void)len;
    return true;
}

bool em_font_ready(int slot) { return slot >= 0 && slot < EM_FONT_COUNT && g_fonts[slot].ok; }

uint32_t em_utf8_next(const char **sp) {
    const unsigned char *s = (const unsigned char *)*sp;
    uint32_t cp;
    if (!*s) return 0;
    if (*s < 0x80) {
        cp = *s++;
    } else if ((*s & 0xE0) == 0xC0 && s[1]) {
        cp = ((s[0] & 0x1F) << 6) | (s[1] & 0x3F);
        s += 2;
    } else if ((*s & 0xF0) == 0xE0 && s[1] && s[2]) {
        cp = ((s[0] & 0x0F) << 12) | ((s[1] & 0x3F) << 6) | (s[2] & 0x3F);
        s += 3;
    } else if ((*s & 0xF8) == 0xF0 && s[1] && s[2] && s[3]) {
        cp = ((s[0] & 0x07) << 18) | ((s[1] & 0x3F) << 12) | ((s[2] & 0x3F) << 6) | (s[3] & 0x3F);
        s += 4;
    } else {
        cp = '?';
        s++;
    }
    *sp = (const char *)s;
    return cp;
}

static void make_halo(glyph_t *g, float r) {
    int ri = (int)ceilf(r);
    int W = g->w, H = g->h;
    // the glyph box was rendered with a margin of ri pixels for this
    g->halo = calloc((size_t)W * H, 1);
    if (!g->halo) return;
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            int best = 0;
            for (int dy = -ri; dy <= ri; dy++) {
                int yy = y + dy;
                if (yy < 0 || yy >= H) continue;
                for (int dx = -ri; dx <= ri; dx++) {
                    int xx = x + dx;
                    if (xx < 0 || xx >= W) continue;
                    float d = sqrtf((float)(dx * dx + dy * dy));
                    if (d > r + 0.5f) continue;
                    float w = d <= r - 0.5f ? 1.0f : (r + 0.5f - d);
                    int v = (int)(g->mask[yy * W + xx] * w);
                    if (v > best) best = v;
                }
            }
            g->halo[y * W + x] = (uint8_t)best;
        }
    }
}

// Cached glyph for (font, code point, size, halo radius). Never freed while running.
static const glyph_t *get_glyph(int font, uint32_t cp, float size, float halo_r) {
    font_t *f = &g_fonts[font];
    if (!f->ok) return NULL;
    uint16_t ks = (uint16_t)lroundf(size * 4);
    uint8_t kh = (uint8_t)lroundf(halo_r * 4);
    uint32_t h = (cp * 2654435761u ^ ks * 40503u ^ (uint32_t)font * 97u ^ kh * 31u) & (GHASH - 1);
    pthread_mutex_lock(&g_lock);
    for (glyph_t *g = g_table[h]; g; g = g->next) {
        if (g->key_cp == cp && g->key_size == ks && g->key_font == font && g->key_halo == kh) {
            pthread_mutex_unlock(&g_lock);
            return g;
        }
    }
    pthread_mutex_unlock(&g_lock);
    // render outside the lock
    float scale = stbtt_ScaleForPixelHeight(&f->info, size * 1.0f);
    int gi = stbtt_FindGlyphIndex(&f->info, (int)cp);
    if (gi == 0 && cp != ' ') gi = stbtt_FindGlyphIndex(&f->info, '?');
    int adv, lsb;
    stbtt_GetGlyphHMetrics(&f->info, gi, &adv, &lsb);
    int x0, y0, x1, y1;
    stbtt_GetGlyphBitmapBox(&f->info, gi, scale, scale, &x0, &y0, &x1, &y1);
    int m = halo_r > 0 ? (int)ceilf(halo_r) + 1 : 0;
    glyph_t *g = calloc(1, sizeof *g);
    if (!g) return NULL;
    g->key_cp = cp;
    g->key_size = ks;
    g->key_font = (uint8_t)font;
    g->key_halo = kh;
    g->advance = adv * scale;
    int bw = x1 - x0, bh = y1 - y0;
    if (bw > 0 && bh > 0) {
        g->w = (int16_t)(bw + 2 * m);
        g->h = (int16_t)(bh + 2 * m);
        g->xoff = (int16_t)(x0 - m);
        g->yoff = (int16_t)(y0 - m);
        g->mask = calloc((size_t)g->w * g->h, 1);
        if (g->mask) {
            stbtt_MakeGlyphBitmap(&f->info, g->mask + m * g->w + m, bw, bh, g->w, scale, scale, gi);
            if (halo_r > 0) make_halo(g, halo_r);
        }
    }
    pthread_mutex_lock(&g_lock);
    // another thread may have inserted it meanwhile; keep one copy
    for (glyph_t *o = g_table[h]; o; o = o->next) {
        if (o->key_cp == cp && o->key_size == ks && o->key_font == font && o->key_halo == kh) {
            pthread_mutex_unlock(&g_lock);
            free(g->mask);
            free(g->halo);
            free(g);
            return o;
        }
    }
    if (g_count < GMAX) {
        g->next = g_table[h];
        g_table[h] = g;
        g_count++;
        pthread_mutex_unlock(&g_lock);
        return g;
    }
    pthread_mutex_unlock(&g_lock);
    // cache full: leak-free fallback is to keep it anyway (rare)
    pthread_mutex_lock(&g_lock);
    g->next = g_table[h];
    g_table[h] = g;
    pthread_mutex_unlock(&g_lock);
    return g;
}

em_text_metrics_t em_text_measure(int font, float size, const char *s) {
    em_text_metrics_t m = {0};
    font_t *f = &g_fonts[font];
    if (!f->ok) return m;
    float scale = stbtt_ScaleForPixelHeight(&f->info, size);
    m.ascent = f->ascent_unit * scale;
    m.descent = -f->descent_unit * scale;
    const char *p = s;
    uint32_t cp;
    while ((cp = em_utf8_next(&p))) {
        int gi = stbtt_FindGlyphIndex(&f->info, (int)cp);
        int adv, lsb;
        stbtt_GetGlyphHMetrics(&f->info, gi, &adv, &lsb);
        m.width += adv * scale;
    }
    return m;
}

void em_text_draw(em_canvas_t *c, int font, float size, float x, float y, const char *s, uint16_t color, uint16_t halo,
                  float halo_px) {
    if (!g_fonts[font].ok) return;
    for (int pass = halo_px > 0 ? 0 : 1; pass < 2; pass++) {
        float pen = x;
        const char *p = s;
        uint32_t cp;
        while ((cp = em_utf8_next(&p))) {
            const glyph_t *g = get_glyph(font, cp, size, halo_px);
            if (!g) continue;
            const uint8_t *mk = pass == 0 ? g->halo : g->mask;
            if (mk)
                em_canvas_mask(c, (int)lroundf(pen) + g->xoff, (int)lroundf(y) + g->yoff, mk, g->w, g->h, g->w,
                               pass == 0 ? halo : color, 255);
            pen += g->advance;
        }
    }
}

// Blends a glyph mask rotated by `a` (cos, sin) with its pen origin at (ox, oy).
static void draw_rot_mask(em_canvas_t *c, const glyph_t *g, const uint8_t *mk, float ox, float oy, float ca, float sa,
                          uint16_t color) {
    // corners of the glyph box in screen space -> bounding box
    float bx[4] = {g->xoff, g->xoff + g->w, g->xoff, g->xoff + g->w};
    float by[4] = {g->yoff, g->yoff, g->yoff + g->h, g->yoff + g->h};
    float minx = 1e9f, maxx = -1e9f, miny = 1e9f, maxy = -1e9f;
    for (int i = 0; i < 4; i++) {
        float sx = ox + bx[i] * ca - by[i] * sa, sy = oy + bx[i] * sa + by[i] * ca;
        minx = fminf(minx, sx);
        maxx = fmaxf(maxx, sx);
        miny = fminf(miny, sy);
        maxy = fmaxf(maxy, sy);
    }
    int x0 = (int)floorf(minx), x1 = (int)ceilf(maxx), y0 = (int)floorf(miny), y1 = (int)ceilf(maxy);
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > c->w - 1) x1 = c->w - 1;
    if (y1 > c->h - 1) y1 = c->h - 1;
    for (int y = y0; y <= y1; y++) {
        uint16_t *row = c->px + (size_t)y * c->stride;
        for (int x = x0; x <= x1; x++) {
            float dx = x + 0.5f - ox, dy = y + 0.5f - oy;
            // inverse rotation into glyph space
            float gx = dx * ca + dy * sa - g->xoff - 0.5f, gy = -dx * sa + dy * ca - g->yoff - 0.5f;
            if (gx < -1 || gy < -1 || gx >= g->w || gy >= g->h) continue;
            int ix = (int)floorf(gx), iy = (int)floorf(gy);
            float fx = gx - ix, fy = gy - iy;
            float v = 0;
            for (int k = 0; k < 4; k++) {
                int xx = ix + (k & 1), yy = iy + (k >> 1);
                if (xx < 0 || yy < 0 || xx >= g->w || yy >= g->h) continue;
                float w = ((k & 1) ? fx : 1 - fx) * ((k >> 1) ? fy : 1 - fy);
                v += mk[yy * g->w + xx] * w;
            }
            if (v >= 4) row[x] = em_blend565(row[x], color, (uint32_t)v);
        }
    }
}

void em_text_draw_rotated(em_canvas_t *c, int font, float size, float cx, float cy, float angle, const char *s,
                          uint16_t color, uint16_t halo, float halo_px) {
    if (!g_fonts[font].ok) return;
    em_text_metrics_t m = em_text_measure(font, size, s);
    float ca = cosf(angle), sa = sinf(angle);
    // pen start: left of center by half width, baseline below center
    float lx = -m.width / 2, ly = (m.ascent - m.descent) / 2 - 0.5f;
    for (int pass = halo_px > 0 ? 0 : 1; pass < 2; pass++) {
        float pen = lx;
        const char *p = s;
        uint32_t cp;
        while ((cp = em_utf8_next(&p))) {
            const glyph_t *g = get_glyph(font, cp, size, halo_px);
            if (!g) continue;
            const uint8_t *mk = pass == 0 ? g->halo : g->mask;
            if (mk) {
                float ox = cx + pen * ca - ly * sa, oy = cy + pen * sa + ly * ca;
                draw_rot_mask(c, g, mk, ox, oy, ca, sa, pass == 0 ? halo : color);
            }
            pen += g->advance;
        }
    }
}

// Point and direction at arc length d along a polyline.
static bool path_at(const float *px, const float *py, int n, float d, float *x, float *y, float *ang) {
    float acc = 0;
    for (int i = 0; i + 1 < n; i++) {
        float dx = px[i + 1] - px[i], dy = py[i + 1] - py[i];
        float l = sqrtf(dx * dx + dy * dy);
        if (acc + l >= d || i + 2 == n) {
            float t = l > 0 ? (d - acc) / l : 0;
            if (t < 0) t = 0;
            if (t > 1) t = 1;
            *x = px[i] + dx * t;
            *y = py[i] + dy * t;
            *ang = atan2f(dy, dx);
            return true;
        }
        acc += l;
    }
    return false;
}

bool em_text_along(em_canvas_t *c, int font, float size, const float *px, const float *py, int n, float center,
                   const char *s, uint16_t color, uint16_t halo, float halo_px) {
    if (!g_fonts[font].ok || n < 2) return false;
    em_text_metrics_t m = em_text_measure(font, size, s);
    float total = 0;
    for (int i = 0; i + 1 < n; i++) total += hypotf(px[i + 1] - px[i], py[i + 1] - py[i]);
    if (total < m.width + 4) return false;
    float start = center - m.width / 2;
    if (start < 0) start = 0;
    if (start + m.width > total) start = total - m.width;
    // read left to right: flip the path if it runs right-to-left here
    float x0, y0, a0, x1, y1, a1;
    path_at(px, py, n, start, &x0, &y0, &a0);
    path_at(px, py, n, start + m.width, &x1, &y1, &a1);
    bool flip = x1 < x0;
    float rx[64], ry[64];
    const float *qx = px, *qy = py;
    if (flip) {
        int k = n < 64 ? n : 64;
        for (int i = 0; i < k; i++) {
            rx[i] = px[n - 1 - i];
            ry[i] = py[n - 1 - i];
        }
        qx = rx;
        qy = ry;
        n = k;
        start = total - start - m.width;
    }
    // reject sharp bends under the text
    float prev = 0;
    for (float d = start; d <= start + m.width; d += size * 0.5f) {
        float x, y, a;
        path_at(qx, qy, n, d, &x, &y, &a);
        if (d > start) {
            float diff = fabsf(remainderf(a - prev, 6.2831853f));
            if (diff > 0.6f) return false;
        }
        prev = a;
    }
    float baseline_shift = (m.ascent - m.descent) / 2 - 0.5f;
    for (int pass = halo_px > 0 ? 0 : 1; pass < 2; pass++) {
        float pen = start;
        const char *p = s;
        uint32_t cp;
        while ((cp = em_utf8_next(&p))) {
            const glyph_t *g = get_glyph(font, cp, size, halo_px);
            if (!g) continue;
            float x, y, a;
            path_at(qx, qy, n, pen + g->advance / 2, &x, &y, &a);
            float ca = cosf(a), sa = sinf(a);
            // glyph pen origin: back half an advance along the path, baseline offset across it
            float ox = x - ca * g->advance / 2 - sa * baseline_shift;
            float oy = y - sa * g->advance / 2 + ca * baseline_shift;
            const uint8_t *mk = pass == 0 ? g->halo : g->mask;
            if (mk) draw_rot_mask(c, g, mk, ox, oy, ca, sa, pass == 0 ? halo : color);
            pen += g->advance;
        }
    }
    return true;
}
