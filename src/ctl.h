// SPDX-License-Identifier: AGPL-3.0-or-later
/* What the buttons do while a film plays, without the screen: OK pauses, Left and Right move the
 * position in small steps, Up and Down in large ones, Back stops. Steps collect while the user
 * presses; the seek starts when the presses stop. Up and Down change the volume. */
#ifndef JF_CTL_H
#define JF_CTL_H
#include <stdint.h>

enum { CTL_KEY_NONE, CTL_KEY_OK, CTL_KEY_LEFT, CTL_KEY_RIGHT, CTL_KEY_UP, CTL_KEY_DOWN, CTL_KEY_BACK,
       /* the media buttons of a speaker */
       CTL_KEY_MEDIA_PLAY, CTL_KEY_MEDIA_PAUSE, CTL_KEY_MEDIA_NEXT, CTL_KEY_MEDIA_PREV };
/* what a call asks of the player, as bits */
enum { CTL_STOP = 1, CTL_SEEK = 2, CTL_PAUSE = 4, CTL_PLAY = 8, CTL_DRAW = 16, CTL_VOLUME = 32 };

#define CTL_STEP_BACK_S 10
#define CTL_STEP_ON_S 30
#define CTL_JUMP_S 300          /* a step after CTL_JUMP_AFTER steps in one direction */
#define CTL_JUMP_AFTER 3
#define CTL_VOLUME_MS 2000      /* the bar shows the volume this long after its last change */
#define CTL_SETTLE_MS 800       /* after the last step the seek starts */
#define CTL_SHOW_MS 4000        /* the bar stays this long after the last key */
#define CTL_END_GAP_S 5         /* a seek stops this far before the end */

typedef struct {
    long duration_s;            /* 0: not known */
    int visible, paused;
    long target_s;              /* -1: no steps collected */
    int64_t key_ms;             /* the last key */
    int run;                    /* steps in a row in one direction: positive on, negative back */
    int volume, volume_step;    /* percent; the caller sets them after ctl_init */
    int64_t volume_ms;          /* the last change of the volume, 0: none */
} ctl_state;

void ctl_init(ctl_state *c, long duration_s, int paused);
/* A key at now_ms, with the film at pos_s. *seek_s is the new position when CTL_SEEK is set. */
int ctl_key(ctl_state *c, int key, long pos_s, int64_t now_ms, long *seek_s);
/* Time went by: a collected seek starts, the bar goes. Call it a few times a second. */
int ctl_tick(ctl_state *c, int64_t now_ms, long *seek_s);
/* The speaker set the volume. Returns CTL_ bits. */
int ctl_volume(ctl_state *c, int percent, int64_t now_ms);
/* 1 while the bar shows the volume in place of the state. */
int ctl_volume_shown(const ctl_state *c, int64_t now_ms);
/* The position that the bar shows. */
long ctl_shown(const ctl_state *c, long pos_s);

#endif
