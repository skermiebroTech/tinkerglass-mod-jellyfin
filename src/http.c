// SPDX-License-Identifier: AGPL-3.0-or-later
#include "http.h"
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

/* macOS (host tests) has neither flag */
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif
#ifndef SOCK_CLOEXEC
#define SOCK_CLOEXEC 0
#endif

#define HEAD_MAX 8192
#define STEP_MS 100         /* how often a wait looks at the stop flag */

const char *http_strerror(int err) {
    switch (err) {
    case 0: return "ok";
    case HTTP_E_URL: return "the address is not an http:// URL";
    case HTTP_E_TLS: return "https is not supported, use http://";
    case HTTP_E_RESOLVE: return "the host name was not found";
    case HTTP_E_CONNECT: return "the server cannot be reached";
    case HTTP_E_TIMEOUT: return "the server did not answer in time";
    case HTTP_E_IO: return "the connection broke";
    case HTTP_E_PROTOCOL: return "the answer is not HTTP";
    case HTTP_E_STOPPED: return "stopped";
    case HTTP_E_TOO_BIG: return "the answer is too large";
    }
    return "unknown error";
}

int http_split_url(const char *url, char *host, size_t host_cap, int *port, const char **path) {
    if (!strncasecmp(url, "https://", 8)) return HTTP_E_TLS;
    if (strncasecmp(url, "http://", 7)) return HTTP_E_URL;
    const char *h = url + 7, *end = h + strcspn(h, "/?#");
    const char *colon = NULL;
    if (*h == '[') {                              /* [v6]:port */
        const char *close = memchr(h, ']', (size_t)(end - h));
        if (!close) return HTTP_E_URL;
        if (close + 1 < end && close[1] == ':') colon = close + 1;
        h++;
        if ((size_t)(close - h) >= host_cap || close == h) return HTTP_E_URL;
        memcpy(host, h, (size_t)(close - h));
        host[close - h] = 0;
    } else {
        colon = memchr(h, ':', (size_t)(end - h));
        const char *he = colon ? colon : end;
        if ((size_t)(he - h) >= host_cap || he == h) return HTTP_E_URL;
        memcpy(host, h, (size_t)(he - h));
        host[he - h] = 0;
    }
    *port = 80;
    if (colon) {
        char *e;
        long p = strtol(colon + 1, &e, 10);
        if (e != end || p < 1 || p > 65535) return HTTP_E_URL;
        *port = (int)p;
    }
    *path = *end == '/' ? end : "/";
    if (*end == '?' || *end == '#') return HTTP_E_URL;   /* a query needs a path */
    return 0;
}

static int stopped(const http_req *req) { return req->stop && *req->stop; }

/* Waits until fd is ready for events: 0, or HTTP_E_TIMEOUT / HTTP_E_STOPPED / HTTP_E_IO. */
static int wait_fd(int fd, short events, const http_req *req, int timeout_ms) {
    for (int waited = 0;;) {
        if (stopped(req)) return HTTP_E_STOPPED;
        struct pollfd p = { .fd = fd, .events = events };
        int step = timeout_ms - waited < STEP_MS ? timeout_ms - waited : STEP_MS;
        int r = poll(&p, 1, step);
        if (r > 0) return 0;
        if (r < 0 && errno != EINTR) return HTTP_E_IO;
        waited += step;
        if (waited >= timeout_ms) return HTTP_E_TIMEOUT;
    }
}

static int dial(const char *host, int port, const http_req *req, int timeout_ms) {
    char service[8];
    snprintf(service, sizeof service, "%d", port);
    struct addrinfo hints = { .ai_family = AF_UNSPEC, .ai_socktype = SOCK_STREAM }, *list = NULL;
    if (getaddrinfo(host, service, &hints, &list) || !list) return HTTP_E_RESOLVE;
    int err = HTTP_E_CONNECT;
    for (struct addrinfo *a = list; a; a = a->ai_next) {
        int fd = socket(a->ai_family, a->ai_socktype | SOCK_CLOEXEC, a->ai_protocol);
        if (fd < 0) continue;
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
        fcntl(fd, F_SETFD, FD_CLOEXEC);
#ifdef SO_NOSIGPIPE
        setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &(int){ 1 }, sizeof(int));
#endif
        int r = connect(fd, a->ai_addr, a->ai_addrlen);
        if (r < 0 && errno == EINPROGRESS) {
            err = wait_fd(fd, POLLOUT, req, timeout_ms);
            int so = 0;
            socklen_t n = sizeof so;
            if (!err && (getsockopt(fd, SOL_SOCKET, SO_ERROR, &so, &n) < 0 || so)) err = HTTP_E_CONNECT;
            r = err ? -1 : 0;
        } else if (r < 0) {
            err = HTTP_E_CONNECT;
        }
        if (r == 0) {
            freeaddrinfo(list);
            return fd;
        }
        close(fd);
        if (err == HTTP_E_STOPPED) break;
    }
    freeaddrinfo(list);
    return err;
}

