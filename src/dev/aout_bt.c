// SPDX-License-Identifier: AGPL-3.0-or-later
/* aout.h on the goggles: an A2DP source of its own over two L2CAP channels (signalling, media).
 * The Bluetooth daemon of the firmware (BlueZ 5.37) cannot configure A2DP with current
 * headphones; it is needed only for the pairing, the kernel holds the link. */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#include "../aout.h"
#include "../avdtp.h"
#include "../avrcp.h"
#include "tg_skermiebrotech_jellyfin_contract.h"

/* <bluetooth/bluetooth.h> and <bluetooth/l2cap.h> of the kernel, which the NDK does not have */
#define AF_BLUETOOTH 31
#define BTPROTO_L2CAP 0
#define SOL_BLUETOOTH 274
#define SOL_L2CAP 6
#define BT_SECURITY 4
#define BT_SECURITY_MEDIUM 2
#define L2CAP_OPTIONS 1
struct sockaddr_l2 { sa_family_t family; uint16_t psm; uint8_t bdaddr[6]; uint16_t cid; uint8_t bdaddr_type; };
struct bt_security { uint8_t level, key_size; };
struct l2cap_options { uint16_t omtu, imtu, flush_to; uint8_t mode, fcs, max_tx; uint16_t txwin_size; };

/* headphones that get no answer to their own service search hold the connection for 10 s */
#define CONNECT_S 25
#define ANSWER_MS 5000
/* the channel of the media buttons is not needed for the sound: a short wait only */
#define BUTTONS_S 3
/* AirPods Pro stay silent when packets come again after a pause without a suspend and a start
 * (measured: 3 timing starts, 1 stream start, no sound after the first pause) */
#define GAP_MS 500

struct aout {
    int sig, media;
    int ctl;                /* the AVCTP channel of the media buttons, -1: none */
    avrcp rc;
    int keys[8], key_r, key_w;
    char no_buttons[48];
    int volume_from;        /* the last volume that the speaker set, -1: none */
    int input;              /* the daemon's key device for the speaker's buttons, -1: none */
    int input_ms;           /* the last search for it */
    unsigned input_keys;
    int label;
    int seid;
    int delay_tenth_ms;     /* -1: not reported */
    int closed;
    int started;
    int starts;
    int last_ms;            /* the time of the last media packet */
    int connect_ms, setup_ms;
    uint8_t asked[12];      /* the signals of the sink's commands, in order */
    int asked_n;
    char ended[64];
};

static int now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

static void ended(aout *a, const char *what, int with_errno) {
    if (a->ended[0]) return;
    if (with_errno) snprintf(a->ended, sizeof a->ended, "%s: %s", what, strerror(errno));
    else snprintf(a->ended, sizeof a->ended, "%s", what);
}

static int l2connect(const uint8_t *bd, int psm, int wait_s, int *omtu) {
    int s = socket(AF_BLUETOOTH, SOCK_SEQPACKET, BTPROTO_L2CAP);
    if (s < 0) return -1;
    struct sockaddr_l2 a = { .family = AF_BLUETOOTH };
    struct bt_security sec = { .level = BT_SECURITY_MEDIUM };
    /* the send timeout also ends a connect to a sink that is not there */
    struct timeval tv = { .tv_sec = wait_s };
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    if (bind(s, (struct sockaddr *)&a, sizeof a) < 0) goto fail;
    setsockopt(s, SOL_BLUETOOTH, BT_SECURITY, &sec, sizeof sec);
    a.psm = (uint16_t)psm;
    memcpy(a.bdaddr, bd, 6);
    if (connect(s, (struct sockaddr *)&a, sizeof a) < 0) goto fail;
    struct l2cap_options o;
    socklen_t n = sizeof o;
    if (omtu && getsockopt(s, SOL_L2CAP, L2CAP_OPTIONS, &o, &n) == 0) *omtu = o.omtu;
    return s;
fail:;
    /* a connect that the send timeout ended reports "in progress" */
    int e = errno == EINPROGRESS || errno == EAGAIN ? ETIMEDOUT : errno;
    close(s);
    errno = e;
    return -1;
}

/* Answers what the sink asks on the signalling channel. */
static void serve(aout *a, const uint8_t *msg, size_t len) {
    uint8_t out[32];
    size_t n = avdtp_answer(msg, len, out, sizeof out, &a->delay_tenth_ms, &a->closed);
    if (n && a->asked_n < (int)sizeof a->asked) a->asked[a->asked_n++] = msg[1] & 63;
    if (a->closed == 2) {
        /* suspended by the sink: the next packet starts the stream again */
        a->closed = 0;
        a->started = 0;
    }
    if (a->closed) ended(a, "the speaker closed the stream", 0);
    if (n && write(a->sig, out, n) < 0) {
        ended(a, "signalling write", 1);
        a->closed = 1;
    }
}

