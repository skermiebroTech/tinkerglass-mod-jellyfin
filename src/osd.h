// SPDX-License-Identifier: AGPL-3.0-or-later
/* The control bar over a film: drawn with the UI toolkit into a popup that the goggles' own UI
 * shows, in the colours and shapes of the active theme (the palette file that a theme mod
 * publishes; without one, the toolkit's own look). */
#ifndef JF_OSD_H
#define JF_OSD_H
#include "png.h"
#include "tg_ui.h"

#define OSD_X 160
#define OSD_Y 868
#define OSD_W 1600
#define OSD_H 172

typedef struct {
    const char *title;
    long pos_s, duration_s;     /* duration 0: not known */
    int paused;
    int seeking;                /* pos_s is where a seek will go */
    int sound;                  /* 1 on, 0 none, -1 lost */
    const png_image *poster;    /* the cover at the bar's left, or NULL */
    int volume;                 /* percent, shown in place of the state; -1: not shown */
} osd_view;

/* The theme, from run_root's palette file. Call it before each osd_draw: a theme can change. */
void osd_theme(const char *run_root);
/* Draws the bar into the popup's rectangle; visible 0 clears it. */
void osd_draw(tg_ui *ui, const osd_view *v, int visible);
/* The whole screen while a film starts: the backdrop (NULL: the card's colour), darkened, with
 * the load icon and the title over it. */
void osd_loading(tg_ui *ui, const png_image *backdrop, const char *title, long long now_ms);
/* The load icon on a small card in the middle of the picture, for a seek; visible 0 clears it. */
void osd_wait(tg_ui *ui, long long now_ms, int visible);
/* The picture of the position that a seek goes to, above the bar at that position's place on
 * the track; im NULL clears it. */
void osd_preview(tg_ui *ui, const png_image *im, long pos_s, long duration_s);
/* Clears the whole canvas. */
void osd_clear(tg_ui *ui);
/* The accent and the card colour of the theme, for the load icon elsewhere. */
uint32_t osd_color(int role);
/* Text that ends with "..." when it is wider than max_w. */
void osd_text_fit(tg_ui *ui, int font, int x, int y, const char *s, int max_w, uint32_t color);
/* The corner radius r as the theme's shapes want it. */
int osd_radius(int r);
/* "1:02:03" or "2:03". */
void osd_time(char *out, size_t cap, long s);

#endif
