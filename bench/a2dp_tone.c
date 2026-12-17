// Bench test: a minimal A2DP source. AVDTP signalling and SBC media on kernel L2CAP sockets, tone as content.
// The pairing must exist already (bluetoothd holds the link key). SBC encoder: the device's own libsbc.so.
#include <dlfcn.h>
#include <errno.h>
#include <math.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define AF_BLUETOOTH 31
#define BTPROTO_L2CAP 0
#define SOL_BLUETOOTH 274
#define SOL_L2CAP 6
#define BT_SECURITY 4
#define L2CAP_OPTIONS 1
struct sockaddr_l2 { sa_family_t family; uint16_t psm; uint8_t bdaddr[6]; uint16_t cid; uint8_t bdaddr_type; };
struct bt_security { uint8_t level, key_size; };
struct l2cap_options { uint16_t omtu, imtu, flush_to; uint8_t mode, fcs, max_tx; uint16_t txwin_size; };

typedef struct { unsigned long flags; uint8_t frequency, blocks, subbands, mode, allocation, bitpool, endian; void *priv, *priv_alloc_base; } sbc_t;

static int l2connect(const uint8_t *bd, int *omtu) {
    int s = socket(AF_BLUETOOTH, SOCK_SEQPACKET, BTPROTO_L2CAP);
    if (s < 0) { perror("socket"); return -1; }
    struct sockaddr_l2 a = { .family = AF_BLUETOOTH };
    if (bind(s, (struct sockaddr *)&a, sizeof a) < 0) { perror("bind"); return -1; }
    struct bt_security sec = { .level = 2 };
    if (setsockopt(s, SOL_BLUETOOTH, BT_SECURITY, &sec, sizeof sec) < 0) perror("BT_SECURITY");
    a.psm = 25;
    memcpy(a.bdaddr, bd, 6);
    if (connect(s, (struct sockaddr *)&a, sizeof a) < 0) { perror("connect"); return -1; }
    struct l2cap_options o; socklen_t n = sizeof o;
    if (getsockopt(s, SOL_L2CAP, L2CAP_OPTIONS, &o, &n) == 0 && omtu) *omtu = o.omtu;
    return s;
}

static int label;
// One AVDTP command; returns 0 on Response Accept.
static int cmd(int s, int id, const uint8_t *payload, int len, const char *name) {
    uint8_t b[64], r[256];
    b[0] = (uint8_t)((label++ & 15) << 4);
    b[1] = (uint8_t)id;
    memcpy(b + 2, payload, (size_t)len);
    if (write(s, b, (size_t)len + 2) < 0) { perror("write"); return -1; }
    for (;;) {
        struct pollfd p = { .fd = s, .events = POLLIN };
        if (poll(&p, 1, 5000) <= 0) { printf("%s: no answer\n", name); return -1; }
        ssize_t n = read(s, r, sizeof r);
        if (n < 2) { printf("%s: link closed\n", name); return -1; }
        if ((r[0] & 3) == 0) continue;                    // a command from the sink: not answered in this test
        int ok = (r[0] & 3) == 2 && (r[1] & 63) == id;
        printf("%s: %s", name, ok ? "accepted" : "REJECTED");
        if (!ok) for (ssize_t i = 0; i < n; i++) printf(" %02x", r[i]);
        printf("\n");
        fflush(stdout);
        return ok ? 0 : -1;
    }
}

