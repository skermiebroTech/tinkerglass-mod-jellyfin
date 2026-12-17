// SPDX-License-Identifier: AGPL-3.0-or-later
#include "jf.h"
#include "http.h"
#include "json.h"
#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define ANSWER_MAX (4u << 20)   /* a page of 100 items is about 100 KiB */

const char *jf_strerror(int err) {
    switch (err) {
    case JF_E_STATUS: return "the server reported an error";
    case JF_E_AUTH: return "the server refused the sign-in";
    case JF_E_JSON: return "the server's answer was not understood";
    case JF_E_ARG: return "an address or ID is not valid";
    case JF_E_NOMEM: return "out of memory";
    }
    return http_strerror(err);
}

/* IDs, secrets and device names go into URLs and JSON as they are, so only these pass. */
static int plain(const char *s, size_t max) {
    size_t n = strlen(s);
    if (!n || n >= max) return 0;
    for (; *s; s++)
        if (!isalnum((unsigned char)*s) && *s != '-' && *s != '_') return 0;
    return 1;
}

int jf_init(jf_client *c, const char *address, const char *device_id) {
    memset(c, 0, sizeof *c);
    while (*address == ' ' || *address == '\t') address++;
    size_t n = strlen(address);
    while (n && (address[n - 1] == '/' || isspace((unsigned char)address[n - 1]))) n--;
    if (!n) return JF_E_ARG;
    int has_scheme = strstr(address, "://") != NULL;
    /* a bare host gets Jellyfin's default port; a bare [v6] or host:port keeps what it says */
    const char *host_end = address + strcspn(address, "/");
    const char *last_colon = NULL, *bracket = memchr(address, ']', (size_t)(host_end - address));
    for (const char *p = bracket ? bracket : address; p < host_end && p < address + n; p++)
        if (*p == ':') last_colon = p;
    int w;
    if (has_scheme) {
        w = snprintf(c->base, sizeof c->base, "%.*s", (int)n, address);
    } else if (last_colon) {
        w = snprintf(c->base, sizeof c->base, "http://%.*s", (int)n, address);
    } else {
        size_t hl = (size_t)(host_end - address) < n ? (size_t)(host_end - address) : n;
        w = snprintf(c->base, sizeof c->base, "http://%.*s:8096%.*s", (int)hl, address, (int)(n - hl), address + hl);
    }
    if (w < 0 || w >= (int)sizeof c->base) return JF_E_ARG;
    for (const char *p = c->base; *p; p++)
        if ((unsigned char)*p <= ' ' || *p == '"' || *p == '\\' || *p == '?' || *p == '#') return JF_E_ARG;
    char host[128];
    const char *path;
    int port, e = http_split_url(c->base, host, sizeof host, &port, &path);
    if (e) return e;
    if (!plain(device_id, sizeof c->device_id)) return JF_E_ARG;
    snprintf(c->device_id, sizeof c->device_id, "%s", device_id);
    return 0;
}

int jf_auth_header(const jf_client *c, char *out, size_t cap) {
    int n = snprintf(out, cap, "Authorization: MediaBrowser Client=\"tinkerglass\", Device=\"DJI Goggles 3\", DeviceId=\"%s\", Version=\"" JF_VERSION "\"%s%s%s\r\n",
                     c->device_id, c->token[0] ? ", Token=\"" : "", c->token, c->token[0] ? "\"" : "");
    return n < 0 || (size_t)n >= cap ? JF_E_ARG : 0;
}

typedef struct { char *buf; size_t len, cap; int failed; } grow;

static int grow_cb(void *user, const uint8_t *data, size_t len) {
    grow *g = user;
    if (g->len + len + 1 > ANSWER_MAX) { g->failed = HTTP_E_TOO_BIG; return 1; }
    if (g->len + len + 1 > g->cap) {
        size_t cap = g->cap ? g->cap : 16384;
        while (cap < g->len + len + 1) cap *= 2;
        char *nb = realloc(g->buf, cap);
        if (!nb) { g->failed = JF_E_NOMEM; return 1; }
        g->buf = nb;
        g->cap = cap;
    }
    memcpy(g->buf + g->len, data, len);
    g->len += len;
    return 0;
}

