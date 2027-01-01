/**
 * SimpleGo - sg_http1.c
 * Apps 19: one HTTP/1.1 request and its answer (see sg_http1.h). No logging
 * here: a path, a header or a body is never written to the log.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "sg_http1.h"

#include <stdio.h>
#include <string.h>

enum { S_STATUS = 0, S_FIELD, S_BODY };

int sg_http1_request(char out[SG_HTTP1_REQ_MAX], const char *method, const char *host, const char *path, size_t len)
{
    static const char *const methods[] = { "GET", "POST", "PUT", "DELETE" };
    bool ok = false;
    out[0] = '\0';
    if (!method || !host || !path || path[0] != '/') return -1;
    for (size_t i = 0; i < sizeof(methods) / sizeof(methods[0]); i++) ok |= strcmp(method, methods[i]) == 0;
    if (!ok || !host[0] || strlen(host) > 255 || strlen(path) > SG_HTTP1_PATH_MAX) return -1;
    for (const char *c = path; *c; c++) {
        if (*c <= 0x20 || *c >= 0x7F) return -1;
    }
    for (const char *c = host; *c; c++) {
        if (!((*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9') || *c == '.' || *c == '-')) return -1;
    }
    int n = len || strcmp(method, "GET") != 0
                ? snprintf(out, SG_HTTP1_REQ_MAX,
                           "%s %s HTTP/1.1\r\nHost: %s\r\nConnection: close\r\n"
                           "Content-Type: application/octet-stream\r\nContent-Length: %lu\r\n\r\n",
                           method, path, host, (unsigned long)len)
                : snprintf(out, SG_HTTP1_REQ_MAX, "%s %s HTTP/1.1\r\nHost: %s\r\nConnection: close\r\n\r\n", method, path, host);
    if (n > 0 && n < SG_HTTP1_REQ_MAX) return n;
    out[0] = '\0';
    return -1;
}

void sg_http1_begin(sg_http1_t *h, uint8_t *body, size_t cap)
{
    memset(h, 0, sizeof(*h));
    h->body = body;
    h->cap = body ? cap : 0;
}

void sg_http1_wipe(sg_http1_t *h)
{
    volatile char *p = h->line;
    for (size_t i = 0; i < sizeof(h->line); i++) p[i] = 0;
    h->line_n = 0;
}

static bool digit(char c) { return c >= '0' && c <= '9'; }

/* "HTTP/1.1 200 OK"; the words behind the number may be missing */
static bool status_line(sg_http1_t *h)
{
    const char *l = h->line;
    if (h->line_n < 12 || memcmp(l, "HTTP/1.1 ", 9) != 0) return false;
    if (!digit(l[9]) || !digit(l[10]) || !digit(l[11]) || (h->line_n > 12 && l[12] != ' ')) return false;
    h->status = (l[9] - '0') * 100 + (l[10] - '0') * 10 + (l[11] - '0');
    return h->status >= 200 && h->status <= 599;
}

static bool is_name(const char *l, size_t n, const char *lower)
{
    size_t k = strlen(lower);
    if (n != k) return false;
    for (size_t i = 0; i < n; i++) {
        char c = l[i] >= 'A' && l[i] <= 'Z' ? (char)(l[i] + 32) : l[i];
        if (c != lower[i]) return false;
    }
    return true;
}

/* the characters of a field's name (RFC 9110, token) */
static bool token(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || digit(c) || (c && strchr("!#$%&'*+-.^_`|~", c));
}

static bool field(sg_http1_t *h)
{
    const char *l = h->line;
    size_t n = h->line_n, name = 0;
    if (++h->fields > SG_HTTP1_FIELDS_MAX) return false;
    while (name < n && token(l[name])) name++;
    if (name == 0 || name == n || l[name] != ':') return false;
    size_t a = name + 1, b = n;
    while (a < b && (l[a] == ' ' || l[a] == '\t')) a++;
    while (b > a && (l[b - 1] == ' ' || l[b - 1] == '\t')) b--;
    if (is_name(l, name, "transfer-encoding") || is_name(l, name, "content-encoding")) return false;
    if (!is_name(l, name, "content-length")) return true;
    if (h->has_len || a == b) return false;
    uint32_t v = 0;
    for (; a < b; a++) {
        if (!digit(l[a]) || v > (UINT32_MAX - 9) / 10) return false;
        v = v * 10 + (uint32_t)(l[a] - '0');
    }
    h->has_len = true;
    h->len = v;
    return true;
}

/* the head is over: what follows */
static sg_http1_res_t head_end(sg_http1_t *h)
{
    h->state = S_BODY;
    if (h->status == 204 || h->status == 304) {
        h->len = 0;
        return SG_HTTP1_DONE;
    }
    if (!h->has_len) return SG_HTTP1_BAD;
    if (h->len > h->cap) return SG_HTTP1_TOO_LARGE;
    return h->len ? SG_HTTP1_MORE : SG_HTTP1_DONE;
}

static sg_http1_res_t head_byte(sg_http1_t *h, char c)
{
    if (++h->head_n > SG_HTTP1_HEAD_MAX) return SG_HTTP1_BAD;
    if (h->cr) {
        if (c != '\n') return SG_HTTP1_BAD;
        h->cr = false;
        h->line[h->line_n] = '\0';
        bool ok = true, last = h->state == S_FIELD && h->line_n == 0;
        if (h->state == S_STATUS) ok = status_line(h);
        else if (!last) ok = field(h);
        h->line_n = 0;
        h->state = S_FIELD;
        return !ok ? SG_HTTP1_BAD : last ? head_end(h) : SG_HTTP1_MORE;
    }
    if (c == '\r') {
        h->cr = true;
        return SG_HTTP1_MORE;
    }
    /* a lone LF and every other control character but the tab */
    if (((unsigned char)c < 0x20 && c != '\t') || c == 0x7F || h->line_n >= SG_HTTP1_LINE_MAX) return SG_HTTP1_BAD;
    h->line[h->line_n++] = c;
    return SG_HTTP1_MORE;
}

sg_http1_res_t sg_http1_feed(sg_http1_t *h, const uint8_t *data, size_t n)
{
    size_t i = 0;
    if (h->res == SG_HTTP1_BAD || h->res == SG_HTTP1_TOO_LARGE) return h->res;
    while (i < n && h->res == SG_HTTP1_MORE) {
        if (h->state != S_BODY) {
            h->res = head_byte(h, (char)data[i++]);
            continue;
        }
        size_t k = n - i < h->len - h->got ? n - i : h->len - h->got;
        memcpy(h->body + h->got, data + i, k);
        h->got += (uint32_t)k;
        i += k;
        if (h->got == h->len) h->res = SG_HTTP1_DONE;
    }
    if (h->res == SG_HTTP1_DONE && i < n) h->res = SG_HTTP1_BAD;       /* something behind it */
    return h->res;
}
