// SPDX-License-Identifier: AGPL-3.0-or-later
/* The GUI lease of core.display (docs/mods.md): while this process holds it, the goggles' GUI
 * plane is hidden, the video plane below shows, and the buttons do not reach the UI. */
#ifndef JF_LEASE_H
#define JF_LEASE_H

/* 0 once core.display hid the GUI, -1 when it did not answer (the lease is given back). */
int lease_begin(void);
/* The GUI plane's opacity while the lease is held: 0 hides it, 255 shows the goggles' UI (and a
 * popup in it) over the video. */
void lease_alpha(int alpha);
void lease_end(void);
/* For a crash handler: only async-signal-safe calls. */
void lease_drop_in_signal(void);

#endif
