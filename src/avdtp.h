// SPDX-License-Identifier: AGPL-3.0-or-later
/* The AVDTP messages of an A2DP source with the SBC codec (Bluetooth AVDTP 1.3, A2DP 1.3):
 * built and read here, sent by the audio output. */
#ifndef JF_AVDTP_H
#define JF_AVDTP_H
#include <stddef.h>
#include <stdint.h>

enum { AVDTP_DISCOVER = 1, AVDTP_GET_CAPS = 2, AVDTP_SET_CONFIG = 3, AVDTP_OPEN = 6, AVDTP_START = 7, AVDTP_CLOSE = 8,
       AVDTP_SUSPEND = 9, AVDTP_ABORT = 10, AVDTP_GET_ALL_CAPS = 12, AVDTP_DELAY_REPORT = 13 };
enum { AVDTP_MSG_COMMAND = 0, AVDTP_MSG_GENERAL_REJECT = 1, AVDTP_MSG_ACCEPT = 2, AVDTP_MSG_REJECT = 3 };
#define AVDTP_PSM 25
#define AVDTP_RTP_HEADER 13         /* RTP header and the SBC payload header */
#define AVDTP_LOCAL_SEID 1
#define SBC_FRAME_SAMPLES 128       /* 16 blocks of 8 subbands */

typedef struct {
    int found;                      /* an SBC audio codec is in the capabilities */
    uint8_t rates_modes;            /* bit masks as sent: sampling frequencies | channel modes */
    uint8_t blocks_bands_alloc;
    int min_bitpool, max_bitpool;
    int delay_reporting;
} avdtp_caps;

typedef struct {
    int rate;                       /* 48000 or 44100 */
    int bitpool;
    uint8_t request[16];            /* the payload of Set Configuration */
    size_t request_len;
} avdtp_config;

/* The header of a single-packet message; returns its length (2). */
size_t avdtp_header(uint8_t *out, int label, int msg_type, int signal);
/* The stream end points of a Discover answer (the bytes after the header) that are audio sinks
 * and not in use: their IDs, at most max. */
int avdtp_sinks(const uint8_t *payload, size_t len, int *seids, int max);
/* The capabilities of a Get (All) Capabilities answer. */
void avdtp_read_caps(const uint8_t *payload, size_t len, avdtp_caps *caps);
/* The configuration for a sink: 48 kHz if it takes it, else 44.1 kHz; joint stereo, 16 blocks,
 * 8 subbands, loudness. 0, or -1 when the sink does not take that. */
int avdtp_choose(const avdtp_caps *caps, int seid, int delay_reporting, avdtp_config *cfg);
/* The answer to a message from the sink: its length, 0 when msg is not a whole command.
 * *delay_tenth_ms is set from a Delay Report (units of 0.1 ms); *closed is set to 1 when the
 * sink ended the stream (Close, Abort) and to 2 when it suspended it (Start opens it again). */
size_t avdtp_answer(const uint8_t *msg, size_t len, uint8_t *out, size_t cap, int *delay_tenth_ms, int *closed);
/* The header of a media packet with frames SBC frames; returns AVDTP_RTP_HEADER. */
size_t avdtp_media_header(uint8_t *out, uint16_t seq, uint32_t timestamp, int frames);

#endif
