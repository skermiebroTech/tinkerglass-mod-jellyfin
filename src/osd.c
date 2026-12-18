// SPDX-License-Identifier: AGPL-3.0-or-later
#include "osd.h"
#include <stdio.h>
#include <string.h>
#include "art.h"
#include "tg_palette.h"

/* the toolkit's own colours, in the order of the roles (device/lib/ui/draw.c) */
static const tg_palette ORIGINAL = { .color = {
    0xff050a0bu, 0x30ffffffu, 0xffe8f1f1u, 0xffa3b5b7u, 0xff5fd4c4u, 0xff062320u, 0xff5ab4f0u, 0xff3a4b4eu,
    0xff0b1315u, 0xff1e3f3du, 0xff091113u, 0xff101d20u, 0xff122226u, 0xff1a2f33u, 0xff1c2d30u, 0xff123a35u,
} };
static tg_palette g_pal = { .color = {
    0xff050a0bu, 0x30ffffffu, 0xffe8f1f1u, 0xffa3b5b7u, 0xff5fd4c4u, 0xff062320u, 0xff5ab4f0u, 0xff3a4b4eu,
    0xff0b1315u, 0xff1e3f3du, 0xff091113u, 0xff101d20u, 0xff122226u, 0xff1a2f33u, 0xff1c2d30u, 0xff123a35u,
} };
static tg_style g_style;

void osd_theme(const char *run_root) {
    char path[300];
    tg_style_file f;
    memset(&f, 0, sizeof f);
    g_pal = ORIGINAL;
    memset(&g_style, 0, sizeof g_style);
    snprintf(path, sizeof path, "%s/%s", run_root ? run_root : "", TG_PALETTE_FILE);
    FILE *fp = fopen(path, "rb");
    if (!fp) return;
    size_t n = fread(&f, 1, sizeof f, fp);
    fclose(fp);
    if (n < sizeof f.head || f.head.magic != TG_PALETTE_MAGIC) return;
    if (f.head.version == TG_PALETTE_VERSION && n == sizeof f.head) g_pal = f.head.palette;
    if (f.head.version == TG_PALETTE_VERSION_STYLED && n == sizeof f) {
        g_pal = f.head.palette;
        g_style = f.style;
    }
}

int osd_radius(int r) { return g_style.square >= 100 ? 0 : r * (100 - (int)g_style.square) / 100; }
static int radius(int r) { return g_style.square >= 100 ? 0 : r * (100 - (int)g_style.square) / 100; }

void osd_time(char *out, size_t cap, long s) {
    if (s < 0) s = 0;
    if (s >= 3600) snprintf(out, cap, "%ld:%02ld:%02ld", s / 3600, s / 60 % 60, s % 60);
    else snprintf(out, cap, "%ld:%02ld", s / 60, s % 60);
}

/* Text that ends with "..." when it is wider than max_w. */
void osd_text_fit(tg_ui *ui, int font, int x, int y, const char *s, int max_w, uint32_t color) {
    char buf[200];
    snprintf(buf, sizeof buf, "%s", s);
    size_t n = strlen(buf);
    while (n > 1 && tg_ui_text_width(ui, font, buf) > max_w) {
        /* not into the middle of a UTF-8 character */
        do n--; while (n > 1 && ((unsigned char)buf[n] & 0xc0) == 0x80);
        snprintf(buf + n, sizeof buf - n, "...");
    }
    tg_ui_text(ui, font, x, y, buf, color);
}

static void glyph(tg_ui *ui, int x, int y, int paused, uint32_t color) {
    if (paused) {
        tg_ui_rect(ui, x + 6, y, 12, 44, radius(3), color);
        tg_ui_rect(ui, x + 26, y, 12, 44, radius(3), color);
        return;
    }
    /* a triangle that points right, of lines */
    for (int r = 0; r < 44; r++) {
        int w = (r < 22 ? r : 43 - r) * 38 / 22 + 2;
        tg_ui_rect(ui, x + 4, y + r, w, 1, 0, color);
    }
}

