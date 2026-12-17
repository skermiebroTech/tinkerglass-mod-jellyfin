// SPDX-License-Identifier: AGPL-3.0-or-later
/* The mod's small files: its settings (key=value lines, written by the platform), the device ID
 * and the sign-in it keeps in its data folder. */
#ifndef JF_STORE_H
#define JF_STORE_H
#include <stddef.h>

/* The value of key in a key=value file (the first line with it): 1, or 0 when the file or the key
 * is missing (out is then empty). */
int store_get(const char *file, const char *key, char *out, size_t cap);
/* Replaces the file with text in one step, readable by its owner only: 0 or -1. */
int store_put(const char *file, const char *text);
/* dir/name in out: 0, or -1 when it does not fit. */
int store_path(char *out, size_t cap, const char *dir, const char *name);
/* 32 hexadecimal digits from the system's random source: 0 or -1. cap at least 33. */
int store_random_id(char *out, size_t cap);
/* The ID in the file, made from random bytes the first time: 0 or -1. */
int store_device_id(const char *file, char *out, size_t cap);

#endif