/* One command: 0 when the sink accepted it (its answer without the header in resp), else -1. */
static int command(aout *a, int signal, const uint8_t *arg, size_t arg_len, uint8_t *resp, size_t cap, size_t *resp_len, int wait_ms) {
    uint8_t b[64], r[512];
    int label = a->label++ & 15;
    size_t n = avdtp_header(b, label, AVDTP_MSG_COMMAND, signal);
    if (arg_len > sizeof b - n) return -1;
    memcpy(b + n, arg, arg_len);
    if (write(a->sig, b, n + arg_len) < 0) return -1;
    for (;;) {
        struct pollfd p = { .fd = a->sig, .events = POLLIN };
        if (poll(&p, 1, wait_ms) <= 0) return -1;
        ssize_t got = read(a->sig, r, sizeof r);
        if (got < 2) return -1;
        if ((r[0] & 3) == AVDTP_MSG_COMMAND) {
            serve(a, r, (size_t)got);
            continue;
        }
        if (r[0] >> 4 != label || (r[1] & 63) != signal) continue;
        if ((r[0] & 3) != AVDTP_MSG_ACCEPT || (r[0] & 0x0c)) return -1;     /* a reject, or an answer in fragments */
        size_t body = (size_t)got - 2;
        if (resp) memcpy(resp, r + 2, body < cap ? body : cap);
        if (resp_len) *resp_len = body < cap ? body : cap;
        return 0;
    }
}

static void fail(char *err, size_t cap, const char *what, int with_errno) {
    if (with_errno) snprintf(err, cap, "%s: %s", what, strerror(errno));
    else snprintf(err, cap, "%s", what);
}

