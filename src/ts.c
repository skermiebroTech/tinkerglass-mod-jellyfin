// SPDX-License-Identifier: AGPL-3.0-or-later
#include "ts.h"
#include <stdlib.h>
#include <string.h>

#define TS_PACKET 188
#define PES_MAX (8u << 20)      /* a 4K keyframe at a high bitrate stays far below */
#define PID_NONE 0x2000

typedef struct {
    int pid, kind, stream_type;
    int cc;                     /* last continuity counter, -1: none yet */
    int open;                   /* a PES packet is in assembly */
    int damaged;                /* a packet of it was lost */
    uint8_t *buf;
    size_t len, cap;
    size_t expect;              /* payload bytes announced by PES_packet_length, 0: unbounded */
    int64_t pts, dts;
} stream;

struct ts_demux {
    ts_unit_cb cb;
    void *user;
    uint8_t part[TS_PACKET];    /* a packet split across two feeds */
    size_t part_len;
    uint8_t hunt[2 * TS_PACKET];    /* while the packet boundary is not known */
    size_t hunt_len;
    int synced;
    int pmt_pid;
    stream video, audio;
    ts_stats stats;
};

ts_demux *ts_open(ts_unit_cb cb, void *user) {
    ts_demux *d = calloc(1, sizeof *d);
    if (!d) return NULL;
    d->cb = cb;
    d->user = user;
    d->pmt_pid = PID_NONE;
    d->video.pid = d->audio.pid = PID_NONE;
    d->video.kind = TS_VIDEO;
    d->audio.kind = TS_AUDIO;
    d->video.cc = d->audio.cc = -1;
    return d;
}

void ts_close(ts_demux *d) {
    if (!d) return;
    free(d->video.buf);
    free(d->audio.buf);
    free(d);
}

const ts_stats *ts_get_stats(const ts_demux *d) { return &d->stats; }

static void emit(ts_demux *d, stream *s) {
    if (!s->open) return;
    s->open = 0;
    /* a bounded PES packet that came short is damaged too */
    if (s->damaged || (s->expect && s->len < s->expect) || !s->len) {
        if (s->len || s->damaged) d->stats.dropped++;
        return;
    }
    ts_unit u = { .kind = s->kind, .stream_type = s->stream_type, .pts = s->pts, .dts = s->dts, .data = s->buf, .len = s->len };
    d->cb(d->user, &u);
}

static void hunt(ts_demux *d, int at_end);

void ts_flush(ts_demux *d) {
    if (!d->synced) hunt(d, 1);
    emit(d, &d->video);
    emit(d, &d->audio);
}

void ts_reset(ts_demux *d) {
    d->video.open = d->audio.open = 0;
    d->video.cc = d->audio.cc = -1;
    d->part_len = d->hunt_len = 0;
    d->synced = 0;
}

static int64_t timestamp(const uint8_t *p) {
    return (int64_t)(p[0] >> 1 & 7) << 30 | (int64_t)p[1] << 22 | (int64_t)(p[2] >> 1) << 15 | (int64_t)p[3] << 7 | p[4] >> 1;
}

static void append(ts_demux *d, stream *s, const uint8_t *data, size_t len) {
    if (!s->open || s->damaged) return;
    if (s->len + len > PES_MAX) {
        s->damaged = 1;
        return;
    }
    if (s->len + len > s->cap) {
        size_t cap = s->cap ? s->cap : 65536;
        while (cap < s->len + len) cap *= 2;
        uint8_t *nb = realloc(s->buf, cap);
        if (!nb) {
            s->damaged = 1;
            return;
        }
        s->buf = nb;
        s->cap = cap;
    }
    memcpy(s->buf + s->len, data, len);
    s->len += len;
    /* a bounded packet (audio) is complete with its last byte: no wait for the next one */
    if (s->expect && s->len >= s->expect) {
        s->len = s->expect;
        emit(d, s);
    }
}

