// SPDX-License-Identifier: AGPL-3.0-or-later
/* Audio output: an A2DP stream of SBC to a Bluetooth sink. On the goggles src/dev/aout_bt.c. */
#ifndef JF_AOUT_H
#define JF_AOUT_H
#include <stddef.h>
#include <stdint.h>

typedef struct aout aout;
typedef struct {
    int rate;               /* what the sink was configured for: 48000 or 44100 */
    int bitpool;
    int max_packet;         /* the largest media packet, header included */
} aout_info;

/* Connects to the sink (which must be paired and in range) and configures a stream. The stream
 * starts with the first packet: headphones suspend a stream that stays silent for some seconds.
 * NULL with a text in err when that fails. */
aout *aout_open(const char *address, aout_info *info, char *err, size_t err_cap);
/* One media packet (avdtp_media_header and SBC frames): 0, 1 when the link did not take it in
 * time (the packet is lost), -1 when the link is gone or the sink ended the stream. */
int aout_send(aout *a, const uint8_t *packet, size_t len);
/* Answers what the sink asked meanwhile; call it while no packet goes out (a pause). 0, or -1
 * when the link is gone. */
int aout_poll(aout *a);
/* The sink's media buttons. aout_state: the film plays (1) or is paused (0), and its title; the
 * sink is told so. aout_key: the next button that the sink pressed (AVRCP_KEY_ of avrcp.h), 0
 * when there is none. Both from the thread that sends. */
void aout_state(aout *a, int playing, const char *title);
/* The volume in percent. 1 when the sink sets the loudness itself, 0 when the samples must
 * carry it. aout_key gives AVRCP_KEY_VOLUME plus a percentage when the sink changed it. */
int aout_volume(aout *a, int percent);
int aout_key(aout *a);
/* The sink's own delay from a packet to the sound, in ms; -1 when it did not report one. */
int aout_delay_ms(const aout *a);
/* What happened on the link, for the log: times of the connection, the sink's questions, why it ended. */
void aout_describe(const aout *a, char *out, size_t cap);
void aout_close(aout *a);

#endif