typedef struct { char *js; size_t len; json_tok *t; int count; } answer;

static void answer_free(answer *a) {
    free(a->js);
    free(a->t);
    memset(a, 0, sizeof *a);
}

/* One API call. With a, the body is parsed as JSON (an empty body gives count 0). */
static int api(jf_client *c, const char *method, const char *path, const char *json_body, answer *a) {
    char url[1024], headers[512];
    if (a) memset(a, 0, sizeof *a);
    if (snprintf(url, sizeof url, "%s%s", c->base, path) >= (int)sizeof url) return JF_E_ARG;
    int e = jf_auth_header(c, headers, sizeof headers);
    if (e) return e;
    size_t hl = strlen(headers);
    snprintf(headers + hl, sizeof headers - hl, "Accept: application/json\r\n%s", json_body ? "Content-Type: application/json\r\n" : "");
    http_req req = { .method = method, .headers = headers, .body = json_body, .body_len = json_body ? strlen(json_body) : 0,
                     .timeout_ms = c->timeout_ms, .stop = c->stop };
    http_resp resp;
    grow g = { 0 };
    e = http_request(url, &req, &resp, grow_cb, &g);
    if (g.failed) e = g.failed;
    if (e) { free(g.buf); return e; }
    c->http_status = resp.status;
    if (resp.status == 401 || resp.status == 403) { free(g.buf); return JF_E_AUTH; }
    if (resp.status < 200 || resp.status >= 300) { free(g.buf); return JF_E_STATUS; }
    if (!a) { free(g.buf); return 0; }
    if (!g.len) { free(g.buf); return 0; }
    g.buf[g.len] = 0;
    a->js = g.buf;
    a->len = g.len;
    for (int max = (int)(g.len / 6) + 64;; max *= 2) {
        json_tok *t = realloc(a->t, (size_t)max * sizeof *t);
        if (!t) { answer_free(a); return JF_E_NOMEM; }
        a->t = t;
        a->count = json_parse(a->js, a->len, a->t, max);
        if (a->count != JSON_E_NOMEM) break;
    }
    if (a->count < 0) { answer_free(a); return JF_E_JSON; }
    return 0;
}

static void field(const answer *a, int obj, const char *key, char *out, size_t cap) {
    out[0] = 0;
    json_str(a->js, a->t, json_get(a->js, a->t, a->count, obj, key), out, cap);
}

int jf_public_info(jf_client *c, jf_info *info) {
    answer a;
    memset(info, 0, sizeof *info);
    int e = api(c, "GET", "/System/Info/Public", NULL, &a);
    if (e) return e;
    if (!a.count || a.t[0].type != JSON_OBJECT || json_get(a.js, a.t, a.count, 0, "Version") < 0) { answer_free(&a); return JF_E_JSON; }
    field(&a, 0, "ServerName", info->name, sizeof info->name);
    field(&a, 0, "Version", info->version, sizeof info->version);
    field(&a, 0, "Id", info->id, sizeof info->id);
    answer_free(&a);
    return 0;
}

int jf_qc_initiate(jf_client *c, char *secret, size_t secret_cap, char *code, size_t code_cap) {
    answer a;
    int e = api(c, "POST", "/QuickConnect/Initiate", NULL, &a);
    /* before 10.9 the same call was a GET */
    if (e == JF_E_STATUS && (c->http_status == 404 || c->http_status == 405)) e = api(c, "GET", "/QuickConnect/Initiate", NULL, &a);
    if (e) return e;
    if (!a.count) return JF_E_JSON;
    field(&a, 0, "Secret", secret, secret_cap);
    field(&a, 0, "Code", code, code_cap);
    answer_free(&a);
    return plain(secret, secret_cap) && code[0] ? 0 : JF_E_JSON;
}