static void pes_start(ts_demux *d, stream *s, const uint8_t *p, size_t len) {
    emit(d, s);
    s->len = 0;
    s->damaged = 0;
    s->expect = 0;
    s->pts = s->dts = TS_NO_PTS;
    if (len < 9 || p[0] || p[1] || p[2] != 1) {
        d->stats.dropped++;
        return;
    }
    size_t pes_len = (size_t)p[4] << 8 | p[5];
    int flags = p[7];
    size_t hdr = 9 + (size_t)p[8];
    if (hdr > len) {
        d->stats.dropped++;
        return;
    }
    if ((flags & 0x80) && p[8] >= 5) s->pts = s->dts = timestamp(p + 9);
    if ((flags & 0xc0) == 0xc0 && p[8] >= 10) s->dts = timestamp(p + 14);
    if (pes_len) {
        if (pes_len < 3 + (size_t)p[8]) {
            d->stats.dropped++;
            return;
        }
        s->expect = pes_len - 3 - p[8];
    }
    s->open = 1;
    append(d, s, p + hdr, len - hdr);
}

/* PAT and PMT: a section that starts in this packet and fits in it (ffmpeg's do). */
static void pat(ts_demux *d, const uint8_t *p, size_t len) {
    if (!len) return;
    size_t skip = (size_t)p[0] + 1;
    if (skip + 8 > len) return;
    p += skip;
    len -= skip;
    if (p[0] != 0x00) return;
    size_t sl = (size_t)(p[1] & 0x0f) << 8 | p[2];
    if (sl < 9 || 3 + sl > len) return;
    for (size_t i = 8; i + 4 <= 3 + sl - 4; i += 4) {
        int program = p[i] << 8 | p[i + 1];
        int pid = (p[i + 2] & 0x1f) << 8 | p[i + 3];
        if (program) {
            if (pid != d->pmt_pid) {
                d->pmt_pid = pid;
                d->video.pid = d->audio.pid = PID_NONE;
            }
            return;
        }
    }
}

static int video_type(int t) { return t == TS_TYPE_H264 || t == TS_TYPE_HEVC; }
static int audio_type(int t) { return t == TS_TYPE_AAC || t == TS_TYPE_MP3 || t == TS_TYPE_MP3_2 || t == TS_TYPE_AC3; }

static void pmt(ts_demux *d, const uint8_t *p, size_t len) {
    if (!len) return;
    size_t skip = (size_t)p[0] + 1;
    if (skip + 12 > len) return;
    p += skip;
    len -= skip;
    if (p[0] != 0x02) return;
    size_t sl = (size_t)(p[1] & 0x0f) << 8 | p[2];
    if (sl < 13 || 3 + sl > len) return;
    size_t end = 3 + sl - 4;                     /* before the CRC */
    size_t i = 12 + ((size_t)(p[10] & 0x0f) << 8 | p[11]);
    int vpid = PID_NONE, apid = PID_NONE, vtype = 0, atype = 0;
    for (; i + 5 <= end; i += 5 + ((size_t)(p[i + 3] & 0x0f) << 8 | p[i + 4])) {
        int type = p[i], pid = (p[i + 1] & 0x1f) << 8 | p[i + 2];
        if (vpid == PID_NONE && video_type(type)) { vpid = pid; vtype = type; }
        else if (apid == PID_NONE && audio_type(type)) { apid = pid; atype = type; }
    }
    if (vpid != d->video.pid) { d->video.pid = vpid; d->video.open = 0; d->video.cc = -1; }
    if (apid != d->audio.pid) { d->audio.pid = apid; d->audio.open = 0; d->audio.cc = -1; }
    d->video.stream_type = d->stats.video_type = vtype;
    d->audio.stream_type = d->stats.audio_type = atype;
}

