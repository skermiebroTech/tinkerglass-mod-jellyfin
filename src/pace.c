// SPDX-License-Identifier: AGPL-3.0-or-later
#include "pace.h"

static uint64_t scaled(const pace_state *p, uint64_t ticks) {
    double us = (double)ticks * (100.0 / 9.0) * (p->scale > 0 ? p->scale : 1.0);
    return (uint64_t)(us + 0.5);
}

static uint64_t due(const pace_state *p) { return p->base_us + scaled(p, p->pos_ticks); }

static void restart(pace_state *p, uint64_t now_us) {
    p->base_us = now_us + p->lead_us - scaled(p, p->pos_ticks);
}

/* the difference of two timestamps as a signed 33-bit number: correct across the wrap */
static int64_t diff33(int64_t a, int64_t b) {
    int64_t d = (a - b) & ((1LL << 33) - 1);
    return d & (1LL << 32) ? d - (1LL << 33) : d;
}

uint64_t pace_wait(pace_state *p, int64_t ts90k, uint64_t now_us) {
    if (!p->started) {
        p->started = 1;
        p->pos_ticks = 0;
        p->base_us = now_us + p->lead_us;
        p->last_ts = ts90k;
        return p->lead_us;
    }
    int64_t d = diff33(ts90k, p->last_ts);
    p->last_ts = ts90k;
    if (d < 0 || d > PACE_JUMP_US / 100 * 9) {
        /* a seek or a damaged timestamp: this unit is due now, the stream time does not jump */
        p->restarts++;
        restart(p, now_us);
        return p->lead_us;
    }
    p->pos_ticks += (uint64_t)d;
    uint64_t t = due(p);
    if (t > now_us) return t - now_us;
    if (now_us - t > PACE_LATE_US) {
        p->restarts++;
        restart(p, now_us);
        return p->lead_us;
    }
    return 0;
}

uint64_t pace_late(const pace_state *p, uint64_t now_us) {
    uint64_t t = due(p);
    return p->started && now_us > t ? now_us - t : 0;
}

uint64_t pace_time_of(const pace_state *p, int64_t ts90k) {
    int64_t d = diff33(ts90k, p->last_ts);
    if (d < 0 && (uint64_t)-d > p->pos_ticks) return p->base_us;
    return p->base_us + scaled(p, p->pos_ticks + (uint64_t)d);
}

void pace_resume(pace_state *p, uint64_t now_us) {
    if (p->started) p->base_us = now_us - scaled(p, p->pos_ticks);
}

uint64_t pace_position(const pace_state *p) { return p->pos_ticks * 100 / 9; }

double pace_fit(pace_state *p, int64_t frame_ticks, double refresh_hz, uint64_t now_us) {
    if (frame_ticks <= 0 || refresh_hz < 1.0) return 1.0;
    double frame_s = (double)frame_ticks / 90000.0;
    double refreshes = (double)(long long)(frame_s * refresh_hz + 0.5);
    if (refreshes < 1.0) return 1.0;
    double scale = refreshes / refresh_hz / frame_s;
    if (scale > 1.0 + PACE_MAX_SPEED_CHANGE || scale < 1.0 - PACE_MAX_SPEED_CHANGE) return 1.0;
    /* the last unit keeps its due time: only what follows runs at the new speed */
    uint64_t t = p->started ? due(p) : now_us;
    p->scale = scale;
    if (p->started) p->base_us = t - scaled(p, p->pos_ticks);
    return 1.0 / scale;
}
