// SPDX-License-Identifier: AGPL-3.0-or-later
/* vout.h on the goggles: PC Display's decoder with zero-copy output on the VIDEO0 plane. */
#include <stdarg.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "bridge.h"
#include "../vout.h"

#define PENDING 64
#define HOLD_MAX_US 1000000     /* never hold the decoder's thread longer: a wrong time must not stall it */

struct vout {
    hwdec_t *dec;
    atomic_ullong shown, misordered, gaps[VOUT_GAP_CLASSES], overdue, worst_overdue;
    uint64_t last_pts, last_us;
    /* the units in the decoder: their pictures leave in the order of pts */
    pthread_mutex_t mu;
    struct { uint64_t pts, show_us; } pending[PENDING];
    int npending;
};

static vout_log_fn g_log;

void vout_set_log(vout_log_fn fn) { g_log = fn; }

void vlog(const char *fmt, ...) {
    char line[400];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (g_log) g_log(line);
}

uint64_t now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}

const char *tmp_path(const char *name) {
    static char path[300];
    const char *run = getenv("TG_RUN_DIR");
    snprintf(path, sizeof path, "%s/%s", run ? run : ".", name);
    return path;
}

int yuv_packed_alpha_to_bgra_staged(const yuv_img_t *img, uint8_t *staging, size_t staging_size,
                                    uint8_t *dst, int dst_stride, int threads, uint8_t alpha) {
    (void)img; (void)staging; (void)staging_size; (void)dst; (void)dst_stride; (void)threads; (void)alpha;
    return -1;
}

int yuv_opaque_to_rgbx_staged(const yuv_img_t *img, uint8_t *staging, size_t staging_size,
                              uint8_t *dst, int dst_stride, int threads) {
    (void)img; (void)staging; (void)staging_size; (void)dst; (void)dst_stride; (void)threads;
    return -1;
}

/* Before a picture goes to the screen (hwdec's hook, on the decoder's thread). The hook does not
 * say which picture: it is the pending one with the earliest pts. on_frame, which knows the pts,
 * removes what a failed unit left behind. */
static int hold_picture(void *user) {
    vout *v = user;
    uint64_t show = 0;
    pthread_mutex_lock(&v->mu);
    int first = -1;
    for (int i = 0; i < v->npending; i++)
        if (first < 0 || v->pending[i].pts < v->pending[first].pts) first = i;
    if (first >= 0) {
        show = v->pending[first].show_us;
        v->pending[first] = v->pending[--v->npending];
    }
    pthread_mutex_unlock(&v->mu);
    uint64_t now = now_us();
    if (show > now) usleep((useconds_t)(show - now > HOLD_MAX_US ? HOLD_MAX_US : show - now));
    else if (show && now - show > 2000) {
        v->overdue++;
        if (now - show > v->worst_overdue) v->worst_overdue = now - show;
    }
    return 0;
}

static void on_frame(void *user, const yuv_img_t *img, uint64_t pts, uint32_t convert_us) {
    (void)img; (void)convert_us;
    vout *v = user;
    pthread_mutex_lock(&v->mu);
    for (int i = 0; i < v->npending;)
        if (v->pending[i].pts <= pts) v->pending[i] = v->pending[--v->npending];
        else i++;
    pthread_mutex_unlock(&v->mu);
    uint64_t t = now_us();
    if (v->shown) {
        uint64_t gap = t - v->last_us;
        v->gaps[gap < 10000 ? 0 : gap < 30000 ? 1 : gap < 50000 ? 2 : gap < 70000 ? 3 : 4]++;
    }
    v->last_us = t;
    if (v->shown && pts < v->last_pts) v->misordered++;
    v->last_pts = pts;
    v->shown++;
}

void vout_prepare(void) { dispout_reset_stale_3d(); }

vout *vout_open(int hevc, int width, int height, int frames, int reorder) {
    vout *v = calloc(1, sizeof *v);
    if (!v) return NULL;
    atomic_init(&v->shown, 0);
    atomic_init(&v->misordered, 0);
    /* VOP 0 drives both eyes; sync -1: the frames are never read by the CPU */
    pthread_mutex_init(&v->mu, NULL);
    hwdec_tune_t tune = { .no_reorder = !reorder, .direct_vops = 1, .prepare_output = hold_picture };
    v->dec = hwdec_open(hevc ? eyepiece_rpc_v1_Codec_CODEC_HEVC : eyepiece_rpc_v1_Codec_CODEC_H264, width, height, frames, -1, &tune, on_frame, v);
    if (!v->dec) {
        free(v);
        return NULL;
    }
    return v;
}

int vout_submit(vout *v, const uint8_t *unit, size_t len, uint64_t pts_us, uint64_t show_us) {
    if (len > VOUT_MAX_UNIT) return -1;
    pthread_mutex_lock(&v->mu);
    if (v->npending < PENDING) {
        v->pending[v->npending].pts = pts_us;
        v->pending[v->npending++].show_us = show_us;
    }
    pthread_mutex_unlock(&v->mu);
    if (hwdec_submit(v->dec, unit, (int)len, pts_us) == 0) return 0;
    pthread_mutex_lock(&v->mu);
    for (int i = 0; i < v->npending; i++)
        if (v->pending[i].pts == pts_us) { v->pending[i] = v->pending[--v->npending]; break; }
    pthread_mutex_unlock(&v->mu);
    return -1;
}

double vout_refresh_hz(void) {
    /* "VOP 0:  <clock>  <fps> ..." */
    FILE *f = fopen("/proc/display/timing", "r");
    if (!f) return 0;
    char line[256];
    double hz = 0, clock;
    while (fgets(line, sizeof line, f))
        if (!strncmp(line, "VOP 0:", 6)) {
            if (sscanf(line + 6, "%lf %lf", &clock, &hz) != 2 || hz < 20 || hz > 400) hz = 0;
            break;
        }
    fclose(f);
    return hz;
}

unsigned long long vout_shown(const vout *v) { return v->shown; }
unsigned long long vout_misordered(const vout *v) { return v->misordered; }
void vout_gaps(const vout *v, unsigned long long out[VOUT_GAP_CLASSES]) {
    for (int i = 0; i < VOUT_GAP_CLASSES; i++) out[i] = v->gaps[i];
}
void vout_overdue(const vout *v, unsigned long long *count, unsigned long long *worst_us) {
    *count = v->overdue;
    *worst_us = v->worst_overdue;
}
