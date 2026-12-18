// SPDX-License-Identifier: AGPL-3.0-or-later
/* jellyfin_player.
 *   --probe             the connection test: asks the configured server who it is, checks a saved
 *                       sign-in and shows the result on the mod's page (the status file)
 *   --sign-in           Quick Connect: shows a code on the page, waits for the approval, keeps the token
 *   --sign-out          ends the session on the server and removes the token
 * Development, from a shell:
 *   --list [parent]     the libraries, or the items of a folder, on stdout
 *   --play <item> [seconds|resume] [--paused]   plays an item from the given position, the sound on the
 *                       configured Bluetooth speaker;
 *                       SIGUSR1 pauses and plays again, --paused starts in the pause
 *   --play-url <url> [--no-reorder]   plays the video of an MPEG-TS stream, no sign-in */
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "art.h"
#include "avrcp.h"
#include "browse.h"
#include "ctl.h"
#include "http.h"
#include "jf.h"
#include "jpg.h"
#include "keys.h"
#include "lease.h"
#include "osd.h"
#include "play.h"
#include "store.h"
#include "tg_status.h"
#include "tg_ui.h"
#include "vout.h"
#include "tg_skermiebrotech_jellyfin_contract.h"

static volatile sig_atomic_t g_stop, g_paused;
static char g_status[512], g_log[512];

static void on_signal(int sig) {
    (void)sig;
    g_stop = 1;
}

/* SIGUSR1: pause, and play again. */
static void on_pause(int sig) {
    (void)sig;
    g_paused = !g_paused;
}