void osd_draw(tg_ui *ui, const osd_view *v, int visible) {
    uint32_t *px = tg_ui_pixels(ui);
    for (int y = OSD_Y; y < OSD_Y + OSD_H; y++) memset(px + (size_t)y * TG_UI_W + OSD_X, 0, OSD_W * 4);
    if (!visible) return;
    const uint32_t text = g_pal.color[TG_PAL_TEXT], muted = g_pal.color[TG_PAL_MUTED], accent = g_pal.color[TG_PAL_ACCENT];
    /* the card is solid: the film shows around the bar, not through it */
    tg_ui_rect(ui, OSD_X, OSD_Y, OSD_W, OSD_H, radius(28), g_pal.color[TG_PAL_CARD] | 0xff000000u);
    if (g_style.flags & TG_STYLE_BEVEL) {
        tg_ui_rect(ui, OSD_X, OSD_Y, OSD_W, 3, 0, g_style.bevel_light);
        tg_ui_rect(ui, OSD_X, OSD_Y, 3, OSD_H, 0, g_style.bevel_light);
        tg_ui_rect(ui, OSD_X, OSD_Y + OSD_H - 3, OSD_W, 3, 0, g_style.bevel_dark);
        tg_ui_rect(ui, OSD_X + OSD_W - 3, OSD_Y, 3, OSD_H, 0, g_style.bevel_dark);
    } else {
        tg_ui_outline(ui, OSD_X, OSD_Y, OSD_W, OSD_H, radius(28), 2, g_pal.color[TG_PAL_CARD_EDGE]);
    }
    const int pad = 36, top = OSD_Y + 26;
    /* the cover takes the left end: the rest moves right */
    int left = OSD_X + pad;
    if (v->poster && v->poster->px) {
        art_blit(px, OSD_X + 18, OSD_Y + 14, 96, OSD_H - 28, v->poster, 0, 256);
        left = OSD_X + 18 + 96 + 24;
    }
    glyph(ui, left, top, v->paused, v->seeking ? muted : accent);

    char pos[16], dur[16], times[48];
    osd_time(pos, sizeof pos, v->pos_s);
    osd_time(dur, sizeof dur, v->duration_s);
    if (v->duration_s > 0) snprintf(times, sizeof times, "%s / %s", pos, dur);
    else snprintf(times, sizeof times, "%s", pos);
    int tw = tg_ui_text_width(ui, TG_FONT_STRONG, times);
    int right = OSD_X + OSD_W - pad;
    tg_ui_text(ui, TG_FONT_STRONG, right - tw, top + 2, times, v->seeking ? accent : text);
    char volume[24];
    snprintf(volume, sizeof volume, "Volume %d %%", v->volume);
    const char *state = v->volume >= 0 ? volume : v->seeking ? "Seek" : v->paused ? "Paused" : v->sound < 0 ? "No sound" : "";
    int sw = state[0] ? tg_ui_text_width(ui, TG_FONT_SMALL, state) + 28 : 0;
    if (state[0]) tg_ui_text(ui, TG_FONT_SMALL, right - tw - sw, top + 8, state, muted);
    int title_x = left + 64;
    osd_text_fit(ui, TG_FONT_STRONG, title_x, top + 2, v->title ? v->title : "", right - tw - sw - 28 - title_x, text);

    /* the track: a trackbar theme gets a groove and a tall thumb, the others a pill with a knob */
    const int tx = left, tw2 = right - left, ty = OSD_Y + 98, th = 12;
    long d = v->duration_s > 0 ? v->duration_s : 0, p = v->pos_s < 0 ? 0 : v->pos_s;
    int fill = d ? (int)((long long)tw2 * (p > d ? d : p) / d) : 0;
    if (g_style.flags & TG_STYLE_TRACKBAR) {
        tg_ui_rect(ui, tx, ty + 3, tw2, 6, 0, g_style.field ? g_style.field : g_pal.color[TG_PAL_OFF]);
        tg_ui_outline(ui, tx, ty + 3, tw2, 6, 0, 1, g_style.field_edge ? g_style.field_edge : muted);
        if (d) tg_ui_rect(ui, tx + (fill > tw2 - 14 ? tw2 - 14 : fill), ty - 8, 14, 28, 0, g_style.thumb ? g_style.thumb : accent);
    } else {
        tg_ui_rect(ui, tx, ty, tw2, th, radius(6), g_pal.color[TG_PAL_OFF] | 0xff000000u);
        if (fill > 0) tg_ui_rect(ui, tx, ty, fill < th ? th : fill, th, radius(6), accent);
        if (d) tg_ui_rect(ui, tx + (fill > tw2 - 24 ? tw2 - 24 : fill < 0 ? 0 : fill), ty - 6, 24, 24, radius(12), text);
    }
    tg_ui_text(ui, TG_FONT_SMALL, tx, OSD_Y + 126, v->paused ? "OK  play     LEFT RIGHT  10 s, 30 s, then 5 min     UP DOWN  volume     BACK  stop" : "OK  pause     LEFT RIGHT  10 s, 30 s, then 5 min     UP DOWN  volume     BACK  stop", muted);
}

