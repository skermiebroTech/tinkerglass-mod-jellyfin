// SPDX-License-Identifier: AGPL-3.0-or-later
/* vout.h for the host tests: writes what the player gives the decoder to the file $VOUT_LOG. */
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "vout.h"

struct vout { FILE *f; unsigned long long n; };

static double ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e3 + (double)ts.tv_nsec / 1e6;
}

void vout_set_log(vout_log_fn fn) { (void)fn; }
void vout_prepare(void) {}

vout *vout_open(int hevc, int width, int height, int frames, int reorder) {
    const char *path = getenv("VOUT_LOG");
    if (getenv("VOUT_FAIL") || !path) return NULL;
    vout *v = calloc(1, sizeof *v);
    v->f = fopen(path, "a");
    fprintf(v->f, "open hevc=%d %dx%d frames=%d reorder=%d\n", hevc, width, height, frames, reorder);
    fflush(v->f);
    return v;
}

int vout_submit(vout *v, const uint8_t *unit, size_t len, uint64_t pts_us, uint64_t show_us) {
    (void)unit;
    if (len > VOUT_MAX_UNIT) return -1;
    v->n++;
    fprintf(v->f, "unit len=%zu pts=%llu at=%.1f show=%.1f\n", len, (unsigned long long)pts_us, ms(), (double)show_us / 1e3);
    fflush(v->f);
    return 0;
}

double vout_refresh_hz(void) { return getenv("VOUT_HZ") ? atof(getenv("VOUT_HZ")) : 0; }

unsigned long long vout_shown(const vout *v) { return v->n; }
unsigned long long vout_misordered(const vout *v) { (void)v; return 0; }
void vout_gaps(const vout *v, unsigned long long out[VOUT_GAP_CLASSES]) {
    (void)v;
    for (int i = 0; i < VOUT_GAP_CLASSES; i++) out[i] = 0;
}
void vout_overdue(const vout *v, unsigned long long *count, unsigned long long *worst_us) {
    (void)v;
    *count = *worst_us = 0;
}
