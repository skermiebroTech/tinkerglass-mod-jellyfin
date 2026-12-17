// SPDX-License-Identifier: AGPL-3.0-or-later
/* A JSON reader without allocation: one pass makes a token array over the text. */
#ifndef JF_JSON_H
#define JF_JSON_H
#include <stddef.h>

enum { JSON_OBJECT = 1, JSON_ARRAY, JSON_STRING, JSON_PRIMITIVE };
enum { JSON_E_NOMEM = -1, JSON_E_INVALID = -2, JSON_E_PARTIAL = -3 };

/* start/end: byte range in the text (a string's range excludes its quotes); size: the number of
 * members (object: keys) or elements. */
typedef struct { int type, start, end, size; } json_tok;

/* The token count, or JSON_E_*. Token 0 is the root value. */
int json_parse(const char *js, size_t len, json_tok *toks, int max);
/* The token after the value at i (its next sibling when it has one). */
int json_skip(const json_tok *t, int count, int i);
/* The value token of key in the object at obj, or -1. */
int json_get(const char *js, const json_tok *t, int count, int obj, const char *key);
/* Element n of the array at arr, or -1. */
int json_at(const json_tok *t, int count, int arr, int n);
/* The string at i with its escapes resolved (UTF-8), cut to fit; the length written, -1 when i is
 * no string. A primitive is copied as it is. */
int json_str(const char *js, const json_tok *t, int i, char *out, size_t cap);
/* 1 for true, 0 for false or anything else. */
int json_bool(const char *js, const json_tok *t, int i);
/* The integer at i, or fallback when i is -1 or no number. */
long long json_int(const char *js, const json_tok *t, int i, long long fallback);

#endif
