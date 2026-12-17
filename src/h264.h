// SPDX-License-Identifier: AGPL-3.0-or-later
/* The few facts of an H.264 stream that the player needs before it opens the decoder. */
#ifndef JF_H264_H
#define JF_H264_H
#include <stddef.h>
#include <stdint.h>

typedef struct {
    int width, height;      /* the picture as shown (after cropping) */
    int profile, level;     /* profile_idc, level_idc */
    int refs;               /* max_num_ref_frames */
    int interlaced;         /* fields or MBAFF: the decoder path here is not tested with it */
} h264_sps;

/* The first sequence parameter set in an Annex B access unit: 1 found, 0 none, -1 damaged. */
int h264_find_sps(const uint8_t *unit, size_t len, h264_sps *out);

#endif
