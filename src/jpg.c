// SPDX-License-Identifier: AGPL-3.0-or-later
#include "jpg.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define MAX_SIDE 16384

typedef struct { int min[17], max[17], ptr[17]; uint8_t vals[256]; int set; } huff;
typedef struct { int id, h, v, tq, td, ta, pred; uint8_t *plane; int pw, ph; } comp;
typedef struct { const uint8_t *d; size_t n, pos; uint32_t acc; int cnt; } bits;

static const uint8_t ZIGZAG[64] = { 0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28,
                                    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63 };

/* A marker in the data ends the bits: zeros follow, and the marker stays for the caller. */
static int bit(bits *b) {
    if (!b->cnt) {
        uint8_t v = 0;
        if (b->pos < b->n) {
            v = b->d[b->pos];
            if (v == 0xff) {
                if (b->pos + 1 < b->n && b->d[b->pos + 1] == 0) b->pos += 2;
                else v = 0;
            } else b->pos++;
        }
        b->acc = v;
        b->cnt = 8;
    }
    return (int)(b->acc >> --b->cnt) & 1;
}

static int take(bits *b, int n) {
    int v = 0;
    while (n--) v = v << 1 | bit(b);
    return v;
}

static int symbol(bits *b, const huff *h) {
    int code = 0;
    for (int len = 1; len <= 16; len++) {
        code = code << 1 | bit(b);
        if (h->max[len] >= 0 && code <= h->max[len]) return h->vals[(h->ptr[len] + code - h->min[len]) & 255];
    }
    return -1;
}

static int extend(int v, int n) { return n && v < 1 << (n - 1) ? v - (1 << n) + 1 : v; }

/* The 64 coefficients of a block, in natural order, times their quantizers; 0 or -1. */
static int block(bits *b, comp *c, const huff *dc, const huff *ac, const uint16_t *q, int *out, int wanted) {
    int s = symbol(b, dc);
    if (s < 0 || s > 11) return -1;
    c->pred += extend(take(b, s), s);
    if (wanted) {
        memset(out, 0, 64 * sizeof *out);
        out[0] = c->pred * q[0];
    }
    for (int k = 1; k < 64;) {
        int rs = symbol(b, ac);
        if (rs < 0) return -1;
        int r = rs >> 4, n = rs & 15;
        if (!n) {
            if (r != 15) break;
            k += 16;
            continue;
        }
        k += r;
        if (k > 63) return -1;
        int v = extend(take(b, n), n);
        if (wanted) out[ZIGZAG[k]] = v * q[k];
        k++;
    }
    return 0;
}

static void idct(const int *in, uint8_t *out, int stride) {
    static float cs[8][8];
    static int made;
    if (!made) {
        for (int x = 0; x < 8; x++) for (int u = 0; u < 8; u++) cs[x][u] = (float)(cos((2 * x + 1) * u * M_PI / 16) * (u ? 0.5 : 0.35355339059327373));
        made = 1;
    }
    float t[64];
    for (int y = 0; y < 8; y++) for (int x = 0; x < 8; x++) {
        float s = 0;
        for (int u = 0; u < 8; u++) s += cs[x][u] * (float)in[y * 8 + u];
        t[y * 8 + x] = s;
    }
    for (int x = 0; x < 8; x++) for (int y = 0; y < 8; y++) {
        float s = 0;
        for (int v = 0; v < 8; v++) s += cs[y][v] * t[v * 8 + x];
        int p = (int)lrintf(s) + 128;
        out[y * stride + x] = (uint8_t)(p < 0 ? 0 : p > 255 ? 255 : p);
    }
}

static int be16(const uint8_t *p) { return p[0] << 8 | p[1]; }

