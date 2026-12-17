// SPDX-License-Identifier: AGPL-3.0-or-later
#include "resample.h"
#include <string.h>

void resample_init(resampler *r) {
    memset(r, 0, sizeof *r);
    r->step = 1.0;
    r->pos = 1.0;
}

void resample_ratio(resampler *r, double in_rate, double out_rate) {
    if (in_rate > 0 && out_rate > 0) r->step = in_rate / out_rate;
}

static inline const int16_t *at(const resampler *r, const int16_t *in, size_t i) {
    return i < 3 ? r->kept[i] : in + 2 * (i - 3);
}

size_t resample_run(resampler *r, const int16_t *in, size_t frames, int16_t *out, size_t out_cap) {
    size_t n = 0;
    /* a point between window frames i and i+1 needs i-1 and i+2 too: i from 1 to frames */
    while (r->pos < (double)frames + 1.0 && n < out_cap) {
        size_t i = (size_t)r->pos;
        double f = r->pos - (double)i;
        const int16_t *p0 = at(r, in, i - 1), *p1 = at(r, in, i), *p2 = at(r, in, i + 1), *p3 = at(r, in, i + 2);
        for (int c = 0; c < 2; c++) {
            double a = p0[c], b = p1[c], d = p2[c], e = p3[c];
            double y = b + 0.5 * f * (d - a + f * (2.0 * a - 5.0 * b + 4.0 * d - e + f * (3.0 * (b - d) + e - a)));
            out[2 * n + c] = y > 32767.0 ? 32767 : y < -32768.0 ? -32768 : (int16_t)(y < 0 ? y - 0.5 : y + 0.5);
        }
        n++;
        r->pos += r->step;
    }
    int16_t last[3][2];
    for (size_t k = 0; k < 3; k++) memcpy(last[k], at(r, in, frames + k), sizeof last[k]);
    memcpy(r->kept, last, sizeof last);
    r->pos -= (double)frames;
    return n;
}
