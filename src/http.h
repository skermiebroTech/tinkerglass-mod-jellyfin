// SPDX-License-Identifier: AGPL-3.0-or-later
/* A small HTTP/1.1 client: plain TCP only (the SDK has no TLS), one request per connection. */
#ifndef JF_HTTP_H
#define JF_HTTP_H
#include <signal.h>
#include <stddef.h>
#include <stdint.h>

enum {
    HTTP_E_URL = -1,        /* not an http:// URL, or too long */
    HTTP_E_TLS = -2,        /* https:// is not supported */
    HTTP_E_RESOLVE = -3,
    HTTP_E_CONNECT = -4,    /* refused, unreachable */
    HTTP_E_TIMEOUT = -5,    /* no progress for timeout_ms */
    HTTP_E_IO = -6,         /* the connection broke */
    HTTP_E_PROTOCOL = -7,   /* not an HTTP answer */
    HTTP_E_STOPPED = -8,    /* the stop flag or the body callback ended it */
    HTTP_E_TOO_BIG = -9,    /* http_fetch: the body does not fit */
};

typedef struct {
    int status;                 /* 200, 404, ... */
    long long content_length;   /* -1: not given */
    char content_type[64];
} http_resp;

/* Body data as it arrives; a return other than 0 ends the request with HTTP_E_STOPPED. */
typedef int (*http_body_cb)(void *user, const uint8_t *data, size_t len);

typedef struct {
    const char *method;         /* NULL: GET, or POST with a body */
    const char *headers;        /* extra header lines, each ending in \r\n; may be NULL */
    const void *body;
    size_t body_len;
    int timeout_ms;             /* for the connect and for each wait on the socket; 0: 10 s */
    const volatile sig_atomic_t *stop;   /* checked while waiting; may be NULL */
} http_req;

/* 0 once the whole body was delivered (any status: check resp->status), else HTTP_E_*. */
int http_request(const char *url, const http_req *req, http_resp *resp, http_body_cb cb, void *user);
/* The same with the body collected in out (always NUL-terminated); *len gets its length. */
int http_fetch(const char *url, const http_req *req, http_resp *resp, char *out, size_t cap, size_t *len);
const char *http_strerror(int err);

/* host and path of an http:// URL; 0 or HTTP_E_URL / HTTP_E_TLS. path starts with '/'. */
int http_split_url(const char *url, char *host, size_t host_cap, int *port, const char **path);

#endif
