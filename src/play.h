// SPDX-License-Identifier: AGPL-3.0-or-later
/* Plays an MPEG-TS stream from an HTTP URL: the pictures on the video output, timed against the
 * clock, and the sound on a Bluetooth speaker, timed to the pictures. One thread reads the
 * stream, the caller's thread shows the pictures, a third one plays the sound. */
#ifndef JF_PLAY_H
#define JF_PLAY_H
#include <signal.h>
#include <stdint.h>
#include "audio.h"
#include "ts.h"

/* Besides these, play_run can return an HTTP_E_* value of http.h. */
enum {
    PLAY_STOPPED = 1,           /* the stop flag ended it */
    PLAY_E_STATUS = -40,        /* the server answered with an error status (play_stats.http_status) */
    PLAY_E_NO_VIDEO = -41,      /* the stream ended before a picture could start */
    PLAY_E_CODEC = -42,         /* not H.264 */
    PLAY_E_SIZE = -43,          /* larger than the decoder takes, or interlaced */
    PLAY_E_OUTPUT = -44,        /* the decoder or the screen's video plane is not free */
    PLAY_E_CHANGED = -45,       /* the picture size changed in the stream */
};

#define PLAY_LATE_US 10000        /* a quarter of a picture's time at 24 pictures per second */

typedef struct {
    int width, height;
    unsigned long long units;       /* video units from the stream */
    unsigned long long submitted;   /* given to the decoder */
    unsigned long long dropped;     /* before the first keyframe, or after a refusal */
    unsigned long long shown;       /* pictures on the screen */
    unsigned long long misordered;  /* of those, out of display order */
    unsigned long long gaps[5];     /* see vout_gaps */
    unsigned long long overdue, worst_overdue_us;   /* see vout_overdue */
    uint64_t position_us;           /* stream time played since the start or the last seek */
    uint64_t at_us;                 /* the position in the item: where the stream started, and what was played */
    unsigned seeks;
    int waiting;                    /* a stream was asked for and its first picture has no time yet */
    uint64_t first_show_us;         /* the clock time (CLOCK_MONOTONIC) of the stream's first picture on the screen */
    unsigned restarts;              /* timing started anew: jumps, late data */
    double speed;                   /* 1, or what the fit to the screen's refresh rate chose */
    double refresh_hz;
    unsigned long long late;        /* units that reached the decoder more than PLAY_LATE_US after their time */
    uint64_t max_late_us;
    int http_status;
    ts_stats ts;
    int sound;                      /* 0 none asked for, 1 played, -1 failed or lost (sound_note says why) */
    char sound_note[120];
    audio_stats audio;
} play_stats;

typedef struct {
    const char *url;                /* the stream, when source is NULL */
    /* The URL of the stream from a position of the item, for the start and for each seek; 0, or
     * not 0 when there is none. Called on the caller's thread. */
    int (*source)(void *user, long start_s, char *url, size_t cap);
    long start_s;                   /* where the item starts (source) */
    volatile sig_atomic_t *seek_s;  /* a seek: set it to the second of the item; the player takes it and sets -1. May be NULL */
    const char *headers;            /* for the request, may be NULL */
    const volatile sig_atomic_t *stop;
    const volatile sig_atomic_t *paused;    /* while not 0 no unit goes to the decoder; may be NULL */
    int reorder;                    /* see vout_open */
    int lead_ms;                    /* data to collect before the first picture and after a stall */
    int seek_lead_ms;               /* the same for the stream after a seek; 0: lead_ms */
    int decode_ms;                  /* from a unit's decode time to its picture's time on the screen: what the decoder
                                     * needs to decode and to put the pictures in order */
    int fit_display;                /* change the speed so that a picture lasts whole screen refreshes */
    const char *speaker;            /* the Bluetooth address of a paired speaker; NULL or "": no sound */
    int audio_delay_ms;             /* from a packet to the sound, for a speaker that does not report it */
    const volatile sig_atomic_t *volume;    /* the sound's volume in percent, read for each frame; NULL: 100 */
    size_t queue_bytes;             /* stream data kept ahead of the players */
    int timeout_ms;                 /* 0: 15 s without data ends the stream */
    void (*progress)(void *user, const play_stats *st);     /* about once a second, may be NULL */
    void (*note)(void *user, const char *text);             /* a line for the log, may be NULL */
    const char *title;              /* for a speaker that shows it; may be NULL */
    void (*media_key)(void *user, int key);                 /* a media button of the speaker (AVRCP_KEY_ of avrcp.h), from the sound thread; may be NULL */
    void *user;
} play_opts;

/* 0 at the end of the stream, PLAY_STOPPED, or an error. st is filled in every case. */
int play_run(const play_opts *o, play_stats *st);
const char *play_strerror(int err);

#endif
