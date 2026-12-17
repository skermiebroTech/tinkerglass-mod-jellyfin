// SPDX-License-Identifier: AGPL-3.0-or-later
#include "avdtp.h"
#include <string.h>

/* A2DP 1.3, 4.3.2: the SBC codec information elements */
#define SBC_48K 0x10
#define SBC_44K 0x20
#define SBC_JOINT 0x01
#define SBC_16_BLOCKS 0x10
#define SBC_8_BANDS 0x04
#define SBC_LOUDNESS 0x01
/* the bit pools that A2DP recommends for high quality joint stereo */
#define BITPOOL_48K 51
#define BITPOOL_44K 53

size_t avdtp_header(uint8_t *out, int label, int msg_type, int signal) {
    out[0] = (uint8_t)((label & 15) << 4 | (msg_type & 3));
    out[1] = (uint8_t)(signal & 63);
    return 2;
}

int avdtp_sinks(const uint8_t *payload, size_t len, int *seids, int max) {
    int n = 0;
    for (size_t i = 0; i + 1 < len && n < max; i += 2) {
        int in_use = payload[i] & 2, media = payload[i + 1] >> 4, sink = payload[i + 1] & 8;
        if (!in_use && media == 0 && sink) seids[n++] = payload[i] >> 2;
    }
    return n;
}

void avdtp_read_caps(const uint8_t *payload, size_t len, avdtp_caps *caps) {
    memset(caps, 0, sizeof *caps);
    for (size_t i = 0; i + 1 < len;) {
        int category = payload[i];
        size_t n = payload[i + 1];
        const uint8_t *v = payload + i + 2;
        if (i + 2 + n > len) break;
        if (category == 8) caps->delay_reporting = 1;
        /* media codec: media type, codec type (0: SBC), then the codec's own elements */
        if (category == 7 && n >= 6 && (v[0] >> 4) == 0 && v[1] == 0 && !caps->found) {
            caps->found = 1;
            caps->rates_modes = v[2];
            caps->blocks_bands_alloc = v[3];
            caps->min_bitpool = v[4];
            caps->max_bitpool = v[5];
        }
        i += 2 + n;
    }
}

int avdtp_choose(const avdtp_caps *caps, int seid, int delay_reporting, avdtp_config *cfg) {
    memset(cfg, 0, sizeof *cfg);
    if (!caps->found || seid < 1 || seid > 62) return -1;
    if (!(caps->rates_modes & SBC_JOINT)) return -1;
    if ((caps->blocks_bands_alloc & (SBC_16_BLOCKS | SBC_8_BANDS | SBC_LOUDNESS)) != (SBC_16_BLOCKS | SBC_8_BANDS | SBC_LOUDNESS)) return -1;
    uint8_t rate_bit;
    if (caps->rates_modes & SBC_48K) {
        rate_bit = SBC_48K;
        cfg->rate = 48000;
        cfg->bitpool = BITPOOL_48K;
    } else if (caps->rates_modes & SBC_44K) {
        rate_bit = SBC_44K;
        cfg->rate = 44100;
        cfg->bitpool = BITPOOL_44K;
    } else {
        return -1;
    }
    if (cfg->bitpool > caps->max_bitpool) cfg->bitpool = caps->max_bitpool;
    if (cfg->bitpool < caps->min_bitpool || cfg->bitpool < 2) return -1;
    uint8_t *r = cfg->request;
    size_t n = 0;
    r[n++] = (uint8_t)(seid << 2);
    r[n++] = AVDTP_LOCAL_SEID << 2;
    r[n++] = 1;                         /* media transport */
    r[n++] = 0;
    r[n++] = 7;                         /* media codec */
    r[n++] = 6;
    r[n++] = 0;                         /* audio */
    r[n++] = 0;                         /* SBC */
    r[n++] = rate_bit | SBC_JOINT;
    r[n++] = SBC_16_BLOCKS | SBC_8_BANDS | SBC_LOUDNESS;
    r[n++] = (uint8_t)(caps->min_bitpool > 2 ? caps->min_bitpool : 2);
    r[n++] = (uint8_t)cfg->bitpool;
    if (delay_reporting && caps->delay_reporting) {
        r[n++] = 8;
        r[n++] = 0;
    }
    cfg->request_len = n;
    return 0;
}

size_t avdtp_answer(const uint8_t *msg, size_t len, uint8_t *out, size_t cap, int *delay_tenth_ms, int *closed) {
    /* a single packet (no fragments) that is a command */
    if (len < 2 || cap < 16 || (msg[0] & 0x0f) != AVDTP_MSG_COMMAND) return 0;
    int label = msg[0] >> 4, signal = msg[1] & 63;
    const uint8_t *arg = msg + 2;
    size_t n = avdtp_header(out, label, AVDTP_MSG_ACCEPT, signal);
    switch (signal) {
    case AVDTP_DISCOVER:
        out[n++] = AVDTP_LOCAL_SEID << 2 | 2;       /* our source, in use */
        out[n++] = 0;                               /* audio, source */
        return n;
    case AVDTP_GET_CAPS:
    case AVDTP_GET_ALL_CAPS:
        out[n++] = 1;
        out[n++] = 0;
        out[n++] = 7;
        out[n++] = 6;
        out[n++] = 0;
        out[n++] = 0;
        out[n++] = SBC_48K | SBC_44K | SBC_JOINT;
        out[n++] = SBC_16_BLOCKS | SBC_8_BANDS | SBC_LOUDNESS;
        out[n++] = 2;
        out[n++] = BITPOOL_44K;
        if (signal == AVDTP_GET_ALL_CAPS) {
            out[n++] = 8;
            out[n++] = 0;
        }
        return n;
    case AVDTP_DELAY_REPORT:
        if (len >= 5 && delay_tenth_ms) *delay_tenth_ms = arg[1] << 8 | arg[2];
        return n;
    case AVDTP_SUSPEND:
        if (closed) *closed = 2;
        return n;
    case AVDTP_CLOSE:
    case AVDTP_ABORT:
        if (closed) *closed = 1;
        return n;
    case AVDTP_SET_CONFIG:
        /* this program configures the stream, not the sink: service category 0, SEP in use */
        n = avdtp_header(out, label, AVDTP_MSG_REJECT, signal);
        out[n++] = 0;
        out[n++] = 0x13;
        return n;
    case AVDTP_OPEN:
        n = avdtp_header(out, label, AVDTP_MSG_REJECT, signal);
        out[n++] = 0x31;                            /* bad state */
        return n;
    case AVDTP_START:
        n = avdtp_header(out, label, AVDTP_MSG_REJECT, signal);
        out[n++] = len > 2 ? arg[0] : 0;
        out[n++] = 0x31;
        return n;
    }
    return avdtp_header(out, label, AVDTP_MSG_GENERAL_REJECT, signal);
}

size_t avdtp_media_header(uint8_t *out, uint16_t seq, uint32_t timestamp, int frames) {
    out[0] = 0x80;                      /* RTP version 2 */
    out[1] = 96;                        /* a dynamic payload type */
    out[2] = (uint8_t)(seq >> 8);
    out[3] = (uint8_t)seq;
    out[4] = (uint8_t)(timestamp >> 24);
    out[5] = (uint8_t)(timestamp >> 16);
    out[6] = (uint8_t)(timestamp >> 8);
    out[7] = (uint8_t)timestamp;
    out[8] = out[9] = out[10] = 0;      /* synchronisation source */
    out[11] = 1;
    out[12] = (uint8_t)(frames & 15);   /* SBC payload header: whole frames only */
    return AVDTP_RTP_HEADER;
}
