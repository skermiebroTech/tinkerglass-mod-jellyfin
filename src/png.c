// SPDX-License-Identifier: AGPL-3.0-or-later
#include "png.h"
#include <stdlib.h>
#include <string.h>

/* ---- inflate (RFC 1951) inside a zlib stream (RFC 1950): the firmware's zlib is not among the
 * libraries that a mod may load ---- */

typedef struct {
    const uint8_t *in;
    size_t in_len, in_pos;
    uint32_t bits;
    int nbits;
    uint8_t *out;
    size_t out_len, out_pos;
    int bad;
} inf;

typedef struct { uint16_t count[16], symbol[288]; } huff;

static uint32_t take(inf *s, int n) {
    while (s->nbits < n) {
        if (s->in_pos >= s->in_len) { s->bad = 1; return 0; }
        s->bits |= (uint32_t)s->in[s->in_pos++] << s->nbits;
        s->nbits += 8;
    }
    uint32_t v = s->bits & ((1u << n) - 1);
    s->bits >>= n;
    s->nbits -= n;
    return v;
}

static void huff_make(huff *h, const uint8_t *lengths, int n) {
    uint16_t offs[16];
    memset(h->count, 0, sizeof h->count);
    for (int i = 0; i < n; i++) h->count[lengths[i]]++;
    h->count[0] = 0;
    offs[1] = 0;
    for (int i = 1; i < 15; i++) offs[i + 1] = (uint16_t)(offs[i] + h->count[i]);
    for (int i = 0; i < n; i++) if (lengths[i]) h->symbol[offs[lengths[i]]++] = (uint16_t)i;
}

static int huff_read(inf *s, const huff *h) {
    int code = 0, first = 0, index = 0;
    for (int len = 1; len <= 15; len++) {
        code |= (int)take(s, 1);
        if (s->bad) return -1;
        int count = h->count[len];
        if (code - count < first) return h->symbol[index + (code - first)];
        index += count;
        first = (first + count) << 1;
        code <<= 1;
    }
    s->bad = 1;
    return -1;
}

