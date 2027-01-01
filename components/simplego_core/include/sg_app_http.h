/**
 * SimpleGo - sg_app_http.h
 * Apps 19: one HTTP/1.1 request of an App to an onion service, over Tor.
 *
 * One connection for one request, sent once: nothing here repeats one. Only
 * onion services, named by their key, and only while the device is in Tor
 * mode: in direct mode nothing is opened. There is no TLS, because the onion
 * address is the server's key and Tor encrypts to it.
 *
 * Who owns what. A stream may need half a second to end, and an open that
 * has begun cannot be ended alone (cancel_opens() ends everybody's, the
 * messenger's too). So the stream belongs to a task of the core with buffers
 * of its own. The caller hands the request over piece by piece and waits.
 * When it is told to stop it returns at once, and from then on nothing
 * touches its memory: the task ends the stream by itself and wipes what it
 * had. Two such tasks exist at most, so a request whose caller left does not
 * hold up the next one.
 *
 * Isolation: an App's streams have an identity of their own, made from the
 * App ID and the server's key. It is no relay's and no contact's, so they
 * never share a circuit with the messenger or with another App.
 *
 * Nothing of a request is logged, no address and no path.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_APP_HTTP_H
#define SG_APP_HTTP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SG_APP_HTTP_TIME_MAX_MS  300000u    /* the longest a request takes */
#define SG_APP_HTTP_RESP_MAX     65536u     /* the longest answer */
#define SG_APP_HTTP_PIECE        4096u      /* the most body() is asked for at once */
#define SG_APP_HTTP_STOP_MS      20u        /* how often the caller's stop() is asked */

typedef enum {
    SG_APP_HTTP_OK = 0,             /* an answer: *status, resp, *resp_len */
    SG_APP_HTTP_E_ARG = -1,
    SG_APP_HTTP_E_DIRECT = -2,      /* not in Tor mode: nothing was opened */
    SG_APP_HTTP_E_NO_ANSWER = -3,   /* not reached, broken off, or not an answer this takes */
    SG_APP_HTTP_E_STOPPED = -4,     /* stop() said so, or body() failed */
    SG_APP_HTTP_E_BUSY = -5,        /* both tasks still end earlier requests */
    SG_APP_HTTP_E_TOO_LARGE = -6,   /* the answer is longer than resp_cap */
    SG_APP_HTTP_E_NO_MEMORY = -7,
} sg_app_http_err_t;

typedef struct {
    const char *app_id;
    const uint8_t *onion;           /* the service's key, 32 bytes */
    uint16_t port;
    const char *method, *path;      /* GET, POST, PUT, DELETE; "/..." */
    /* the body in order, at most SG_APP_HTTP_PIECE at once; not 0: stop */
    int (*body)(void *ctx, size_t off, uint8_t *buf, size_t n);
    void *ctx;
    size_t len;
    uint8_t *resp;
    size_t resp_cap;                /* at most SG_APP_HTTP_RESP_MAX */
    size_t *resp_len;
    int *status;
    bool (*stop)(void *ctx);        /* asked every SG_APP_HTTP_STOP_MS; NULL: never */
    void *stop_ctx;
    uint32_t timeout_ms;            /* 0 or more than the longest: the longest */
} sg_app_http_req_t;

/** Runs on the caller's task, which waits. Not on the UI's. After it has
 *  returned, for whatever reason, nothing of r is used any more. */
int sg_app_http(const sg_app_http_req_t *r);

/** "xxxx.onion" of a service's key (63 bytes with the zero) */
#define SG_ONION_NAME_MAX 63
void sg_onion_name(const uint8_t key[32], char out[SG_ONION_NAME_MAX]);
/** The key in an onion name (version 3, its check is right); false: none */
bool sg_onion_key(const char *name, uint8_t key[32]);

/** A short English name of a result, for logs and tests */
const char *sg_app_http_err_name(int rc);

#ifdef __cplusplus
}
#endif

#endif /* SG_APP_HTTP_H */
