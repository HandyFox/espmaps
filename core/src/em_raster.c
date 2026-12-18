#include "em_raster.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

struct em_raster {
    float *acc;  // (w + 2) per row
    int maxw, maxh, w, h, stride;
    int dx0, dy0, dx1, dy1;  // dirty box (inclusive rows, columns)
    bool any;
};

em_raster_t *em_raster_new(int maxw, int maxh) {
    em_raster_t *r = calloc(1, sizeof *r);
    if (!r) return NULL;
    r->maxw = maxw;
    r->maxh = maxh;
    r->acc = calloc((size_t)(maxw + 2) * maxh, sizeof(float));
    if (!r->acc) {
        free(r);
        return NULL;
    }
    return r;
}

void em_raster_free(em_raster_t *r) {
    if (!r) return;
    free(r->acc);
    free(r);
}

void em_raster_begin(em_raster_t *r, int w, int h) {
    r->w = w < r->maxw ? w : r->maxw;
    r->h = h < r->maxh ? h : r->maxh;
    r->stride = r->w + 2;
    r->dx0 = r->w;
    r->dy0 = r->h;
    r->dx1 = -1;
    r->dy1 = -1;
    r->any = false;
}

bool em_raster_empty(const em_raster_t *r) { return !r->any; }

// Signed-area accumulation of one edge (after font-rs).
static void line(em_raster_t *r, float x0, float y0, float x1, float y1) {
    if (fabsf(y0 - y1) < 1e-6f) return;
    float dir = 1.0f;
    if (y0 > y1) {
        float t = x0;
        x0 = x1;
        x1 = t;
        t = y0;
        y0 = y1;
        y1 = t;
        dir = -1.0f;
    }
    if (y1 <= 0 || y0 >= r->h) return;
    float dxdy = (x1 - x0) / (y1 - y0);
    // clip vertically
    if (y0 < 0) {
        x0 -= y0 * dxdy;
        y0 = 0;
    }
    if (y1 > r->h) {
        x1 -= (y1 - r->h) * dxdy;
        y1 = (float)r->h;
    }
    const float maxx = r->w - 0.001f;
    int ys = (int)y0, ye = (int)ceilf(y1);
    if (ye > r->h) ye = r->h;
    float x = x0;
    if (ys < r->dy0) r->dy0 = ys;
    if (ye - 1 > r->dy1) r->dy1 = ye - 1;
    r->any = true;
    for (int y = ys; y < ye; y++) {
        float *row = r->acc + (size_t)y * r->stride;
        float dy = fminf((float)(y + 1), y1) - fmaxf((float)y, y0);
        float xnext = x + dxdy * dy;
        float d = dy * dir;
        float xa = x < xnext ? x : xnext, xb = x < xnext ? xnext : x;
        // horizontal clamp keeps the winding, drops coverage outside
        if (xa < 0) xa = 0;
        if (xb < 0) xb = 0;
        if (xa > maxx) xa = maxx;
        if (xb > maxx) xb = maxx;
        float xm = 0.5f * (x + xnext);
        if (xm < 0) xm = 0;
        if (xm > maxx) xm = maxx;
        float x0f_ = floorf(xa);
        int x0i = (int)x0f_;
        float x1c = ceilf(xb);
        int x1i = (int)x1c;
        if (x0i < r->dx0) r->dx0 = x0i;
        if (x1i > r->dx1) r->dx1 = x1i;
        if (x1i <= x0i + 1) {
            float xmf = xm - x0f_;
            row[x0i] += d - d * xmf;
            row[x0i + 1] += d * xmf;
        } else {
            float s = 1.0f / (xb - xa);
            float x0f = xa - x0f_;
            float a0 = 0.5f * s * (1.0f - x0f) * (1.0f - x0f);
            float x1f = xb - x1c + 1.0f;
            float am = 0.5f * s * x1f * x1f;
            row[x0i] += d * a0;
            if (x1i == x0i + 2) {
                row[x0i + 1] += d * (1.0f - a0 - am);
            } else {
                float a1 = s * (1.5f - x0f);
                row[x0i + 1] += d * (a1 - a0);
                for (int xi = x0i + 2; xi < x1i - 1; xi++) row[xi] += d * s;
                float a2 = a1 + (float)(x1i - x0i - 3) * s;
                row[x1i - 1] += d * (1.0f - a2 - am);
            }
            row[x1i] += d * am;
        }
        x = xnext;
    }
}

void em_raster_poly(em_raster_t *r, const float *x, const float *y, int n) {
    if (n < 3) return;
    for (int i = 0; i < n; i++) {
        int j = i + 1 == n ? 0 : i + 1;
        line(r, x[i], y[i], x[j], y[j]);
    }
}

// Ring with positive orientation regardless of input order.
static void add_oriented(em_raster_t *r, const float *x, const float *y, int n) {
    float a = 0;
    for (int i = 0; i < n; i++) {
        int j = i + 1 == n ? 0 : i + 1;
        a += x[i] * y[j] - x[j] * y[i];
    }
    if (a >= 0) {
        em_raster_poly(r, x, y, n);
        return;
    }
    for (int i = 0; i < n; i++) {
        int k = n - 1 - i, l = k == 0 ? n - 1 : k - 1;
        line(r, x[k], y[k], x[l], y[l]);
    }
}

void em_raster_circle(em_raster_t *r, float cx, float cy, float rad) {
    int seg = rad < 2 ? 8 : rad < 6 ? 12 : rad < 20 ? 20 : 32;
    float xs[32], ys[32];
    for (int i = 0; i < seg; i++) {
        float a = (float)i * 6.2831853f / seg;
        xs[i] = cx + rad * cosf(a);
        ys[i] = cy + rad * sinf(a);
    }
    add_oriented(r, xs, ys, seg);
}