aout *aout_open(const char *address, aout_info *info, char *err, size_t err_cap) {
    unsigned x[6];
    uint8_t bd[6], resp[256];
    size_t n = 0;
    if (sscanf(address, "%2x:%2x:%2x:%2x:%2x:%2x", &x[5], &x[4], &x[3], &x[2], &x[1], &x[0]) != 6) {
        fail(err, err_cap, "the speaker's address is not valid", 0);
        return NULL;
    }
    for (int i = 0; i < 6; i++) bd[i] = (uint8_t)x[i];
    aout *a = calloc(1, sizeof *a);
    if (!a) return NULL;
    a->media = -1;
    a->delay_tenth_ms = -1;
    int t0 = now_ms();
    a->ctl = -1;
    a->volume_from = -1;
    avrcp_init(&a->rc);
    a->input = -1;
    a->sig = l2connect(bd, AVDTP_PSM, CONNECT_S, NULL);
    a->connect_ms = now_ms() - t0;
    if (a->sig < 0) {
        if (errno == ETIMEDOUT || errno == EHOSTDOWN) fail(err, err_cap, "the speaker did not answer: switch it on, near the goggles, and not in use by another device", 0);
        else fail(err, err_cap, "no Bluetooth link to the speaker", 1);
        goto bad;
    }
    /* The channel of the media buttons, before the stream: AirPods Pro open it themselves at
     * some time after the stream is there, to the firmware's daemon, which listens on that PSM
     * and makes key events of the buttons (seen on hardware: the player's own connection came
     * second and got no press). A speaker has one such channel, so the first one counts. */
    a->ctl = l2connect(bd, AVCTP_PSM, BUTTONS_S, NULL);
    if (a->ctl < 0) snprintf(a->no_buttons, sizeof a->no_buttons, "%s", strerror(errno));
    if (command(a, AVDTP_DISCOVER, NULL, 0, resp, sizeof resp, &n, ANSWER_MS)) {
        fail(err, err_cap, "the speaker did not list its audio inputs", 0);
        goto bad;
    }
    int seids[8], sinks = avdtp_sinks(resp, n, seids, 8);
    avdtp_config cfg;
    int chosen = 0;
    for (int i = 0; i < sinks && !chosen; i++) {
        uint8_t acp = (uint8_t)(seids[i] << 2);
        avdtp_caps caps;
        if (command(a, AVDTP_GET_ALL_CAPS, &acp, 1, resp, sizeof resp, &n, ANSWER_MS) && command(a, AVDTP_GET_CAPS, &acp, 1, resp, sizeof resp, &n, ANSWER_MS)) continue;
        avdtp_read_caps(resp, n, &caps);
        if (avdtp_choose(&caps, seids[i], 1, &cfg) == 0) chosen = seids[i];
    }
    if (!chosen) {
        fail(err, err_cap, "the speaker has no free SBC input", 0);
        goto bad;
    }
    a->seid = chosen;
    uint8_t acp = (uint8_t)(chosen << 2);
    if (command(a, AVDTP_SET_CONFIG, cfg.request, cfg.request_len, NULL, 0, NULL, ANSWER_MS) || command(a, AVDTP_OPEN, &acp, 1, NULL, 0, NULL, ANSWER_MS)) {
        fail(err, err_cap, "the speaker refused the stream's configuration", 0);
        goto bad;
    }
    int omtu = 672;
    a->media = l2connect(bd, AVDTP_PSM, CONNECT_S, &omtu);
    if (a->media < 0) {
        fail(err, err_cap, "no media channel to the speaker", 1);
        goto bad;
    }
    /* a full link must not hold the sound thread for long: the packet is left out instead */
    struct timeval tv = { .tv_usec = 100000 };
    setsockopt(a->media, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    a->setup_ms = now_ms() - t0;
    info->rate = cfg.rate;
    info->bitpool = cfg.bitpool;
    info->max_packet = omtu;
    return a;
bad:
    aout_close(a);
    return NULL;
}

/* The second path for the buttons: when the daemon has the speaker's channel, it gives each
 * button as a key of an input device of its own (bus type Bluetooth). */
static int input_open(void) {
    /* The bus type comes from sysfs: to open each input device took 0.3 s on the goggles, and
     * the sound had a gap each time (measured). */
    DIR *d = opendir(TG_JELLYFIN_BT_INPUT_SYS);
    if (!d) return -1;
    int found = -1;
    for (struct dirent *e; found < 0 && (e = readdir(d)) != NULL;) {
        char path[300], bus[8] = "";
        if (strncmp(e->d_name, "event", 5)) continue;
        snprintf(path, sizeof path, "%s/%s/device/id/bustype", TG_JELLYFIN_BT_INPUT_SYS, e->d_name);
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        ssize_t got = read(fd, bus, sizeof bus - 1);
        close(fd);
        if (got <= 0 || strtol(bus, NULL, 16) != BUS_BLUETOOTH) continue;
        snprintf(path, sizeof path, "%s/%s", TG_JELLYFIN_BT_INPUT_DIR, e->d_name);
        found = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    }
    closedir(d);
    return found;
}

static void queue_key(aout *a, int key) {
    if (key && (a->key_w + 1) % 8 != a->key_r) {
        a->keys[a->key_w] = key;
        a->key_w = (a->key_w + 1) % 8;
    }
}

static void input_poll(aout *a) {
    int now = now_ms();
    /* the device comes when the speaker connects to the daemon, and goes with that connection */
    if (a->ctl >= 0) return;    /* the player has the speaker's channel itself */
    if (a->input < 0 && now - a->input_ms >= 2000) {
        a->input_ms = now;
        a->input = input_open();
    }
    struct input_event ev[8];
    ssize_t got;
    while (a->input >= 0 && (got = read(a->input, ev, sizeof ev)) != 0) {
        if (got < 0) {
            if (errno == EAGAIN || errno == EINTR) break;
            close(a->input);
            a->input = -1;
            break;
        }
        for (size_t i = 0; i < (size_t)got / sizeof ev[0]; i++) {
            if (ev[i].type != EV_KEY || ev[i].value != 1) continue;
            int key = 0;
            switch (ev[i].code) {
            /* the daemon does not tell the speaker the play state, so the speaker may send
             * "pause" each time: both are "play", which the player takes as play or pause */
            case KEY_PLAYCD: case KEY_PAUSECD: case KEY_PLAYPAUSE: case KEY_PLAY: key = AVRCP_KEY_PLAY; break;
            case KEY_STOPCD: key = AVRCP_KEY_STOP; break;
            case KEY_NEXTSONG: case KEY_FASTFORWARD: key = AVRCP_KEY_NEXT; break;
            case KEY_PREVIOUSSONG: case KEY_REWIND: key = AVRCP_KEY_PREV; break;
            case KEY_VOLUMEUP: key = AVRCP_KEY_VOLUME_UP; break;
            case KEY_VOLUMEDOWN: key = AVRCP_KEY_VOLUME_DOWN; break;
            }
            if (key) a->input_keys++;
            queue_key(a, key);
        }
    }
}

int aout_poll(aout *a) {
    uint8_t r[512];
    struct pollfd p = { .fd = a->sig, .events = POLLIN };
    while (poll(&p, 1, 0) > 0) {
        ssize_t got = read(a->sig, r, sizeof r);
        if (got <= 0) {
            ended(a, got ? "signalling read" : "the speaker closed the signalling channel", got != 0);
            return -1;
        }
        serve(a, r, (size_t)got);
    }
    p.fd = a->ctl;
    while (a->ctl >= 0 && poll(&p, 1, 0) > 0) {
        uint8_t out[512];
        int key;
        ssize_t got = read(a->ctl, r, sizeof r);
        if (got <= 0) {
            /* the sound goes on without the buttons */
            snprintf(a->no_buttons, sizeof a->no_buttons, "%s", got ? strerror(errno) : "closed by the speaker");
            close(a->ctl);
            a->ctl = -1;
            break;
        }
        size_t n = avrcp_answer(&a->rc, r, (size_t)got, out, sizeof out, &key);
        if (n && write(a->ctl, out, n) < 0) continue;
        if (key >= AVRCP_KEY_VOLUME) a->volume_from = key - AVRCP_KEY_VOLUME;
        queue_key(a, key);
    }
    input_poll(a);
    uint8_t cmd[32];
    size_t n;
    while (a->ctl >= 0 && (n = avrcp_next(&a->rc, cmd, sizeof cmd)) != 0)
        if (write(a->ctl, cmd, n) < 0) break;
    return a->closed ? -1 : 0;
}

int aout_volume(aout *a, int percent) { return a->ctl >= 0 && avrcp_volume(&a->rc, percent); }

void aout_state(aout *a, int playing, const char *title) {
    uint8_t out[32];
    if (title && strncmp(a->rc.title, title, sizeof a->rc.title - 1)) snprintf(a->rc.title, sizeof a->rc.title, "%s", title);
    size_t n = avrcp_status(&a->rc, playing ? AVRCP_PLAYING : AVRCP_PAUSED, out, sizeof out);
    if (n && a->ctl >= 0 && write(a->ctl, out, n) < 0) return;
}

int aout_key(aout *a) {
    if (a->key_r == a->key_w) return 0;
    int k = a->keys[a->key_r];
    a->key_r = (a->key_r + 1) % 8;
    return k;
}

int aout_send(aout *a, const uint8_t *packet, size_t len) {
    if (aout_poll(a) < 0) return -1;
    uint8_t acp = (uint8_t)(a->seid << 2);
    if (a->started && now_ms() - a->last_ms > GAP_MS) {
        command(a, AVDTP_SUSPEND, &acp, 1, NULL, 0, NULL, 2000);
        a->started = 0;
    }
    if (!a->started) {
        if (command(a, AVDTP_START, &acp, 1, NULL, 0, NULL, 2000)) {
            ended(a, "the speaker refused to start the stream", 0);
            return -1;
        }
        a->started = 1;
        a->starts++;
    }
    a->last_ms = now_ms();
    if (write(a->media, packet, len) < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return 1;
        ended(a, "media write", 1);
        return -1;
    }
    return 0;
}

int aout_delay_ms(const aout *a) { return a->delay_tenth_ms < 0 ? -1 : a->delay_tenth_ms / 10; }

void aout_close(aout *a) {
    if (!a) return;
    if (a->sig >= 0 && a->media >= 0 && !a->closed) {
        uint8_t acp = (uint8_t)(a->seid << 2);
        command(a, AVDTP_CLOSE, &acp, 1, NULL, 0, NULL, 500);
    }
    if (a->input >= 0) close(a->input);
    if (a->ctl >= 0) close(a->ctl);
    if (a->media >= 0) close(a->media);
    if (a->sig >= 0) close(a->sig);
    free(a);
}

void aout_describe(const aout *a, char *out, size_t cap) {
    int n = snprintf(out, cap, "link in %d ms, stream in %d ms, %d starts; the speaker asked", a->connect_ms, a->setup_ms, a->starts);
    for (int i = 0; i < a->asked_n && n > 0 && (size_t)n < cap; i++) n += snprintf(out + n, cap - (size_t)n, " %02x", a->asked[i]);
    if (n > 0 && (size_t)n < cap) {
        if (a->no_buttons[0]) n += snprintf(out + n, cap - (size_t)n, "; no media buttons: %s", a->no_buttons);
        else {
            n += snprintf(out + n, cap - (size_t)n, "; media buttons: %u messages, %u presses, first", a->rc.commands, a->rc.presses);
            for (int i = 0; i < a->rc.asked_n && n > 0 && (size_t)n < cap; i++) n += snprintf(out + n, cap - (size_t)n, " %02x", a->rc.asked[i]);
            if (n > 0 && (size_t)n < cap) n += snprintf(out + n, cap - (size_t)n, "; the volume is set by %s", a->rc.remote == 1 ? "the speaker" : a->rc.remote ? "the player (the speaker refused)" : "the player (no answer)");
            if (n > 0 && (size_t)n < cap && a->volume_from >= 0) n += snprintf(out + n, cap - (size_t)n, ", last from the speaker %d %%", a->volume_from);
        }
    }
    if (n > 0 && (size_t)n < cap && (a->input >= 0 || a->input_keys)) n += snprintf(out + n, cap - (size_t)n, "; %u buttons through the daemon", a->input_keys);
    if (n > 0 && (size_t)n < cap && a->ended[0]) snprintf(out + n, cap - (size_t)n, "; ended: %s", a->ended);
}
