// SPDX-License-Identifier: AGPL-3.0-or-later
/* Bluetooth for the host tests. $BT_DEVICES: "address|name|paired|audio|rssi" separated by ';'.
 * $BT_OFF: off until bt_start. $BT_START_FAIL, $BT_PAIR_FAIL: the text of the failure.
 * Calls are written to $BT_LOG. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "bt.h"

static int g_started, g_scan;
static char g_paired[8][18], g_gone[8][18];
static int g_npaired, g_ngone;

static void note(const char *fmt, const char *arg) {
    const char *p = getenv("BT_LOG");
    FILE *f = p ? fopen(p, "a") : NULL;
    if (!f) return;
    fprintf(f, fmt, arg);
    fputc('\n', f);
    fclose(f);
}

static int in(char list[][18], int n, const char *a) {
    for (int i = 0; i < n; i++) if (!strcmp(list[i], a)) return 1;
    return 0;
}

int bt_address_ok(const char *t) { return t && strlen(t) == 17 && t[2] == ':' && t[14] == ':'; }
int bt_on(void) { return g_started || !getenv("BT_OFF"); }

int bt_start(void (*step)(void *user, const char *what), void *user, char *err, size_t cap) {
    const char *fail = getenv("BT_START_FAIL");
    if (step) step(user, "Starting the radio");
    note("start%s", "");
    if (fail) {
        snprintf(err, cap, "%s", fail);
        return -1;
    }
    g_started = 1;
    return 0;
}

int bt_scan(int on) {
    note("scan %s", on ? "on" : "off");
    g_scan = on;
    return 0;
}

int bt_devices(bt_device *out, int max) {
    char buf[1024];
    int n = 0;
    snprintf(buf, sizeof buf, "%s", getenv("BT_DEVICES") ? getenv("BT_DEVICES") : "");
    for (char *save, *d = strtok_r(buf, ";", &save); d && n < max; d = strtok_r(NULL, ";", &save)) {
        bt_device *o = &out[n];
        int seen_in_scan = 0;
        memset(o, 0, sizeof *o);
        if (sscanf(d, "%17[^|]|%63[^|]|%d|%d|%d", o->address, o->name, &o->paired, &o->audio, &o->rssi) < 5) continue;
        if (!strcmp(o->name, "-")) o->name[0] = 0;
        seen_in_scan = !o->paired;
        if (in(g_paired, g_npaired, o->address)) o->paired = 1;
        if (in(g_gone, g_ngone, o->address)) continue;
        /* a device that is not paired shows only in a search */
        if (seen_in_scan && !g_scan && !o->paired) continue;
        n++;
    }
    return n;
}

int bt_pair(const char *address, char *err, size_t cap) {
    const char *fail = getenv("BT_PAIR_FAIL");
    note("pair %s", address);
    if (fail) {
        snprintf(err, cap, "%s", fail);
        return -1;
    }
    if (g_npaired < 8) snprintf(g_paired[g_npaired++], 18, "%s", address);
    return 0;
}

int bt_forget(const char *address) {
    note("forget %s", address);
    if (g_ngone < 8) snprintf(g_gone[g_ngone++], 18, "%s", address);
    return 0;
}
