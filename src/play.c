// SPDX-License-Identifier: AGPL-3.0-or-later
#include "play.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "adts.h"
#include "h264.h"
#include "http.h"
#include "pace.h"
#include "uq.h"
#include "vout.h"

#define TICKS_33 ((1LL << 33) - 1)

typedef struct {
    const play_opts *o;
    play_stats *st;
    http_resp *resp;
    ts_demux *ts;
    vout *out;
    uq *q;
    const char *url;
    audio *snd;
    volatile sig_atomic_t quit;     /* set by the picture thread: the other two end */
    volatile sig_atomic_t err;      /* ends the request */
    int http_err;
    pthread_mutex_t clock;          /* for the next three: the sound thread reads them */
    pace_state pace;
    int clock_ready;                /* the speed is chosen: the sound can start */
    int clock_paused;
    int need_key;                   /* units are dropped until the next keyframe */
    int64_t prev_dts;
    int fitted;
    uint64_t last_progress;
    uint64_t base_us;               /* the item's position at the start of this stream */
    int new_stream;                 /* the next picture is the first of a stream */
    int64_t pts_shift;              /* added to the timestamps for the decoder: they rise across a seek, so the output
                                     * keeps each picture's own time */
    uint64_t pts_high;
    uint64_t t_seek, t_url, t_body, t_key;      /* the stages of a stream's start, for the log */
    long seek_to;
} player;

static uint64_t clock_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}

static int seeking(const player *p) { return p->o->seek_s && *p->o->seek_s >= 0; }
/* This stream ends: the user stopped, a seek asks for another one, or the picture thread said so. */
static int stopped(const player *p) { return (p->o->stop && *p->o->stop) || p->quit || seeking(p); }
static int paused(const player *p) { return p->o->paused && *p->o->paused; }

static void progress(player *p, uint64_t now) {
    if (now - p->last_progress < 1000000) return;
    p->last_progress = now;
    pthread_mutex_lock(&p->clock);
    p->st->position_us = pace_position(&p->pace);
    p->st->at_us = p->base_us + p->st->position_us;
    pthread_mutex_unlock(&p->clock);
    if (p->out) p->st->shown = vout_shown(p->out);
    if (p->o->progress) p->o->progress(p->o->user, p->st);
}

static int open_output(player *p, const uq_unit *u) {
    h264_sps sps;
    if (h264_find_sps(u->data, u->len, &sps) != 1) return 0;       /* a keyframe without its header: wait for the next */
    p->st->width = sps.width;
    p->st->height = sps.height;
    if (sps.interlaced || sps.width < 16 || sps.height < 16 || sps.width > VOUT_MAX_W || sps.height > VOUT_MAX_H) return PLAY_E_SIZE;
    /* the decoder holds the reference pictures, the display those on their way to the screen */
    int frames = sps.refs + 8;
    p->out = vout_open(0, sps.width, sps.height, frames < 10 ? 10 : frames > 20 ? 20 : frames, p->o->reorder);
    return p->out ? 0 : PLAY_E_OUTPUT;
}

