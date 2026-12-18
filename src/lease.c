// SPDX-License-Identifier: AGPL-3.0-or-later
#include "lease.h"
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#include "tg_contract.h"

static int g_fd = -1;
static char g_hide[256], g_hidden[256];

/* core.display removes a lease file that nobody holds, perhaps between our open and our lock:
 * the lock counts only while the path still names the locked file. */
static int lock_file(const char *path) {
    for (int tries = 0; tries < 10; tries++) {
        int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0666);
        if (fd < 0) return -1;
        if (flock(fd, LOCK_EX | LOCK_NB) < 0) { close(fd); return -1; }
        struct stat locked, named;
        if (fstat(fd, &locked) == 0 && stat(path, &named) == 0 && locked.st_dev == named.st_dev && locked.st_ino == named.st_ino) return fd;
        close(fd);
    }
    return -1;
}

/* the line's length is fixed (PC Display's format): core.display never reads a short one */
static void write_line(int fd, int alpha) {
    char line[64];
    /* all buttons stay with the player while the goggles' UI shows below the bar: without the
     * list a press for the bar also opened the UI's own menu over the film (seen on hardware) */
    int n = snprintf(line, sizeof line, "%d alpha=%d keys=%d,%d,%d,%d,%d,%d", (int)getpid(), alpha, TG_KEY_BACK_CODE, TG_KEY_OK_CODE, TG_KEY_UP_CODE,
                     TG_KEY_DOWN_CODE, TG_KEY_LEFT_CODE, TG_KEY_RIGHT_CODE);
    if (n > (int)sizeof line - 1) n = (int)sizeof line - 1;
    memset(line + n, ' ', sizeof line - 1 - (size_t)n);
    line[sizeof line - 1] = '\n';
    (void)!pwrite(fd, line, sizeof line, 0);
}

void lease_alpha(int alpha) {
    if (g_fd >= 0) write_line(g_fd, alpha < 0 ? 0 : alpha > 255 ? 255 : alpha);
}

int lease_begin(void) {
    const char *root = getenv("TG_RUN_ROOT");
    if (!root || !*root) root = TG_PATH_RUN;
    snprintf(g_hide, sizeof g_hide, "%s/%s", root, TG_FILE_GUI_HIDE);
    snprintf(g_hidden, sizeof g_hidden, "%s/%s", root, TG_FILE_GUI_HIDDEN);
    int fd = lock_file(g_hide);
    if (fd < 0) return -1;
    write_line(fd, 0);
    for (int i = 0; i < 50; i++) {      /* core.display polls every 20 ms */
        if (access(g_hidden, F_OK) == 0) { g_fd = fd; return 0; }
        usleep(20000);
    }
    unlink(g_hide);
    close(fd);
    return -1;
}

void lease_end(void) {
    if (g_fd < 0) return;
    unlink(g_hide);
    close(g_fd);
    g_fd = -1;
    for (int i = 0; i < 25 && access(g_hidden, F_OK) == 0; i++) usleep(20000);
}

void lease_drop_in_signal(void) {
    if (g_fd >= 0) unlink(g_hide);
}
