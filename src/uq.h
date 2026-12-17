// SPDX-License-Identifier: AGPL-3.0-or-later
/* The units between the thread that reads the stream and the threads that play it: one line for
 * the pictures and one for the sound, with one limit for both. */
#ifndef JF_UQ_H
#define JF_UQ_H
#include <stddef.h>
#include <stdint.h>
#include "ts.h"

typedef struct uq_unit {
    struct uq_unit *next;
    int kind, stream_type;
    int64_t pts, dts;
    size_t len;
    uint8_t data[];
} uq_unit;

typedef struct uq uq;

uq *uq_open(size_t max_bytes);
/* Keeps a copy. Waits while the queue is full. 0, or -1 after uq_close. */
int uq_push(uq *q, const ts_unit *u);
/* No more units come. */
void uq_end(uq *q);
/* The next unit of a kind (free() it), or NULL: none came in wait_ms, or uq_done. */
uq_unit *uq_pop(uq *q, int kind, int wait_ms);
/* 1 when no unit of this kind is left and none will come. */
int uq_done(uq *q, int kind);
/* Units of this kind are not kept from now on. */
void uq_ignore(uq *q, int kind);
/* Ends every wait; nothing is kept or given after it. */
void uq_close(uq *q);
void uq_free(uq *q);

#endif