int jf_qc_state(jf_client *c, const char *secret) {
    char path[256];
    if (!plain(secret, 128)) return JF_E_ARG;
    snprintf(path, sizeof path, "/QuickConnect/Connect?secret=%s", secret);
    answer a;
    int e = api(c, "GET", path, NULL, &a);
    if (e) return e;
    int ok = a.count ? json_bool(a.js, a.t, json_get(a.js, a.t, a.count, 0, "Authenticated")) : 0;
    answer_free(&a);
    return ok;
}

int jf_qc_login(jf_client *c, const char *secret) {
    char body[192];
    if (!plain(secret, 128)) return JF_E_ARG;
    snprintf(body, sizeof body, "{\"Secret\":\"%s\"}", secret);
    answer a;
    int e = api(c, "POST", "/Users/AuthenticateWithQuickConnect", body, &a);
    if (e) return e;
    char token[sizeof c->token], user[sizeof c->user_id];
    token[0] = user[0] = 0;
    if (a.count) {
        field(&a, 0, "AccessToken", token, sizeof token);
        field(&a, json_get(a.js, a.t, a.count, 0, "User"), "Id", user, sizeof user);
    }
    answer_free(&a);
    if (!plain(token, sizeof token) || !plain(user, sizeof user)) return JF_E_JSON;
    memcpy(c->token, token, sizeof token);
    memcpy(c->user_id, user, sizeof user);
    return 0;
}

int jf_me(jf_client *c, char *name, size_t cap) {
    answer a;
    if (cap) name[0] = 0;
    int e = api(c, "GET", "/Users/Me", NULL, &a);
    if (e) return e;
    char user[sizeof c->user_id] = "";
    if (a.count) {
        field(&a, 0, "Name", name, cap);
        field(&a, 0, "Id", user, sizeof user);
    }
    answer_free(&a);
    if (!plain(user, sizeof user)) return JF_E_JSON;
    if (!c->user_id[0]) memcpy(c->user_id, user, sizeof user);
    return 0;
}

static void read_item(const answer *a, int obj, jf_item *it) {
    memset(it, 0, sizeof *it);
    field(a, obj, "Id", it->id, sizeof it->id);
    field(a, obj, "Name", it->name, sizeof it->name);
    field(a, obj, "Type", it->type, sizeof it->type);
    field(a, obj, "SeriesName", it->series, sizeof it->series);
    field(a, obj, "SeriesId", it->series_id, sizeof it->series_id);
    it->is_folder = json_bool(a->js, a->t, json_get(a->js, a->t, a->count, obj, "IsFolder"));
    it->index = (int)json_int(a->js, a->t, json_get(a->js, a->t, a->count, obj, "IndexNumber"), -1);
    it->parent_index = (int)json_int(a->js, a->t, json_get(a->js, a->t, a->count, obj, "ParentIndexNumber"), -1);
    it->year = (int)json_int(a->js, a->t, json_get(a->js, a->t, a->count, obj, "ProductionYear"), 0);
    it->runtime_ticks = json_int(a->js, a->t, json_get(a->js, a->t, a->count, obj, "RunTimeTicks"), 0);
    int ud = json_get(a->js, a->t, a->count, obj, "UserData");
    it->position_ticks = json_int(a->js, a->t, json_get(a->js, a->t, a->count, ud, "PlaybackPositionTicks"), 0);
    it->played = json_bool(a->js, a->t, json_get(a->js, a->t, a->count, ud, "Played"));
    /* Trickplay: { "<media source>": { "<width>": { ... } } }: the first source, the narrowest pictures of 240 or more */
    int tp = json_get(a->js, a->t, a->count, obj, "Trickplay");
    memset(&it->trick, 0, sizeof it->trick);
    if (tp >= 0 && a->t[tp].type == JSON_OBJECT && a->t[tp].size > 0 && tp + 2 < a->count && a->t[tp + 2].type == JSON_OBJECT) {
        int src = tp + 2, k = src + 1;
        for (int i = 0; i < a->t[src].size && k >= 0 && k + 1 < a->count; i++) {
            int v = k + 1;
            int w = (int)json_int(a->js, a->t, json_get(a->js, a->t, a->count, v, "Width"), 0);
            if (w > 0 && (!it->trick.width || (it->trick.width < 240 && w > it->trick.width) || (w >= 240 && w < it->trick.width))) {
                it->trick.width = w;
                it->trick.height = (int)json_int(a->js, a->t, json_get(a->js, a->t, a->count, v, "Height"), 0);
                it->trick.tile_w = (int)json_int(a->js, a->t, json_get(a->js, a->t, a->count, v, "TileWidth"), 0);
                it->trick.tile_h = (int)json_int(a->js, a->t, json_get(a->js, a->t, a->count, v, "TileHeight"), 0);
                it->trick.count = (int)json_int(a->js, a->t, json_get(a->js, a->t, a->count, v, "ThumbnailCount"), 0);
                it->trick.interval_ms = (int)json_int(a->js, a->t, json_get(a->js, a->t, a->count, v, "Interval"), 0);
            }
            k = json_skip(a->t, a->count, v);
        }
        if (it->trick.height < 1 || it->trick.tile_w < 1 || it->trick.tile_h < 1 || it->trick.interval_ms < 1 || it->trick.count < 1) it->trick.width = 0;
    }
}

