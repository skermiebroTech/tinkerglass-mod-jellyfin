// SPDX-License-Identifier: AGPL-3.0-or-later
#include "keys.h"
#ifdef __linux__
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <pthread.h>
#include <time.h>
#include <unistd.h>
#include "tg_contract.h"

static volatile sig_atomic_t *g_stop;
static int g_fd = -1;

static void *run(void *arg) {
    (void)arg;
    struct input_event ev;
    struct timespec start, now;
    clock_gettime(CLOCK_MONOTONIC, &start);
    int down = 0;
    while (!*g_stop) {
        struct pollfd pf = { .fd = g_fd, .events = POLLIN };
        if (poll(&pf, 1, 100) <= 0) continue;
        if (read(g_fd, &ev, sizeof ev) != (ssize_t)sizeof ev) break;
        if (ev.type != EV_KEY || ev.code != TG_KEY_BACK_CODE) continue;
        clock_gettime(CLOCK_MONOTONIC, &now);
        /* the press that started the player from the menu can still be on its way */
        if (now.tv_sec - start.tv_sec < 1) continue;
        if (ev.value == 1) down = 1;
        else if (ev.value == 0 && down) *g_stop = 1;
    }
    return NULL;
}

int keys_start(volatile sig_atomic_t *stop) {
    g_fd = open(TG_PATH_INPUT_DIR "/" TG_KEY_BACK_DEV, O_RDONLY | O_CLOEXEC);
    if (g_fd < 0) return -1;
    g_stop = stop;
    pthread_t t;
    if (pthread_create(&t, NULL, run, NULL) != 0) {
        close(g_fd);
        return -1;
    }
    pthread_detach(t);
    return 0;
}
#else
int keys_start(volatile sig_atomic_t *stop) {
    (void)stop;
    return -1;
}
#endif
