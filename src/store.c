// SPDX-License-Identifier: AGPL-3.0-or-later
#include "store.h"
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int store_get(const char *file, const char *key, char *out, size_t cap) {
    char text[4096];
    out[0] = 0;
    int fd = open(file, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    ssize_t n = read(fd, text, sizeof text - 1);
    close(fd);
    if (n <= 0) return 0;
    text[n] = 0;
    size_t kl = strlen(key);
    for (char *line = text; line && *line; line = strchr(line, '\n') ? strchr(line, '\n') + 1 : NULL) {
        if (strncmp(line, key, kl) || line[kl] != '=') continue;
        const char *v = line + kl + 1;
        size_t vl = strcspn(v, "\r\n");
        if (vl >= cap) vl = cap - 1;
        memcpy(out, v, vl);
        out[vl] = 0;
        return 1;
    }
    return 0;
}

int store_put(const char *file, const char *text) {
    char tmp[512];
    if (snprintf(tmp, sizeof tmp, "%s.%d.tmp", file, (int)getpid()) >= (int)sizeof tmp) return -1;
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    size_t n = strlen(text);
    int ok = write(fd, text, n) == (ssize_t)n;
    if (close(fd) < 0) ok = 0;
    if (!ok || rename(tmp, file) < 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

int store_path(char *out, size_t cap, const char *dir, const char *name) {
    int n = snprintf(out, cap, "%s/%s", dir, name);
    return n < 0 || (size_t)n >= cap ? -1 : 0;
}

int store_random_id(char *out, size_t cap) {
    unsigned char raw[16];
    if (cap < 33) return -1;
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t n = read(fd, raw, sizeof raw);
    close(fd);
    if (n != (ssize_t)sizeof raw) return -1;
    for (int i = 0; i < 16; i++) snprintf(out + 2 * i, 3, "%02x", raw[i]);
    return 0;
}

int store_device_id(const char *file, char *out, size_t cap) {
    if (cap < 33) return -1;
    int fd = open(file, O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        ssize_t n = read(fd, out, 32);
        close(fd);
        if (n == 32) {
            out[32] = 0;
            if (strspn(out, "0123456789abcdef") == 32) return 0;
        }
    }
    if (store_random_id(out, cap)) return -1;
    return store_put(file, out);
}
