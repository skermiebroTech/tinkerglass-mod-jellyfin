// SPDX-License-Identifier: AGPL-3.0-or-later
/* Host test driver: one command per unit, results as text on stdout. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "jpg.h"
#include "png.h"
#include "adts.h"
#include "avdtp.h"
#include "avrcp.h"
#include "ctl.h"
#include "http.h"
#include "jf.h"
#include "json.h"
#include "h264.h"
#include "pace.h"
#include "resample.h"
#include "ts.h"

static char *slurp(FILE *f, size_t *len) {
    size_t cap = 1 << 16, n = 0;
    char *buf = malloc(cap);
    for (size_t r; (r = fread(buf + n, 1, cap - n - 1, f)) > 0;) {
        n += r;
        if (n + 1 >= cap) buf = realloc(buf, cap *= 2);
    }
    buf[n] = 0;
    *len = n;
    return buf;
}

/* json <path>: the value at a.b.0.c of the JSON on stdin */
static int cmd_json(const char *path) {
    size_t len;
    char *js = slurp(stdin, &len);
    static json_tok toks[4096];
    int count = json_parse(js, len, toks, 4096);
    if (count < 0) { printf("error=%d\n", count); return 0; }
    int i = 0;
    char seg[64];
    while (*path && i >= 0) {
        size_t n = strcspn(path, ".");
        snprintf(seg, sizeof seg, "%.*s", (int)n, path);
        path += n + (path[n] == '.');
        i = toks[i].type == JSON_ARRAY ? json_at(toks, count, i, atoi(seg)) : json_get(js, toks, count, i, seg);
    }
    if (i < 0) { printf("count=%d none\n", count); return 0; }
    char out[256];
    int n = json_str(js, toks, i, out, sizeof out);
    printf("count=%d type=%d size=%d int=%lld bool=%d len=%d str=%s\n", count, toks[i].type, toks[i].size,
           json_int(js, toks, i, -99), json_bool(js, toks, i), n, n >= 0 ? out : "");
    return 0;
}

static int print_body(void *user, const uint8_t *data, size_t len) {
    size_t *total = user;
    *total += len;
    fwrite(data, 1, len, stdout);
    return 0;
}

/* http <url> [method] [body] [headers]: the body on stdout, the result on stderr */
static int cmd_http(int argc, char **argv) {
    http_req req = { .method = argc > 1 && argv[1][0] ? argv[1] : NULL, .body = argc > 2 && argv[2][0] ? argv[2] : NULL,
                     .headers = argc > 3 ? argv[3] : NULL, .timeout_ms = getenv("T_TIMEOUT") ? atoi(getenv("T_TIMEOUT")) : 3000 };
    req.body_len = req.body ? strlen(req.body) : 0;
    http_resp resp;
    size_t total = 0;
    int e = http_request(argv[0], &req, &resp, print_body, &total);
    fflush(stdout);
    fprintf(stderr, "err=%d status=%d length=%lld type=%s bytes=%zu\n", e, resp.status, resp.content_length, resp.content_type, total);
    return 0;
}

static unsigned sum(const uint8_t *p, size_t n) {
    unsigned h = 2166136261u;
    while (n--) h = (h ^ *p++) * 16777619u;
    return h;
}

static void unit(void *user, const ts_unit *u) {
    (void)user;
    printf("%c type=%02x pts=%lld dts=%lld len=%zu key=%d sum=%08x\n", u->kind == TS_VIDEO ? 'V' : 'A', u->stream_type,
           u->pts == TS_NO_PTS ? -1 : (long long)u->pts, u->dts == TS_NO_PTS ? -1 : (long long)u->dts, u->len,
           u->kind == TS_VIDEO ? ts_is_keyframe(u->stream_type, u->data, u->len) : 0, sum(u->data, u->len));
}

/* ts <file> <chunk>: every unit of the file, fed in pieces of chunk bytes */
static int cmd_ts(const char *file, size_t chunk) {
    FILE *f = fopen(file, "rb");
    if (!f) return 1;
    size_t len;
    uint8_t *data = (uint8_t *)slurp(f, &len);
    fclose(f);
    ts_demux *d = ts_open(unit, NULL);
    for (size_t o = 0; o < len; o += chunk) ts_feed(d, data + o, len - o < chunk ? len - o : chunk);
    ts_flush(d);
    const ts_stats *s = ts_get_stats(d);
    printf("stats packets=%llu resyncs=%llu cc=%llu dropped=%llu video=%02x audio=%02x\n", (unsigned long long)s->packets,
           (unsigned long long)s->resyncs, (unsigned long long)s->cc_errors, (unsigned long long)s->dropped, s->video_type, s->audio_type);
    ts_close(d);
    free(data);
    return 0;
}

