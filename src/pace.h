// SPDX-License-Identifier: AGPL-3.0-or-later
/* The player's clock: when a unit goes to the decoder and when its picture goes to the screen,
 * from the stream's timestamps and the system clock. */
#ifndef JF_PACE_H
#define JF_PACE_H
#include <stdint.h>

#define PACE_JUMP_US 2000000    /* a step between two units larger than this starts anew */
#define PACE_LATE_US 500000     /* this far behind the clock: do not try to catch up */
#define PACE_MAX_SPEED_CHANGE 0.05      /* pace_fit changes the speed by at most this part */

typedef struct {
    int started;
    int64_t last_ts;        /* 90 kHz, 33 bits */
    uint64_t base_us;       /* the clock time of position 0 */
    uint64_t pos_ticks;     /* stream time since base, in 90 kHz ticks: no rounding adds up */
    double scale;           /* clock time for each stream time; 0 means 1 (set by pace_fit) */
    unsigned restarts;      /* jumps and late starts, the first unit not counted */
    uint64_t lead_us;       /* set before the first unit: the first unit, and each one after a restart, waits this long,
                             * so that data collects ahead of the clock */
} pace_state;

/* The time in µs to wait from now_us until the unit with this timestamp is due (0: now).
 * Timestamps wrap at 33 bits. */
uint64_t pace_wait(pace_state *p, int64_t ts90k, uint64_t now_us);
/* How far behind its due time the last unit is at now_us, in µs (0: not late). */
uint64_t pace_late(const pace_state *p, uint64_t now_us);
/* The clock time for another timestamp near the last unit's (its presentation time). */
uint64_t pace_time_of(const pace_state *p, int64_t ts90k);
/* After a pause: the last unit's time is now_us, the next one follows a picture time later. */
void pace_resume(pace_state *p, uint64_t now_us);
/* Stream time of the last unit, in µs since the first. */
uint64_t pace_position(const pace_state *p);
/* Changes the speed so that a picture of frame_ticks lasts a whole number of screen refreshes
 * (as Kodi's "sync playback to display" does): a 23.976 Hz film on a 100 Hz panel runs 4 %
 * faster, each picture for 4 refreshes. Leaves the speed alone when the change would be larger
 * than PACE_MAX_SPEED_CHANGE. Returns the speed (1: unchanged). */
double pace_fit(pace_state *p, int64_t frame_ticks, double refresh_hz, uint64_t now_us);

#endif
