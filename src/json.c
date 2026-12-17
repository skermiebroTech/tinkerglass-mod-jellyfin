// SPDX-License-Identifier: AGPL-3.0-or-later
#include "json.h"
#include <stdlib.h>
#include <string.h>

#define JSON_DEPTH 32

static int is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

int json_parse(const char *js, size_t len, json_tok *toks, int max) {
    int stack[JSON_DEPTH], depth = 0, count = 0;
    int expect_value = 1;                    /* a value may start here */
    size_t i = 0;
    if (len > 0x7fffffff) return JSON_E_INVALID;
    for (;;) {
        while (i < len && is_space(js[i])) i++;
        if (i >= len) break;
        char c = js[i];
        if (c == '}' || c == ']') {
            if (!depth) return JSON_E_INVALID;
            json_tok *top = &toks[stack[depth - 1]];
            if ((c == '}') != (top->type == JSON_OBJECT)) return JSON_E_INVALID;
            top->end = (int)i + 1;
            depth--;
            i++;
            expect_value = 0;
            continue;
        }
        if (c == ',' || c == ':') {
            if (!depth || expect_value) return JSON_E_INVALID;
            expect_value = 1;
            i++;
            continue;
        }
        if (!expect_value) return JSON_E_INVALID;
        if (count >= max) return JSON_E_NOMEM;
        json_tok *t = &toks[count];
        t->size = 0;
        int is_key = 0;
        if (c == '{' || c == '[') {
            if (depth >= JSON_DEPTH) return JSON_E_INVALID;
            t->type = c == '{' ? JSON_OBJECT : JSON_ARRAY;
            t->start = (int)i;
            t->end = -1;
            i++;
        } else if (c == '"') {
            size_t s = ++i;
            while (i < len && js[i] != '"') {
                if ((unsigned char)js[i] < 0x20) return JSON_E_INVALID;
                if (js[i] == '\\') i++;
                i++;
            }
            if (i >= len) return JSON_E_PARTIAL;
            t->type = JSON_STRING;
            t->start = (int)s;
            t->end = (int)i;
            i++;
            /* a string directly in an object, at an even place, is a key */
            if (depth && toks[stack[depth - 1]].type == JSON_OBJECT) {
                size_t k = i;
                while (k < len && is_space(js[k])) k++;
                is_key = k < len && js[k] == ':';
            }
        } else if (c == '-' || (c >= '0' && c <= '9') || c == 't' || c == 'f' || c == 'n') {
            size_t s = i;
            while (i < len && !is_space(js[i]) && js[i] != ',' && js[i] != '}' && js[i] != ']') {
                if (js[i] == '"' || js[i] == ':' || js[i] == '{' || js[i] == '[') return JSON_E_INVALID;
                i++;
            }
            t->type = JSON_PRIMITIVE;
            t->start = (int)s;
            t->end = (int)i;
        } else {
            return JSON_E_INVALID;
        }
        if (depth && !is_key) {
            json_tok *top = &toks[stack[depth - 1]];
            if (top->type == JSON_ARRAY) top->size++;
        }
        if (is_key) toks[stack[depth - 1]].size++;
        if (t->type == JSON_OBJECT || t->type == JSON_ARRAY) {
            stack[depth++] = count;
            expect_value = 1;                /* also allows the empty container's close */
        } else {
            expect_value = 0;
        }
        count++;
    }
    if (depth) return JSON_E_PARTIAL;
    if (!count) return JSON_E_INVALID;
    return count;
}

int json_skip(const json_tok *t, int count, int i) {
    if (i < 0 || i >= count) return count;
    int end = t[i].end, j = i + 1;
    if (t[i].type == JSON_OBJECT || t[i].type == JSON_ARRAY)
        while (j < count && t[j].start < end) j++;
    return j;
}

int json_get(const char *js, const json_tok *t, int count, int obj, const char *key) {
    if (obj < 0 || obj >= count || t[obj].type != JSON_OBJECT) return -1;
    size_t klen = strlen(key);
    int i = obj + 1;
    for (int n = 0; n < t[obj].size && i + 1 < count; n++) {
        int match = t[i].type == JSON_STRING && (size_t)(t[i].end - t[i].start) == klen &&
                    !memcmp(js + t[i].start, key, klen);
        if (match) return i + 1;
        i = json_skip(t, count, i + 1);
    }
    return -1;
}