static void print_items(const jf_item *it, int n) {
    for (int i = 0; i < n; i++)
        printf("item id=%s type=%s folder=%d idx=%d/%d year=%d played=%d run=%lld pos=%lld series=[%s] name=[%s]\n", it[i].id, it[i].type,
               it[i].is_folder, it[i].parent_index, it[i].index, it[i].year, it[i].played, it[i].runtime_ticks, it[i].position_ticks,
               it[i].series, it[i].name);
}

/* jf <address> <token> <user> <command> [args] */
static int cmd_jf(int argc, char **argv) {
    jf_client c;
    int e = jf_init(&c, argv[0], "testdevice01");
    printf("init=%d base=%s\n", e, e ? "" : c.base);
    if (e || argc < 4) return 0;
    snprintf(c.token, sizeof c.token, "%s", argv[1]);
    snprintf(c.user_id, sizeof c.user_id, "%s", argv[2]);
    c.timeout_ms = 3000;
    const char *cmd = argv[3], *arg = argc > 4 ? argv[4] : "";
    static jf_item items[64];
    if (!strcmp(cmd, "info")) {
        jf_info info;
        e = jf_public_info(&c, &info);
        printf("e=%d status=%d name=[%s] version=[%s] id=[%s]\n", e, c.http_status, info.name, info.version, info.id);
    } else if (!strcmp(cmd, "qc")) {
        char secret[128], code[16];
        e = jf_qc_initiate(&c, secret, sizeof secret, code, sizeof code);
        printf("initiate=%d secret=%s code=%s\n", e, e ? "" : secret, e ? "" : code);
        if (e) return 0;
        printf("state=%d\n", jf_qc_state(&c, secret));
        printf("state=%d\n", jf_qc_state(&c, secret));
        e = jf_qc_login(&c, secret);
        printf("login=%d token=%s user=%s\n", e, c.token, c.user_id);
    } else if (!strcmp(cmd, "me")) {
        char name[64];
        e = jf_me(&c, name, sizeof name);
        printf("e=%d name=[%s] user=%s\n", e, name, c.user_id);
    } else if (!strcmp(cmd, "views")) {
        int n = jf_views(&c, items, 64);
        printf("n=%d\n", n);
        print_items(items, n);
    } else if (!strcmp(cmd, "items")) {
        int total = -1, n = jf_items(&c, arg, argc > 5 ? atoi(argv[5]) : 0, 50, items, argc > 6 ? atoi(argv[6]) : 64, &total);
        printf("n=%d total=%d status=%d\n", n, total, c.http_status);
        print_items(items, n);
    } else if (!strcmp(cmd, "resume")) {
        int n = jf_resume(&c, items, 10);
        printf("n=%d\n", n);
        print_items(items, n);
    } else if (!strcmp(cmd, "url")) {
        char url[1024], header[512];
        jf_stream_opts o = { .audio_index = -1, .subtitle_index = -1 };
        if (argc > 5 && !strcmp(argv[5], "full"))
            o = (jf_stream_opts){ .hevc = 1, .max_width = 1280, .max_height = 720, .video_kbps = 4000, .audio_kbps = 128, .start_ticks = 6000000000LL,
                                  .audio_index = 2, .subtitle_index = 3, .play_session = "sess1" };
        e = jf_stream_url(&c, arg, &o, url, sizeof url);
        printf("e=%d url=%s\n", e, e ? "" : url);
        e = jf_auth_header(&c, header, sizeof header);
        printf("e=%d header=%s", e, header);
    } else if (!strcmp(cmd, "report")) {
        printf("start=%d\n", jf_report(&c, JF_REPORT_START, arg, "sess1", 0, 0));
        printf("progress=%d\n", jf_report(&c, JF_REPORT_PROGRESS, arg, "sess1", 123456789, 1));
        printf("stop=%d\n", jf_report(&c, JF_REPORT_STOP, arg, "sess1", 987654321, 0));
    }
    return 0;
}

