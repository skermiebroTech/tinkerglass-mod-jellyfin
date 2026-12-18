// SPDX-License-Identifier: AGPL-3.0-or-later
#include "ctl.h"

void ctl_init(ctl_state *c, long duration_s, int paused) {
    c->duration_s = duration_s > 0 ? duration_s : 0;
    c->visible = c->paused = paused;
    c->target_s = -1;
    c->key_ms = 0;
    c->run = 0;
    c->volume = 100;
    c->volume_step = 5;
    c->volume_ms = 0;
}

static long clamp(const ctl_state *c, long s) {
    long end = c->duration_s > CTL_END_GAP_S ? c->duration_s - CTL_END_GAP_S : 0;
    if (c->duration_s && s > end) s = end;
    return s < 0 ? 0 : s;
}

int ctl_key(ctl_state *c, int key, long pos_s, int64_t now_ms, long *seek_s) {
    int out = 0, step = 0;
    if (key == CTL_KEY_NONE) return 0;
    if (key == CTL_KEY_BACK) return CTL_STOP;
    c->key_ms = now_ms;
    if (!c->visible) {
        c->visible = 1;
        out |= CTL_DRAW;
    }
    /* "Play" while the film plays is a pause: a speaker that does not ask for the play state
     * sends the same button each time. "Pause" in a pause does nothing: headphones send it when
     * they come off the ear. */
    if (key == CTL_KEY_MEDIA_PAUSE && c->paused) return out;
    if (key == CTL_KEY_MEDIA_PLAY || key == CTL_KEY_MEDIA_PAUSE) key = CTL_KEY_OK;
    if (key == CTL_KEY_MEDIA_NEXT) key = CTL_KEY_RIGHT;
    if (key == CTL_KEY_MEDIA_PREV) key = CTL_KEY_LEFT;
    switch (key) {
    case CTL_KEY_OK:
        if (c->target_s >= 0) {
            /* OK ends the collection: the seek starts now, and the film plays */
            *seek_s = c->target_s;
            c->target_s = -1;
            out |= CTL_SEEK;
            if (c->paused) out |= CTL_PLAY;
            c->paused = 0;
        } else {
            c->paused = !c->paused;
            out |= c->paused ? CTL_PAUSE : CTL_PLAY;
        }
        return out | CTL_DRAW;
    case CTL_KEY_LEFT:
        c->run = c->target_s >= 0 && c->run < 0 ? c->run - 1 : -1;
        step = c->run < -CTL_JUMP_AFTER ? -CTL_JUMP_S : -CTL_STEP_BACK_S;
        break;
    case CTL_KEY_RIGHT:
        c->run = c->target_s >= 0 && c->run > 0 ? c->run + 1 : 1;
        step = c->run > CTL_JUMP_AFTER ? CTL_JUMP_S : CTL_STEP_ON_S;
        break;
    case CTL_KEY_DOWN:
    case CTL_KEY_UP: {
        int v = c->volume + (key == CTL_KEY_UP ? c->volume_step : -c->volume_step);
        v = v < 0 ? 0 : v > 100 ? 100 : v;
        c->volume_ms = now_ms ? now_ms : 1;
        if (v != c->volume) out |= CTL_VOLUME;
        c->volume = v;
        return out | CTL_DRAW;
    }
    default: return out;
    }
    c->target_s = clamp(c, (c->target_s >= 0 ? c->target_s : pos_s) + step);
    return out | CTL_DRAW;
}

int ctl_tick(ctl_state *c, int64_t now_ms, long *seek_s) {
    int out = 0;
    if (c->target_s >= 0 && now_ms - c->key_ms >= CTL_SETTLE_MS) {
        *seek_s = c->target_s;
        c->target_s = -1;
        out |= CTL_SEEK | CTL_DRAW;
        if (c->paused) out |= CTL_PLAY;
        c->paused = 0;
        c->key_ms = now_ms;     /* the bar stays while the new stream starts */
    }
    if (c->visible && !c->paused && c->target_s < 0 && now_ms - c->key_ms >= CTL_SHOW_MS) {
        c->visible = 0;
        out |= CTL_DRAW;
    }
    return out;
}

int ctl_volume(ctl_state *c, int percent, int64_t now_ms) {
    c->volume = percent < 0 ? 0 : percent > 100 ? 100 : percent;
    c->volume_ms = c->key_ms = now_ms ? now_ms : 1;
    c->visible = 1;
    return CTL_DRAW | CTL_VOLUME;
}

int ctl_volume_shown(const ctl_state *c, int64_t now_ms) { return c->volume_ms && now_ms - c->volume_ms < CTL_VOLUME_MS; }

long ctl_shown(const ctl_state *c, long pos_s) { return c->target_s >= 0 ? c->target_s : pos_s; }