static int send_all(int fd, const void *data, size_t len, const http_req *req, int timeout_ms) {
    const char *p = data;
    while (len) {
        ssize_t w = send(fd, p, len, MSG_NOSIGNAL);
        if (w > 0) { p += w; len -= (size_t)w; continue; }
        if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            int e = wait_fd(fd, POLLOUT, req, timeout_ms);
            if (e) return e;
            continue;
        }
        if (w < 0 && errno == EINTR) continue;
        return HTTP_E_IO;
    }
    return 0;
}

/* Bytes read (0: the peer closed), or HTTP_E_*. */
static ssize_t recv_some(int fd, void *buf, size_t cap, const http_req *req, int timeout_ms) {
    for (;;) {
        ssize_t r = recv(fd, buf, cap, 0);
        if (r >= 0) return r;
        if (errno == EINTR) continue;
        if (errno != EAGAIN && errno != EWOULDBLOCK) return HTTP_E_IO;
        int e = wait_fd(fd, POLLIN, req, timeout_ms);
        if (e) return e;
    }
}

/* The value of a header in the head block (lines end in \r\n), or NULL. */
static const char *header(const char *head, const char *name, size_t *len) {
    size_t n = strlen(name);
    for (const char *line = strstr(head, "\r\n"); line && line[2]; line = strstr(line + 2, "\r\n")) {
        const char *p = line + 2;
        if (strncasecmp(p, name, n) || p[n] != ':') continue;
        p += n + 1;
        while (*p == ' ' || *p == '\t') p++;
        const char *e = strstr(p, "\r\n");
        if (!e) return NULL;
        while (e > p && (e[-1] == ' ' || e[-1] == '\t')) e--;
        *len = (size_t)(e - p);
        return p;
    }
    return NULL;
}

typedef struct {
    int fd;
    const http_req *req;
    int timeout_ms;
    uint8_t buf[16384];
    size_t have, pos;           /* unread bytes are buf[pos..have) */
} conn;

/* Refills the buffer: 1 with data, 0 at the end of the stream, or HTTP_E_*. */
static int fill(conn *c) {
    if (c->pos < c->have) return 1;
    ssize_t r = recv_some(c->fd, c->buf, sizeof c->buf, c->req, c->timeout_ms);
    if (r < 0) return (int)r;
    c->pos = 0;
    c->have = (size_t)r;
    return r > 0;
}

/* Delivers up to want bytes (all when want < 0) of the stream to cb. */
static int deliver(conn *c, long long want, http_body_cb cb, void *user) {
    while (want) {
        int r = fill(c);
        if (r < 0) return r;
        if (!r) return want < 0 ? 0 : HTTP_E_IO;
        size_t n = c->have - c->pos;
        if (want > 0 && (long long)n > want) n = (size_t)want;
        if (cb && cb(user, c->buf + c->pos, n)) return HTTP_E_STOPPED;
        c->pos += n;
        if (want > 0) want -= (long long)n;
    }
    return 0;
}

/* One line of the chunked framing, without its \r\n. */
static int read_line(conn *c, char *line, size_t cap) {
    size_t n = 0;
    for (;;) {
        int r = fill(c);
        if (r < 0) return r;
        if (!r) return HTTP_E_IO;
        char ch = (char)c->buf[c->pos++];
        if (ch == '\n') break;
        if (n + 1 >= cap) return HTTP_E_PROTOCOL;
        line[n++] = ch;
    }
    if (n && line[n - 1] == '\r') n--;
    line[n] = 0;
    return 0;
}

static int chunked(conn *c, http_body_cb cb, void *user) {
    char line[128];
    for (;;) {
        int e = read_line(c, line, sizeof line);
        if (e) return e;
        char *end;
        errno = 0;
        unsigned long long size = strtoull(line, &end, 16);
        if (end == line || errno || size > 0x7fffffffffffLL) return HTTP_E_PROTOCOL;
        if (!size) {
            /* trailers up to the empty line; a server that closes here is tolerated */
            while (!(e = read_line(c, line, sizeof line)) && line[0]) {}
            return 0;
        }
        if ((e = deliver(c, (long long)size, cb, user))) return e;
        if ((e = read_line(c, line, sizeof line))) return e;
        if (line[0]) return HTTP_E_PROTOCOL;
    }
}