static void packet(ts_demux *d, const uint8_t *p) {
    d->stats.packets++;
    if (p[1] & 0x80) return;                     /* transport error */
    int start = p[1] >> 6 & 1;
    int pid = (p[1] & 0x1f) << 8 | p[2];
    int afc = p[3] >> 4 & 3, cc = p[3] & 15;
    if (!(afc & 1)) return;                      /* no payload */
    size_t off = 4;
    int discontinuity = 0;
    if (afc & 2) {
        size_t al = p[4];
        if (al && (p[5] & 0x80)) discontinuity = 1;
        off = 5 + al;
        if (off >= TS_PACKET) return;
    }
    const uint8_t *payload = p + off;
    size_t len = TS_PACKET - off;
    if (pid == 0) { pat(d, payload, start ? len : 0); return; }
    if (pid == d->pmt_pid) { pmt(d, payload, start ? len : 0); return; }
    stream *s = pid == d->video.pid ? &d->video : pid == d->audio.pid ? &d->audio : NULL;
    if (!s) return;
    if (s->cc >= 0 && !discontinuity) {
        if (cc == s->cc) return;                 /* a repeated packet */
        if (cc != ((s->cc + 1) & 15)) {
            d->stats.cc_errors++;
            if (s->open) s->damaged = 1;
        }
    }
    s->cc = cc;
    if (start) pes_start(d, s, payload, len);
    else append(d, s, payload, len);
}

/* Looks for the packet boundary in the bytes collected: a sync byte with another one a packet
 * later. Takes the packets found and leaves the rest for the normal path. */
static void hunt(ts_demux *d, int at_end) {
    size_t i = 0;
    for (; i + TS_PACKET < d->hunt_len; i++)
        if (d->hunt[i] == 0x47 && d->hunt[i + TS_PACKET] == 0x47) break;
    if (i + TS_PACKET >= d->hunt_len) {
        /* the last packet of a stream has no successor to confirm it */
        if (at_end && d->hunt_len >= TS_PACKET && d->hunt[d->hunt_len - TS_PACKET] == 0x47) packet(d, d->hunt + d->hunt_len - TS_PACKET);
        size_t keep = d->hunt_len < TS_PACKET ? d->hunt_len : TS_PACKET;      /* places not yet checked */
        memmove(d->hunt, d->hunt + d->hunt_len - keep, keep);
        d->hunt_len = at_end ? 0 : keep;
        return;
    }
    d->synced = 1;
    packet(d, d->hunt + i);
    size_t rest = d->hunt_len - i - TS_PACKET;
    memcpy(d->part, d->hunt + i + TS_PACKET, rest);
    d->part_len = rest;
    d->hunt_len = 0;
    if (rest == TS_PACKET) {
        d->part_len = 0;
        packet(d, d->part);
    }
}

void ts_feed(ts_demux *d, const uint8_t *data, size_t len) {
    while (len) {
        if (!d->synced) {
            size_t n = sizeof d->hunt - d->hunt_len < len ? sizeof d->hunt - d->hunt_len : len;
            memcpy(d->hunt + d->hunt_len, data, n);
            d->hunt_len += n;
            data += n;
            len -= n;
            hunt(d, 0);
            continue;
        }
        if (d->part_len) {                       /* complete the split packet */
            size_t n = TS_PACKET - d->part_len < len ? TS_PACKET - d->part_len : len;
            memcpy(d->part + d->part_len, data, n);
            d->part_len += n;
            data += n;
            len -= n;
            if (d->part_len < TS_PACKET) return;
            d->part_len = 0;
            packet(d, d->part);
            continue;
        }
        if (data[0] != 0x47) {
            d->stats.resyncs++;
            d->synced = 0;
            continue;
        }
        if (len < TS_PACKET) {
            memcpy(d->part, data, len);
            d->part_len = len;
            return;
        }
        packet(d, data);
        data += TS_PACKET;
        len -= TS_PACKET;
    }
}

int ts_is_keyframe(int stream_type, const uint8_t *data, size_t len) {
    for (size_t i = 0; i + 4 <= len; i++) {
        if (data[i] || data[i + 1] || data[i + 2] != 1) continue;
        int b = data[i + 3];
        if (stream_type == TS_TYPE_H264) {
            int nal = b & 0x1f;
            if (nal == 5) return 1;
            if (nal == 1) return 0;              /* a non-IDR slice comes first */
        } else if (stream_type == TS_TYPE_HEVC) {
            int nal = b >> 1 & 0x3f;
            if (nal >= 16 && nal <= 21) return 1;
            if (nal < 16) return 0;
        }
        i += 2;
    }
    return 0;
}
