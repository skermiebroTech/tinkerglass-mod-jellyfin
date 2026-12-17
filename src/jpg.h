// SPDX-License-Identifier: AGPL-3.0-or-later
/* A baseline JPEG decoder for the server's trickplay sheets: it gives one rectangle of the
 * picture, so a sheet of many small pictures costs the work of one. */
#ifndef JF_JPG_H
#define JF_JPG_H
#include "png.h"

/* The rectangle x, y, w, h of the picture (cut at its edges) as out. 0, or -1: not a baseline
 * JPEG (8 bits, 1 or 3 components, sampling 1 or 2), damaged, the rectangle is outside, or no memory. */
int jpg_decode_rect(const uint8_t *data, size_t len, int x, int y, int w, int h, png_image *out);
/* The size of the picture. 0 or -1. */
int jpg_size(const uint8_t *data, size_t len, int *w, int *h);

#endif