/* A list call: the answer is {"Items":[...],"TotalRecordCount":n}. */
static int list(jf_client *c, const char *path, jf_item *items, int max, int *total) {
    answer a;
    int e = api(c, "GET", path, NULL, &a);
    if (e) return e;
    int arr = a.count ? json_get(a.js, a.t, a.count, 0, "Items") : -1;
    if (arr < 0 || a.t[arr].type != JSON_ARRAY) { answer_free(&a); return JF_E_JSON; }
    int n = 0, i = arr + 1;
    for (int k = 0; k < a.t[arr].size && n < max; k++, i = json_skip(a.t, a.count, i)) {
        if (a.t[i].type != JSON_OBJECT) continue;
        read_item(&a, i, &items[n]);
        if (plain(items[n].id, sizeof items[n].id)) n++;      /* an item without a usable ID is left out */
    }
    if (total) *total = (int)json_int(a.js, a.t, json_get(a.js, a.t, a.count, 0, "TotalRecordCount"), a.t[arr].size);
    answer_free(&a);
    return n;
}

int jf_views(jf_client *c, jf_item *items, int max) {
    char path[256];
    if (!plain(c->user_id, sizeof c->user_id)) return JF_E_AUTH;
    snprintf(path, sizeof path, "/UserViews?userId=%s", c->user_id);
    return list(c, path, items, max, NULL);
}

int jf_items(jf_client *c, const char *parent_id, int start, int limit, jf_item *items, int max, int *total) {
    char path[512];
    if (!plain(c->user_id, sizeof c->user_id)) return JF_E_AUTH;
    if (!plain(parent_id, 40) || start < 0 || limit < 1) return JF_E_ARG;
    /* episodes and seasons by number, everything else by name: the numbers are absent there */
    snprintf(path, sizeof path,
             "/Items?userId=%s&parentId=%s&startIndex=%d&limit=%d&sortBy=ParentIndexNumber,IndexNumber,SortName&sortOrder=Ascending"
             "&enableImages=false&enableUserData=true&enableTotalRecordCount=true",
             c->user_id, parent_id, start, limit);
    return list(c, path, items, max, total);
}

int jf_resume(jf_client *c, jf_item *items, int max) {
    char path[256];
    if (!plain(c->user_id, sizeof c->user_id)) return JF_E_AUTH;
    snprintf(path, sizeof path, "/UserItems/Resume?userId=%s&mediaTypes=Video&limit=%d&enableImages=false&enableUserData=true", c->user_id, max);
    return list(c, path, items, max, NULL);
}