int http_request(const char *url, const http_req *req_in, http_resp *resp, http_body_cb cb, void *user) {
    static const http_req none;
    const http_req *req = req_in ? req_in : &none;
    int timeout_ms = req->timeout_ms > 0 ? req->timeout_ms : 10000;
    char host[128];
    const char *path;
    int port;
    http_resp local;
    if (!resp) resp = &local;
    memset(resp, 0, sizeof *resp);
    resp->content_length = -1;
    int e = http_split_url(url, host, sizeof host, &port, &path);
    if (e) return e;

    char head[HEAD_MAX];
    const char *method = req->method ? req->method : req->body ? "POST" : "GET";
    int v6 = strchr(host, ':') != NULL;
    int n = snprintf(head, sizeof head,
                     "%s %s HTTP/1.1\r\nHost: %s%s%s:%d\r\nConnection: close\r\nAccept-Encoding: identity\r\n%s",
                     method, path, v6 ? "[" : "", host, v6 ? "]" : "", port, req->headers ? req->headers : "");
    if (n < 0 || n >= (int)sizeof head) return HTTP_E_URL;
    if (req->body || !strcmp(method, "POST"))
        n += snprintf(head + n, sizeof head - (size_t)n, "Content-Length: %zu\r\n", req->body_len);
    if (n + 2 >= (int)sizeof head) return HTTP_E_URL;
    memcpy(head + n, "\r\n", 3);
    n += 2;

    conn *c = calloc(1, sizeof *c);
    if (!c) return HTTP_E_IO;
    c->req = req;
    c->timeout_ms = timeout_ms;
    c->fd = dial(host, port, req, timeout_ms);
    if (c->fd < 0) {
        e = c->fd;
        free(c);
        return e;
    }
    e = send_all(c->fd, head, (size_t)n, req, timeout_ms);
    if (!e && req->body_len) e = send_all(c->fd, req->body, req->body_len, req, timeout_ms);

    /* the head: up to the empty line */
    size_t hl = 0;
    char *body_start = NULL;
    while (!e && !body_start) {
        if (hl + 1 >= sizeof head) { e = HTTP_E_PROTOCOL; break; }
        ssize_t r = recv_some(c->fd, head + hl, sizeof head - 1 - hl, req, timeout_ms);
        if (r < 0) { e = (int)r; break; }
        if (!r) { e = hl ? HTTP_E_PROTOCOL : HTTP_E_IO; break; }
        hl += (size_t)r;
        head[hl] = 0;
        body_start = strstr(head, "\r\n\r\n");
    }
    if (!e) {
        size_t extra = hl - (size_t)(body_start + 4 - head);
        memcpy(c->buf, body_start + 4, extra);
        c->have = extra;
        body_start[2] = 0;                       /* the head ends after its last \r\n */
        int major, minor;
        if (sscanf(head, "HTTP/%d.%d %d", &major, &minor, &resp->status) != 3 || resp->status < 100) e = HTTP_E_PROTOCOL;
    }
    if (!e) {
        size_t len;
        const char *v = header(head, "Content-Type", &len);
        if (v) snprintf(resp->content_type, sizeof resp->content_type, "%.*s", (int)len, v);
        int is_chunked = (v = header(head, "Transfer-Encoding", &len)) && len >= 7 && !strncasecmp(v + len - 7, "chunked", 7);
        if (!is_chunked && (v = header(head, "Content-Length", &len))) {
            char *end;
            resp->content_length = strtoll(v, &end, 10);
            if (end == v || resp->content_length < 0) e = HTTP_E_PROTOCOL;
        }
        int no_body = !strcmp(method, "HEAD") || resp->status == 204 || resp->status == 304 || resp->status < 200;
        if (e || no_body) {}
        else if (is_chunked) e = chunked(c, cb, user);
        else e = deliver(c, resp->content_length, cb, user);
    }
    close(c->fd);
    free(c);
    return e;
}

typedef struct { char *out; size_t cap, len; int overflow; } collect;

static int collect_cb(void *user, const uint8_t *data, size_t len) {
    collect *c = user;
    if (c->len + len >= c->cap) { c->overflow = 1; return 1; }
    memcpy(c->out + c->len, data, len);
    c->len += len;
    return 0;
}

int http_fetch(const char *url, const http_req *req, http_resp *resp, char *out, size_t cap, size_t *len) {
    collect c = { .out = out, .cap = cap };
    if (!cap) return HTTP_E_TOO_BIG;
    int e = http_request(url, req, resp, collect_cb, &c);
    out[c.len] = 0;
    if (len) *len = c.len;
    return c.overflow ? HTTP_E_TOO_BIG : e;
}
