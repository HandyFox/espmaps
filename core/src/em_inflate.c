// Small DEFLATE decoder (RFC 1951) with gzip and zlib wrappers.
// Table-driven for codes up to 9 bits, canonical decode for longer ones.
#include "em_inflate.h"

#include <stdlib.h>
#include <string.h>

#define FAST 9
#define MAXBITS 15

typedef struct {
    uint16_t count[MAXBITS + 1];
    uint16_t symbol[320];
    uint16_t fast[1 << FAST];  // (symbol << 4) | length, 0 = not in table
} huff_t;

typedef struct {
    const uint8_t *in;
    size_t inlen, pos;
    uint32_t bitbuf;
    int bitcnt;
    uint8_t *out;
    size_t outlen, outcap, outmax;
    int err;
} st_t;

static inline void refill(st_t *s) {
    while (s->bitcnt <= 24) {
        uint32_t b = s->pos < s->inlen ? s->in[s->pos] : 0;
        if (s->pos < s->inlen + 4) s->pos++;
        else {
            s->err = 1;
            return;
        }
        s->bitbuf |= b << s->bitcnt;
        s->bitcnt += 8;
    }
}

static inline uint32_t getbits(st_t *s, int need) {
    if (need == 0) return 0;
    if (s->bitcnt < need) refill(s);
    uint32_t v = s->bitbuf & ((1u << need) - 1);
    s->bitbuf >>= need;
    s->bitcnt -= need;
    return v;
}

static int build(huff_t *h, const uint8_t *lens, int n) {
    memset(h->count, 0, sizeof h->count);
    memset(h->fast, 0, sizeof h->fast);
    for (int i = 0; i < n; i++) h->count[lens[i]]++;
    if (h->count[0] == n) return 0;
    int left = 1;
    for (int l = 1; l <= MAXBITS; l++) {
        left <<= 1;
        left -= h->count[l];
        if (left < 0) return -1;
    }
    uint16_t offs[MAXBITS + 2];
    offs[1] = 0;
    for (int l = 1; l < MAXBITS; l++) offs[l + 1] = offs[l] + h->count[l];
    for (int i = 0; i < n; i++)
        if (lens[i]) h->symbol[offs[lens[i]]++] = (uint16_t)i;
    // fast table: canonical codes, bit-reversed
    int code = 0, k = 0;
    for (int l = 1; l <= FAST; l++) {
        for (int j = 0; j < h->count[l]; j++, k++) {
            int c = code + j;
            int r = 0;
            for (int b = 0; b < l; b++) r |= ((c >> b) & 1) << (l - 1 - b);
            for (int fill = r; fill < (1 << FAST); fill += 1 << l) h->fast[fill] = (uint16_t)((h->symbol[k] << 4) | l);
        }
        code = (code + h->count[l]) << 1;
    }
    return left;
}

