// SPDX-License-Identifier: AGPL-3.0-or-later
#include "art.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "http.h"
#include "tg_skermiebrotech_jellyfin_contract.h"

typedef struct { uint8_t *buf; size_t len, cap; int failed; } body;

static int on_body(void *user, const uint8_t *data, size_t len) {
    body *b = user;
    if (b->len + len > TG_JELLYFIN_ART_MAX_BYTES) { b->failed = HTTP_E_TOO_BIG; return 1; }
    if (b->len + len > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 1u << 16;
        while (cap < b->len + len) cap *= 2;
        uint8_t *n = realloc(b->buf, cap);
        if (!n) { b->failed = JF_E_NOMEM; return 1; }
        b->buf = n;
        b->cap = cap;
    }
    memcpy(b->buf + b->len, data, len);
    b->len += len;
    return 0;
}

int art_get(const jf_client *c, const char *url, int timeout_ms, const volatile sig_atomic_t *stop, uint8_t **data, size_t *len) {
    char headers[512];
    *data = NULL;
    *len = 0;
    int e = jf_auth_header(c, headers, sizeof headers);
    if (e) return e;
    http_req req = { .headers = headers, .timeout_ms = timeout_ms, .stop = stop };
    http_resp resp;
    body b = { 0 };
    e = http_request(url, &req, &resp, on_body, &b);
    if (b.failed) e = b.failed;
    if (!e && resp.status != 200) e = JF_E_STATUS;
    if (e) {
        free(b.buf);
        return e;
    }
    *data = b.buf;
    *len = b.len;
    return 0;
}

int art_fetch(const jf_client *c, const char *item_id, const char *kind, int max_w, int max_h, int timeout_ms, const volatile sig_atomic_t *stop, png_image *out) {
    char url[512];
    uint8_t *data;
    size_t len;
    memset(out, 0, sizeof *out);
    for (const char *p = item_id; *p; p++)
        if (!((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || *p == '-')) return JF_E_ARG;
    if (!item_id[0] || snprintf(url, sizeof url, "%s/Items/%s/Images/%s?maxWidth=%d&maxHeight=%d&format=Png", c->base, item_id, kind, max_w, max_h) >= (int)sizeof url) return JF_E_ARG;
    int e = art_get(c, url, timeout_ms, stop, &data, &len);
    if (!e && png_decode(data, len, out)) e = JF_E_JSON;
    free(data);
    return e;
}

void art_blit(uint32_t *canvas, int x, int y, int w, int h, const png_image *im, int cover, int light) {
    if (!im || !im->px || w < 1 || h < 1) return;
    /* 16.16 steps of the source for one canvas pixel */
    double sx = (double)im->w / w, sy = (double)im->h / h, s = cover ? (sx < sy ? sx : sy) : (sx > sy ? sx : sy);
    int dw = (int)(im->w / s + 0.5), dh = (int)(im->h / s + 0.5);
    if (dw < 1 || dh < 1) return;
    int ox = x + (w - dw) / 2, oy = y + (h - dh) / 2;
    int64_t step = (int64_t)(s * 65536.0);
    for (int cy = y < 0 ? 0 : y; cy < y + h && cy < TG_UI_H; cy++) {
        if (cy < oy || cy >= oy + dh) continue;
        int64_t fy = (int64_t)(cy - oy) * step + step / 2 - 32768;
        if (fy < 0) fy = 0;
        int y0 = (int)(fy >> 16), wy = (int)(fy & 0xffff) >> 8;
        if (y0 >= im->h - 1) { y0 = im->h - 1; wy = 0; }
        const uint32_t *r0 = im->px + (size_t)y0 * im->w, *r1 = r0 + (wy ? im->w : 0);
        uint32_t *o = canvas + (size_t)cy * TG_UI_W;
        for (int cx = x < 0 ? 0 : x; cx < x + w && cx < TG_UI_W; cx++) {
            if (cx < ox || cx >= ox + dw) continue;
            int64_t fx = (int64_t)(cx - ox) * step + step / 2 - 32768;
            if (fx < 0) fx = 0;
            int x0 = (int)(fx >> 16), wx = (int)(fx & 0xffff) >> 8;
            if (x0 >= im->w - 1) { x0 = im->w - 1; wx = 0; }
            uint32_t a = r0[x0], b = r0[x0 + (wx ? 1 : 0)], c2 = r1[x0], d = r1[x0 + (wx ? 1 : 0)], px = 0xff000000u;
            for (int sh = 0; sh < 24; sh += 8) {
                uint32_t top = ((a >> sh) & 255) * (256 - wx) + ((b >> sh) & 255) * wx, bot = ((c2 >> sh) & 255) * (256 - wx) + ((d >> sh) & 255) * wx;
                uint32_t v = (top * (256 - wy) + bot * wy) >> 16;
                px |= ((v * (uint32_t)light) >> 8) << sh;
            }
            o[cx] = px;
        }
    }
}

void art_spinner(tg_ui *ui, int cx, int cy, int radius, long long now_ms, uint32_t color) {
    const int dots = 10, size = radius / 3 < 6 ? 6 : radius / 3;
    int lead = (int)(now_ms / 90 % dots);
    for (int i = 0; i < dots; i++) {
        double a = 2.0 * M_PI * i / dots - M_PI / 2;
        /* the dots behind the bright one fade */
        int age = (lead - i + dots) % dots;
        uint32_t alpha = age == 0 ? 255 : age < 6 ? (uint32_t)(200 - age * 30) : 40;
        tg_ui_rect(ui, cx + (int)lround(cos(a) * radius) - size / 2, cy + (int)lround(sin(a) * radius) - size / 2, size, size, size / 2, (alpha << 24) | (color & 0xffffffu));
    }
}