static void inf_block(inf *s, const huff *lit, const huff *dist) {
    static const uint16_t len_base[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
    static const uint8_t len_extra[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
    static const uint16_t dist_base[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
    static const uint8_t dist_extra[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };
    while (!s->bad) {
        int sym = huff_read(s, lit);
        if (sym < 0) return;
        if (sym < 256) {
            if (s->out_pos >= s->out_len) { s->bad = 1; return; }
            s->out[s->out_pos++] = (uint8_t)sym;
        } else if (sym == 256) {
            return;
        } else {
            sym -= 257;
            if (sym >= 29) { s->bad = 1; return; }
            size_t len = len_base[sym] + take(s, len_extra[sym]);
            int d = huff_read(s, dist);
            if (d < 0 || d >= 30) { s->bad = 1; return; }
            size_t back = dist_base[d] + take(s, dist_extra[d]);
            if (s->bad || back > s->out_pos || len > s->out_len - s->out_pos) { s->bad = 1; return; }
            for (size_t i = 0; i < len; i++, s->out_pos++) s->out[s->out_pos] = s->out[s->out_pos - back];
        }
    }
}

/* 0 when the stream filled out exactly. */
static int inflate_zlib(const uint8_t *in, size_t in_len, uint8_t *out, size_t out_len) {
    static const uint8_t order[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
    if (in_len < 2 || (in[0] & 15) != 8 || (in[1] & 0x20)) return -1;
    inf s = { .in = in + 2, .in_len = in_len - 2, .out = out, .out_len = out_len };
    huff lit, dist;
    uint8_t lengths[320];
    int last;
    do {
        last = (int)take(&s, 1);
        int type = (int)take(&s, 2);
        if (type == 0) {
            s.bits = 0;
            s.nbits = 0;
            if (s.in_len - s.in_pos < 4) return -1;
            size_t n = s.in[s.in_pos] | (size_t)s.in[s.in_pos + 1] << 8;
            s.in_pos += 4;
            if (n > s.in_len - s.in_pos || n > s.out_len - s.out_pos) return -1;
            memcpy(s.out + s.out_pos, s.in + s.in_pos, n);
            s.in_pos += n;
            s.out_pos += n;
        } else if (type == 1) {
            for (int i = 0; i < 288; i++) lengths[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
            huff_make(&lit, lengths, 288);
            for (int i = 0; i < 30; i++) lengths[i] = 5;
            huff_make(&dist, lengths, 30);
            inf_block(&s, &lit, &dist);
        } else if (type == 2) {
            int nlit = (int)take(&s, 5) + 257, ndist = (int)take(&s, 5) + 1, ncode = (int)take(&s, 4) + 4;
            if (s.bad || nlit > 286 || ndist > 30) return -1;
            memset(lengths, 0, 19);
            for (int i = 0; i < ncode; i++) lengths[order[i]] = (uint8_t)take(&s, 3);
            huff code;
            huff_make(&code, lengths, 19);
            int i = 0;
            while (i < nlit + ndist && !s.bad) {
                int sym = huff_read(&s, &code);
                if (sym < 0) return -1;
                if (sym < 16) lengths[i++] = (uint8_t)sym;
                else {
                    int prev = 0, rep;
                    if (sym == 16) {
                        if (!i) return -1;
                        prev = lengths[i - 1];
                        rep = 3 + (int)take(&s, 2);
                    } else if (sym == 17) rep = 3 + (int)take(&s, 3);
                    else rep = 11 + (int)take(&s, 7);
                    if (i + rep > nlit + ndist) return -1;
                    while (rep--) lengths[i++] = (uint8_t)prev;
                }
            }
            if (s.bad) return -1;
            huff_make(&lit, lengths, nlit);
            huff_make(&dist, lengths + nlit, ndist);
            inf_block(&s, &lit, &dist);
        } else return -1;
    } while (!last && !s.bad);
    return s.bad || s.out_pos != s.out_len ? -1 : 0;
}

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static int paeth(int a, int b, int c) {
    int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
    return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
}

void png_free(png_image *im) {
    free(im->px);
    im->px = NULL;
    im->w = im->h = 0;
}

int png_decode(const uint8_t *d, size_t len, png_image *out) {
    static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', 13, 10, 26, 10 };
    memset(out, 0, sizeof *out);
    if (len < 8 + 25 || memcmp(d, sig, 8)) return -1;
    int w = 0, h = 0, type = -1, channels = 0, rc = -1, ended = 0;
    uint8_t pal[256][4];
    int npal = 0;
    uint8_t *raw = NULL;
    size_t raw_len = 0, stride = 0;
    uint8_t *packed = malloc(len);      /* the IDAT chunks together are shorter than the file */
    size_t packed_len = 0;
    if (!packed) return -1;
    memset(pal, 255, sizeof pal);
    for (size_t off = 8; off + 12 <= len && !ended;) {
        uint32_t n = be32(d + off);
        const uint8_t *tag = d + off + 4, *body = d + off + 8;
        if (n > len - off - 12) goto done;
        if (!memcmp(tag, "IHDR", 4)) {
            if (n < 13 || raw) goto done;
            w = (int)be32(body);
            h = (int)be32(body + 4);
            type = body[9];
            /* 8 bits, no interlace */
            if (body[8] != 8 || body[12] != 0 || w < 1 || h < 1 || w > PNG_MAX_SIDE || h > PNG_MAX_SIDE) goto done;
            channels = type == 0 ? 1 : type == 2 ? 3 : type == 3 ? 1 : type == 4 ? 2 : type == 6 ? 4 : 0;
            if (!channels) goto done;
            stride = (size_t)w * (size_t)channels + 1;
            raw_len = stride * (size_t)h;
            raw = malloc(raw_len);
            if (!raw) goto done;
        } else if (!memcmp(tag, "PLTE", 4)) {
            npal = (int)(n / 3 > 256 ? 256 : n / 3);
            for (int i = 0; i < npal; i++) memcpy(pal[i], body + 3 * i, 3);
        } else if (!memcmp(tag, "tRNS", 4) && type == 3) {
            for (uint32_t i = 0; i < n && i < 256; i++) pal[i][3] = body[i];
        } else if (!memcmp(tag, "IDAT", 4)) {
            if (!raw) goto done;
            memcpy(packed + packed_len, body, n);
            packed_len += n;
        } else if (!memcmp(tag, "IEND", 4)) ended = 1;
        off += 12 + (size_t)n;
    }
    if (!raw || inflate_zlib(packed, packed_len, raw, raw_len)) goto done;
    uint32_t *px = malloc((size_t)w * (size_t)h * 4);
    if (!px) goto done;
    int bpp = channels;
    for (int y = 0; y < h; y++) {
        uint8_t *row = raw + (size_t)y * stride + 1, *up = y ? row - stride : NULL;
        int filter = row[-1];
        if (filter > 4) { free(px); goto done; }
        for (size_t i = 0; i < stride - 1; i++) {
            int a = i >= (size_t)bpp ? row[i - bpp] : 0, b = up ? up[i] : 0, c = up && i >= (size_t)bpp ? up[i - bpp] : 0;
            int add = filter == 1 ? a : filter == 2 ? b : filter == 3 ? (a + b) / 2 : filter == 4 ? paeth(a, b, c) : 0;
            row[i] = (uint8_t)(row[i] + add);
        }
        uint32_t *o = px + (size_t)y * w;
        for (int x = 0; x < w; x++) {
            const uint8_t *s = row + (size_t)x * channels;
            switch (type) {
            case 0: o[x] = 0xff000000u | (uint32_t)s[0] << 16 | (uint32_t)s[0] << 8 | s[0]; break;
            case 2: o[x] = 0xff000000u | (uint32_t)s[0] << 16 | (uint32_t)s[1] << 8 | s[2]; break;
            case 3: o[x] = (uint32_t)pal[s[0]][3] << 24 | (uint32_t)pal[s[0]][0] << 16 | (uint32_t)pal[s[0]][1] << 8 | pal[s[0]][2]; break;
            case 4: o[x] = (uint32_t)s[1] << 24 | (uint32_t)s[0] << 16 | (uint32_t)s[0] << 8 | s[0]; break;
            default: o[x] = (uint32_t)s[3] << 24 | (uint32_t)s[0] << 16 | (uint32_t)s[1] << 8 | s[2]; break;
            }
        }
    }
    out->w = w;
    out->h = h;
    out->px = px;
    rc = 0;
done:
    free(packed);
    free(raw);
    return rc;
}
