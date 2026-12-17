// SPDX-License-Identifier: AGPL-3.0-or-later
/* The pictures of an item from the server, how they go onto a canvas, and the load icon. */
#ifndef JF_ART_H
#define JF_ART_H
#include <signal.h>
#include "jf.h"
#include "png.h"
#include "tg_ui.h"

/* The picture of a kind ("Primary", "Backdrop") no larger than max_w x max_h. 0, or an error of
 * jf.h or http.h (JF_E_STATUS: the item has none). Uses nothing that changes in c. */
int art_fetch(const jf_client *c, const char *item_id, const char *kind, int max_w, int max_h, int timeout_ms, const volatile sig_atomic_t *stop, png_image *out);

/* The body of a GET with the sign-in, at most art_max_bytes; free() *data. 0 or an error. */
int art_get(const jf_client *c, const char *url, int timeout_ms, const volatile sig_atomic_t *stop, uint8_t **data, size_t *len);

/* Draws im into the box of a canvas of TG_UI_W x TG_UI_H. cover 1: it fills the box and its edges
 * are cut; 0: all of it shows, in the middle. light 0..256 darkens it. */
void art_blit(uint32_t *canvas, int x, int y, int w, int h, const png_image *im, int cover, int light);

/* The load icon: a ring of dots of which the bright one goes around with the time. */
void art_spinner(tg_ui *ui, int cx, int cy, int radius, long long now_ms, uint32_t color);

#endif
