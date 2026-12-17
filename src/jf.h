// SPDX-License-Identifier: AGPL-3.0-or-later
/* Client for the parts of the Jellyfin HTTP API that the player uses. */
#ifndef JF_H
#define JF_H
#include <signal.h>
#include <stddef.h>

#define JF_VERSION "0.1.0"

/* Besides these, a call can return an HTTP_E_* value of http.h (transport). */
enum {
    JF_E_STATUS = -20,      /* the server answered with an error status (jf_client.http_status) */
    JF_E_AUTH = -21,        /* 401 or 403: no or a bad token, or Quick Connect is off */
    JF_E_JSON = -22,        /* the answer is not the JSON that was expected */
    JF_E_ARG = -23,         /* an ID or address with characters that are not allowed */
    JF_E_NOMEM = -24,
};

typedef struct {
    char base[200];         /* http://host:port[/prefix], no slash at the end */
    char token[80];         /* empty: not signed in */
    char user_id[40];
    char device_id[40];
    int timeout_ms;         /* 0: http.h's default */
    const volatile sig_atomic_t *stop;
    int http_status;        /* of the last call that got an answer */
} jf_client;

typedef struct { char name[96], version[32], id[40]; } jf_info;

typedef struct {
    char id[40];
    char name[160];
    char type[24];          /* Movie, Series, Season, Episode, CollectionFolder, Folder, BoxSet, ... */
    char series[96];        /* an episode's series */
    char series_id[40];
    int is_folder;
    int index, parent_index;        /* episode and season number, -1 when absent */
    int year;                       /* 0 when absent */
    int played;
    long long runtime_ticks;        /* 100 ns units; 0 when absent */
    long long position_ticks;       /* where the user stopped */
    /* the trickplay pictures (jf_item_info only): sheets of tile_w x tile_h pictures of width x
     * height, one picture each interval_ms; width 0: the item has none */
    struct { int width, height, tile_w, tile_h, count, interval_ms; } trick;
} jf_item;

typedef struct {
    int hevc;               /* ask for H.265 instead of H.264 */
    int max_width, max_height;      /* 0: 1920 x 1080 */
    int video_kbps;         /* 0: 8000 */
    int audio_kbps;         /* 0: 192 */
    long long start_ticks;
    int audio_index;        /* the item's stream index, -1: the server's choice */
    int subtitle_index;     /* burned into the picture, -1: none */
    const char *play_session;       /* may be NULL */
} jf_stream_opts;

enum { JF_REPORT_START, JF_REPORT_PROGRESS, JF_REPORT_STOP };

/* Sets base from what a user typed: adds http://, and port 8096 when neither a scheme nor a port
 * was given; https:// gives HTTP_E_TLS. device_id: letters, digits and '-'. */
int jf_init(jf_client *c, const char *address, const char *device_id);
const char *jf_strerror(int err);

int jf_public_info(jf_client *c, jf_info *info);

/* Quick Connect: initiate gives a secret and the code the user types in another Jellyfin client;
 * state is 1 once they approved, 0 before; login then signs in (fills token and user_id). */
int jf_qc_initiate(jf_client *c, char *secret, size_t secret_cap, char *code, size_t code_cap);
int jf_qc_state(jf_client *c, const char *secret);
int jf_qc_login(jf_client *c, const char *secret);

/* Checks the token: the user's name, and user_id when it is still empty. */
int jf_me(jf_client *c, char *name, size_t cap);

/* Lists: the number of items written (at most max); *total, when not NULL, the server's count. */
int jf_views(jf_client *c, jf_item *items, int max);
int jf_items(jf_client *c, const char *parent_id, int start, int limit, jf_item *items, int max, int *total);
int jf_resume(jf_client *c, jf_item *items, int max);
/* One item by its ID: 0, or an error (JF_E_STATUS with http_status 404 when it is not there). */
int jf_item_info(jf_client *c, const char *item_id, jf_item *item);

/* The URL of a transcoded MPEG-TS stream and the header line that authorizes requests. */
int jf_stream_url(const jf_client *c, const char *item_id, const jf_stream_opts *o, char *out, size_t cap);
int jf_auth_header(const jf_client *c, char *out, size_t cap);

/* Ends the session on the server: the token is no longer valid there. */
int jf_logout(jf_client *c);
/* Stops the server's transcoder for a play session that was not played to its end. */
int jf_stop_encoding(jf_client *c, const char *play_session);

/* The URL of sheet number index of an item's trickplay pictures (JPEG). */
int jf_trick_url(const jf_client *c, const char *item_id, int width, int index, char *out, size_t cap);

int jf_report(jf_client *c, int kind, const char *item_id, const char *play_session, long long position_ticks, int paused);

#endif