static void first_key(void *user, const ts_unit *u) {
    int *done = user;
    if (*done || u->kind != TS_VIDEO || !ts_is_keyframe(u->stream_type, u->data, u->len)) return;
    h264_sps s;
    int r = h264_find_sps(u->data, u->len, &s);
    printf("sps=%d %dx%d profile=%d level=%d refs=%d interlaced=%d\n", r, s.width, s.height, s.profile, s.level, s.refs, s.interlaced);
    *done = 1;
}

/* sps <file>: the header of the first keyframe of a TS file; sps - : of the Annex B bytes on stdin */
static int cmd_sps(const char *file) {
    size_t len;
    if (!strcmp(file, "-")) {
        uint8_t *data = (uint8_t *)slurp(stdin, &len);
        h264_sps s = { 0 };
        int r = h264_find_sps(data, len, &s);
        printf("sps=%d %dx%d\n", r, s.width, s.height);
        return 0;
    }
    FILE *f = fopen(file, "rb");
    if (!f) return 1;
    uint8_t *data = (uint8_t *)slurp(f, &len);
    fclose(f);
    int done = 0;
    ts_demux *d = ts_open(first_key, &done);
    ts_feed(d, data, len);
    ts_flush(d);
    ts_close(d);
    free(data);
    if (!done) printf("no keyframe\n");
    return 0;
}

/* pace <ts>@<now_us> ...: the wait for each unit. T_LEAD: a lead in µs. T_FIT=<ticks>,<hz>: the
 * speed is fitted after the first unit. A step "p<ts>" prints the clock time of that timestamp. */
static int cmd_pace(int argc, char **argv) {
    pace_state p = { 0 };
    if (getenv("T_LEAD")) p.lead_us = (uint64_t)atoll(getenv("T_LEAD"));
    for (int i = 0; i < argc; i++) {
        long long ts, now;
        if (argv[i][0] == 'p') {
            printf("t=%llu ", (unsigned long long)pace_time_of(&p, atoll(argv[i] + 1)));
            continue;
        }
        if (sscanf(argv[i], "%lld@%lld", &ts, &now) != 2) return 2;
        printf("%llu ", (unsigned long long)pace_wait(&p, ts, (uint64_t)now));
        long long ticks;
        double hz;
        if (i == 0 && getenv("T_FIT") && sscanf(getenv("T_FIT"), "%lld,%lf", &ticks, &hz) == 2) printf("speed=%.4f ", pace_fit(&p, ticks, hz, (uint64_t)now));
    }
    printf("pos=%llu restarts=%u\n", (unsigned long long)pace_position(&p), p.restarts);
    return 0;
}

static size_t read_hex(const char *hex, uint8_t *out, size_t cap) {
    size_t n = 0;
    unsigned v;
    for (; n < cap && sscanf(hex, "%2x", &v) == 1 && strlen(hex) >= 2; hex += 2) out[n++] = (uint8_t)v;
    return n;
}

static void print_hex(const uint8_t *b, size_t n) {
    for (size_t i = 0; i < n; i++) printf("%02x", b[i]);
}

/* adts: the frames of stdin */
static int cmd_adts(void) {
    static uint8_t buf[1 << 16];
    size_t len = fread(buf, 1, sizeof buf, stdin), off = 0;
    adts_frame f;
    int r;
    while ((r = adts_parse(buf + off, len - off, &f)) == 1) {
        printf("frame len=%zu rate=%d channels=%d samples=%d\n", f.len, f.rate, f.channels, f.samples);
        off += f.len;
    }
    printf("end=%d rest=%zu\n", r, len - off);
    return 0;
}

/* resample <in rate> <out rate> <frames> <piece>: a 1 kHz tone on the left and a ramp on the
 * right, given in pieces; prints the output count, the tone's frequency from its zero crossings,
 * its peak and the largest step of the ramp. */
