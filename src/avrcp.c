// SPDX-License-Identifier: AGPL-3.0-or-later
/* Message layouts: AVCTP 1.4 section 6, AV/C Panel Subunit 1.23 (pass through), AVRCP 1.6
 * section 6 (the vendor dependent commands of the Bluetooth SIG). */
#include "avrcp.h"
#include <string.h>

#define PID_AVRCP 0x110e
enum { C_CONTROL = 0, C_STATUS = 1, C_NOTIFY = 3, R_NOT_IMPLEMENTED = 8, R_ACCEPTED = 9, R_REJECTED = 10, R_STABLE = 12, R_CHANGED = 13, R_INTERIM = 15 };
enum { OP_VENDOR = 0x00, OP_UNIT_INFO = 0x30, OP_SUBUNIT_INFO = 0x31, OP_PASS_THROUGH = 0x7c };
enum { PDU_CAPABILITIES = 0x10, PDU_ATTRIBUTES = 0x20, PDU_PLAY_STATUS = 0x30, PDU_NOTIFY = 0x31, PDU_SET_VOLUME = 0x50 };
enum { EVENT_STATUS = 1, EVENT_TRACK = 2, EVENT_VOLUME = 13 };
#define PANEL 0x48
static const uint8_t SIG[3] = { 0x00, 0x19, 0x58 };

void avrcp_init(avrcp *t) {
    memset(t, 0, sizeof *t);
    t->waits = -1;
    t->percent = t->want = t->send = t->stale = -1;
    t->ask = 1;
}

static int button(int op) {
    switch (op) {
    case 0x44: return AVRCP_KEY_PLAY;
    case 0x46: return AVRCP_KEY_PAUSE;
    case 0x45: return AVRCP_KEY_STOP;
    case 0x4b: case 0x49: return AVRCP_KEY_NEXT;    /* forward, fast forward */
    case 0x4c: case 0x48: return AVRCP_KEY_PREV;    /* backward, rewind */
    case 0x41: return AVRCP_KEY_VOLUME_UP;
    case 0x42: return AVRCP_KEY_VOLUME_DOWN;
    default: return AVRCP_KEY_NONE;
    }
}

/* The head of an answer to a vendor dependent command; the parameters follow at out + 13. */
static size_t vendor_any(uint8_t *out, int head, int ctype, int pdu, size_t params) {
    out[0] = (uint8_t)head;
    out[1] = PID_AVRCP >> 8;
    out[2] = PID_AVRCP & 255;
    out[3] = (uint8_t)ctype;
    out[4] = PANEL;
    out[5] = OP_VENDOR;
    memcpy(out + 6, SIG, 3);
    out[9] = (uint8_t)pdu;
    out[10] = 0;
    out[11] = (uint8_t)(params >> 8);
    out[12] = (uint8_t)params;
    return 13 + params;
}

static size_t vendor(uint8_t *out, int label, int ctype, int pdu, size_t params) { return vendor_any(out, label << 4 | 2, ctype, pdu, params); }

/* The speaker's answer to a command of this side: its volume. */
static void response(avrcp *t, const uint8_t *in, size_t len, int *key) {
    if (len < 14 || in[5] != OP_VENDOR || memcmp(in + 6, SIG, 3) || in[9] != PDU_NOTIFY) return;
    int ctype = in[3] & 15;
    if (ctype == R_REJECTED || ctype == R_NOT_IMPLEMENTED) {
        t->remote = -1;
        return;
    }
    if (len < 15 || in[13] != EVENT_VOLUME || (ctype != R_INTERIM && ctype != R_CHANGED)) return;
    int percent = ((in[14] & 0x7f) * 100 + 63) / 127;
    t->remote = 1;
    if (ctype == R_INTERIM) {
        /* the start: the speaker takes the volume of this side */
        if (t->want >= 0 && t->want != percent) t->send = t->want;
        t->percent = t->want >= 0 ? t->want : percent;
        return;
    }
    t->ask = 1;         /* one request gives one message */
    if (percent != t->percent) {
        *key = AVRCP_KEY_VOLUME + percent;
        t->stale = t->want;
    }
    t->percent = t->want = percent;
    t->send = -1;
}

int avrcp_volume(avrcp *t, int percent) {
    /* the caller takes the speaker's value a moment later: its old value must not go back */
    if (t->stale >= 0) {
        if (percent == t->stale) return t->remote == 1;
        t->stale = -1;
    }
    t->want = percent;
    if (t->remote == 1 && percent != t->percent) {
        t->send = percent;
        t->percent = percent;
    }
    return t->remote == 1;
}

size_t avrcp_next(avrcp *t, uint8_t *out, size_t cap) {
    if (cap < 18) return 0;
    if (t->ask) {
        t->ask = 0;
        t->label = (t->label + 1) & 15;
        out[13] = EVENT_VOLUME;
        memset(out + 14, 0, 4);
        return vendor_any(out, t->label << 4, C_NOTIFY, PDU_NOTIFY, 5);
    }
    if (t->send >= 0 && t->remote == 1) {
        out[13] = (uint8_t)(t->send * 127 / 100);
        t->send = -1;
        t->label = (t->label + 1) & 15;
        return vendor_any(out, t->label << 4, C_CONTROL, PDU_SET_VOLUME, 1);
    }
    return 0;
}

