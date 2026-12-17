// SPDX-License-Identifier: AGPL-3.0-or-later
#include "browse.h"
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "art.h"
#include "bt.h"
#include "osd.h"
#include "store.h"
#include "tg_skermiebrotech_jellyfin_contract.h"
#include "tg_ui.h"

#define PAGE TG_JELLYFIN_PAGE_ITEMS
#define MAX_VIEWS 8
#define MAX_DEPTH 8
#define MAX_DEVICES 16
#define MAX_ROWS (PAGE + MAX_DEVICES + 8)
#define COVERS 64
/* the grid: cells of a cover and a line of text, in the toolkit's list pane */
#define GRID_X 350
#define GRID_Y 151
#define GRID_COLS 8
#define GRID_ROWS 3
#define CELL_W 166
#define CELL_H 271
#define CELL_GAP_X 30
#define CELL_GAP_Y 18
#define CELL_PAD 8
#define ART_W 150
#define ART_H 225
/* the middle of the toolkit's list pane */
#define SPIN_X 1122
#define SPIN_Y 560
/* a row of the toolkit's list: where its tiles start, their height, and the cover at a tile's left */
#define TILE_X 350
#define SCAN_X 374          /* right of a tile's round corner */
#define TILE_TOP 151
#define TILE_H 96
#define THUMB_W 60
#define THUMB_H 88

/* what a row does */
enum { ROW_NONE = -1, ROW_PREV = -2, ROW_NEXT = -3, ROW_BT_ON = -4, ROW_SCAN = -5, ROW_NO_SPEAKER = -6, ROW_RETRY = -7, ROW_VIEW = -8, ROW_DEVICE = 1000 };

typedef struct { char id[40], title[160]; int start, sel; } level;

typedef struct {
    tg_ui *ui;
    const browse_env *env;
    int signed_in;
    jf_item views[MAX_VIEWS];
    int nviews, tab, focus;
    /* the folder on the screen: path[0] is the library */
    level path[MAX_DEPTH];
    int depth;
    jf_item items[PAGE];
    int n, total, failed;
    char error[120];
    /* the speaker */
    bt_device devices[MAX_DEVICES];
    int ndevices, bt_on;
    long long scan_end_ms;
    char speaker[18], speaker_name[64];
    /* the rows, and the text they point to */
    tg_ui_item rows[MAX_ROWS];
    int ref[MAX_ROWS], nrows, sel;
    char label[MAX_ROWS][200], detail[MAX_ROWS][120], value[MAX_ROWS][40];
    char note[120];
    int note_failed;
    /* the covers that were read, the newest replaces the oldest */
    struct { char id[40]; png_image im; int none; } covers[COVERS];
    int next_cover;
    char want[40];              /* the next cover to read */
    char indent[24];            /* spaces as wide as a cover, before an item's text */
    int grid, grid_top;         /* the view, and the first line of cells on the screen */
    int fresh;                  /* a list was just read: the selection starts on its first item */
} browser;

