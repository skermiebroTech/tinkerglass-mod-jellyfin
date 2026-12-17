// SPDX-License-Identifier: AGPL-3.0-or-later
/* MPEG-TS demultiplexer for one program: one video and one audio elementary stream, as a
 * transcoding server sends them. Input in pieces of any size; output one PES payload at a time
 * (for video from ffmpeg's muxer that is one access unit in Annex B). */
#ifndef JF_TS_H
#define JF_TS_H
#include <stddef.h>
#include <stdint.h>

enum { TS_VIDEO = 1, TS_AUDIO = 2 };
/* stream_type values of the PMT that the demultiplexer takes */
enum { TS_TYPE_MP3 = 0x03, TS_TYPE_MP3_2 = 0x04, TS_TYPE_AAC = 0x0f, TS_TYPE_H264 = 0x1b, TS_TYPE_HEVC = 0x24, TS_TYPE_AC3 = 0x81 };
#define TS_NO_PTS INT64_MIN

typedef struct {
    int kind;               /* TS_VIDEO or TS_AUDIO */
    int stream_type;        /* TS_TYPE_* */
    int64_t pts, dts;       /* 90 kHz, 33 bits as sent (no unwrap); TS_NO_PTS when absent; dts = pts without a DTS */
    const uint8_t *data;    /* valid during the callback only */
    size_t len;
} ts_unit;

typedef void (*ts_unit_cb)(void *user, const ts_unit *unit);

typedef struct {
    uint64_t packets;       /* TS packets taken */
    uint64_t resyncs;       /* times the 0x47 sync byte was lost */
    uint64_t cc_errors;     /* continuity counter gaps (packets lost) */
    uint64_t dropped;       /* PES packets dropped: incomplete, damaged or too large */
    int video_type, audio_type;   /* 0 until the PMT was read */
} ts_stats;

typedef struct ts_demux ts_demux;

ts_demux *ts_open(ts_unit_cb cb, void *user);
void ts_feed(ts_demux *d, const uint8_t *data, size_t len);
/* Emits the PES packets still in assembly (the end of the stream). */
void ts_flush(ts_demux *d);
/* Forgets what is in assembly and the continuity state (after a seek); keeps the PMT. */
void ts_reset(ts_demux *d);
void ts_close(ts_demux *d);
const ts_stats *ts_get_stats(const ts_demux *d);

/* 1 when the Annex B access unit holds a picture that decoding can start at (H.264 IDR,
 * HEVC IRAP), 0 otherwise. */
int ts_is_keyframe(int stream_type, const uint8_t *data, size_t len);

#endif
