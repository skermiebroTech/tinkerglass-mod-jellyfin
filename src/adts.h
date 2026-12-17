// SPDX-License-Identifier: AGPL-3.0-or-later
/* ADTS: the framing of AAC in an MPEG-TS stream. */
#ifndef JF_ADTS_H
#define JF_ADTS_H
#include <stddef.h>
#include <stdint.h>

typedef struct {
    int rate, channels;     /* from the header; with SBR the decoder gives twice the rate */
    int samples;            /* for each channel, without SBR: 1024 for each raw data block */
    size_t len;             /* the frame with its header */
} adts_frame;

/* The frame at p: 1 whole, 0 its end is beyond len, -1 no frame starts at p. */
int adts_parse(const uint8_t *p, size_t len, adts_frame *f);

#endif
