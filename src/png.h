// SPDX-License-Identifier: AGPL-3.0-or-later
/* A PNG decoder for the server's pictures: 8 bits a channel, not interlaced. */
#ifndef JF_PNG_H
#define JF_PNG_H
#include <stddef.h>
#include <stdint.h>

#define PNG_MAX_SIDE 2048

typedef struct {
    int w, h;
    uint32_t *px;       /* ARGB, straight alpha; free() it */
} png_image;

/* 0, or -1: not a PNG of the kind above, damaged, or no memory. */
int png_decode(const uint8_t *data, size_t len, png_image *out);
void png_free(png_image *im);

#endif
