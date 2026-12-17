// SPDX-License-Identifier: AGPL-3.0-or-later
/* The library on the goggles' screen: what the user did not finish, the server's libraries with
 * their folders, and the speaker. Drawn with the platform's UI toolkit, so it has the look of
 * the console and follows a theme mod. A film plays in a process of its own. */
#ifndef JF_BROWSE_H
#define JF_BROWSE_H
#include "jf.h"

typedef struct {
    jf_client *c;               /* NULL: no server address is set */
    const char *self;           /* this program, to start the player */
    const char *data_dir;
    const char *config_file;    /* the settings: the speaker, while none was chosen on the goggles */
    void (*log)(const char *line);
} browse_env;

/* Runs until the user leaves: 0, or 1 when the screen cannot be opened. */
int browse_run(const browse_env *env);

#endif