/* One video unit: waits for its time, then gives it to the decoder. */
static void picture(player *p, const uq_unit *u) {
    if (u->stream_type != TS_TYPE_H264) { p->err = PLAY_E_CODEC; return; }
    p->st->units++;
    int key = ts_is_keyframe(u->stream_type, u->data, u->len);
    if (p->need_key && !key) { p->st->dropped++; return; }
    if (!p->out) {
        p->err = open_output(p, u);
        if (p->err || !p->out) { p->st->dropped++; return; }
    } else if (key) {
        h264_sps sps;
        if (h264_find_sps(u->data, u->len, &sps) == 1 && (sps.width != p->st->width || sps.height != p->st->height)) { p->err = PLAY_E_CHANGED; return; }
    }
    if (p->need_key && !p->t_key) p->t_key = clock_us();
    p->need_key = 0;
    int64_t ts = u->dts != TS_NO_PTS ? u->dts : 0;
    if (paused(p)) {
        /* the queue fills and the reader waits, so the server waits; the pictures in the decoder stay there */
        pthread_mutex_lock(&p->clock);
        p->clock_paused = 1;
        pthread_mutex_unlock(&p->clock);
        while (paused(p) && !stopped(p)) usleep(20000);
        pthread_mutex_lock(&p->clock);
        pace_resume(&p->pace, clock_us());
        p->clock_paused = 0;
        pthread_mutex_unlock(&p->clock);
    }
    pthread_mutex_lock(&p->clock);
    /* the first step between two units is the picture time: fit the speed to the screen once */
    if (p->o->fit_display && !p->fitted && p->st->submitted == 1) {
        p->fitted = 1;
        p->st->refresh_hz = vout_refresh_hz();
        p->st->speed = pace_fit(&p->pace, ts - p->prev_dts, p->st->refresh_hz, clock_us());
    }
    pthread_mutex_unlock(&p->clock);
    p->prev_dts = ts;
    for (;;) {
        pthread_mutex_lock(&p->clock);
        uint64_t wait = pace_wait(&p->pace, ts, clock_us());
        if (p->fitted || !p->o->fit_display) p->clock_ready = 1;
        pthread_mutex_unlock(&p->clock);
        if (!wait || stopped(p)) break;
        usleep(wait > 50000 ? 50000 : (useconds_t)wait);
        /* short sleeps: the stop flag is seen soon; the same timestamp asks for the rest of the wait */
        progress(p, clock_us());
    }
    if (stopped(p)) return;
    pthread_mutex_lock(&p->clock);
    uint64_t late = pace_late(&p->pace, clock_us());
    uint64_t show = pace_time_of(&p->pace, u->pts != TS_NO_PTS ? u->pts : ts) + (uint64_t)(p->o->decode_ms > 0 ? p->o->decode_ms : 0) * 1000;
    pthread_mutex_unlock(&p->clock);
    if (late > PLAY_LATE_US) p->st->late++;
    if (late > p->st->max_late_us) p->st->max_late_us = late;
    uint64_t pts_us = u->pts != TS_NO_PTS ? (uint64_t)u->pts * 100 / 9 : 0;
    if (p->new_stream) {
        p->new_stream = 0;
        p->st->waiting = 0;
        p->st->first_show_us = show;
        p->last_progress = 0;       /* the caller learns it now */
        if (p->o->note && p->t_seek) {
            char line[200];
            uint64_t now = clock_us();
            snprintf(line, sizeof line, "start at %ld s: address after %d ms, answer %d, first key picture %d, to the decoder %d, on the screen %d",
                     p->seek_to, (int)((p->t_url - p->t_seek) / 1000), (int)((p->t_body - p->t_seek) / 1000), (int)((p->t_key - p->t_seek) / 1000),
                     (int)((now - p->t_seek) / 1000), (int)((show > p->t_seek ? show - p->t_seek : 0) / 1000));
            p->o->note(p->o->user, line);
        }
        if (p->st->submitted) p->pts_shift = (int64_t)(p->pts_high + 10000000) - (int64_t)pts_us;
    }
    pts_us = (uint64_t)((int64_t)pts_us + p->pts_shift);
    if (pts_us > p->pts_high) p->pts_high = pts_us;
    if (vout_submit(p->out, u->data, u->len, pts_us, show) == 0) {
        p->st->submitted++;
    } else {
        p->st->dropped++;
        p->need_key = 1;
    }
    progress(p, clock_us());
}

/* The sound thread: each AAC frame of a unit gets the time of the picture with its timestamp. */
static void media_keys(player *p) {
    int k;
    while ((k = audio_key(p->snd)) != 0)
        if (p->o->media_key) p->o->media_key(p->o->user, k);
}

