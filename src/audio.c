// SPDX-License-Identifier: AGPL-3.0-or-later
#include "audio.h"
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "acodec.h"
#include "aout.h"
#include "avdtp.h"
#include "resample.h"

#define FIFO_FRAMES 8192
#define MAX_PACKET_FRAMES 5     /* 13 ms of sound; a packet of this size fits one radio packet */

struct audio {
    adec *dec;
    senc *enc;
    aout *out;
    aout_info info;
    int default_delay_ms;
    resampler rs;
    int synced;
    volatile sig_atomic_t gain;     /* of 256 */
    uint64_t t0;                /* the time at which output frame 0 goes out */
    uint64_t made, sent;        /* output frames since t0: resampled, in packets */
    int16_t fifo[FIFO_FRAMES * 2];
    size_t fill;                /* frames */
    int per;                    /* SBC frames in a packet */
    uint16_t seq;
    uint32_t rtp_time;
    audio_stats st;
    int16_t pcm[ADEC_MAX_SAMPLES], stereo[2 * 2048];
    uint8_t packet[AVDTP_RTP_HEADER + MAX_PACKET_FRAMES * 512];
};

static uint64_t clock_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}

audio *audio_open(const char *address, int delay_ms, char *err, size_t err_cap) {
    audio *a = calloc(1, sizeof *a);
    if (!a) return NULL;
    a->default_delay_ms = delay_ms;
    a->gain = 256;
    a->dec = adec_open();
    if (!a->dec) {
        strncpy(err, "no AAC decoder", err_cap - 1);
        goto bad;
    }
    a->out = aout_open(address, &a->info, err, err_cap);
    if (!a->out) goto bad;
    a->enc = senc_open(a->info.rate, a->info.bitpool);
    size_t frame = a->enc ? senc_frame_bytes(a->enc) : 0;
    if (!frame || frame > 512 || a->info.max_packet < (int)(AVDTP_RTP_HEADER + frame)) {
        strncpy(err, "no SBC encoder for the speaker's configuration", err_cap - 1);
        goto bad;
    }
    a->per = (a->info.max_packet - AVDTP_RTP_HEADER) / (int)frame;
    if (a->per > MAX_PACKET_FRAMES) a->per = MAX_PACKET_FRAMES;
    a->st.rate_out = a->info.rate;
    a->st.bitpool = a->info.bitpool;
    a->st.delay_ms = delay_ms;
    resample_init(&a->rs);
    return a;
bad:
    if (err_cap) err[err_cap - 1] = 0;
    audio_close(a);
    return NULL;
}

void audio_restart(audio *a) { a->synced = 0; }

void audio_set_volume(audio *a, int percent) {
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    /* a speaker with a volume of its own gets the number, and the samples stay whole; else the
     * square: equal steps then sound like equal steps */
    a->gain = aout_volume(a->out, percent) ? 256 : percent * percent * 256 / 10000;
}

static uint64_t frames_us(const audio *a, uint64_t frames) { return frames * 1000000u / (uint64_t)a->info.rate; }

/* Sends the whole packets that are in the fifo, each at its time. */
static int send_due(audio *a, const volatile sig_atomic_t *quit) {
    size_t need = (size_t)a->per * SBC_FRAME_SAMPLES, used = 0;
    int rc = 0;
    while (a->fill - used >= need && a->synced) {
        size_t n = avdtp_media_header(a->packet, a->seq, a->rtp_time, a->per);
        for (int f = 0; f < a->per; f++) {
            int w = senc_encode(a->enc, a->fifo + 2 * (used + (size_t)f * SBC_FRAME_SAMPLES), a->packet + n, sizeof a->packet - n);
            if (w < 0) return -1;
            n += (size_t)w;
        }
        uint64_t due = a->t0 + frames_us(a, a->sent), now;
        while ((now = clock_us()) < due) {
            if (quit && *quit) return 0;
            usleep(due - now > 20000 ? 20000 : (useconds_t)(due - now));
        }
        used += need;
        a->sent += need;
        a->seq++;
        a->rtp_time += (uint32_t)need;
        if (now - due > AUDIO_STALL_US) {
            /* what collected meanwhile would arrive in one burst and stay late: leave it out */
            a->synced = 0;
            a->st.lost++;
            break;
        }
        rc = aout_send(a->out, a->packet, n);
        if (rc < 0) return -1;
        if (rc > 0) a->st.lost++;
        else a->st.packets++;
    }
    a->fill -= used;
    memmove(a->fifo, a->fifo + 2 * used, a->fill * 2 * sizeof *a->fifo);
    return 0;
}

int audio_frame(audio *a, const uint8_t *frame, size_t len, uint64_t heard_us, double speed, const volatile sig_atomic_t *quit) {
    int rate = 0, channels = 0;
    int n = adec_decode(a->dec, frame, len, a->pcm, &rate, &channels);
    if (n < 0 || n > 2048) {
        a->st.bad++;
        return 0;
    }
    if (n == 0) return 0;
    a->st.frames++;
    a->st.rate_in = rate;
    a->st.channels = channels;
    /* more than two channels: the front pair as it is (the server is asked for stereo) */
    int gain = a->gain;
    for (int i = 0; i < n; i++) {
        a->stereo[2 * i] = (int16_t)(a->pcm[i * channels] * gain / 256);
        a->stereo[2 * i + 1] = (int16_t)(a->pcm[i * channels + (channels > 1)] * gain / 256);
    }
    int reported = aout_delay_ms(a->out);
    a->st.delay_reported = reported >= 0;
    a->st.delay_ms = reported >= 0 ? reported : a->default_delay_ms;
    uint64_t delay = (uint64_t)a->st.delay_ms * 1000;
    uint64_t target = heard_us > delay ? heard_us - delay : 0;
    int64_t err = (int64_t)(a->t0 + frames_us(a, a->made)) - (int64_t)target;
    if (!a->synced || err > AUDIO_RESYNC_US || err < -AUDIO_RESYNC_US) {
        a->synced = 0;
        if (target < clock_us()) {
            a->st.late++;
            return 0;
        }
        a->t0 = target;
        a->made = a->sent = 0;
        a->fill = 0;
        resample_init(&a->rs);
        a->synced = 1;
        a->st.starts++;
        err = 0;
    }
    /* behind its time: fewer output samples for this frame, and the other way */
    double trim = (double)err / 2e6;
    if (trim > AUDIO_MAX_TRIM) trim = AUDIO_MAX_TRIM;
    if (trim < -AUDIO_MAX_TRIM) trim = -AUDIO_MAX_TRIM;
    if (speed < 0.5 || speed > 2.0) speed = 1.0;
    a->rs.step = (double)rate / (double)a->info.rate * speed * (1.0 + trim);
    size_t made = resample_run(&a->rs, a->stereo, (size_t)n, a->fifo + 2 * a->fill, FIFO_FRAMES - a->fill);
    a->fill += made;
    a->made += made;
    return send_due(a, quit);
}

int audio_idle(audio *a) { return aout_poll(a->out); }

void audio_state(audio *a, int playing, const char *title) { aout_state(a->out, playing, title); }

int audio_key(audio *a) { return aout_key(a->out); }

const audio_stats *audio_get_stats(audio *a) {
    aout_describe(a->out, a->st.link, sizeof a->st.link);
    return &a->st;
}

void audio_close(audio *a) {
    if (!a) return;
    if (a->out) aout_close(a->out);
    if (a->enc) senc_close(a->enc);
    if (a->dec) adec_close(a->dec);
    free(a);
}
