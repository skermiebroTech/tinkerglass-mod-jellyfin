// SPDX-License-Identifier: AGPL-3.0-or-later
/* Video output: access units in, pictures on the goggles' screen. One output for each process:
 * the decoder cannot be closed and opened again on this firmware, the process ends instead. */
#ifndef JF_VOUT_H
#define JF_VOUT_H
#include <stddef.h>
#include <stdint.h>

#define VOUT_MAX_W 1920
#define VOUT_MAX_H 1088
#define VOUT_MAX_UNIT (1u << 20)        /* the decoder's stream buffers */

typedef struct vout vout;
typedef void (*vout_log_fn)(const char *line);

void vout_set_log(vout_log_fn fn);
/* Call once before the process has a second thread: it may fork (a display mode left by a killed
 * program is undone in a child). */
void vout_prepare(void);
/* frames: decoder picture buffers. reorder: pictures leave in display order (B-frames), else each
 * leaves as soon as it is decoded. NULL when the decoder or the screen's video plane is not free. */
vout *vout_open(int hevc, int width, int height, int frames, int reorder);
/* 0, or -1 when the decoder did not take the unit (start again at a keyframe). show_us: the time
 * on the monotonic clock at which the unit's picture goes to the screen; the decoder releases
 * reordered pictures in groups, so the output holds each one until then. */
int vout_submit(vout *v, const uint8_t *unit, size_t len, uint64_t pts_us, uint64_t show_us);
/* Pictures that the decoder released after their time, and the longest such delay in µs. */
void vout_overdue(const vout *v, unsigned long long *count, unsigned long long *worst_us);
/* The screen's refresh rate in Hz, 0 when it is not known. */
double vout_refresh_hz(void);
/* Pictures that reached the screen. */
unsigned long long vout_shown(const vout *v);
/* Pictures that left the decoder with an earlier time than the one before (display order broken). */
unsigned long long vout_misordered(const vout *v);
/* The times between two pictures at the decoder's output, counted in classes:
 * under 10 ms, 10 to 30, 30 to 50, 50 to 70, 70 ms and more. */
#define VOUT_GAP_CLASSES 5
void vout_gaps(const vout *v, unsigned long long out[VOUT_GAP_CLASSES]);

#endif