int json_at(const json_tok *t, int count, int arr, int n) {
    if (arr < 0 || arr >= count || t[arr].type != JSON_ARRAY || n < 0 || n >= t[arr].size) return -1;
    int i = arr + 1;
    while (n-- > 0) i = json_skip(t, count, i);
    return i < count ? i : -1;
}

static int hex4(const char *p) {
    int v = 0;
    for (int k = 0; k < 4; k++) {
        char c = p[k];
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) return -1;
        v = v * 16 + d;
    }
    return v;
}

static size_t put_utf8(char *out, size_t o, size_t cap, unsigned cp) {
    char b[4];
    size_t n;
    if (cp < 0x80) { b[0] = (char)cp; n = 1; }
    else if (cp < 0x800) { b[0] = (char)(0xc0 | cp >> 6); b[1] = (char)(0x80 | (cp & 63)); n = 2; }
    else if (cp < 0x10000) { b[0] = (char)(0xe0 | cp >> 12); b[1] = (char)(0x80 | (cp >> 6 & 63)); b[2] = (char)(0x80 | (cp & 63)); n = 3; }
    else { b[0] = (char)(0xf0 | cp >> 18); b[1] = (char)(0x80 | (cp >> 12 & 63)); b[2] = (char)(0x80 | (cp >> 6 & 63)); b[3] = (char)(0x80 | (cp & 63)); n = 4; }
    if (o + n >= cap) return 0;              /* never half a character */
    memcpy(out + o, b, n);
    return n;
}

int json_str(const char *js, const json_tok *t, int i, char *out, size_t cap) {
    if (!cap) return -1;
    out[0] = 0;
    if (i < 0 || (t[i].type != JSON_STRING && t[i].type != JSON_PRIMITIVE)) return -1;
    size_t o = 0;
    const char *p = js + t[i].start, *end = js + t[i].end;
    while (p < end) {
        unsigned cp;
        if (*p != '\\' || t[i].type == JSON_PRIMITIVE) {
            /* copy one UTF-8 sequence whole */
            unsigned char c = (unsigned char)*p;
            size_t n = c < 0x80 ? 1 : c >= 0xf0 ? 4 : c >= 0xe0 ? 3 : c >= 0xc0 ? 2 : 1;
            if (p + n > end) n = (size_t)(end - p);
            if (o + n >= cap) break;
            memcpy(out + o, p, n);
            o += n;
            p += n;
            continue;
        }
        if (++p >= end) break;
        switch (*p++) {
        case 'n': cp = '\n'; break;
        case 't': cp = '\t'; break;
        case 'r': cp = '\r'; break;
        case 'b': cp = '\b'; break;
        case 'f': cp = '\f'; break;
        case 'u': {
            int hi = end - p >= 4 ? hex4(p) : -1;
            if (hi < 0) { cp = 0xfffd; break; }
            p += 4;
            cp = (unsigned)hi;
            if (cp >= 0xd800 && cp < 0xdc00 && end - p >= 6 && p[0] == '\\' && p[1] == 'u') {
                int lo = hex4(p + 2);
                if (lo >= 0xdc00 && lo < 0xe000) {
                    cp = 0x10000 + ((cp - 0xd800) << 10) + ((unsigned)lo - 0xdc00);
                    p += 6;
                }
            }
            if (cp >= 0xd800 && cp < 0xe000) cp = 0xfffd;
            break;
        }
        default: cp = (unsigned char)p[-1]; break;   /* \" \\ \/ */
        }
        size_t n = put_utf8(out, o, cap, cp);
        if (!n) break;
        o += n;
    }
    out[o] = 0;
    return (int)o;
}

int json_bool(const char *js, const json_tok *t, int i) {
    return i >= 0 && t[i].type == JSON_PRIMITIVE && js[t[i].start] == 't';
}

long long json_int(const char *js, const json_tok *t, int i, long long fallback) {
    if (i < 0 || t[i].type != JSON_PRIMITIVE) return fallback;
    char c = js[t[i].start];
    if (c != '-' && (c < '0' || c > '9')) return fallback;
    char buf[32];
    size_t n = (size_t)(t[i].end - t[i].start);
    if (n >= sizeof buf) return fallback;
    memcpy(buf, js + t[i].start, n);
    buf[n] = 0;
    return strtoll(buf, NULL, 10);
}