static int decode(st_t *s, const huff_t *h) {
    if (s->bitcnt < MAXBITS) refill(s);
    uint16_t e = h->fast[s->bitbuf & ((1 << FAST) - 1)];
    if (e) {
        int l = e & 15;
        s->bitbuf >>= l;
        s->bitcnt -= l;
        return e >> 4;
    }
    // canonical decode, bit by bit
    int code = 0, first = 0, index = 0;
    for (int l = 1; l <= MAXBITS; l++) {
        code |= (int)getbits(s, 1);
        int count = h->count[l];
        if (code - count < first) return h->symbol[index + (code - first)];
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    s->err = 1;
    return -1;
}

static int ensure(st_t *s, size_t extra) {
    if (s->outlen + extra <= s->outcap) return 0;
    size_t nc = s->outcap ? s->outcap : 4096;
    while (nc < s->outlen + extra) nc *= 2;
    if (s->outmax && nc > s->outmax) {
        if (s->outlen + extra > s->outmax) return -1;
        nc = s->outmax;
    }
    uint8_t *n = realloc(s->out, nc);
    if (!n) return -1;
    s->out = n;
    s->outcap = nc;
    return 0;
}

static const uint16_t LBASE[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
                                   35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
static const uint8_t LEXT[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const uint16_t DBASE[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129,
                                   193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
static const uint8_t DEXT[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

static int codes(st_t *s, const huff_t *lc, const huff_t *dc) {
    for (;;) {
        int sym = decode(s, lc);
        if (sym < 0 || s->err) return -1;
        if (sym < 256) {
            if (ensure(s, 1)) return -1;
            s->out[s->outlen++] = (uint8_t)sym;
        } else if (sym == 256) {
            return 0;
        } else {
            sym -= 257;
            if (sym >= 29) return -1;
            int len = LBASE[sym] + (int)getbits(s, LEXT[sym]);
            int ds = decode(s, dc);
            if (ds < 0 || ds >= 30) return -1;
            size_t dist = DBASE[ds] + getbits(s, DEXT[ds]);
            if (dist > s->outlen) return -1;
            if (ensure(s, len)) return -1;
            uint8_t *o = s->out + s->outlen;
            const uint8_t *src = o - dist;
            if (dist >= (size_t)len) memcpy(o, src, len);
            else
                for (int i = 0; i < len; i++) o[i] = src[i];
            s->outlen += len;
        }
    }
}

static int fixed(st_t *s) {
    static huff_t lc, dc;
    static int built;
    if (!built) {
        uint8_t l[288];
        int i = 0;
        for (; i < 144; i++) l[i] = 8;
        for (; i < 256; i++) l[i] = 9;
        for (; i < 280; i++) l[i] = 7;
        for (; i < 288; i++) l[i] = 8;
        build(&lc, l, 288);
        for (i = 0; i < 30; i++) l[i] = 5;
        build(&dc, l, 30);
        built = 1;
    }
    return codes(s, &lc, &dc);
}

static int dynamic(st_t *s) {
    static const uint8_t order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    int nlen = (int)getbits(s, 5) + 257, ndist = (int)getbits(s, 5) + 1, ncode = (int)getbits(s, 4) + 4;
    if (nlen > 286 || ndist > 30) return -1;
    uint8_t lens[320];
    memset(lens, 0, sizeof lens);
    for (int i = 0; i < ncode; i++) lens[order[i]] = (uint8_t)getbits(s, 3);
    huff_t *hc = malloc(sizeof(huff_t) * 3);
    if (!hc) return -1;
    huff_t *lc = hc + 1, *dc = hc + 2;
    int ret = -1;
    if (build(hc, lens, 19) != 0) goto done;
    int idx = 0;
    while (idx < nlen + ndist) {
        int sym = decode(s, hc);
        if (sym < 0) goto done;
        if (sym < 16) {
            lens[idx++] = (uint8_t)sym;
        } else {
            int len = 0, rep;
            if (sym == 16) {
                if (idx == 0) goto done;
                len = lens[idx - 1];
                rep = 3 + (int)getbits(s, 2);
            } else if (sym == 17) rep = 3 + (int)getbits(s, 3);
            else rep = 11 + (int)getbits(s, 7);
            if (idx + rep > nlen + ndist) goto done;
            while (rep--) lens[idx++] = (uint8_t)len;
        }
    }
    if (lens[256] == 0) goto done;
    int e = build(lc, lens, nlen);
    if (e < 0 || (e > 0 && nlen - lc->count[0] != 1)) goto done;
    e = build(dc, lens + nlen, ndist);
    if (e < 0 || (e > 0 && ndist - dc->count[0] != 1)) goto done;
    ret = codes(s, lc, dc);
done:
    free(hc);
    return ret;
}

static int stored(st_t *s) {
    s->bitbuf = 0;
    // drop to byte boundary: unread whole bytes go back
    s->pos -= s->bitcnt / 8;
    s->bitcnt = 0;
    if (s->pos + 4 > s->inlen) return -1;
    unsigned len = s->in[s->pos] | (s->in[s->pos + 1] << 8);
    unsigned nlen = s->in[s->pos + 2] | (s->in[s->pos + 3] << 8);
    s->pos += 4;
    if (len != (~nlen & 0xffff) || s->pos + len > s->inlen) return -1;
    if (ensure(s, len)) return -1;
    memcpy(s->out + s->outlen, s->in + s->pos, len);
    s->outlen += len;
    s->pos += len;
    return 0;
}

static int inflate_raw(st_t *s) {
    int last;
    do {
        last = (int)getbits(s, 1);
        int type = (int)getbits(s, 2);
        int r = type == 0 ? stored(s) : type == 1 ? fixed(s) : type == 2 ? dynamic(s) : -1;
        if (r || s->err) return -1;
    } while (!last);
    return 0;
}

uint8_t *em_inflate(const uint8_t *src, size_t n, size_t *out_len, size_t hint, size_t max_out) {
    size_t start = 0;
    if (n >= 18 && src[0] == 0x1f && src[1] == 0x8b && src[2] == 8) {
        uint8_t flg = src[3];
        start = 10;
        if (flg & 4) {
            if (start + 2 > n) return NULL;
            start += 2 + (src[start] | (src[start + 1] << 8));
        }
        if (flg & 8)
            while (start < n && src[start++]) {
            }
        if (flg & 16)
            while (start < n && src[start++]) {
            }
        if (flg & 2) start += 2;
        if (start >= n) return NULL;
    } else if (n >= 2 && (src[0] & 0x0f) == 8 && ((src[0] << 8) | src[1]) % 31 == 0) {
        start = 2;
    }
    st_t s = {0};
    s.in = src + start;
    s.inlen = n - start;
    s.outmax = max_out;
    if (ensure(&s, hint ? hint : n * 4)) return NULL;
    if (inflate_raw(&s)) {
        free(s.out);
        return NULL;
    }
    *out_len = s.outlen;
    return s.out;
}