static int cmd_resample(int argc, char **argv) {
    if (argc < 4) return 2;
    double in_rate = atof(argv[0]), out_rate = atof(argv[1]);
    size_t frames = (size_t)atol(argv[2]), piece = (size_t)atol(argv[3]), total = 0, crossings = 0;
    static int16_t in[2 * 4096], out[2 * 8192];
    resampler r;
    resample_init(&r);
    resample_ratio(&r, in_rate, out_rate);
    int prev = 0, peak = 0, prev_ramp = 0, max_step = 0;
    double first = -1, last = -1;
    for (size_t done = 0; done < frames; done += piece) {
        size_t n = frames - done < piece ? frames - done : piece;
        for (size_t i = 0; i < n; i++) {
            in[2 * i] = (int16_t)(20000.0 * sin(2 * M_PI * 1000.0 * (double)(done + i) / in_rate));
            in[2 * i + 1] = (int16_t)((done + i) / 4);
        }
        size_t made = resample_run(&r, in, n, out, 8192);
        for (size_t i = 0; i < made; i++, total++) {
            int v = out[2 * i], ramp = out[2 * i + 1];
            if (prev < 0 && v >= 0) {
                double t = (double)total - (double)v / (double)(v - prev);
                if (first < 0) first = t;
                last = t;
                crossings++;
            }
            if (abs(v) > peak) peak = abs(v);
            if (total && abs(ramp - prev_ramp) > max_step) max_step = abs(ramp - prev_ramp);
            prev = v;
            prev_ramp = ramp;
        }
    }
    printf("out=%zu tone=%.1f peak=%d ramp_step=%d\n", total, crossings > 1 ? (double)(crossings - 1) * out_rate / (last - first) : 0, peak, max_step);
    return 0;
}

/* avdtp sinks <hex> | caps <seid> <hex> | answer <hex> | media <seq> <time> <frames> */
static int cmd_avdtp(int argc, char **argv) {
    uint8_t in[256], out[64];
    if (argc == 2 && !strcmp(argv[0], "sinks")) {
        int seids[8], n = avdtp_sinks(in, read_hex(argv[1], in, sizeof in), seids, 8);
        printf("sinks=%d", n);
        for (int i = 0; i < n; i++) printf(" %d", seids[i]);
        printf("\n");
        return 0;
    }
    if (argc == 3 && !strcmp(argv[0], "caps")) {
        avdtp_caps caps;
        avdtp_config cfg;
        avdtp_read_caps(in, read_hex(argv[2], in, sizeof in), &caps);
        int e = avdtp_choose(&caps, atoi(argv[1]), 1, &cfg);
        printf("sbc=%d delay=%d choose=%d rate=%d bitpool=%d request=", caps.found, caps.delay_reporting, e, cfg.rate, cfg.bitpool);
        print_hex(cfg.request, cfg.request_len);
        printf("\n");
        return 0;
    }
    if (argc == 2 && !strcmp(argv[0], "answer")) {
        int delay = -1, closed = 0;
        size_t n = avdtp_answer(in, read_hex(argv[1], in, sizeof in), out, sizeof out, &delay, &closed);
        printf("answer=");
        print_hex(out, n);
        printf(" delay=%d closed=%d\n", delay, closed);
        return 0;
    }
    if (argc == 4 && !strcmp(argv[0], "media")) {
        print_hex(out, avdtp_media_header(out, (uint16_t)atoi(argv[1]), (uint32_t)strtoul(argv[2], NULL, 10), atoi(argv[3])));
        printf("\n");
        return 0;
    }
    return 2;
}

/* ctl <duration_s> <paused> <KEY:ms:pos_s>...   KEY: OK LEFT RIGHT UP DOWN BACK, or T for time only */
static int cmd_ctl(int argc, char **argv) {
    static const char *names[] = { "T", "OK", "LEFT", "RIGHT", "UP", "DOWN", "BACK", "PLAY", "PAUSE", "NEXT", "PREV" };
    ctl_state c;
    ctl_init(&c, atol(argv[0]), atoi(argv[1]));
    for (int i = 2; i < argc; i++) {
        char key[8];
        long long ms;
        long pos, seek = -1;
        if (sscanf(argv[i], "%7[A-Z]:%lld:%ld", key, &ms, &pos) != 3) return 2;
        int k = 0;
        for (int j = 0; j < 11; j++) if (!strcmp(key, names[j])) k = j;
        int act = ctl_key(&c, k, pos, ms, &seek) | ctl_tick(&c, ms, &seek);
        printf("%s%s%s%s%s%s seek=%ld visible=%d paused=%d shown=%ld", act & CTL_STOP ? "stop " : "", act & CTL_SEEK ? "seek " : "", act & CTL_PAUSE ? "pause " : "",
               act & CTL_PLAY ? "play " : "", act & CTL_VOLUME ? "volume " : "", act & CTL_DRAW ? "draw" : "-", seek, c.visible, c.paused, ctl_shown(&c, pos));
        if (ctl_volume_shown(&c, ms)) printf(" volume=%d", c.volume);
        printf("\n");
    }
    return 0;
}

