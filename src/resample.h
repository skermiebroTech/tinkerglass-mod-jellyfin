// SPDX-License-Identifier: AGPL-3.0-or-later
/* Stereo sample rate conversion by a free ratio (cubic interpolation): for the speed fitted to
 * the screen and for a sink that does not take the stream's rate. */
#ifndef JF_RESAMPLE_H
#define JF_RESAMPLE_H
#include <stddef.h>
#include <stdint.h>

typedef struct {
    double step;            /* input frames for each output frame */
    double pos;             /* in the window: the 3 frames kept from before, then the new input */
    int16_t kept[3][2];
} resampler;

void resample_init(resampler *r);
/* May change between two calls; the position is kept, so the sound has no step. */
void resample_ratio(resampler *r, double in_rate, double out_rate);
/* Takes all of in (frames: one sample for each of the 2 channels); gives the number of frames
 * written to out. out must hold frames / step + 2. */
size_t resample_run(resampler *r, const int16_t *in, size_t frames, int16_t *out, size_t out_cap);

#endif
