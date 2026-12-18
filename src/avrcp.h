// SPDX-License-Identifier: AGPL-3.0-or-later
/* The media buttons of a Bluetooth speaker: the target side of AVRCP over AVCTP. The speaker
 * sends a button as a command; it asks for the play state so that it knows which button to
 * send. Messages only, no sockets. */
#ifndef JF_AVRCP_H
#define JF_AVRCP_H
#include <stddef.h>
#include <stdint.h>

#define AVCTP_PSM 0x17
enum { AVRCP_KEY_NONE, AVRCP_KEY_PLAY, AVRCP_KEY_PAUSE, AVRCP_KEY_STOP, AVRCP_KEY_NEXT, AVRCP_KEY_PREV, AVRCP_KEY_VOLUME_UP, AVRCP_KEY_VOLUME_DOWN,
       /* the speaker set the volume: this value plus the percentage */
       AVRCP_KEY_VOLUME = 0x100 };
enum { AVRCP_STOPPED, AVRCP_PLAYING, AVRCP_PAUSED };

typedef struct {
    int status;             /* AVRCP_STOPPED... */
    int waits;              /* the label of the speaker's request to hear of the next change, -1: none */
    char title[128];        /* what plays, UTF-8 */
    unsigned commands;      /* messages of the speaker */
    unsigned presses;       /* buttons among them */
    /* the speaker's own volume ("absolute volume"): this side asks to hear of each change */
    int remote;             /* 1: the speaker sets the loudness, -1: it does not do that, 0: not known yet */
    int percent;            /* the volume that both sides have, -1: none yet */
    int want;               /* the volume of this side, to send when it differs */
    int stale;              /* this side's volume from before the speaker's change, until this side has the new one; -1: none */
    int ask, send;          /* commands to send: the request to hear of a change; a volume (-1: none) */
    int label;
    uint8_t asked[12];      /* for the log: the first messages; the code of a button, or of a command of the Bluetooth SIG */
    int asked_n;
} avrcp;

void avrcp_init(avrcp *t);
/* The answer to one message of the speaker, 0 when it gets none. *key: the button that it
 * pressed, or AVRCP_KEY_NONE. */
size_t avrcp_answer(avrcp *t, const uint8_t *in, size_t len, uint8_t *out, size_t cap, int *key);
/* The volume of this side in percent. 1 when the speaker sets the loudness itself (the samples
 * then stay as they are), else 0. */
int avrcp_volume(avrcp *t, int percent);
/* The next command to send to the speaker, 0 when there is none. */
size_t avrcp_next(avrcp *t, uint8_t *out, size_t cap);
/* The play state is status now: the message that tells a speaker which asked for it, or 0. */
size_t avrcp_status(avrcp *t, int status, uint8_t *out, size_t cap);

#endif