/* avrcp <title> <hex or "playing" or "paused">...: the answers of the target, one line each */
static int cmd_avrcp(int argc, char **argv) {
    avrcp t;
    uint8_t in[512], out[512];
    avrcp_init(&t);
    snprintf(t.title, sizeof t.title, "%s", argv[0]);
    for (int i = 1; i < argc; i++) {
        int key = 0;
        size_t n = !strcmp(argv[i], "playing") ? avrcp_status(&t, AVRCP_PLAYING, out, sizeof out)
                 : !strcmp(argv[i], "paused") ? avrcp_status(&t, AVRCP_PAUSED, out, sizeof out)
                 : !strcmp(argv[i], "next") ? avrcp_next(&t, out, sizeof out)
                 : !strncmp(argv[i], "vol:", 4) ? (size_t)(printf("own=%d ", avrcp_volume(&t, atoi(argv[i] + 4))), 0)
                 : avrcp_answer(&t, in, read_hex(argv[i], in, sizeof in), out, sizeof out, &key);
        for (size_t j = 0; j < n; j++) printf("%02x", out[j]);
        printf("%s key=%d\n", n ? "" : "-", key);
    }
    return 0;
}

/* png: a PNG on stdin; prints its size and its pixels as ARGB */
static int cmd_png(void) {
    static uint8_t in[1 << 20];
    size_t n = fread(in, 1, sizeof in, stdin);
    png_image im;
    if (png_decode(in, n, &im)) {
        printf("bad\n");
        return 0;
    }
    printf("%d %d", im.w, im.h);
    for (int i = 0; i < im.w * im.h; i++) printf(" %08x", (unsigned)im.px[i]);
    printf("\n");
    png_free(&im);
    return 0;
}

/* jpg <x> <y> <w> <h>: a JPEG on stdin; prints the size of the rectangle and the mean of its red, green and blue */
static int cmd_jpg(char **argv) {
    static uint8_t in[4 << 20];
    size_t n = fread(in, 1, sizeof in, stdin);
    png_image im;
    int w = 0, h = 0;
    if (jpg_size(in, n, &w, &h) || jpg_decode_rect(in, n, atoi(argv[0]), atoi(argv[1]), atoi(argv[2]), atoi(argv[3]), &im)) {
        printf("bad\n");
        return 0;
    }
    unsigned long long r = 0, g = 0, b = 0, count = (unsigned long long)im.w * im.h;
    for (unsigned long long i = 0; i < count; i++) { r += im.px[i] >> 16 & 255; g += im.px[i] >> 8 & 255; b += im.px[i] & 255; }
    printf("%dx%d of %dx%d: %llu %llu %llu\n", im.w, im.h, w, h, r / count, g / count, b / count);
    png_free(&im);
    return 0;
}

int main(int argc, char **argv) {
    if (argc > 5 && !strcmp(argv[1], "jpg")) return cmd_jpg(argv + 2);
    if (argc > 1 && !strcmp(argv[1], "png")) return cmd_png();
    if (argc > 1 && !strcmp(argv[1], "adts")) return cmd_adts();
    if (argc > 2 && !strcmp(argv[1], "resample")) return cmd_resample(argc - 2, argv + 2);
    if (argc > 2 && !strcmp(argv[1], "avdtp")) return cmd_avdtp(argc - 2, argv + 2);
    if (argc > 2 && !strcmp(argv[1], "sps")) return cmd_sps(argv[2]);
    if (argc > 3 && !strcmp(argv[1], "avrcp")) return cmd_avrcp(argc - 2, argv + 2);
    if (argc > 3 && !strcmp(argv[1], "ctl")) return cmd_ctl(argc - 2, argv + 2);
    if (argc > 2 && !strcmp(argv[1], "pace")) return cmd_pace(argc - 2, argv + 2);
    if (argc > 2 && !strcmp(argv[1], "json")) return cmd_json(argv[2]);
    if (argc > 2 && !strcmp(argv[1], "http")) return cmd_http(argc - 2, argv + 2);
    if (argc > 3 && !strcmp(argv[1], "ts")) return cmd_ts(argv[2], (size_t)atol(argv[3]));
    if (argc > 2 && !strcmp(argv[1], "jf")) return cmd_jf(argc - 2, argv + 2);
    fprintf(stderr, "usage: driver json|http|ts|jf ...\n");
    return 2;
}
