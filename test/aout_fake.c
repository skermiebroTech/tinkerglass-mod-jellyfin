// SPDX-License-Identifier: AGPL-3.0-or-later
/* aout.h for the host tests: writes each packet to the file $AOUT_LOG. $AOUT_RATE: the sink's
 * rate (48000), $AOUT_DELAY_MS: the delay it reports (none), $AOUT_LOSE_AFTER: the link goes
 * after this many packets. $AOUT_KEYS: media buttons, "<ms after the open>:<AVRCP_KEY_ number>"
 * with commas between them. Each change of the play state is a line "state". */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "aout.h"
#include "avdtp.h"

struct aout { FILE *f; int n, lose_after; double t0; const char *keys; int playing; };

static double ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e3 + (double)ts.tv_nsec / 1e6;
}

aout *aout_open(const char *address, aout_info *info, char *err, size_t err_cap) {
    const char *path = getenv("AOUT_LOG");
    if (!path || getenv("AOUT_FAIL")) {
        snprintf(err, err_cap, "no Bluetooth link to the speaker: test");
        return NULL;
    }
    aout *a = calloc(1, sizeof *a);
    a->f = fopen(path, "a");
    a->lose_after = getenv("AOUT_LOSE_AFTER") ? atoi(getenv("AOUT_LOSE_AFTER")) : -1;
    info->rate = getenv("AOUT_RATE") ? atoi(getenv("AOUT_RATE")) : 48000;
    info->bitpool = 51;
    info->max_packet = 672;
    a->t0 = ms();
    a->keys = getenv("AOUT_KEYS");
    a->playing = -1;
    fprintf(a->f, "open %s rate=%d\n", address, info->rate);
    fflush(a->f);
    return a;
}

int aout_send(aout *a, const uint8_t *p, size_t len) {
    if (a->lose_after >= 0 && a->n >= a->lose_after) return -1;
    a->n++;
    /* the first sample of the last SBC frame: with the fake codecs the number of its AAC frame */
    const uint8_t *last = p + AVDTP_RTP_HEADER + (size_t)((p[12] & 15) - 1) * 16;
    int v = (int16_t)(last[1] | last[2] << 8);
    fprintf(a->f, "packet at=%.1f len=%zu seq=%u time=%u frames=%d v=%d\n", ms(), len, (unsigned)(p[2] << 8 | p[3]),
            (unsigned)p[4] << 24 | (unsigned)p[5] << 16 | (unsigned)p[6] << 8 | p[7], p[12], v);
    fflush(a->f);
    return 0;
}

void aout_state(aout *a, int playing, const char *title) {
    if (playing == a->playing) return;
    a->playing = playing;
    fprintf(a->f, "state at=%.1f playing=%d title=%s\n", ms(), playing, title ? title : "");
    fflush(a->f);
}

int aout_volume(aout *a, int percent) {
    static int last = -1;
    if (percent != last) fprintf(a->f, "volume %d\n", last = percent);
    return getenv("AOUT_OWN_VOLUME") != NULL;
}

int aout_key(aout *a) {
    int at, key, used;
    if (!a->keys || sscanf(a->keys, "%d:%d%n", &at, &key, &used) != 2 || ms() - a->t0 < at) return 0;
    a->keys += used;
    if (*a->keys == ',') a->keys++;
    return key;
}

int aout_delay_ms(const aout *a) {
    (void)a;
    return getenv("AOUT_DELAY_MS") ? atoi(getenv("AOUT_DELAY_MS")) : -1;
}

void aout_close(aout *a) {
    if (!a) return;
    fprintf(a->f, "close\n");
    fclose(a->f);
    free(a);
}

void aout_describe(const aout *a, char *out, size_t cap) {
    snprintf(out, cap, "fake link, %d packets", a->n);
}

int aout_poll(aout *a) { (void)a; return 0; }