static void *sound_main(void *arg) {
    player *p = arg;
    int lost = 0;
    while (!lost && !stopped(p)) {
        uq_unit *u = uq_pop(p->q, TS_AUDIO, 50);
        if (!u) {
            if (uq_done(p->q, TS_AUDIO)) break;
            continue;
        }
        int64_t pts = u->pts;
        adts_frame f;
        for (size_t off = 0; pts != TS_NO_PTS && !lost && off < u->len && adts_parse(u->data + off, u->len - off, &f) == 1; off += f.len) {
            uint64_t heard = 0;
            double speed = 1.0;
            int waited = 0;
            for (;;) {
                if (stopped(p)) break;
                pthread_mutex_lock(&p->clock);
                int ready = p->clock_ready && !p->clock_paused && !paused(p);
                if (ready) {
                    heard = pace_time_of(&p->pace, pts) + (uint64_t)(p->o->decode_ms > 0 ? p->o->decode_ms : 0) * 1000;
                    if (p->pace.scale > 0) speed = 1.0 / p->pace.scale;
                }
                pthread_mutex_unlock(&p->clock);
                if (ready) break;
                waited = 1;
                /* the speaker hears of a pause, not of a wait for data */
                if (paused(p)) audio_state(p->snd, 0, p->o->title);
                if (audio_idle(p->snd) < 0) {
                    lost = 1;
                    break;
                }
                media_keys(p);
                usleep(10000);
            }
            if (stopped(p) || lost) break;
            if (waited) audio_restart(p->snd);
            if (p->o->volume) audio_set_volume(p->snd, *p->o->volume);
            audio_state(p->snd, 1, p->o->title);
            if (audio_frame(p->snd, u->data + off, f.len, heard, speed, &p->quit) < 0) lost = 1;
            media_keys(p);
            pts = (pts + (int64_t)f.samples * 90000 / f.rate) & TICKS_33;
        }
        free(u);
    }
    if (lost) {
        /* the film goes on without sound */
        uq_ignore(p->q, TS_AUDIO);
        p->st->sound = -1;
        snprintf(p->st->sound_note, sizeof p->st->sound_note, "the speaker ended the stream or the link is gone");
    }
    return NULL;
}

static void on_unit(void *user, const ts_unit *u) {
    player *p = user;
    if (p->err || stopped(p)) return;
    if (u->kind == TS_AUDIO && (!p->snd || u->stream_type != TS_TYPE_AAC)) return;
    uq_push(p->q, u);
}

static int on_body(void *user, const uint8_t *data, size_t len) {
    player *p = user;
    if (p->resp->status != 200) { p->err = PLAY_E_STATUS; return 1; }
    if (!p->t_body) p->t_body = clock_us();
    ts_feed(p->ts, data, len);
    return p->err || stopped(p);
}

static void *reader_main(void *arg) {
    player *p = arg;
    http_req req = { .headers = p->o->headers, .timeout_ms = p->o->timeout_ms ? p->o->timeout_ms : 15000, .stop = &p->quit };
    p->http_err = http_request(p->url, &req, p->resp, on_body, p);
    if (!p->http_err) ts_flush(p->ts);
    uq_end(p->q);
    return NULL;
}

/* One stream, from its request to its end, a stop or a seek. */
static void play_stream(player *p, const char *url, http_resp *resp) {
    const play_opts *o = p->o;
    play_stats *st = p->st;
    pthread_t reader, sound;
    pthread_attr_t attr;
    double scale = p->pace.scale;
    memset(resp, 0, sizeof *resp);
    memset(&p->pace, 0, sizeof p->pace);
    p->pace.scale = scale;      /* the speed that fits the screen stays */
    int lead_ms = st->seeks && o->seek_lead_ms > 0 ? o->seek_lead_ms : o->lead_ms;
    p->pace.lead_us = lead_ms > 0 ? (uint64_t)lead_ms * 1000 : 0;
    st->waiting = 1;
    if (o->progress) o->progress(o->user, st);
    p->quit = 0;
    p->http_err = 0;
    p->need_key = 1;
    p->new_stream = 1;
    p->clock_ready = p->clock_paused = 0;
    p->url = url;
    p->ts = ts_open(on_unit, p);
    p->q = uq_open(o->queue_bytes ? o->queue_bytes : 4u << 20);
    if (!p->ts || !p->q) {
        p->err = HTTP_E_IO;
        goto out;
    }
    if (p->snd) audio_restart(p->snd);
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 1u << 20);
    if (pthread_create(&reader, &attr, reader_main, p)) {
        pthread_attr_destroy(&attr);
        p->err = HTTP_E_IO;
        goto out;
    }
    int has_sound = p->snd && st->sound > 0 && pthread_create(&sound, &attr, sound_main, p) == 0;
    pthread_attr_destroy(&attr);

    while (!p->err && !stopped(p)) {
        uq_unit *u = uq_pop(p->q, TS_VIDEO, 50);
        if (u) {
            picture(p, u);
            free(u);
        } else if (uq_done(p->q, TS_VIDEO)) {
            break;
        } else {
            progress(p, clock_us());
        }
    }
    p->t_seek = clock_us();
    if (!p->err && !stopped(p) && p->out) usleep(300000);     /* the last pictures reach the screen, the last sound goes out */
    p->quit = 1;
    uq_close(p->q);
    pthread_join(reader, NULL);
    if (has_sound) pthread_join(sound, NULL);
    st->http_status = resp->status;
    st->ts = *ts_get_stats(p->ts);
    pthread_mutex_lock(&p->clock);
    st->position_us = pace_position(&p->pace);
    st->at_us = p->base_us + st->position_us;
    st->restarts += p->pace.restarts;
    pthread_mutex_unlock(&p->clock);
