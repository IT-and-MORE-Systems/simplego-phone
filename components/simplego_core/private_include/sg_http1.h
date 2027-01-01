/**
 * SimpleGo - sg_http1.h
 * Apps 19: one HTTP/1.1 request and its answer, as bytes. Portable C without
 * memory of its own and without a network: sg_app_http.c gives it the bytes
 * of a stream, the host test (tests/host/test_http1.c) whatever it likes.
 *
 * It takes little, on purpose. The answer needs a Content-Length (but for
 * 204 and 304); a transfer coding, a folded line, a line that does not end
 * with CR LF, two lengths, an answer before the answer (1xx) and anything
 * behind the body are refused. A redirect is an answer like any other:
 * nothing follows it.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_HTTP1_H
#define SG_HTTP1_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SG_HTTP1_LINE_MAX   512     /* one line of the head, without CR LF */
#define SG_HTTP1_HEAD_MAX   4096    /* the whole head */
#define SG_HTTP1_FIELDS_MAX 32
#define SG_HTTP1_PATH_MAX   256
#define SG_HTTP1_REQ_MAX    640     /* a request's head, with its zero */

typedef enum {
    SG_HTTP1_MORE = 0,
    SG_HTTP1_DONE = 1,          /* the whole answer is there */
    SG_HTTP1_BAD = -1,          /* not an answer this takes */
    SG_HTTP1_TOO_LARGE = -2,    /* its body is longer than the room for it */
} sg_http1_res_t;

typedef struct {
    uint8_t state;
    bool cr;                    /* the last byte of the head was a CR */
    bool has_len;
    int status;
    uint16_t line_n, fields;
    uint32_t head_n;
    uint32_t len;               /* Content-Length */
    uint32_t got;               /* of the body */
    uint8_t *body;
    size_t cap;
    sg_http1_res_t res;         /* final once it is not MORE */
    char line[SG_HTTP1_LINE_MAX + 1];
} sg_http1_t;

/** The head of a request with its empty line into out (SG_HTTP1_REQ_MAX).
 *  Its length, or -1: a method other than GET, POST, PUT, DELETE, a path that
 *  does not begin with '/' or has anything but printable ASCII, or a host
 *  with another character than a name has. */
int sg_http1_request(char out[SG_HTTP1_REQ_MAX], const char *method, const char *host, const char *path, size_t len);

/** An answer is to come; its body goes to body (cap bytes) */
void sg_http1_begin(sg_http1_t *h, uint8_t *body, size_t cap);

/** The next n bytes of it. After anything but MORE every call gives the same. */
sg_http1_res_t sg_http1_feed(sg_http1_t *h, const uint8_t *data, size_t n);

/** What was read of the head is wiped */
void sg_http1_wipe(sg_http1_t *h);

#endif /* SG_HTTP1_H */