int jf_item_info(jf_client *c, const char *item_id, jf_item *item) {
    char path[256];
    if (!plain(c->user_id, sizeof c->user_id)) return JF_E_AUTH;
    if (!plain(item_id, 40)) return JF_E_ARG;
    snprintf(path, sizeof path, "/Items?userId=%s&ids=%s&enableImages=false&enableUserData=true&fields=Trickplay", c->user_id, item_id);
    int n = list(c, path, item, 1, NULL);
    if (n < 0) return n;
    if (n == 0) {
        c->http_status = 404;
        return JF_E_STATUS;
    }
    return 0;
}

int jf_trick_url(const jf_client *c, const char *item_id, int width, int index, char *out, size_t cap) {
    if (!plain(item_id, 40) || width < 1 || index < 0) return JF_E_ARG;
    return snprintf(out, cap, "%s/Videos/%s/Trickplay/%d/%d.jpg?mediaSourceId=%s", c->base, item_id, width, index, item_id) < (int)cap ? 0 : JF_E_ARG;
}

int jf_stream_url(const jf_client *c, const char *item_id, const jf_stream_opts *o, char *out, size_t cap) {
    static const jf_stream_opts defaults = { .audio_index = -1, .subtitle_index = -1 };
    if (!o) o = &defaults;
    if (!plain(item_id, 40) || (o->play_session && !plain(o->play_session, 64))) return JF_E_ARG;
    size_t n = 0;
#define ADD(...) do { int w = snprintf(out + n, cap - n, __VA_ARGS__); if (w < 0 || (size_t)w >= cap - n) return JF_E_ARG; n += (size_t)w; } while (0)
    /* AAC at 48 kHz stereo: what the A2DP path takes without resampling */
    ADD("%s/Videos/%s/stream.ts?static=false&mediaSourceId=%s&deviceId=%s", c->base, item_id, item_id, c->device_id);
    ADD("&videoCodec=%s&audioCodec=aac&audioSampleRate=48000&maxAudioChannels=2", o->hevc ? "hevc" : "h264");
    ADD("&maxWidth=%d&maxHeight=%d", o->max_width > 0 ? o->max_width : 1920, o->max_height > 0 ? o->max_height : 1080);
    ADD("&videoBitRate=%d&audioBitRate=%d", (o->video_kbps > 0 ? o->video_kbps : 8000) * 1000, (o->audio_kbps > 0 ? o->audio_kbps : 192) * 1000);
    if (o->start_ticks > 0) ADD("&startTimeTicks=%lld", o->start_ticks);
    if (o->audio_index >= 0) ADD("&audioStreamIndex=%d", o->audio_index);
    if (o->subtitle_index >= 0) ADD("&subtitleStreamIndex=%d&subtitleMethod=Encode", o->subtitle_index);
    if (o->play_session) ADD("&playSessionId=%s", o->play_session);
#undef ADD
    return 0;
}

int jf_report(jf_client *c, int kind, const char *item_id, const char *play_session, long long position_ticks, int paused) {
    static const char *const paths[] = { "/Sessions/Playing", "/Sessions/Playing/Progress", "/Sessions/Playing/Stopped" };
    char body[384];
    if (kind < 0 || kind > JF_REPORT_STOP || !plain(item_id, 40) || (play_session && !plain(play_session, 64))) return JF_E_ARG;
    snprintf(body, sizeof body, "{\"ItemId\":\"%s\",\"MediaSourceId\":\"%s\",\"PlaySessionId\":\"%s\",\"PositionTicks\":%lld,\"IsPaused\":%s,\"PlayMethod\":\"Transcode\"}",
             item_id, item_id, play_session ? play_session : "", position_ticks < 0 ? 0 : position_ticks, paused ? "true" : "false");
    return api(c, "POST", paths[kind], body, NULL);
}

int jf_logout(jf_client *c) { return api(c, "POST", "/Sessions/Logout", NULL, NULL); }

int jf_stop_encoding(jf_client *c, const char *play_session) {
    char path[256];
    if (!plain(play_session, 64)) return JF_E_ARG;
    snprintf(path, sizeof path, "/Videos/ActiveEncodings?deviceId=%s&playSessionId=%s", c->device_id, play_session);
    return api(c, "DELETE", path, NULL, NULL);
}