out:
    if (p->ts) ts_close(p->ts);
    uq_free(p->q);
    p->ts = NULL;
    p->q = NULL;
}

int play_run(const play_opts *o, play_stats *st) {
    http_resp resp;
    char url[1024];
    memset(st, 0, sizeof *st);
    st->speed = 1.0;
    player p = { .o = o, .st = st, .resp = &resp };
    long start_s = o->source ? o->start_s : 0;
    p.t_seek = clock_us();
    p.seek_to = start_s;
    if (o->source ? o->source(o->user, start_s, url, sizeof url) != 0 : (size_t)snprintf(url, sizeof url, "%s", o->url) >= sizeof url) return HTTP_E_URL;
    pthread_mutex_init(&p.clock, NULL);
    /* before the request: the link to a speaker takes seconds, and the server sends from the start */
    if (o->speaker && o->speaker[0]) {
        p.snd = audio_open(o->speaker, o->audio_delay_ms, st->sound_note, sizeof st->sound_note);
        st->sound = p.snd ? 1 : -1;
    }
    int result;
    for (;;) {
        p.base_us = (uint64_t)(start_s > 0 ? start_s : 0) * 1000000u;
        p.t_url = clock_us();
        p.t_body = p.t_key = 0;
        play_stream(&p, url, &resp);
        int user_stop = o->stop && *o->stop;
        if (p.err) result = p.err;
        else if (user_stop) result = PLAY_STOPPED;
        else if (seeking(&p) && o->source) {
            /* the same decoder takes the new stream: it starts with a keyframe of the same size */
            start_s = (long)*o->seek_s;
            p.seek_to = start_s;
            *o->seek_s = -1;
            st->seeks++;
            if (o->source(o->user, start_s, url, sizeof url) == 0) continue;
            result = HTTP_E_URL;
        } else if (p.http_err) result = p.http_err;
        else if (resp.status != 200) result = PLAY_E_STATUS;
        else result = p.out && st->submitted ? 0 : PLAY_E_NO_VIDEO;
        break;
    }
    if (o->seek_s) *o->seek_s = -1;
    if (p.out) {
        st->shown = vout_shown(p.out);
        st->misordered = vout_misordered(p.out);
        vout_gaps(p.out, st->gaps);
        vout_overdue(p.out, &st->overdue, &st->worst_overdue_us);
    }
    if (p.snd) {
        st->audio = *audio_get_stats(p.snd);
        audio_close(p.snd);
    }
    pthread_mutex_destroy(&p.clock);
    return result;
}

const char *play_strerror(int err) {
    switch (err) {
    case PLAY_E_STATUS: return "the server reported an error";
    case PLAY_E_NO_VIDEO: return "the stream has no video that can be played";
    case PLAY_E_CODEC: return "the video is not H.264";
    case PLAY_E_SIZE: return "the video is too large or interlaced";
    case PLAY_E_OUTPUT: return "the decoder or the screen is in use";
    case PLAY_E_CHANGED: return "the picture size changed";
    }
    return http_strerror(err);
}