void em_raster_stroke(em_raster_t *r, const float *x, const float *y, int n, float width) {
    if (n < 2) return;
    float hw = width * 0.5f;
    if (hw < 0.35f) hw = 0.35f;
    // skip lines entirely off the area
    float minx = x[0], maxx = x[0], miny = y[0], maxy = y[0];
    for (int i = 1; i < n; i++) {
        if (x[i] < minx) minx = x[i];
        if (x[i] > maxx) maxx = x[i];
        if (y[i] < miny) miny = y[i];
        if (y[i] > maxy) maxy = y[i];
    }
    if (maxx < -hw || minx > r->w + hw || maxy < -hw || miny > r->h + hw) return;
    for (int i = 0; i + 1 < n; i++) {
        float dx = x[i + 1] - x[i], dy = y[i + 1] - y[i];
        float len = sqrtf(dx * dx + dy * dy);
        if (len < 1e-4f) continue;
        float nx = -dy / len * hw, ny = dx / len * hw;
        float qx[4] = {x[i] + nx, x[i + 1] + nx, x[i + 1] - nx, x[i] - nx};
        float qy[4] = {y[i] + ny, y[i + 1] + ny, y[i + 1] - ny, y[i] - ny};
        add_oriented(r, qx, qy, 4);
    }
    if (hw >= 0.9f) {
        for (int i = 0; i < n; i++) em_raster_circle(r, x[i], y[i], hw);
    }
}

void em_raster_fill(em_raster_t *r, em_canvas_t *c, int ox, int oy, uint16_t color, uint8_t alpha) {
    if (!r->any) return;
    int y0 = r->dy0 < 0 ? 0 : r->dy0, y1 = r->dy1 >= r->h ? r->h - 1 : r->dy1;
    int x0 = r->dx0 < 0 ? 0 : r->dx0, x1 = r->dx1 > r->w ? r->w : r->dx1;
    for (int y = y0; y <= y1; y++) {
        float *row = r->acc + (size_t)y * r->stride;
        int cy = y + oy;
        bool on = cy >= 0 && cy < c->h;
        uint16_t *dst = on ? c->px + (size_t)cy * c->stride : NULL;
        float sum = 0;
        for (int x = x0; x <= x1 + 1 && x < r->stride; x++) {
            sum += row[x];
            row[x] = 0;
            if (!on || x >= r->w) continue;
            float cov = fabsf(sum);
            if (cov < 0.004f) continue;
            if (cov > 1) cov = 1;
            int cx = x + ox;
            if (cx < 0 || cx >= c->w) continue;
            uint32_t a = (uint32_t)(cov * alpha + 0.5f);
            dst[cx] = em_blend565(dst[cx], color, a);
        }
    }
    r->any = false;
    r->dx0 = r->w;
    r->dy0 = r->h;
    r->dx1 = -1;
    r->dy1 = -1;
}

void em_canvas_fill(em_canvas_t *c, uint16_t color) {
    for (int y = 0; y < c->h; y++) {
        uint16_t *row = c->px + (size_t)y * c->stride;
        for (int x = 0; x < c->w; x++) row[x] = color;
    }
}

void em_canvas_rect(em_canvas_t *c, int x, int y, int w, int h, uint16_t color, uint8_t alpha) {
    int x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y;
    int x1 = x + w > c->w ? c->w : x + w, y1 = y + h > c->h ? c->h : y + h;
    for (int yy = y0; yy < y1; yy++) {
        uint16_t *row = c->px + (size_t)yy * c->stride;
        for (int xx = x0; xx < x1; xx++) row[xx] = alpha >= 255 ? color : em_blend565(row[xx], color, alpha);
    }
}

void em_canvas_mask(em_canvas_t *c, int x, int y, const uint8_t *mask, int mw, int mh, int mstride, uint16_t color,
                    uint8_t alpha) {
    for (int j = 0; j < mh; j++) {
        int cy = y + j;
        if (cy < 0 || cy >= c->h) continue;
        uint16_t *row = c->px + (size_t)cy * c->stride;
        const uint8_t *m = mask + (size_t)j * mstride;
        for (int i = 0; i < mw; i++) {
            int cx = x + i;
            if (cx < 0 || cx >= c->w || !m[i]) continue;
            row[cx] = em_blend565(row[cx], color, (uint32_t)m[i] * alpha / 255);
        }
    }
}

void em_dash(const float *x, const float *y, int n, float on, float off, em_dash_cb cb, void *ctx) {
    float bx[64], by[64];
    int bn = 0;
    float phase = 0;  // distance into current on/off period
    bool drawing = true;
    for (int i = 0; i + 1 < n; i++) {
        float sx = x[i], sy = y[i];
        float dx = x[i + 1] - sx, dy = y[i + 1] - sy;
        float len = sqrtf(dx * dx + dy * dy);
        float t = 0;
        while (t < len) {
            float limit = drawing ? on : off;
            float step = fminf(limit - phase, len - t);
            float px = sx + dx * (t / len), py = sy + dy * (t / len);
            if (drawing && bn == 0) {
                bx[0] = px;
                by[0] = py;
                bn = 1;
            }
            t += step;
            phase += step;
            float qx = sx + dx * (t / len), qy = sy + dy * (t / len);
            if (drawing && bn < 64) {
                bx[bn] = qx;
                by[bn] = qy;
                bn++;
            }
            if (phase >= limit - 1e-4f) {
                if (drawing && bn >= 2) cb(ctx, bx, by, bn);
                bn = 0;
                drawing = !drawing;
                phase = 0;
            }
        }
    }
    if (drawing && bn >= 2) cb(ctx, bx, by, bn);
}
