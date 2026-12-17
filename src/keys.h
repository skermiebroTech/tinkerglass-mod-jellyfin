// SPDX-License-Identifier: AGPL-3.0-or-later
#ifndef JF_KEYS_H
#define JF_KEYS_H
#include <signal.h>

/* Starts a thread that sets *stop when the Back button is clicked. 0, or -1 when the buttons
 * cannot be read (the player then runs to the end of the stream). */
int keys_start(volatile sig_atomic_t *stop);

#endif