static long long mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void say(browser *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void say(browser *b, const char *fmt, ...) {
    char line[240];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (b->env->log) b->env->log(line);
}

static int speaker_tab(const browser *b) { return b->signed_in ? b->nviews + 1 : 1; }
static int ntabs(const browser *b) { return speaker_tab(b) + 1; }

/* ---- the speaker's file ---- */

static void speaker_load(browser *b) {
    char path[512];
    b->speaker[0] = b->speaker_name[0] = 0;
    if (!store_path(path, sizeof path, b->env->data_dir, TG_JELLYFIN_SPEAKER_FILE) && store_get(path, "address", b->speaker, sizeof b->speaker))
        store_get(path, "name", b->speaker_name, sizeof b->speaker_name);
    else if (b->env->config_file) store_get(b->env->config_file, "speaker", b->speaker, sizeof b->speaker);
    if (!bt_address_ok(b->speaker)) b->speaker[0] = 0;
}

static int speaker_save(browser *b, const char *address, const char *name) {
    char path[512], text[160], clean[64];
    /* one line for each value: a name from the air must not add lines */
    snprintf(clean, sizeof clean, "%s", name ? name : "");
    for (char *c = clean; *c; c++) if ((unsigned char)*c < 0x20) *c = ' ';
    snprintf(text, sizeof text, "address=%s\nname=%s\n", address, clean);
    if (store_path(path, sizeof path, b->env->data_dir, TG_JELLYFIN_SPEAKER_FILE) || store_put(path, text)) return -1;
    speaker_load(b);
    return 0;
}

/* ---- the view's file ---- */

static void view_load(browser *b) {
    char path[512], v[16] = "";
    b->grid = 1;
    if (!store_path(path, sizeof path, b->env->data_dir, TG_JELLYFIN_VIEW_FILE) && store_get(path, "view", v, sizeof v)) b->grid = strcmp(v, "list") != 0;
}

static void view_save(const browser *b) {
    char path[512];
    if (!store_path(path, sizeof path, b->env->data_dir, TG_JELLYFIN_VIEW_FILE)) store_put(path, b->grid ? "view=grid\n" : "view=list\n");
}

/* ---- the rows ---- */

static void minutes(char *out, size_t cap, long long ticks) {
    long m = (long)((ticks + 300000000LL) / 600000000LL);
    if (m >= 60) snprintf(out, cap, "%ld h %ld min", m / 60, m % 60);
    else snprintf(out, cap, "%ld min", m < 1 ? 1 : m);
}

static tg_ui_item *row(browser *b, int kind, int ref) {
    if (b->nrows >= MAX_ROWS) return &b->rows[MAX_ROWS - 1];
    int i = b->nrows++;
    b->label[i][0] = b->detail[i][0] = b->value[i][0] = 0;
    b->rows[i] = (tg_ui_item){ .label = b->label[i], .kind = kind };
    b->ref[i] = ref;
    return &b->rows[i];
}

#define LABEL(b, ...) snprintf((b)->label[(b)->nrows - 1], sizeof (b)->label[0], __VA_ARGS__)
#define DETAIL(b, it, ...) (snprintf((b)->detail[(b)->nrows - 1], sizeof (b)->detail[0], __VA_ARGS__), (it)->detail = (b)->detail[(b)->nrows - 1])
#define VALUE(b, it, ...) (snprintf((b)->value[(b)->nrows - 1], sizeof (b)->value[0], __VA_ARGS__), (it)->value = (b)->value[(b)->nrows - 1])

static void item_row(browser *b, int i, int with_series) {
    const jf_item *it = &b->items[i];
    if (it->is_folder) {
        tg_ui_item *r = row(b, TG_ITEM_SUBMENU, i);
        LABEL(b, "%s%s", b->indent, it->name);
        if (it->year) VALUE(b, r, "%d", it->year);
        if (it->played) r->tag = "watched";
        return;
    }
    /* the kind with a value at the right: the length, or where the user stopped */
    tg_ui_item *r = row(b, TG_ITEM_SUBMENU, i);
    char number[24] = "";
    if (it->index >= 0 && it->parent_index >= 0 && with_series) snprintf(number, sizeof number, "S%d E%d  ", it->parent_index, it->index);
    else if (it->index >= 0 && !strcmp(it->type, "Episode")) snprintf(number, sizeof number, "%d.  ", it->index);
    if (with_series && it->series[0]) LABEL(b, "%s%s", b->indent, it->series);
    else LABEL(b, "%s%s%s", b->indent, number, it->name);
    char length[24] = "", at[24];
    if (it->runtime_ticks > 0) minutes(length, sizeof length, it->runtime_ticks);
    if (with_series && it->series[0]) DETAIL(b, r, "%s%s%s", b->indent, number, it->name);
    if (it->position_ticks > 0) {
        osd_time(at, sizeof at, (long)(it->position_ticks / 10000000));
        VALUE(b, r, "%s%s%s", at, length[0] ? " of " : "", length);
        r->tag = "resume";
    } else {
        if (length[0]) VALUE(b, r, "%s", length);
        else if (it->year) VALUE(b, r, "%d", it->year);
        if (it->played) r->tag = "watched";
    }
}

static void note_row(browser *b, const char *text) {
    row(b, TG_ITEM_NOTE, ROW_NONE);
    LABEL(b, "%s", text);
}

static void build_items(browser *b, int resume) {
    if (b->failed) {
        note_row(b, b->error);
        tg_ui_item *r = row(b, TG_ITEM_ACTION, ROW_RETRY);
        LABEL(b, "Try again");
        (void)r;
        return;
    }
    static const level none;
    const level *l = b->depth ? &b->path[b->depth - 1] : &none;
    if (b->n) {
        tg_ui_item *r = row(b, TG_ITEM_SUBMENU, ROW_VIEW);
        LABEL(b, "View");
        VALUE(b, r, "%s", b->grid ? "Grid" : "List");
    }
    if (!resume && l->start > 0) {
        row(b, TG_ITEM_ACTION, ROW_PREV);
        LABEL(b, "Previous page");
    }
    for (int i = 0; i < b->n; i++) item_row(b, i, resume);
    if (!b->n) note_row(b, resume ? "Nothing to continue. Start a film from a library." : "This folder is empty.");
    if (!resume && l->start + b->n < b->total) {
        tg_ui_item *r = row(b, TG_ITEM_SUBMENU, ROW_NEXT);
        LABEL(b, "Next page");
        VALUE(b, r, "%d to %d of %d", l->start + 1, l->start + b->n, b->total);
    }
}

static void build_speaker(browser *b) {
    tg_ui_item *r = row(b, TG_ITEM_ROW, ROW_NONE);
    LABEL(b, "Speaker");
    const char *name = b->speaker_name;
    /* an address from the settings has no name of its own */
    for (int i = 0; !name[0] && i < b->ndevices; i++) if (!strcasecmp(b->devices[i].address, b->speaker)) name = b->devices[i].name;
    VALUE(b, r, "%s", b->speaker[0] ? (name[0] ? name : "Set in the settings") : "None");
    r->dot = b->speaker[0] ? TG_UI_DOT_GREEN : TG_UI_DOT_GREY;
    if (!b->bt_on) {
        r = row(b, TG_ITEM_ACTION, ROW_BT_ON);
        LABEL(b, "Switch Bluetooth on");
        DETAIL(b, r, "Starts the goggles' Bluetooth radio. It takes up to half a minute.");
        note_row(b, b->speaker[0] ? "The chosen speaker has sound while Bluetooth is on." : "Bluetooth is off: films play without sound.");
        return;
    }
    int scanning = b->scan_end_ms != 0;
    r = row(b, TG_ITEM_ACTION, ROW_SCAN);
    LABEL(b, "%s", scanning ? "Stop the search" : "Search for speakers");
    if (scanning) DETAIL(b, r, "Searching. The devices that answer show below.");
    else DETAIL(b, r, "Put the speaker or the headphones in their pairing mode first.");
    if (b->ndevices) {
        row(b, TG_ITEM_HEADER, ROW_NONE);
        LABEL(b, "Devices");
    }
    for (int i = 0; i < b->ndevices; i++) {
        const bt_device *d = &b->devices[i];
        int chosen = !strcasecmp(d->address, b->speaker);
        r = row(b, TG_ITEM_SUBMENU, ROW_DEVICE + i);
        if (d->name[0]) LABEL(b, "%s", d->name);
        else LABEL(b, "No name (...%s)", d->address + 12);
        VALUE(b, r, "%s", chosen ? "In use" : d->paired ? "Paired" : "New");
        if (!d->audio && !d->paired) DETAIL(b, r, "It does not say that it plays sound.");
        r->dot = chosen ? TG_UI_DOT_GREEN : 0;
        r->level = !d->rssi ? 0 : d->rssi > -60 ? 4 : d->rssi > -70 ? 3 : d->rssi > -80 ? 2 : 1;
    }
    if (!b->ndevices) note_row(b, scanning ? "No device found yet." : "No device is known. Search for one.");
    if (b->speaker[0]) {
        r = row(b, TG_ITEM_ACTION, ROW_NO_SPEAKER);
        LABEL(b, "Use no speaker");
        r->danger = 1;
    }
}

static void build(browser *b) {
    b->nrows = 0;
    if (b->tab == speaker_tab(b)) build_speaker(b);
    else if (!b->signed_in) {
        note_row(b, !b->env->c ? "No server address is set. Set it in the web app, on the mod's page."
                               : b->failed ? b->error : "Not signed in. Use Jellyfin sign-in in the tinkerglass menu, or the mod's page in the web app.");
        if (b->env->c && b->failed) {
            row(b, TG_ITEM_ACTION, ROW_RETRY);
            LABEL(b, "Try again");
        }
    } else build_items(b, b->tab == 0);
    if (b->fresh && b->sel == 0 && b->nrows > 1 && b->ref[0] == ROW_VIEW) b->sel = 1;
    b->fresh = 0;
    if (b->sel >= b->nrows) b->sel = b->nrows - 1;
    if (b->sel < 0) b->sel = 0;
    /* the selection rests on a row that takes OK */
    if (b->nrows && b->ref[b->sel] == ROW_NONE) {
        for (int i = 0; i < b->nrows; i++) {
            /* the nearest one, below first */
            int down = b->sel + i, up = b->sel - i;
            if (down < b->nrows && b->ref[down] != ROW_NONE) { b->sel = down; break; }
            if (up >= 0 && b->ref[up] != ROW_NONE) { b->sel = up; break; }
        }
    }
}

static int selectable(const browser *b) {
    for (int i = 0; i < b->nrows; i++) if (b->ref[i] != ROW_NONE) return 1;
    return 0;
}

/* The item whose cover belongs to a row: a series' poster for an episode in a mixed list. NULL: none. */
static const char *cover_id(const browser *b, int r) {
    if (r < 0 || r >= b->nrows) return NULL;
    int ref = b->ref[r];
    if (ref < 0 || ref >= b->n) return NULL;
    const jf_item *it = &b->items[ref];
    return b->tab == 0 && it->series_id[0] ? it->series_id : it->id;
}

/* The slot of an item's cover, or -1 when it was not asked for yet. */
static int cover_slot(const browser *b, const char *id) {
    for (int i = 0; i < COVERS; i++) if (b->covers[i].id[0] && !strcmp(b->covers[i].id, id)) return i;
    return -1;
}

static void cover_load(browser *b, const char *id) {
    int i = b->next_cover;
    b->next_cover = (i + 1) % COVERS;
    png_free(&b->covers[i].im);
    snprintf(b->covers[i].id, sizeof b->covers[i].id, "%s", id);
    /* a cell of the grid is larger than a row's cover */
    int w = b->grid ? TG_JELLYFIN_POSTER_W : TG_JELLYFIN_THUMB_W, h = b->grid ? TG_JELLYFIN_POSTER_H : TG_JELLYFIN_THUMB_H;
    b->covers[i].none = art_fetch(b->env->c, id, "Primary", w, h, TG_JELLYFIN_ART_TIMEOUT_MS, NULL, &b->covers[i].im) != 0;
}

static int near(uint32_t a, uint32_t b) {
    for (int sh = 0; sh < 24; sh += 8) if (abs((int)((a >> sh) & 255) - (int)((b >> sh) & 255)) > 48) return 0;
    return 1;
}

/* The covers in the rows. The toolkit does not say where it drew the rows, so they are found on
 * the canvas: a row is a tile of TILE_H lines that differs from the card around it, and the
 * selected one has the accent on its edge. Where that does not hold (a theme with other shapes),
 * the rows have no covers. b->want gets the first cover that is not read yet. */
static void draw_covers(browser *b) {
    b->want[0] = 0;
    if (!b->indent[0] || !b->signed_in || b->tab == speaker_tab(b) || b->failed) return;
    uint32_t *px = tg_ui_pixels(b->ui);
    int ys[16], tiles = 0, chosen = -1;
    uint32_t card = px[(size_t)(TILE_TOP - 4) * TG_UI_W + SCAN_X];
    osd_theme(getenv("TG_RUN_ROOT"));
    for (int y = TILE_TOP - 2; y < TG_UI_H - 40 && tiles < 16;) {
        if (px[(size_t)y * TG_UI_W + SCAN_X] == card) { y++; continue; }
        int end = y;
        while (end < TG_UI_H && px[(size_t)end * TG_UI_W + SCAN_X] != card) end++;
        if (end - y >= TILE_H - 4 && end - y <= TILE_H + 4) {
            for (int e = 0; e < 3; e++) if (near(px[(size_t)(y + e) * TG_UI_W + SCAN_X + 200], osd_color(TG_PAL_ACCENT))) chosen = tiles;
            ys[tiles++] = y;
        }
        y = end;
    }
    if (b->focus && chosen < 0) return;
    for (int j = 0; j < tiles; j++) {
        /* in these lists every row is a tile, so the rows around the selected one follow in order */
        const char *id = cover_id(b, b->focus ? b->sel + j - chosen : j);
        if (!id) continue;
        int slot = cover_slot(b, id);
        if (slot < 0) {
            if (!b->want[0]) snprintf(b->want, sizeof b->want, "%s", id);
        } else if (!b->covers[slot].none) {
            art_blit(px, TILE_X + 14, ys[j] + (TILE_H - THUMB_H) / 2, THUMB_W, THUMB_H, &b->covers[slot].im, 0, 256);
        }
    }
}

/* The grid shows a list of items: the first row is the view's switch, each other row a cell. */
static int grid_mode(const browser *b) {
    return b->grid && b->signed_in && b->tab != speaker_tab(b) && !b->failed && b->nrows > 1 && b->ref[0] == ROW_VIEW;
}

static void draw_grid(browser *b) {
    uint32_t *px = tg_ui_pixels(b->ui);
    osd_theme(getenv("TG_RUN_ROOT"));
    const uint32_t text = osd_color(TG_PAL_TEXT), muted = osd_color(TG_PAL_MUTED), accent = osd_color(TG_PAL_ACCENT);
    int cells = b->nrows - 1, lines = (cells + GRID_COLS - 1) / GRID_COLS;
    b->want[0] = 0;
    /* the line of the selected cell stays on the screen */
    if (b->sel > 0) {
        int line = (b->sel - 1) / GRID_COLS;
        if (line < b->grid_top) b->grid_top = line;
        if (line >= b->grid_top + GRID_ROWS) b->grid_top = line - GRID_ROWS + 1;
    }
    if (b->grid_top > lines - GRID_ROWS) b->grid_top = lines > GRID_ROWS ? lines - GRID_ROWS : 0;
    /* the switch, at the right of the title */
    const char *view = "View  Grid";
    int vw = tg_ui_text_width(b->ui, TG_FONT_SMALL, view) + 36, vx = GRID_X + GRID_COLS * CELL_W + (GRID_COLS - 1) * CELL_GAP_X - vw, vy = 76;
    int on = b->focus && b->sel == 0;
    tg_ui_rect(b->ui, vx, vy, vw, 46, osd_radius(23), osd_color(on ? TG_PAL_SELECTION : TG_PAL_TILE));
    if (on) tg_ui_outline(b->ui, vx, vy, vw, 46, osd_radius(23), 2, accent);
    tg_ui_text(b->ui, TG_FONT_SMALL, vx + 18, vy + 9, view, on ? text : muted);
    if (lines > GRID_ROWS) {
        char at[48];
        snprintf(at, sizeof at, "Lines %d to %d of %d", b->grid_top + 1, b->grid_top + GRID_ROWS, lines);
        tg_ui_text(b->ui, TG_FONT_SMALL, vx - 28 - tg_ui_text_width(b->ui, TG_FONT_SMALL, at), vy + 9, at, muted);
    }
    for (int i = b->grid_top * GRID_COLS; i < cells && i < (b->grid_top + GRID_ROWS) * GRID_COLS; i++) {
        int r = i + 1, ref = b->ref[r];
        int x = GRID_X + i % GRID_COLS * (CELL_W + CELL_GAP_X), y = GRID_Y + (i / GRID_COLS - b->grid_top) * (CELL_H + CELL_GAP_Y);
        int chosen = b->focus && b->sel == r;
        tg_ui_rect(b->ui, x, y, CELL_W, CELL_H, osd_radius(16), osd_color(chosen ? TG_PAL_SELECTION : TG_PAL_TILE));
        if (chosen) tg_ui_outline(b->ui, x, y, CELL_W, CELL_H, osd_radius(16), 3, accent);
        const char *label = b->label[r];
        while (*label == ' ') label++;
        int ax = x + CELL_PAD, ay = y + CELL_PAD;
        const char *id = cover_id(b, r);
        int slot = id ? cover_slot(b, id) : -1;
        if (id && slot < 0 && !b->want[0]) snprintf(b->want, sizeof b->want, "%s", id);
        if (slot >= 0 && !b->covers[slot].none) {
            art_blit(px, ax, ay, ART_W, ART_H, &b->covers[slot].im, 0, 256);
        } else {
            /* no picture (yet), or a page step: the text takes the cover's place */
            tg_ui_rect(b->ui, ax, ay, ART_W, ART_H, osd_radius(10), osd_color(TG_PAL_CHIP));
            if (!id || slot >= 0) osd_text_fit(b->ui, TG_FONT_SMALL, ax + 10, ay + ART_H / 2 - 16, label, ART_W - 20, muted);
        }
        if (ref >= 0 && ref < b->n) {
            const jf_item *it = &b->items[ref];
            if (it->position_ticks > 0 && it->runtime_ticks > 0) {
                int fill = (int)(it->position_ticks * ART_W / it->runtime_ticks);
                tg_ui_rect(b->ui, ax, ay + ART_H - 8, ART_W, 8, 0, osd_color(TG_PAL_OFF) | 0xff000000u);
                tg_ui_rect(b->ui, ax, ay + ART_H - 8, fill > ART_W ? ART_W : fill < 4 ? 4 : fill, 8, 0, accent);
            } else if (it->played) {
                tg_ui_rect(b->ui, ax + ART_W - 30, ay + 8, 22, 22, 11, osd_color(TG_PAL_CARD) | 0xff000000u);
                tg_ui_rect(b->ui, ax + ART_W - 26, ay + 12, 14, 14, 7, accent);
            }
        }
        osd_text_fit(b->ui, TG_FONT_SMALL, x + CELL_PAD, y + CELL_PAD + ART_H + 4, label, CELL_W - 2 * CELL_PAD, chosen ? text : muted);
    }
}

/* A direction key in the grid. 1: handled; 0: Left at the left edge, which is the way back. */
static int grid_move(browser *b, int k) {
    int cells = b->nrows - 1, c = b->sel - 1;
    if (k == TG_UI_UP) {
        if (b->sel > 0) b->sel = c < GRID_COLS ? 0 : b->sel - GRID_COLS;
    } else if (k == TG_UI_DOWN) {
        if (b->sel == 0) b->sel = 1 + b->grid_top * GRID_COLS;
        else if (c + GRID_COLS < cells) b->sel += GRID_COLS;
        else if (c / GRID_COLS < (cells - 1) / GRID_COLS) b->sel = cells;
    } else if (k == TG_UI_RIGHT) {
        if (b->sel > 0 && c % GRID_COLS < GRID_COLS - 1 && c + 1 < cells) b->sel++;
    } else if (k == TG_UI_LEFT) {
        if (b->sel == 0 || c % GRID_COLS == 0) return 0;
        b->sel--;
    }
    return 1;
}

/* The screen from the rows as they are; spin: the load icon in the middle of the list. */
static void paint(browser *b, int spin) {
    tg_ui_tab tabs[MAX_VIEWS + 3];
    int n = 0;
    if (b->signed_in) {
        tabs[n++] = (tg_ui_tab){ .label = "Continue" };
        for (int i = 0; i < b->nviews; i++) tabs[n++] = (tg_ui_tab){ .label = b->views[i].name };
    } else tabs[n++] = (tg_ui_tab){ .label = "Jellyfin" };
    tabs[n++] = (tg_ui_tab){ .label = "Speaker", .dot = b->speaker[0] && b->bt_on ? TG_UI_DOT_GREEN : TG_UI_DOT_GREY };
    const char *title = b->tab == speaker_tab(b) ? "Speaker" : !b->signed_in ? "Jellyfin" : b->tab == 0 || !b->depth ? "Continue watching" : b->path[b->depth - 1].title;
    tg_ui_screen s = { .tabs = tabs, .ntabs = n, .tab = b->tab, .focus = b->focus, .head = { .title = title, .note = b->note[0] ? b->note : NULL, .note_failed = b->note_failed },
                       .items = b->rows, .n = b->nrows, .sel = b->sel, .hint = b->focus ? "BACK  up" : "BACK  close" };
    int grid = grid_mode(b);
    if (grid) s.n = 0;          /* the pane's frame and rail from the toolkit, the cells from here */
    tg_ui_pane(b->ui, &s);
    if (grid) draw_grid(b);
    if (spin) {
        osd_theme(getenv("TG_RUN_ROOT"));
        tg_ui_rect(b->ui, SPIN_X - 80, SPIN_Y - 80, 160, 160, 28, (osd_color(TG_PAL_CARD) & 0xffffffu) | 0xe0000000u);
        art_spinner(b->ui, SPIN_X, SPIN_Y, 40, mono_ms(), osd_color(TG_PAL_ACCENT));
    } else if (!grid) draw_covers(b);
    tg_ui_present(b->ui);
}

static void draw(browser *b) {
    build(b);
    paint(b, 0);
}

/* Work that waits for the server or the radio runs on a thread of its own; the screen shows the
 * load icon meanwhile, with the rows as they were. The work must not touch the rows. */
typedef struct { browser *b; void (*fn)(browser *b); volatile sig_atomic_t done; } job;

static void *job_main(void *arg) {
    job *j = arg;
    j->fn(j->b);
    j->done = 1;
    return NULL;
}

static void wait_for(browser *b, const char *text, void (*fn)(browser *b)) {
    job j = { .b = b, .fn = fn };
    pthread_t t;
    snprintf(b->note, sizeof b->note, "%s", text);
    b->note_failed = 0;
    build(b);
    if (pthread_create(&t, NULL, job_main, &j)) {
        paint(b, 1);
        fn(b);
    } else {
        while (!j.done) {
            paint(b, 1);
            usleep(90000);
        }
        pthread_join(t, NULL);
    }
    b->note[0] = 0;
}

/* ---- the server ---- */

static void fail(browser *b, const char *what, int e) {
    jf_client *c = b->env->c;
    b->failed = 1;
    b->n = b->total = 0;
    if (e == JF_E_AUTH || c->http_status == 401) snprintf(b->error, sizeof b->error, "The server refused the sign-in. Sign in again.");
    else if (e == JF_E_STATUS) snprintf(b->error, sizeof b->error, "The server answered with status %d.", c->http_status);
    else snprintf(b->error, sizeof b->error, "%s.", jf_strerror(e));
    if (b->error[0] >= 'a' && b->error[0] <= 'z') b->error[0] -= 'a' - 'A';
    say(b, "browser: %s: %s (status %d)", what, jf_strerror(e), c->http_status);
}

static void load_job(browser *b) {
    jf_client *c = b->env->c;
    if (b->tab == 0) {
        int n = jf_resume(c, b->items, PAGE < 50 ? PAGE : 50);
        if (n < 0) fail(b, "continue watching", n);
        else b->n = b->total = n;
        return;
    }
    if (!b->depth) return;
    level *l = &b->path[b->depth - 1];
    int total = 0, n = jf_items(c, l->id, l->start, PAGE, b->items, PAGE, &total);
    if (n < 0) fail(b, "items", n);
    else {
        b->n = n;
        b->total = total > l->start + n ? total : l->start + n;
    }
}

static void load(browser *b) {
    /* without a sign-in the reason of that stays on the page */
    if (b->tab == speaker_tab(b) || !b->signed_in) return;
    b->failed = 0;
    b->error[0] = 0;
    int first = b->sel == 0;
    wait_for(b, "Loading", load_job);
    /* after the answer: the rows of the list before it are still on the screen during the wait */
    b->fresh = first;
    if (first) b->grid_top = 0;
}

static void open_tab(browser *b, int tab) {
    b->tab = tab;
    b->sel = 0;
    b->depth = 0;
    b->n = b->total = 0;
    if (b->signed_in && tab >= 1 && tab <= b->nviews) {
        level *l = &b->path[b->depth++];
        memset(l, 0, sizeof *l);
        snprintf(l->id, sizeof l->id, "%s", b->views[tab - 1].id);
        snprintf(l->title, sizeof l->title, "%s", b->views[tab - 1].name);
    }
    if (tab == speaker_tab(b)) {
        b->bt_on = bt_on();
        int n = b->bt_on ? bt_devices(b->devices, MAX_DEVICES) : 0;
        b->ndevices = n > 0 ? n : 0;
    }
    load(b);
}

/* The sign-in and the libraries; the tab stays when it still is there. */
static jf_item g_views[MAX_VIEWS];
static int g_nviews;

static void connect_job(browser *b) {
    g_nviews = jf_views(b->env->c, g_views, MAX_VIEWS);
    if (g_nviews < 0) fail(b, "libraries", g_nviews);
}

static void connect(browser *b) {
    jf_client *c = b->env->c;
    b->signed_in = 0;
    b->nviews = 0;
    b->failed = 0;
    if (!c || !c->token[0]) return;
    /* the tabs are on the screen meanwhile: the answer goes into them afterwards */
    wait_for(b, "Connecting", connect_job);
    if (g_nviews < 0) return;
    memcpy(b->views, g_views, sizeof b->views);
    b->nviews = g_nviews;
    b->signed_in = 1;
}

/* ---- playing ---- */

/* The player is this program again: the decoder needs a process of its own, and the screen must
 * be free. 0, or the player's exit code. */
static int play(browser *b, const jf_item *it, long start_s) {
    char start[24];
    snprintf(start, sizeof start, "%ld", start_s);
    snprintf(b->note, sizeof b->note, "Starting");
    b->note_failed = 0;
    build(b);
    paint(b, 1);
    b->note[0] = 0;
    tg_ui_close(b->ui);
    b->ui = NULL;
    say(b, "browser: play %s from %ld s", it->id, start_s);
    pid_t pid = fork();
    if (pid == 0) {
#ifdef TG_HOST
        unsetenv("TG_UI_KEYS");     /* the test's key script is the browser's */
#endif
        execl(b->env->self, b->env->self, "--play", it->id, start, (char *)NULL);
        _exit(127);
    }
    int st = 0, rc = 1;
    if (pid > 0) {
        while (waitpid(pid, &st, 0) < 0) {
            if (errno != EINTR) break;
            kill(pid, SIGTERM);     /* the session ends: the film with it */
        }
        rc = WIFEXITED(st) ? WEXITSTATUS(st) : 1;
    }
    b->ui = tg_ui_open("jellyfin");
    if (!b->ui) return -1;
    tg_ui_key_sounds(b->ui);
    tg_ui_load_palette(b->ui);
#ifndef TG_HOST
    /* measured: the Back that stopped the film came once more and closed the library */
    for (long long end = mono_ms() + 400; mono_ms() < end;) tg_ui_key(b->ui, 50);
#endif
    return rc;
}

static int activate_item(browser *b, int i) {
    const jf_item *it = &b->items[i];
    if (it->is_folder) {
        if (b->tab == 0 || b->depth >= MAX_DEPTH) return 0;
        b->path[b->depth - 1].sel = b->sel;
        level *l = &b->path[b->depth++];
        memset(l, 0, sizeof *l);
        snprintf(l->id, sizeof l->id, "%s", it->id);
        snprintf(l->title, sizeof l->title, "%s", it->name);
        b->sel = 0;
        load(b);
        return 0;
    }
    long start = 0, at = (long)(it->position_ticks / 10000000);
    if (at > 0) {
        char resume[48], time[24];
        osd_time(time, sizeof time, at);
        snprintf(resume, sizeof resume, "Resume at %s", time);
        const char *options[] = { resume, "From the start" };
        int r = tg_ui_dropdown(b->ui, it->name, options, 2, 0);
        if (r == -2) return -2;
        if (r < 0) return 0;
        if (r == 0) start = at;
    }
    int sel = b->sel;
    int rc = play(b, it, start);
    if (rc < 0) return -1;
    /* the positions changed: the list is read again */
    load(b);
    b->sel = sel;
    if (rc) {
        snprintf(b->note, sizeof b->note, "Playback failed");
        b->note_failed = 1;
    }
    return 0;
}

/* ---- the speaker's rows ---- */

static void refresh_devices(browser *b) {
    b->bt_on = bt_on();
    int n = b->bt_on ? bt_devices(b->devices, MAX_DEVICES) : 0;
    b->ndevices = n > 0 ? n : 0;
}

/* from the work's thread: the next picture of the load icon shows it */
static void start_step(void *user, const char *what) {
    browser *b = user;
    snprintf(b->note, sizeof b->note, "%s", what);
}

static char g_bt_err[120], g_bt_address[18];
static int g_bt_rc;
static void bt_start_job(browser *b) { g_bt_rc = bt_start(start_step, b, g_bt_err, sizeof g_bt_err); }
static void bt_pair_job(browser *b) { (void)b; g_bt_rc = bt_pair(g_bt_address, g_bt_err, sizeof g_bt_err); }

static void result(browser *b, int failed, const char *text) {
    snprintf(b->note, sizeof b->note, "%s", text);
    b->note_failed = failed;
}

static int activate_speaker(browser *b, int ref) {
    char err[120];
    if (ref == ROW_BT_ON) {
        wait_for(b, "Starting Bluetooth", bt_start_job);
        if (g_bt_rc) {
            say(b, "bluetooth: %s", g_bt_err);
            result(b, 1, g_bt_err);
        } else {
            say(b, "bluetooth: on");
            result(b, 0, "Bluetooth is on");
        }
        refresh_devices(b);
    } else if (ref == ROW_SCAN) {
        int on = !b->scan_end_ms;
        if (bt_scan(on)) result(b, 1, "The search did not start");
        b->scan_end_ms = on ? mono_ms() + TG_JELLYFIN_SCAN_S * 1000LL : 0;
        refresh_devices(b);
    } else if (ref == ROW_NO_SPEAKER) {
        speaker_save(b, "", "");
        result(b, 0, "No speaker: films play without sound");
    } else if (ref >= ROW_DEVICE && ref - ROW_DEVICE < b->ndevices) {
        bt_device d = b->devices[ref - ROW_DEVICE];
        const char *name = d.name[0] ? d.name : "The device";
        if (d.paired) {
            const char *options[] = { "Use as speaker", "Forget this device" };
            int r = tg_ui_dropdown(b->ui, name, options, 2, 0);
            if (r == -2) return -2;
            if (r < 0) return 0;
            if (r == 1) {
                if (bt_forget(d.address)) result(b, 1, "The device was not removed");
                else if (!strcasecmp(d.address, b->speaker)) speaker_save(b, "", "");
                refresh_devices(b);
                return 0;
            }
        } else {
            if (b->scan_end_ms) {
                bt_scan(0);     /* a search and a pairing at the same time do not go together on one radio */
                b->scan_end_ms = 0;
            }
            snprintf(g_bt_address, sizeof g_bt_address, "%s", d.address);
            wait_for(b, "Pairing. This can take a minute.", bt_pair_job);
            if (g_bt_rc) {
                say(b, "bluetooth: pairing failed: %s", g_bt_err);
                result(b, 1, g_bt_err);
                refresh_devices(b);
                return 0;
            }
            say(b, "bluetooth: paired with a device");
        }
        if (speaker_save(b, d.address, d.name)) result(b, 1, "The choice was not saved");
        else {
            snprintf(err, sizeof err, "%s is the speaker", name);
            result(b, 0, err);
        }
        refresh_devices(b);
    }
    return 0;
}

/* As many spaces as a cover is wide: the toolkit draws a row's text from the tile's left. */
static void indent_set(browser *b) {
    int space = tg_ui_text_width(b->ui, TG_FONT_BODY, " "), strong = tg_ui_text_width(b->ui, TG_FONT_STRONG, " ");
    if (strong > 0 && strong < space) space = strong;
    b->indent[0] = 0;
    if (space <= 0) return;
    int n = (THUMB_W + 8 + space - 1) / space;
    if (n >= (int)sizeof b->indent) return;
    memset(b->indent, ' ', (size_t)n);
    b->indent[n] = 0;
}

static int activate(browser *b) {
    if (!b->nrows) return 0;
    int ref = b->ref[b->sel];
    if (b->tab == speaker_tab(b)) return activate_speaker(b, ref);
    level *l = b->depth ? &b->path[b->depth - 1] : NULL;
    if (ref == ROW_VIEW) {
        b->grid = !b->grid;
        b->grid_top = 0;
        view_save(b);
        /* the two views ask for covers of different sizes */
        for (int i = 0; i < COVERS; i++) {
            png_free(&b->covers[i].im);
            b->covers[i].id[0] = 0;
        }
    } else if (ref == ROW_RETRY) {
        if (!b->signed_in) {
            connect(b);
            if (b->signed_in) open_tab(b, 0);
        } else load(b);
    } else if (ref == ROW_NEXT && l) {
        l->start += PAGE;
        b->sel = 0;
        load(b);
    } else if (ref == ROW_PREV && l) {
        l->start = l->start > PAGE ? l->start - PAGE : 0;
        b->sel = 0;
        load(b);
    } else if (ref >= 0 && ref < b->n) return activate_item(b, ref);
    return 0;
}

int browse_run(const browse_env *env) {
    static browser b;
    memset(&b, 0, sizeof b);
    b.env = env;
    b.ui = tg_ui_open("jellyfin");
    if (!b.ui) return 1;
    tg_ui_key_sounds(b.ui);
    tg_ui_load_palette(b.ui);
    indent_set(&b);
    view_load(&b);
    speaker_load(&b);
    b.bt_on = bt_on();
    connect(&b);
    open_tab(&b, 0);
    int dirty = 1, rc = 0;
    for (;;) {
        if (dirty) draw(&b);
        dirty = 1;
        int need_cover = b.want[0] != 0;
        /* one cover between two looks at the buttons: they stay live while a page fills */
        int k = tg_ui_key(b.ui, need_cover ? 20 : 1000);
        int themed = tg_ui_load_palette(b.ui);
        if (k == TG_UI_EXIT) break;
        if (k == TG_UI_NONE) {
            dirty = themed;
            if (need_cover) {
                cover_load(&b, b.want);
                dirty = 1;
            }
            /* a search fills the list while the user looks at it */
            if (b.tab == speaker_tab(&b) && b.scan_end_ms) {
                if (mono_ms() >= b.scan_end_ms) {
                    bt_scan(0);
                    b.scan_end_ms = 0;
                }
                refresh_devices(&b);
                dirty = 1;
            }
            continue;
        }
        b.note[0] = 0;
        if (!b.focus) {
            if (k == TG_UI_BACK) break;
            if (k == TG_UI_UP && b.tab > 0) open_tab(&b, b.tab - 1);
            else if (k == TG_UI_DOWN && b.tab < ntabs(&b) - 1) open_tab(&b, b.tab + 1);
            else if ((k == TG_UI_RIGHT || k == TG_UI_OK) && selectable(&b)) b.focus = 1;
            continue;
        }
        if (grid_mode(&b) && (k == TG_UI_UP || k == TG_UI_DOWN || k == TG_UI_LEFT || k == TG_UI_RIGHT) && grid_move(&b, k)) continue;
        if (k == TG_UI_UP || k == TG_UI_DOWN) {
            int s = tg_ui_move(b.rows, b.nrows, b.sel, k == TG_UI_UP ? -1 : 1);
            if (s >= 0 && s < b.nrows) b.sel = s;
        }
        else if (k == TG_UI_LEFT || k == TG_UI_BACK) {
            if (b.depth > 1) {
                b.depth--;
                b.sel = b.path[b.depth - 1].sel;
                load(&b);
            } else b.focus = 0;
        } else if (k == TG_UI_OK) {
            int r = activate(&b);
            if (r == -2) break;
            if (r < 0) {
                rc = 1;
                break;
            }
            if (!selectable(&b)) {
                build(&b);
                if (!selectable(&b)) b.focus = 0;
            }
        }
    }
    if (b.scan_end_ms) bt_scan(0);
    if (b.ui) tg_ui_close(b.ui);
    return rc;
}
