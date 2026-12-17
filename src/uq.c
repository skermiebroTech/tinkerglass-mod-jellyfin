// SPDX-License-Identifier: AGPL-3.0-or-later
#include "uq.h"
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

struct uq {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    uq_unit *head[2], *tail[2];
    size_t bytes, max;
    int ended, closed, ignored[2];
};

static int line(int kind) { return kind == TS_AUDIO; }

uq *uq_open(size_t max_bytes) {
    uq *q = calloc(1, sizeof *q);
    if (!q) return NULL;
    pthread_mutex_init(&q->mu, NULL);
    pthread_cond_init(&q->cv, NULL);
    q->max = max_bytes;
    return q;
}

static void drop_line(uq *q, int k) {
    for (uq_unit *u = q->head[k], *next; u; u = next) {
        next = u->next;
        q->bytes -= u->len;
        free(u);
    }
    q->head[k] = q->tail[k] = NULL;
}

int uq_push(uq *q, const ts_unit *u) {
    int k = line(u->kind), rc = -1;
    pthread_mutex_lock(&q->mu);
    /* a unit larger than the limit goes into an empty queue */
    while (!q->closed && !q->ignored[k] && q->bytes && q->bytes + u->len > q->max) pthread_cond_wait(&q->cv, &q->mu);
    if (!q->closed) {
        rc = 0;
        uq_unit *n = q->ignored[k] ? NULL : malloc(sizeof *n + u->len);
        if (n) {
            n->next = NULL;
            n->kind = u->kind;
            n->stream_type = u->stream_type;
            n->pts = u->pts;
            n->dts = u->dts;
            n->len = u->len;
            memcpy(n->data, u->data, u->len);
            if (q->tail[k]) q->tail[k]->next = n;
            else q->head[k] = n;
            q->tail[k] = n;
            q->bytes += u->len;
            pthread_cond_broadcast(&q->cv);
        }
    }
    pthread_mutex_unlock(&q->mu);
    return rc;
}

void uq_end(uq *q) {
    pthread_mutex_lock(&q->mu);
    q->ended = 1;
    pthread_cond_broadcast(&q->cv);
    pthread_mutex_unlock(&q->mu);
}

uq_unit *uq_pop(uq *q, int kind, int wait_ms) {
    int k = line(kind);
    struct timeval tv;
    gettimeofday(&tv, NULL);
    long long ns = (long long)tv.tv_usec * 1000 + (long long)wait_ms * 1000000;
    struct timespec until = { .tv_sec = tv.tv_sec + (time_t)(ns / 1000000000), .tv_nsec = (long)(ns % 1000000000) };
    pthread_mutex_lock(&q->mu);
    while (!q->head[k] && !q->ended && !q->closed)
        if (pthread_cond_timedwait(&q->cv, &q->mu, &until)) break;
    uq_unit *u = q->closed ? NULL : q->head[k];
    if (u) {
        q->head[k] = u->next;
        if (!u->next) q->tail[k] = NULL;
        q->bytes -= u->len;
        pthread_cond_broadcast(&q->cv);
    }
    pthread_mutex_unlock(&q->mu);
    return u;
}

int uq_done(uq *q, int kind) {
    pthread_mutex_lock(&q->mu);
    int done = q->closed || (q->ended && !q->head[line(kind)]);
    pthread_mutex_unlock(&q->mu);
    return done;
}

void uq_ignore(uq *q, int kind) {
    pthread_mutex_lock(&q->mu);
    q->ignored[line(kind)] = 1;
    drop_line(q, line(kind));
    pthread_cond_broadcast(&q->cv);
    pthread_mutex_unlock(&q->mu);
}

void uq_close(uq *q) {
    pthread_mutex_lock(&q->mu);
    q->closed = 1;
    pthread_cond_broadcast(&q->cv);
    pthread_mutex_unlock(&q->mu);
}

void uq_free(uq *q) {
    if (!q) return;
    drop_line(q, 0);
    drop_line(q, 1);
    pthread_cond_destroy(&q->cv);
    pthread_mutex_destroy(&q->mu);
    free(q);
}