uint32_t osd_color(int role) { return g_pal.color[role]; }

void osd_clear(tg_ui *ui) { memset(tg_ui_pixels(ui), 0, (size_t)TG_UI_W * TG_UI_H * 4); }

void osd_loading(tg_ui *ui, const png_image *backdrop, const char *title, long long now_ms) {
    uint32_t *px = tg_ui_pixels(ui);
    tg_ui_rect(ui, 0, 0, TG_UI_W, TG_UI_H, 0, g_pal.color[TG_PAL_CARD] | 0xff000000u);
    /* dark enough that the icon and the title read on any picture */
    if (backdrop && backdrop->px) art_blit(px, 0, 0, TG_UI_W, TG_UI_H, backdrop, 1, 110);
    art_spinner(ui, TG_UI_W / 2, 470, 46, now_ms, g_pal.color[TG_PAL_ACCENT]);
    if (title && title[0]) {
        int w = tg_ui_text_width(ui, TG_FONT_TITLE, title);
        if (w > TG_UI_W - 240) osd_text_fit(ui, TG_FONT_TITLE, 120, 580, title, TG_UI_W - 240, g_pal.color[TG_PAL_TEXT]);
        else tg_ui_text(ui, TG_FONT_TITLE, (TG_UI_W - w) / 2, 580, title, g_pal.color[TG_PAL_TEXT]);
    }
    const char *text = "Loading";
    tg_ui_text(ui, TG_FONT_SMALL, (TG_UI_W - tg_ui_text_width(ui, TG_FONT_SMALL, text)) / 2, 670, text, g_pal.color[TG_PAL_MUTED]);
}

#define WAIT_SIZE 180
void osd_wait(tg_ui *ui, long long now_ms, int visible) {
    uint32_t *px = tg_ui_pixels(ui);
    const int x = (TG_UI_W - WAIT_SIZE) / 2, y = (TG_UI_H - WAIT_SIZE) / 2;
    for (int r = y; r < y + WAIT_SIZE; r++) memset(px + (size_t)r * TG_UI_W + x, 0, WAIT_SIZE * 4);
    if (!visible) return;
    tg_ui_rect(ui, x, y, WAIT_SIZE, WAIT_SIZE, radius(28), (g_pal.color[TG_PAL_CARD] & 0xffffffu) | 0xd0000000u);
    art_spinner(ui, TG_UI_W / 2, TG_UI_H / 2, 42, now_ms, g_pal.color[TG_PAL_ACCENT]);
}

#define PREVIEW_W 384
#define PREVIEW_H 216
#define PREVIEW_PAD 8
void osd_preview(tg_ui *ui, const png_image *im, long pos_s, long duration_s) {
    uint32_t *px = tg_ui_pixels(ui);
    const int band = PREVIEW_H + 2 * PREVIEW_PAD + 12, top = OSD_Y - band;
    for (int y = top; y < OSD_Y; y++) memset(px + (size_t)y * TG_UI_W + OSD_X, 0, OSD_W * 4);
    if (!im || !im->px || im->w < 1 || im->h < 1) return;
    /* the picture keeps its shape inside the largest size */
    int w = PREVIEW_W, h = im->h * PREVIEW_W / im->w;
    if (h > PREVIEW_H) {
        h = PREVIEW_H;
        w = im->w * PREVIEW_H / im->h;
    }
    int x = OSD_X + 36 + (duration_s > 0 ? (int)((long long)(OSD_W - 72) * (pos_s < 0 ? 0 : pos_s > duration_s ? duration_s : pos_s) / duration_s) : 0) - w / 2 - PREVIEW_PAD;
    if (x < OSD_X) x = OSD_X;
    if (x + w + 2 * PREVIEW_PAD > OSD_X + OSD_W) x = OSD_X + OSD_W - w - 2 * PREVIEW_PAD;
    int y = OSD_Y - 12 - h - 2 * PREVIEW_PAD;
    tg_ui_rect(ui, x, y, w + 2 * PREVIEW_PAD, h + 2 * PREVIEW_PAD, radius(16), g_pal.color[TG_PAL_CARD] | 0xff000000u);
    tg_ui_outline(ui, x, y, w + 2 * PREVIEW_PAD, h + 2 * PREVIEW_PAD, radius(16), 2, g_pal.color[TG_PAL_CARD_EDGE]);
    art_blit(px, x + PREVIEW_PAD, y + PREVIEW_PAD, w, h, im, 0, 256);
}