size_t avrcp_answer(avrcp *t, const uint8_t *in, size_t len, uint8_t *out, size_t cap, int *key) {
    *key = AVRCP_KEY_NONE;
    /* single packets only */
    if (len < 3 || cap < 13 + 16 + sizeof t->title || (in[0] & 0x0c)) return 0;
    if (in[0] & 2) {
        response(t, in, len, key);
        return 0;
    }
    int label = in[0] >> 4;
    t->commands++;
    if ((in[1] << 8 | in[2]) != PID_AVRCP) {
        out[0] = (uint8_t)(label << 4 | 3);     /* a profile that is not here */
        out[1] = in[1];
        out[2] = in[2];
        return 3;
    }
    if (len < 6 || len > cap) return 0;
    int ctype = in[3] & 15, op = in[5];
    if (t->asked_n < (int)sizeof t->asked) t->asked[t->asked_n++] = op == OP_VENDOR && len > 9 ? in[9] : op == OP_PASS_THROUGH && len > 6 ? in[6] : (uint8_t)op;
    /* what is not known goes back as it came, as "not implemented" */
    memcpy(out, in, len);
    out[0] = (uint8_t)(label << 4 | 2);
    out[3] = R_NOT_IMPLEMENTED;
    if (op == OP_PASS_THROUGH && len >= 8 && ctype == C_CONTROL) {
        int k = button(in[6] & 0x7f);
        if (!k) return len;
        out[3] = R_ACCEPTED;
        if (!(in[6] & 0x80)) {      /* the press, not the release */
            *key = k;
            t->presses++;
        }
        return len;
    }
    if (op == OP_UNIT_INFO && ctype == C_STATUS) {
        const uint8_t unit[] = { R_STABLE, 0xff, OP_UNIT_INFO, 0x07, PANEL, SIG[0], SIG[1], SIG[2] };
        memcpy(out + 3, unit, sizeof unit);
        return 3 + sizeof unit;
    }
    if (op == OP_SUBUNIT_INFO && ctype == C_STATUS) {
        const uint8_t sub[] = { R_STABLE, 0xff, OP_SUBUNIT_INFO, 0x07, PANEL, 0xff, 0xff, 0xff };
        memcpy(out + 3, sub, sizeof sub);
        return 3 + sizeof sub;
    }
    if (op != OP_VENDOR || len < 13 || memcmp(in + 6, SIG, 3)) return len;
    int pdu = in[9];
    size_t n = (size_t)(in[11] << 8 | in[12]);
    const uint8_t *arg = in + 13;
    uint8_t *p = out + 13;
    if (13 + n > len) n = 0;
    if (pdu == PDU_CAPABILITIES && ctype == C_STATUS && n >= 1 && arg[0] == 2) {
        p[0] = 2;
        p[1] = 1;
        memcpy(p + 2, SIG, 3);
        return vendor(out, label, R_STABLE, pdu, 5);
    }
    if (pdu == PDU_CAPABILITIES && ctype == C_STATUS && n >= 1 && arg[0] == 3) {
        p[0] = 3;
        p[1] = 2;
        p[2] = EVENT_STATUS;
        p[3] = EVENT_TRACK;
        return vendor(out, label, R_STABLE, pdu, 4);
    }
    if (pdu == PDU_PLAY_STATUS && ctype == C_STATUS) {
        memset(p, 0xff, 8);         /* the length and the position: not given */
        p[8] = (uint8_t)t->status;
        return vendor(out, label, R_STABLE, pdu, 9);
    }
    if (pdu == PDU_NOTIFY && ctype == C_NOTIFY && n >= 1 && arg[0] == EVENT_STATUS) {
        t->waits = label;
        p[0] = EVENT_STATUS;
        p[1] = (uint8_t)t->status;
        return vendor(out, label, R_INTERIM, pdu, 2);
    }
    if (pdu == PDU_NOTIFY && ctype == C_NOTIFY && n >= 1 && arg[0] == EVENT_TRACK) {
        p[0] = EVENT_TRACK;
        memset(p + 1, 0, 8);        /* one track, and it is selected; it does not change */
        return vendor(out, label, R_INTERIM, pdu, 9);
    }
    if (pdu == PDU_ATTRIBUTES && ctype == C_STATUS && n >= 9) {
        /* the title only, when the speaker asks for all attributes or for the title */
        int wanted = arg[8] == 0;
        for (int i = 0; i < arg[8] && 9 + 4 * (size_t)i + 4 <= n; i++)
            if (!arg[9 + 4 * i] && !arg[10 + 4 * i] && !arg[11 + 4 * i] && arg[12 + 4 * i] == 1) wanted = 1;
        size_t tl = strlen(t->title);
        if (!wanted || !tl) {
            p[0] = 0;
            return vendor(out, label, R_STABLE, pdu, 1);
        }
        const uint8_t head[] = { 1, 0, 0, 0, 1, 0x00, 0x6a, (uint8_t)(tl >> 8), (uint8_t)tl };    /* attribute 1 (title), UTF-8 */
        memcpy(p, head, sizeof head);
        memcpy(p + sizeof head, t->title, tl);
        return vendor(out, label, R_STABLE, pdu, sizeof head + tl);
    }
    p[0] = pdu == PDU_NOTIFY || pdu == PDU_CAPABILITIES ? 1 : 0;    /* invalid parameter, invalid command */
    return vendor(out, label, R_REJECTED, pdu, 1);
}

size_t avrcp_status(avrcp *t, int status, uint8_t *out, size_t cap) {
    if (status == t->status) return 0;
    t->status = status;
    if (t->waits < 0 || cap < 15) return 0;
    out[13] = EVENT_STATUS;
    out[14] = (uint8_t)status;
    size_t n = vendor(out, t->waits, R_CHANGED, PDU_NOTIFY, 2);
    t->waits = -1;      /* one request gives one message */
    return n;
}