static int decode(const uint8_t *d, size_t len, int rx, int ry, int rw, int rh, png_image *out, int *pw, int *ph) {
    uint16_t q[4][64];
    huff hd[4], ha[4];
    comp cs[3];
    int ncomp = 0, W = 0, H = 0, restart = 0, rc = -1;
    memset(q, 0, sizeof q);
    memset(hd, 0, sizeof hd);
    memset(ha, 0, sizeof ha);
    memset(cs, 0, sizeof cs);
    if (len < 4 || d[0] != 0xff || d[1] != 0xd8) return -1;
    size_t pos = 2;
    for (;;) {
        if (pos + 4 > len || d[pos] != 0xff) return -1;
        int m = d[pos + 1];
        if (m == 0xff) { pos++; continue; }
        size_t n = (size_t)be16(d + pos + 2);
        if (n < 2 || pos + 2 + n > len) return -1;
        const uint8_t *s = d + pos + 4, *end = d + pos + 2 + n;
        if (m == 0xdb) {
            while (s < end) {
                int wide = s[0] >> 4, id = s[0] & 15;
                if (id > 3 || s + 1 + (wide ? 128 : 64) > end) return -1;
                for (int i = 0; i < 64; i++) q[id][i] = (uint16_t)(wide ? be16(s + 1 + 2 * i) : s[1 + i]);
                s += 1 + (wide ? 128 : 64);
            }
        } else if (m == 0xc4) {
            while (s + 17 <= end) {
                int ac = s[0] >> 4, id = s[0] & 15, total = 0, code = 0;
                if (ac > 1 || id > 3) return -1;
                huff *h = ac ? &ha[id] : &hd[id];
                for (int l = 1; l <= 16; l++) {
                    int count = s[l];
                    h->ptr[l] = total;
                    h->min[l] = code;
                    h->max[l] = count ? code + count - 1 : -1;
                    code = (code + count) << 1;
                    total += count;
                }
                if (total > 256 || s + 17 + total > end) return -1;
                memcpy(h->vals, s + 17, (size_t)total);
                h->set = 1;
                s += 17 + total;
            }
        } else if (m == 0xc0 || m == 0xc1) {
            if (n < 8 || s[0] != 8) return -1;
            H = be16(s + 1);
            W = be16(s + 3);
            ncomp = s[5];
            if ((ncomp != 1 && ncomp != 3) || n < (size_t)(8 + 3 * ncomp) || W < 1 || H < 1 || W > MAX_SIDE || H > MAX_SIDE) return -1;
            for (int i = 0; i < ncomp; i++) {
                cs[i].id = s[6 + 3 * i];
                cs[i].h = s[7 + 3 * i] >> 4;
                cs[i].v = s[7 + 3 * i] & 15;
                cs[i].tq = s[8 + 3 * i];
                if (cs[i].h < 1 || cs[i].h > 2 || cs[i].v < 1 || cs[i].v > 2 || cs[i].tq > 3) return -1;
            }
        } else if (m == 0xdd) {
            if (n < 4) return -1;
            restart = be16(s);
        } else if (m == 0xda) {
            if (!ncomp || n < (size_t)(6 + 2 * ncomp) || s[0] != ncomp) return -1;
            for (int i = 0; i < ncomp; i++) {
                if (s[1 + 2 * i] != cs[i].id) return -1;
                cs[i].td = s[2 + 2 * i] >> 4;
                cs[i].ta = s[2 + 2 * i] & 15;
                if (cs[i].td > 3 || cs[i].ta > 3 || !hd[cs[i].td].set || !ha[cs[i].ta].set) return -1;
            }
            pos += 2 + n;
            break;
        } else if (m == 0xc2 || (m >= 0xc5 && m <= 0xcf && m != 0xc8 && m != 0xcc) || m == 0xd9) {
            return -1;      /* progressive, arithmetic, or no picture data */
        }
        pos += 2 + n;
    }
    if (pw) {
        *pw = W;
        *ph = H;
        return 0;
    }
    if (rx < 0 || ry < 0 || rw < 1 || rh < 1 || rx >= W || ry >= H) return -1;
    if (rw > W - rx) rw = W - rx;
    if (rh > H - ry) rh = H - ry;
    int hmax = 1, vmax = 1;
    for (int i = 0; i < ncomp; i++) {
        if (cs[i].h > hmax) hmax = cs[i].h;
        if (cs[i].v > vmax) vmax = cs[i].v;
    }
    if (ncomp == 1) cs[0].h = cs[0].v = hmax = vmax = 1;
    int mw = 8 * hmax, mh = 8 * vmax, mcux = (W + mw - 1) / mw, mcuy = (H + mh - 1) / mh;
    int mx0 = rx / mw, mx1 = (rx + rw - 1) / mw, my0 = ry / mh, my1 = (ry + rh - 1) / mh;
    for (int i = 0; i < ncomp; i++) {
        cs[i].pw = (mx1 - mx0 + 1) * cs[i].h * 8;
        cs[i].ph = (my1 - my0 + 1) * cs[i].v * 8;
        cs[i].plane = malloc((size_t)cs[i].pw * (size_t)cs[i].ph);
        if (!cs[i].plane) goto done;
    }
    bits b = { .d = d, .n = len, .pos = pos };
    int coef[64], count = 0;
    for (int my = 0; my < mcuy && my <= my1; my++) {
        for (int mx = 0; mx < mcux; mx++) {
            if (restart && count && count % restart == 0) {
                b.cnt = 0;
                if (b.pos + 1 < b.n && b.d[b.pos] == 0xff && (b.d[b.pos + 1] & 0xf8) == 0xd0) b.pos += 2;
                for (int i = 0; i < ncomp; i++) cs[i].pred = 0;
            }
            count++;
            int wanted = mx >= mx0 && mx <= mx1 && my >= my0;
            for (int i = 0; i < ncomp; i++) {
                comp *c = &cs[i];
                for (int v = 0; v < c->v; v++) for (int h = 0; h < c->h; h++) {
                    if (block(&b, c, &hd[c->td], &ha[c->ta], q[c->tq], coef, wanted)) goto done;
                    if (wanted) idct(coef, c->plane + (size_t)((my - my0) * c->v * 8 + v * 8) * c->pw + (mx - mx0) * c->h * 8 + h * 8, c->pw);
                }
            }
        }
    }
    uint32_t *px = malloc((size_t)rw * (size_t)rh * 4);
    if (!px) goto done;
    for (int y = 0; y < rh; y++) for (int x = 0; x < rw; x++) {
        /* the place in the planes: they start at the first block that the rectangle touches */
        int fx = rx + x - mx0 * mw, fy = ry + y - my0 * mh, v[3] = { 0, 128, 128 };
        for (int i = 0; i < ncomp; i++) v[i] = cs[i].plane[(size_t)(fy * cs[i].v / vmax) * cs[i].pw + fx * cs[i].h / hmax];
        int cb = v[1] - 128, cr = v[2] - 128;
        int r = v[0] + ((91881 * cr) >> 16), g = v[0] - ((22554 * cb + 46802 * cr) >> 16), bl = v[0] + ((116130 * cb) >> 16);
        r = r < 0 ? 0 : r > 255 ? 255 : r;
        g = g < 0 ? 0 : g > 255 ? 255 : g;
        bl = bl < 0 ? 0 : bl > 255 ? 255 : bl;
        px[(size_t)y * rw + x] = 0xff000000u | (uint32_t)r << 16 | (uint32_t)g << 8 | (uint32_t)bl;
    }
    out->w = rw;
    out->h = rh;
    out->px = px;
    rc = 0;
done:
    for (int i = 0; i < ncomp; i++) free(cs[i].plane);
    return rc;
}

int jpg_decode_rect(const uint8_t *data, size_t len, int x, int y, int w, int h, png_image *out) {
    memset(out, 0, sizeof *out);
    return decode(data, len, x, y, w, h, out, NULL, NULL);
}

int jpg_size(const uint8_t *data, size_t len, int *w, int *h) { return decode(data, len, 0, 0, 0, 0, NULL, w, h); }
