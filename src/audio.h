// SPDX-License-Identifier: AGPL-3.0-or-later
/* The sound of a stream: AAC frames in, a timed A2DP stream out. Each frame comes with the time
 * at which it must be heard; the module decodes it, changes its rate for the speed and for the
 * sink, and sends the packets when they are due. */
#ifndef JF_AUDIO_H
#define JF_AUDIO_H
#include <signal.h>
#include <stddef.h>
#include <stdint.h>

#define AUDIO_RESYNC_US 80000       /* farther than this from its time: the stream starts anew there */
#define AUDIO_MAX_TRIM 0.005        /* smaller errors go away by a rate change of at most this part */
#define AUDIO_STALL_US 150000       /* a packet this late (a stalled link): start anew, no burst */

typedef struct {
    int rate_in, channels;          /* of the stream, 0 before the first frame */
    int rate_out, bitpool;
    int delay_ms;                   /* from a packet to the sound, as used */
    int delay_reported;             /* 1: the sink reported it, 0: the default */
    unsigned long long frames;      /* AAC frames decoded */
    unsigned long long bad;         /* not decoded */
    unsigned long long late;        /* left out: their time was over */
    unsigned long long starts;      /* times the timing started anew, the first included */
    unsigned long long packets;     /* sent */
    unsigned long long lost;        /* not taken by the link in time */
    char link[360];                 /* see aout_describe */
} audio_stats;

typedef struct audio audio;

/* Connects to the sink. delay_ms: used when the sink does not report its delay. NULL with a text
 * in err when there is no sound. */
audio *audio_open(const char *address, int delay_ms, char *err, size_t err_cap);
/* One ADTS frame whose first sample must be heard at heard_us (monotonic clock), played at speed
 * (1: as recorded). Returns after its packets went out, which is when they are due; *quit ends
 * the wait. 0, or -1 when the sink is gone. */
int audio_frame(audio *a, const uint8_t *frame, size_t len, uint64_t heard_us, double speed, const volatile sig_atomic_t *quit);
/* The volume in percent, 0 to 100 (100: as the stream has it). From the thread that gives the frames. */
void audio_set_volume(audio *a, int percent);
/* The speaker's media buttons: audio_state tells it that the film plays or is paused, and the
 * title; audio_key gives the next button that it pressed (AVRCP_KEY_ of avrcp.h), or 0. From the
 * thread that gives the frames. */
void audio_state(audio *a, int playing, const char *title);
int audio_key(audio *a);
/* The next frame starts the timing anew (after a pause). */
void audio_restart(audio *a);
/* Call it while no frame is given (a pause): the speaker's questions get their answers. 0, or -1
 * when the sink is gone. */
int audio_idle(audio *a);
const audio_stats *audio_get_stats(audio *a);
void audio_close(audio *a);

#endif