int main(int argc, char **argv) {
    if (argc < 5) { fprintf(stderr, "usage: a2dp_tone <addr> <acp_seid> <seconds> <level 0..1>\n"); return 2; }
    unsigned x[6];
    if (sscanf(argv[1], "%x:%x:%x:%x:%x:%x", &x[5], &x[4], &x[3], &x[2], &x[1], &x[0]) != 6) return 2;
    uint8_t bd[6]; for (int i = 0; i < 6; i++) bd[i] = (uint8_t)x[i];
    int seid = atoi(argv[2]); double secs = atof(argv[3]), level = atof(argv[4]);

    void *h = dlopen("libsbc.so", RTLD_NOW);
    if (!h) { fprintf(stderr, "libsbc: %s\n", dlerror()); return 1; }
    int (*sbc_init)(sbc_t *, unsigned long) = dlsym(h, "sbc_init");
    ssize_t (*sbc_encode)(sbc_t *, const void *, size_t, void *, size_t, ssize_t *) = dlsym(h, "sbc_encode");
    size_t (*sbc_get_frame_length)(sbc_t *) = dlsym(h, "sbc_get_frame_length");
    size_t (*sbc_get_codesize)(sbc_t *) = dlsym(h, "sbc_get_codesize");
    sbc_t sbc;
    sbc_init(&sbc, 0);
    sbc.frequency = 3; sbc.blocks = 3; sbc.subbands = 1; sbc.mode = 3; sbc.allocation = 0; sbc.bitpool = 51; sbc.endian = 0;
    size_t code = sbc_get_codesize(&sbc), flen = sbc_get_frame_length(&sbc);
    printf("SBC 48 kHz joint stereo, bitpool 51: %zu PCM bytes -> %zu byte frames\n", code, flen);

    int sig = l2connect(bd, NULL);
    if (sig < 0) return 1;
    printf("signalling channel: connected\n");
    uint8_t acp = (uint8_t)(seid << 2);
    uint8_t disc[1] = { 0 };
    if (cmd(sig, 0x01, disc, 0, "Discover")) return 1;
    // Media Transport; Media Codec: audio, SBC, 48 kHz | joint stereo, 16 blocks | 8 subbands | loudness, bitpool 2..53
    uint8_t conf[] = { acp, 1 << 2, 0x01, 0x00, 0x07, 0x06, 0x00, 0x00, 0x11, 0x15, 2, 53 };
    if (cmd(sig, 0x03, conf, sizeof conf, "Set Configuration")) return 1;
    if (cmd(sig, 0x06, &acp, 1, "Open")) return 1;
    int omtu = 672;
    int media = l2connect(bd, &omtu);
    if (media < 0) return 1;
    printf("media channel: connected, omtu=%d\n", omtu);
    if (cmd(sig, 0x07, &acp, 1, "Start")) return 1;

    int per = (omtu - 13) / (int)flen;
    if (per > 5) per = 5;
    if (per < 1) return 1;
    int spf = (int)code / 4;                              // samples in one SBC frame
    long total = (long)(48000 * secs), done = 0;
    uint16_t seq = 0; uint32_t ts = 0;
    int16_t pcm[2 * 128];
    uint8_t pkt[1024];
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    long sent = 0;
    double freqs[3] = { 1000, 1500, 440 };
    while (done < total) {
        pkt[0] = 0x80; pkt[1] = 96; pkt[2] = (uint8_t)(seq >> 8); pkt[3] = (uint8_t)seq;
        pkt[4] = (uint8_t)(ts >> 24); pkt[5] = (uint8_t)(ts >> 16); pkt[6] = (uint8_t)(ts >> 8); pkt[7] = (uint8_t)ts;
        pkt[8] = 0; pkt[9] = 0; pkt[10] = 0; pkt[11] = 1;
        pkt[12] = (uint8_t)per;
        size_t off = 13;
        for (int f = 0; f < per; f++) {
            for (int k = 0; k < spf; k++) {
                long s = done + k;
                double fr = freqs[(int)(3.0 * s / total) % 3];
                double env = fmin(1.0, fmin(s / 4800.0, (total - s) / 4800.0));
                if (env < 0) env = 0;
                int16_t v = (int16_t)(32767 * level * env * sin(2 * M_PI * fr * s / 48000.0));
                pcm[2 * k] = pcm[2 * k + 1] = v;
            }
            ssize_t w = 0;
            sbc_encode(&sbc, pcm, code, pkt + off, sizeof pkt - off, &w);
            off += (size_t)w;
            done += spf;
        }
        if (write(media, pkt, off) < 0) { perror("media write"); break; }
        sent++; seq++; ts += (uint32_t)(per * spf);
        long ns = (long)(1e9 * per * spf / 48000.0);
        t.tv_nsec += ns;
        while (t.tv_nsec >= 1000000000L) { t.tv_nsec -= 1000000000L; t.tv_sec++; }
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, NULL);
    }
    printf("media: %ld packets, %d frames each, %.1f s\n", sent, per, done / 48000.0);
    usleep(300000);
    cmd(sig, 0x08, &acp, 1, "Close");
    close(media); close(sig);
    return 0;
}