static void logf_(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void logf_(const char *fmt, ...) {
    struct stat st;
    /* run/ is on flash: the log starts anew instead of growing */
    const char *mode = stat(g_log, &st) == 0 && st.st_size > TG_JELLYFIN_LOG_MAX_BYTES ? "w" : "a";
    FILE *f = fopen(g_log, mode);
    if (!f) return;
    fprintf(f, "%lld ", (long long)time(NULL));
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}

/* The page's reading. live: with this process's pid, so it goes when the process does. */
static void status(int live, const char *tone, const char *value, const char *detail) {
    char text[768];
    int n = live ? tg_status_self(text, sizeof text) : 0;
    snprintf(text + n, sizeof text - (size_t)n, "tone=%s\nvalue=%s\ndetail=%s\nshort=%s\n", tone, value, detail, value);
    tg_status_store(g_status, text);
}

/* The client for the configured server, with the saved sign-in if there is one.
 * 0, or 1 after it wrote why not to the page (not_set: no address is set, which is no fault). */
static int client_open(jf_client *c, const char *data_dir, const char *config_file, int *not_set) {
    char server[200], path[512], device[40];
    if (not_set) *not_set = 0;
    store_get(config_file, "server", server, sizeof server);
    if (!server[0]) {
        status(0, "grey", "Not set up", "Set the server address in the web app");
        logf_("no server address is set");
        if (not_set) *not_set = 1;
        return 1;
    }
    if (store_path(path, sizeof path, data_dir, TG_JELLYFIN_DEVICE_ID_FILE) || store_device_id(path, device, sizeof device)) {
        status(0, "red", "Storage fault", "Cannot keep the device ID");
        logf_("error: cannot read or write %s: %s", path, strerror(errno));
        return 1;
    }
    int e = jf_init(c, server, device);
    if (e) {
        status(0, "red", "Bad address", jf_strerror(e));
        logf_("error: address \"%s\": %s", server, jf_strerror(e));
        return 1;
    }
    c->timeout_ms = TG_JELLYFIN_API_TIMEOUT_MS;
    c->stop = &g_stop;
    if (!store_path(path, sizeof path, data_dir, TG_JELLYFIN_SESSION_FILE)) {
        store_get(path, "token", c->token, sizeof c->token);
        store_get(path, "user", c->user_id, sizeof c->user_id);
    }
    return 0;
}

/* A failed call on the page and in the log. */
static void call_failed(const jf_client *c, const char *value, int e) {
    int link = e == HTTP_E_CONNECT || e == HTTP_E_TIMEOUT || e == HTTP_E_RESOLVE;
    char detail[160];
    if (e == JF_E_STATUS) snprintf(detail, sizeof detail, "The server answered with status %d", c->http_status);
    else snprintf(detail, sizeof detail, "%s%s", link ? "Switch Network on (Join); " : "", jf_strerror(e));
    status(0, "red", value, detail);
    logf_("error: %s: %s (status %d)", c->base, jf_strerror(e), c->http_status);
}

static int probe(const char *data_dir, const char *config_file) {
    jf_client c;
    int not_set, e;
    status(1, "blue", "Checking", "Asking the server");
    if (client_open(&c, data_dir, config_file, &not_set)) return !not_set;
    c.timeout_ms = TG_JELLYFIN_PROBE_TIMEOUT_MS;
    jf_info info;
    e = jf_public_info(&c, &info);
    if (e) {
        call_failed(&c, "No connection", e);
        return 1;
    }
    char who[96] = "", detail[200];
    const char *tone = "amber";
    if (!c.token[0]) {
        snprintf(detail, sizeof detail, "Jellyfin %s, not signed in", info.version);
    } else if ((e = jf_me(&c, who, sizeof who)) == 0) {
        snprintf(detail, sizeof detail, "Jellyfin %s, signed in as %s", info.version, who);
        tone = "green";
    } else if (e == JF_E_AUTH) {
        snprintf(detail, sizeof detail, "Jellyfin %s, the sign-in is no longer valid", info.version);
    } else {
        snprintf(detail, sizeof detail, "Jellyfin %s, sign-in check failed: %s", info.version, jf_strerror(e));
    }
    status(0, tone, info.name[0] ? info.name : "Jellyfin", detail);
    logf_("%s: %s (%s)", c.base, info.name, detail);
    return 0;
}

static int sign_in(const char *data_dir, const char *config_file) {
    jf_client c;
    char secret[128], code[16], path[512], text[256], who[96] = "";
    status(1, "blue", "Signing in", "Asking the server for a code");
    if (client_open(&c, data_dir, config_file, NULL)) return 1;
    int e = jf_qc_initiate(&c, secret, sizeof secret, code, sizeof code);
    if (e == JF_E_AUTH) {
        status(0, "red", "Quick Connect is off", "Switch Quick Connect on in the server's dashboard");
        logf_("error: %s refused Quick Connect (status %d)", c.base, c.http_status);
        return 1;
    }
    if (e) {
        call_failed(&c, "Sign-in failed", e);
        return 1;
    }
    logf_("%s: Quick Connect started, the code is on the page", c.base);
    status(1, "blue", code, "Enter this code in Jellyfin: your user menu, Quick Connect");
    time_t give_up = time(NULL) + TG_JELLYFIN_QC_WAIT_S;
    int failures = 0;
    for (;;) {
        for (int ms = 0; ms < TG_JELLYFIN_QC_POLL_MS && !g_stop; ms += 100) usleep(100000);
        if (g_stop) {
            status(0, "grey", "Not signed in", "The sign-in was stopped");
            return 0;
        }
        e = jf_qc_state(&c, secret);
        if (e == 1) break;
        /* one lost answer does not end the wait; a code the server forgot does */
        if (e < 0 && (e == JF_E_STATUS || ++failures >= 5)) {
            call_failed(&c, "Sign-in failed", e);
            return 1;
        }
        if (e == 0) failures = 0;
        if (time(NULL) >= give_up) {
            status(0, "amber", "Not signed in", "The code was not entered in time");
            logf_("the Quick Connect code was not approved in %d s", TG_JELLYFIN_QC_WAIT_S);
            return 1;
        }
    }
    e = jf_qc_login(&c, secret);
    if (e) {
        call_failed(&c, "Sign-in failed", e);
        return 1;
    }
    snprintf(text, sizeof text, "token=%s\nuser=%s\n", c.token, c.user_id);
    if (store_path(path, sizeof path, data_dir, TG_JELLYFIN_SESSION_FILE) || store_put(path, text)) {
        status(0, "red", "Storage fault", "Cannot keep the sign-in");
        logf_("error: cannot write the session file: %s", strerror(errno));
        return 1;
    }
    jf_me(&c, who, sizeof who);
    snprintf(text, sizeof text, "as %s", who[0] ? who : "your user");
    status(0, "green", "Signed in", text);
    logf_("%s: signed in %s", c.base, text);
    return 0;
}

static int sign_out(const char *data_dir, const char *config_file) {
    jf_client c;
    char path[512];
    if (store_path(path, sizeof path, data_dir, TG_JELLYFIN_SESSION_FILE)) return 1;
    /* the token goes from the goggles in every case; the server is told when it can be reached */
    if (client_open(&c, data_dir, config_file, NULL) == 0 && c.token[0]) {
        int e = jf_logout(&c);
        logf_("%s: sign-out on the server: %s", c.base, e ? jf_strerror(e) : "done");
    }
    if (unlink(path) < 0 && errno != ENOENT) {
        status(0, "red", "Storage fault", "Cannot remove the sign-in");
        return 1;
    }
    status(0, "grey", "Signed out", "");
    return 0;
}

static int list(const char *data_dir, const char *config_file, const char *parent) {
    static jf_item items[100];
    jf_client c;
    if (client_open(&c, data_dir, config_file, NULL)) return 1;
    int total = -1, n = parent ? jf_items(&c, parent, 0, 100, items, 100, &total) : jf_views(&c, items, 100);
    if (n < 0) {
        fprintf(stderr, "%s (status %d)\n", jf_strerror(n), c.http_status);
        return 1;
    }
    for (int i = 0; i < n; i++)
        printf("%s\t%s\t%s%s%s\t%lld s\n", items[i].id, items[i].type, items[i].series, items[i].series[0] ? ": " : "", items[i].name, items[i].runtime_ticks / 10000000);
    if (total > n) printf("(%d of %d)\n", n, total);
    return 0;
}

static void log_line(const char *line) { logf_("%s", line); }

/* Gives the screen back when the process dies: without the lease file core.display shows the GUI. */
static void on_crash(int sig) {
    lease_drop_in_signal();
    signal(sig, SIG_DFL);
    raise(sig);
}

/* ---- playing: the picture thread is the caller's, the control bar has its own ---- */

typedef struct {
    jf_client c;                /* NULL item: a plain URL, no server calls */
    const char *item;
    char session[40];
    pthread_mutex_t mu;         /* c and session: the picture thread asks for streams, the bar's thread reports */
    char title[200];
    long duration_s;
    int started;
    /* after a seek: the old transcoder's stop and the report, on a thread of their own */
    pthread_t after;
    int has_after;
    char old_session[40];
    long long after_ticks;
    /* the pictures: the art thread fills them and then sets the flag */
    char series_id[40];
    png_image backdrop, poster;
    volatile sig_atomic_t has_backdrop, has_poster;
    /* the trickplay pictures: the trick thread decodes the one for g_trick_s */
    struct { int width, height, tile_w, tile_h, count, interval_ms; } trick;
    pthread_mutex_t trick_mu;
    png_image trick_im;
    volatile sig_atomic_t trick_gen;    /* rises with each new picture */
} playing;

static volatile sig_atomic_t g_trick_s = -1;    /* the position whose picture is wanted, -1: none */

static volatile sig_atomic_t g_seek = -1, g_pos_s, g_sound, g_bar_done, g_wait = 1;
static volatile sig_atomic_t g_volume = 100;
static volatile long long g_show_ms;    /* the clock time of the stream's first picture */

/* The speaker's media buttons, from the sound thread to the bar's thread. */
static volatile sig_atomic_t g_media[8], g_media_r, g_media_w, g_has_bar;

static void on_media_key(void *user, int key) {
    (void)user;
    static const char *const names[] = { "", "play", "pause", "stop", "next", "previous", "volume up", "volume down" };
    if (key >= AVRCP_KEY_VOLUME) logf_("the speaker set the volume: %d %%", key - AVRCP_KEY_VOLUME);
    else logf_("media button: %s", key > 0 && key < 8 ? names[key] : "?");
    if (!g_has_bar) {
        if (key >= AVRCP_KEY_VOLUME) g_volume = key - AVRCP_KEY_VOLUME;
        /* no bar (a stream by its address): play and pause only */
        if (key == AVRCP_KEY_PLAY) g_paused = !g_paused;
        else if (key == AVRCP_KEY_PAUSE || key == AVRCP_KEY_STOP) g_paused = 1;
        return;
    }
    int next = (g_media_w + 1) % 8;
    if (next == g_media_r) return;
    g_media[g_media_w] = key;
    g_media_w = next;
}

/* The next button of the speaker as a CTL_KEY_; *volume: the volume that it set, or -1. */
static int media_key(int *volume) {
    static const int keys[] = { [AVRCP_KEY_VOLUME_UP] = CTL_KEY_UP, [AVRCP_KEY_VOLUME_DOWN] = CTL_KEY_DOWN, [AVRCP_KEY_PLAY] = CTL_KEY_MEDIA_PLAY, [AVRCP_KEY_PAUSE] = CTL_KEY_MEDIA_PAUSE, [AVRCP_KEY_STOP] = CTL_KEY_MEDIA_PAUSE,
                                [AVRCP_KEY_NEXT] = CTL_KEY_MEDIA_NEXT, [AVRCP_KEY_PREV] = CTL_KEY_MEDIA_PREV };
    *volume = -1;
    if (g_media_r == g_media_w) return CTL_KEY_NONE;
    int k = g_media[g_media_r];
    g_media_r = (g_media_r + 1) % 8;
    if (k >= AVRCP_KEY_VOLUME) {
        *volume = k - AVRCP_KEY_VOLUME;
        return CTL_KEY_NONE;
    }
    return k > 0 && k < (int)(sizeof keys / sizeof *keys) ? keys[k] : CTL_KEY_NONE;
}

static void on_note(void *user, const char *text) {
    (void)user;
    logf_("%s", text);
}

static void on_progress(void *user, const play_stats *st) {
    (void)user;
    char value[32], detail[96];
    unsigned s = (unsigned)(st->at_us / 1000000);
    g_pos_s = (sig_atomic_t)s;
    g_sound = st->sound;
    if (!st->waiting) g_show_ms = (long long)(st->first_show_us / 1000);
    g_wait = st->waiting;
    snprintf(value, sizeof value, "%s %u:%02u", g_paused ? "Paused" : "Playing", s / 60, s % 60);
    snprintf(detail, sizeof detail, "%dx%d, %llu pictures, %s", st->width, st->height, st->shown, st->sound > 0 ? "sound on" : "no sound");
    status(1, g_paused ? "amber" : "green", value, detail);
}

/* play.h's source: the stream of the item from a position. The transcoder of the stream before
 * it is stopped, and each stream has its own play session. */
static void *after_seek(void *arg) {
    playing *pl = arg;
    pthread_mutex_lock(&pl->mu);
    jf_client *c = &pl->c;
    c->stop = NULL;
    c->timeout_ms = TG_JELLYFIN_PROBE_TIMEOUT_MS;
    int e = jf_stop_encoding(c, pl->old_session);
    if (e) logf_("transcoder stop: %s (status %d)", jf_strerror(e), c->http_status);
    e = jf_report(c, JF_REPORT_PROGRESS, pl->item, pl->session, pl->after_ticks, 0);
    if (e) logf_("playback progress report: %s (status %d)", jf_strerror(e), c->http_status);
    pthread_mutex_unlock(&pl->mu);
    return NULL;
}

static int item_stream(void *user, long start_s, char *url, size_t cap) {
    playing *pl = user;
    if (pl->has_after) pthread_join(pl->after, NULL);
    pl->has_after = 0;
    pthread_mutex_lock(&pl->mu);
    jf_client *c = &pl->c;
    c->stop = NULL;
    snprintf(pl->old_session, sizeof pl->old_session, "%s", pl->session);
    long long ticks = start_s > 0 ? start_s * 10000000LL : 0;
    jf_stream_opts o = { .start_ticks = ticks, .audio_index = -1, .subtitle_index = -1, .play_session = pl->session };
    int rc = store_random_id(pl->session, sizeof pl->session) || jf_stream_url(c, pl->item, &o, url, cap);
    if (!rc && !pl->started) {
        int e = jf_report(c, JF_REPORT_START, pl->item, pl->session, ticks, 0);
        if (e) logf_("playback start report: %s (status %d)", jf_strerror(e), c->http_status);
        pl->started = 1;
    } else if (!rc) {
        /* measured: these two calls took 0.8 to 1.8 s before the request of the new stream */
        pl->after_ticks = ticks;
        pl->has_after = pthread_create(&pl->after, NULL, after_seek, pl) == 0;
    }
    if (!rc) logf_("stream from %ld s", start_s);
    pthread_mutex_unlock(&pl->mu);
    return rc;
}

static void report_progress(playing *pl) {
    if (!pl->item || !pl->started) return;
    pthread_mutex_lock(&pl->mu);
    pl->c.stop = NULL;
    pl->c.timeout_ms = TG_JELLYFIN_PROBE_TIMEOUT_MS;
    jf_report(&pl->c, JF_REPORT_PROGRESS, pl->item, pl->session, (long long)g_pos_s * 10000000LL, g_paused);
    pthread_mutex_unlock(&pl->mu);
}

static long long mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* The pictures of the item, on a thread of their own: the buttons stay live while they load. */
static void *art_main(void *arg) {
    playing *pl = arg;
    jf_client c = pl->c;        /* a copy: the calls of the other threads change theirs */
    const char *cover = pl->series_id[0] ? pl->series_id : pl->item;
    int t = TG_JELLYFIN_ART_TIMEOUT_MS;
    if (art_fetch(&c, pl->item, "Backdrop", TG_JELLYFIN_BACKDROP_W, TG_JELLYFIN_BACKDROP_H, t, &g_stop, &pl->backdrop) == 0
        || (pl->series_id[0] && art_fetch(&c, pl->series_id, "Backdrop", TG_JELLYFIN_BACKDROP_W, TG_JELLYFIN_BACKDROP_H, t, &g_stop, &pl->backdrop) == 0))
        pl->has_backdrop = 1;
    if (art_fetch(&c, cover, "Primary", TG_JELLYFIN_POSTER_W, TG_JELLYFIN_POSTER_H, t, &g_stop, &pl->poster) == 0) pl->has_poster = 1;
    return NULL;
}

/* The picture of the wanted position, on a thread of its own: a sheet comes over the network. */
static void *trick_main(void *arg) {
    playing *pl = arg;
    jf_client c = pl->c;
    uint8_t *sheet = NULL;
    size_t sheet_len = 0;
    int have = -1, done = -1, per = pl->trick.tile_w * pl->trick.tile_h;
    while (!g_bar_done && !g_stop) {
        long want = g_trick_s;
        int index = want < 0 ? -1 : (int)((long long)want * 1000 / pl->trick.interval_ms);
        if (index >= pl->trick.count) index = pl->trick.count - 1;
        if (index < 0 || index == done) {
            usleep(40000);
            continue;
        }
        done = index;
        if (index / per != have) {
            char url[512];
            free(sheet);
            sheet = NULL;
            have = -1;
            if (jf_trick_url(&c, pl->item, pl->trick.width, index / per, url, sizeof url)
                || art_get(&c, url, TG_JELLYFIN_ART_TIMEOUT_MS, &g_stop, &sheet, &sheet_len)) continue;
            have = index / per;
        }
        png_image im;
        int at = index % per;
        if (jpg_decode_rect(sheet, sheet_len, at % pl->trick.tile_w * pl->trick.width, at / pl->trick.tile_w * pl->trick.height, pl->trick.width, pl->trick.height, &im)) continue;
        pthread_mutex_lock(&pl->trick_mu);
        png_free(&pl->trick_im);
        pl->trick_im = im;
        pl->trick_gen++;
        pthread_mutex_unlock(&pl->trick_mu);
    }
    free(sheet);
    return NULL;
}

/* The control bar's thread: the load screen, the buttons, the bar, the progress reports. */
static void *bar_main(void *arg) {
    playing *pl = arg;
    static const int keys[] = { [TG_UI_OK] = CTL_KEY_OK, [TG_UI_LEFT] = CTL_KEY_LEFT, [TG_UI_RIGHT] = CTL_KEY_RIGHT, [TG_UI_UP] = CTL_KEY_UP,
                                [TG_UI_DOWN] = CTL_KEY_DOWN, [TG_UI_BACK] = CTL_KEY_BACK, [TG_UI_EXIT] = CTL_KEY_BACK };
    /* the whole screen: the load screen fills it, the bar and the load icon use their parts */
    tg_ui *ui = tg_ui_open_popup_at("jellyfin", 0, 0, TG_UI_W, TG_UI_H);
    /* the toolkit took the stop signals for its own flag: they are this program's */
    signal(SIGTERM, on_signal);
    signal(SIGINT, on_signal);
    if (!ui) {
        logf_("the control bar cannot be shown: only Back works");
        if (keys_start(&g_stop) < 0) logf_("the Back button cannot be read: the stream plays to its end");
        return NULL;
    }
    tg_ui_key_sounds(ui);
    pthread_t art;
    int has_art = pl->item && pthread_create(&art, NULL, art_main, pl) == 0;
    pthread_t trick;
    int has_trick = pl->item && pl->trick.width && pthread_create(&trick, NULL, trick_main, pl) == 0;
    long preview_s = -1, drawn_preview = -1;
    int drawn_gen = -1;
    ctl_state c;
    ctl_init(&c, pl->duration_s, g_paused);
    c.volume = g_volume;
    c.volume_step = TG_JELLYFIN_VOLUME_STEP;
    int drawn_volume = -1;
    int shown = -1, drawn_paused = -1, drawn_sound = 0, drawn_poster = 0, alpha = -1;
    int loading = 1, waited = 0, drawn_backdrop = -1;
    long drawn_s = -1;
    long long reported = mono_ms(), spun = 0;
    while (!g_bar_done && !g_stop) {
        int k = tg_ui_key(ui, loading || waited ? 90 : 200);
#ifdef TG_HOST
        if (k == TG_UI_NONE) usleep(200000);    /* the toolkit's scripted keys do not wait */
#endif
        long long now = mono_ms();
        /* a stream was asked for, or its first picture is not on the screen yet */
        int busy = g_wait || now < g_show_ms;
        if (loading) {
            if (k == TG_UI_BACK || k == TG_UI_EXIT) {
                g_stop = 1;
                break;
            }
            if (busy) {
                if (now - spun >= 90 || drawn_backdrop != pl->has_backdrop) {
                    osd_theme(getenv("TG_RUN_ROOT"));
                    osd_loading(ui, pl->has_backdrop ? &pl->backdrop : NULL, pl->title, now);
                    tg_ui_present(ui);
                    drawn_backdrop = pl->has_backdrop;
                    spun = now;
                }
                if (alpha != 255) lease_alpha(alpha = 255);
                continue;
            }
            loading = 0;
            osd_clear(ui);
            tg_ui_present(ui);
            lease_alpha(alpha = 0);
            c.key_ms = now;
            k = TG_UI_NONE;
        }
        long seek = -1;
        /* a pause from the signal (a host's command) shows as one from the button */
        if (!!g_paused != c.paused) {
            c.paused = !!g_paused;
            c.visible = 1;
            c.key_ms = now;
        }
        int key = k >= 0 && k < (int)(sizeof keys / sizeof *keys) ? keys[k] : CTL_KEY_NONE;
        int from_speaker = -1;
        if (key == CTL_KEY_NONE) key = media_key(&from_speaker);
        int act = ctl_key(&c, key, g_pos_s, now, &seek) | ctl_tick(&c, now, &seek);
        if (from_speaker >= 0) act |= ctl_volume(&c, from_speaker, now);
        if (act & CTL_STOP) {
            g_stop = 1;
            break;
        }
        if (act & CTL_VOLUME) g_volume = c.volume;
        if (act & CTL_PAUSE) g_paused = 1;
        if (act & CTL_PLAY) g_paused = 0;
        if (act & CTL_SEEK) {
            if (pl->item) {
                g_pos_s = (sig_atomic_t)seek;
                g_wait = 1;
                g_seek = (sig_atomic_t)seek;
                busy = 1;
            } else {
                logf_("a plain URL has no seek");
            }
        }
        long at = ctl_shown(&c, g_pos_s);
        int draw = 0;
        int volume = ctl_volume_shown(&c, now) ? c.volume : -1;
        if (c.visible != shown || (c.visible && (at != drawn_s || c.paused != drawn_paused || g_sound != drawn_sound || pl->has_poster != drawn_poster || volume != drawn_volume))) {
            osd_view v = { .title = pl->title, .pos_s = at, .duration_s = pl->duration_s, .paused = c.paused, .seeking = c.target_s >= 0, .sound = g_sound,
                           .poster = pl->has_poster ? &pl->poster : NULL, .volume = volume };
            drawn_volume = volume;
            osd_theme(getenv("TG_RUN_ROOT"));
            osd_draw(ui, &v, c.visible);
            draw = 1;
            shown = c.visible;
            drawn_s = at;
            drawn_paused = c.paused;
            drawn_sound = g_sound;
            drawn_poster = pl->has_poster;
        }
        /* the picture of the seek's target: while the steps collect, and until the film is there */
        if (c.target_s >= 0) preview_s = c.target_s;
        else if (!busy) preview_s = -1;
        if (has_trick) {
            g_trick_s = (sig_atomic_t)preview_s;
            if (preview_s != drawn_preview || (preview_s >= 0 && pl->trick_gen != drawn_gen)) {
                pthread_mutex_lock(&pl->trick_mu);
                osd_preview(ui, preview_s >= 0 ? &pl->trick_im : NULL, preview_s, pl->duration_s);
                drawn_gen = pl->trick_gen;
                pthread_mutex_unlock(&pl->trick_mu);
                drawn_preview = preview_s;
                draw = 1;
            }
        }
        /* the load icon while the server makes the stream of a seek */
        if (busy ? now - spun >= 90 : waited) {
            osd_wait(ui, now, busy);
            spun = now;
            draw = 1;
        }
        waited = busy;
        if (draw) tg_ui_present(ui);
        /* the goggles' UI layer carries the bar and the icon: it shows only while one of them does */
        int want = c.visible || busy ? 255 : 0;
        if (want != alpha) lease_alpha(alpha = want);
        if ((act & (CTL_PAUSE | CTL_PLAY)) || now - reported >= TG_JELLYFIN_REPORT_S * 1000) {
            reported = now;
            report_progress(pl);
        }
    }
    lease_alpha(0);
    if (has_art) pthread_join(art, NULL);
    if (has_trick) pthread_join(trick, NULL);
    tg_ui_close(ui);
    signal(SIGTERM, on_signal);
    signal(SIGINT, on_signal);
    return NULL;
}

/* Plays one stream (pl->item: of a server item, with seek) and writes the result to the page and
 * the log. st is filled in every case. */
static int play_stream(playing *pl, const char *url, const char *headers, const char *speaker, long start_s, int reorder, play_stats *st) {
    static const int crashes[] = { SIGSEGV, SIGBUS, SIGABRT, SIGILL, SIGFPE };
    for (size_t i = 0; i < sizeof crashes / sizeof *crashes; i++) signal(crashes[i], on_crash);
    memset(st, 0, sizeof *st);
    vout_set_log(log_line);
    vout_prepare();
    status(1, "blue", "Starting", "Waiting for the stream");
    if (lease_begin() < 0) {
        status(0, "red", "Screen busy", "The goggles' UI did not give the screen");
        logf_("error: core.display did not hide the GUI");
        return 1;
    }
    pthread_t bar;
    int has_bar = 0;
    g_pos_s = (sig_atomic_t)start_s;
#ifdef TG_HOST
    /* host tests: the toolkit reads its keys from $TG_UI_KEYS, and ends the program without them */
    if (getenv("TG_UI_KEYS"))
#endif
        g_has_bar = has_bar = pthread_create(&bar, NULL, bar_main, pl) == 0;
    const char *lead = getenv("JF_LEAD_MS");
    play_opts o = { .url = url, .headers = headers, .stop = &g_stop, .paused = &g_paused, .reorder = reorder, .lead_ms = lead ? atoi(lead) : TG_JELLYFIN_PLAY_LEAD_MS,
                    .seek_lead_ms = lead ? atoi(lead) : TG_JELLYFIN_SEEK_LEAD_MS,
                    .decode_ms = getenv("JF_DECODE_MS") ? atoi(getenv("JF_DECODE_MS")) : TG_JELLYFIN_PLAY_DECODE_MS,
                    .fit_display = !getenv("JF_NO_FIT"), .progress = on_progress, .note = on_note, .title = pl->title, .media_key = on_media_key, .speaker = speaker, .volume = &g_volume, .queue_bytes = TG_JELLYFIN_PLAY_QUEUE_BYTES,
                    .audio_delay_ms = getenv("JF_AUDIO_DELAY_MS") ? atoi(getenv("JF_AUDIO_DELAY_MS")) : TG_JELLYFIN_AUDIO_DELAY_MS,
                    .source = pl->item ? item_stream : NULL, .start_s = start_s, .seek_s = pl->item ? &g_seek : NULL, .user = pl };
    logf_("play %s (reorder %d, lead %d ms)", pl->item ? pl->item : url, reorder, o.lead_ms);
    int e = play_run(&o, st);
    g_bar_done = 1;
    if (has_bar) pthread_join(bar, NULL);
    lease_end();
    logf_("%s: %dx%d, %llu units, %llu to the decoder, %llu dropped, %llu shown (%llu out of order), %u.%u s, %u timing restarts, %llu late (worst %u ms); stream: %llu packets, %llu lost, %llu resyncs, status %d",
          e == 0 ? "end of the stream" : e == PLAY_STOPPED ? "stopped" : play_strerror(e), st->width, st->height, st->units, st->submitted, st->dropped,
          st->shown, st->misordered, (unsigned)(st->position_us / 1000000), (unsigned)(st->position_us / 100000 % 10), st->restarts, st->late, (unsigned)(st->max_late_us / 1000),
          (unsigned long long)st->ts.packets, (unsigned long long)st->ts.cc_errors, (unsigned long long)st->ts.resyncs, st->http_status);
    logf_("speed %.4f for a screen of %.3f Hz; decode time %d ms: %llu pictures left the decoder after their time (worst %llu ms)", st->speed, st->refresh_hz,
          o.decode_ms, st->overdue, st->worst_overdue_us / 1000);
    logf_("time between pictures at the output: %llu under 10 ms, %llu of 10 to 30, %llu of 30 to 50, %llu of 50 to 70, %llu longer",
          st->gaps[0], st->gaps[1], st->gaps[2], st->gaps[3], st->gaps[4]);
    if (pl->item) logf_("%u seeks, at %u s of the item", st->seeks, (unsigned)(st->at_us / 1000000));
    const audio_stats *au = &st->audio;
    if (st->sound < 0) logf_("no sound: %s", st->sound_note);
    if (st->sound && au->rate_out)
        logf_("sound: %d Hz, %d channels to SBC %d Hz, bit pool %d; delay %d ms (%s); %llu frames, %llu not decoded, %llu after their time, %llu timing starts; %llu packets, %llu not sent",
              au->rate_in, au->channels, au->rate_out, au->bitpool, au->delay_ms, au->delay_reported ? "reported by the speaker" : "the default", au->frames, au->bad, au->late,
              au->starts, au->packets, au->lost);
    if (st->sound && au->link[0]) logf_("speaker: %s", au->link);
    if (e < 0) {
        char detail[96];
        if (e == PLAY_E_STATUS) snprintf(detail, sizeof detail, "The server answered with status %d", st->http_status);
        else snprintf(detail, sizeof detail, "%s", play_strerror(e));
        status(0, "red", "Playback failed", detail);
        return 1;
    }
    status(0, "grey", e == PLAY_STOPPED ? "Stopped" : "Finished", "");
    return 0;
}

/* The speaker: the one chosen on the goggles (the data folder), else the setting. */
static void speaker_address(const char *data_dir, const char *config_file, char *out, size_t cap) {
    char path[512];
    out[0] = 0;
    /* an empty address in the file is a choice too: no speaker */
    if (!store_path(path, sizeof path, data_dir, TG_JELLYFIN_SPEAKER_FILE) && store_get(path, "address", out, cap)) return;
    store_get(config_file, "speaker", out, cap);
}

static int play_item(const char *data_dir, const char *config_file, const char *item, long start_s) {
    static playing pl;
    char header[512], speaker[32];
    if (client_open(&pl.c, data_dir, config_file, NULL)) return 1;
    if (!pl.c.token[0]) {
        status(0, "amber", "Not signed in", "Sign in first");
        return 1;
    }
    speaker_address(data_dir, config_file, speaker, sizeof speaker);
    char volume_path[512] = "", volume_text[32];
    if (!store_path(volume_path, sizeof volume_path, data_dir, TG_JELLYFIN_VOLUME_FILE) && store_get(volume_path, "volume", volume_text, sizeof volume_text)) {
        int v = atoi(volume_text);
        g_volume = v < 0 ? 0 : v > 100 ? 100 : v;
    }
    int volume_before = g_volume;
    pthread_mutex_init(&pl.mu, NULL);
    pthread_mutex_init(&pl.trick_mu, NULL);
    pl.item = item;
    jf_item info;
    int e = jf_item_info(&pl.c, item, &info);
    if (e == JF_E_ARG || jf_auth_header(&pl.c, header, sizeof header)) {
        status(0, "red", "Playback failed", "The item ID is not valid");
        return 1;
    }
    if (e) {
        logf_("item information: %s (status %d)", jf_strerror(e), pl.c.http_status);
    } else {
        if (info.series[0]) snprintf(pl.title, sizeof pl.title, "%s: %s", info.series, info.name);
        else snprintf(pl.title, sizeof pl.title, "%s", info.name);
        pl.duration_s = (long)(info.runtime_ticks / 10000000);
        snprintf(pl.series_id, sizeof pl.series_id, "%s", info.series_id);
        pl.trick.width = info.trick.width;
        pl.trick.height = info.trick.height;
        pl.trick.tile_w = info.trick.tile_w;
        pl.trick.tile_h = info.trick.tile_h;
        pl.trick.count = info.trick.count;
        pl.trick.interval_ms = info.trick.interval_ms;
        if (info.trick.width) logf_("trickplay: %dx%d, %dx%d on a sheet, %d pictures, one each %d ms", info.trick.width, info.trick.height, info.trick.tile_w, info.trick.tile_h, info.trick.count, info.trick.interval_ms);
        else logf_("trickplay: the item has none");
        /* -1: from where the user stopped */
        if (start_s < 0) start_s = (long)(info.position_ticks / 10000000);
    }
    if (start_s < 0) start_s = 0;
    play_stats st;
    int rc = play_stream(&pl, NULL, header, speaker, start_s, 1, &st);
    if (pl.has_after) pthread_join(pl.after, NULL);
    if (g_volume != volume_before && volume_path[0]) {
        snprintf(volume_text, sizeof volume_text, "volume=%d\n", (int)g_volume);
        store_put(volume_path, volume_text);
    }
    /* after Back the stop flag is set: these calls must still go out, and the transcoder must not run on */
    pl.c.stop = NULL;
    pl.c.timeout_ms = TG_JELLYFIN_PROBE_TIMEOUT_MS;
    if (pl.session[0]) {
        e = jf_stop_encoding(&pl.c, pl.session);
        if (e) logf_("transcoder stop: %s (status %d)", jf_strerror(e), pl.c.http_status);
        e = jf_report(&pl.c, JF_REPORT_STOP, item, pl.session, (long long)st.at_us * 10, 0);
        if (e) logf_("playback stop report: %s (status %d)", jf_strerror(e), pl.c.http_status);
    }
    return rc;
}

/* The library on the goggles' screen. */
static int browse(const char *data_dir, const char *config_file, const char *self) {
    static jf_client c;
    int not_set = 0;
    int opened = client_open(&c, data_dir, config_file, &not_set) == 0;
    /* a list that hangs must not hold the screen: the calls end with their time limit, not with the stop flag */
    c.stop = NULL;
    browse_env env = { .c = opened ? &c : NULL, .self = self, .data_dir = data_dir, .config_file = config_file, .log = log_line };
    logf_("browser: open");
    int rc = browse_run(&env);
    logf_("browser: closed");
    return rc;
}

int main(int argc, char **argv) {
    const char *run = getenv("TG_RUN_DIR"), *data = getenv("TG_DATA_DIR"), *config = getenv("TG_CONFIG_FILE");
    if (!run || !data || !config) {
        fprintf(stderr, "jellyfin_player: start it from the tinkerglass console (TG_RUN_DIR, TG_DATA_DIR, TG_CONFIG_FILE)\n");
        return 2;
    }
    if (store_path(g_status, sizeof g_status, run, TG_JELLYFIN_STATUS_FILE) || store_path(g_log, sizeof g_log, run, TG_JELLYFIN_LOG_FILE)) return 2;
    mkdir(run, 0755);
    mkdir(data, 0755);
    signal(SIGTERM, on_signal);
    signal(SIGINT, on_signal);
    signal(SIGPIPE, SIG_IGN);
    if (argc > 2 && (!strcmp(argv[1], "--play-url") || !strcmp(argv[1], "--play"))) {
        signal(SIGUSR1, on_pause);
        /* --paused as the last argument: the stream is opened and waits for SIGUSR1 */
        if (!strcmp(argv[argc - 1], "--paused")) g_paused = 1;
        play_stats st;
        char speaker[32];
        static playing url_only;
        speaker_address(data, config, speaker, sizeof speaker);
        pthread_mutex_init(&url_only.mu, NULL);
        /* --play <item> resume: from where the user stopped */
        long start = argc > 3 && !strcmp(argv[3], "resume") ? -1 : argc > 3 ? atol(argv[3]) : 0;
        int rc = !strcmp(argv[1], "--play") ? play_item(data, config, argv[2], start)
                                            : play_stream(&url_only, argv[2], NULL, speaker, 0, !(argc > 3 && !strcmp(argv[3], "--no-reorder")), &st);
        /* the decoder cannot be closed on this firmware, and DJI's libraries must not run their exit handlers */
        _exit(rc);
    }
    if (argc > 1 && !strcmp(argv[1], "--browse")) {
        /* /proc/self/exe: the menu starts the program by a path that a new install can replace */
        static char self[512];
        ssize_t n = readlink("/proc/self/exe", self, sizeof self - 1);
        if (n <= 0) snprintf(self, sizeof self, "%s", argv[0]);
        else self[n] = 0;
        return browse(data, config, self);
    }
    if (argc > 1 && !strcmp(argv[1], "--sign-in")) return sign_in(data, config);
    if (argc > 1 && !strcmp(argv[1], "--sign-out")) return sign_out(data, config);
    if (argc > 1 && !strcmp(argv[1], "--list")) return list(data, config, argc > 2 ? argv[2] : NULL);
    if (argc > 1 && strcmp(argv[1], "--probe")) {
        fprintf(stderr, "usage: jellyfin_player [--browse | --probe | --sign-in | --sign-out | --list [parent] | --play <item> [seconds] | --play-url <url> [--no-reorder]]\n");
        return 2;
    }
    return probe(data, config);
}
