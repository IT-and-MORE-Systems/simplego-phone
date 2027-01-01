/*
 * Host test, Apps 19: HTTP/1.1 for an App (util/sg_http1.c).
 *
 *  - the request's head, and what is not written into one;
 *  - answers as they come, in one piece and byte by byte, give the same;
 *  - every answer cut at every byte is not an answer;
 *  - broken, oversized and doubled ones are refused;
 *  - random damage and random bytes: no crash, no write past the room, and
 *    what is called whole is the length it says. Built with the address and
 *    undefined-behaviour sanitizers where the compiler has them (build.sh).
 *
 * SPDX-License-Identifier: AGPL-3.0
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sg_http1.h"

static int g_fail;
#define CHECK(cond, name) do { \
    if (cond) printf("ok   %s\n", name); \
    else { printf("FAIL %s\n", name); g_fail++; } \
} while (0)

#define ROOM 64
static uint8_t *g_body;         /* exactly ROOM bytes, so that a byte more is seen */
static sg_http1_t g_h;

static sg_http1_res_t all(const char *a, size_t n)
{
    memset(g_body, 0xEE, ROOM);
    sg_http1_begin(&g_h, g_body, ROOM);
    return sg_http1_feed(&g_h, (const uint8_t *)a, n);
}

static sg_http1_res_t bytes(const char *a, size_t n)
{
    sg_http1_res_t r = SG_HTTP1_MORE;
    memset(g_body, 0xEE, ROOM);
    sg_http1_begin(&g_h, g_body, ROOM);
    for (size_t i = 0; i < n; i++) r = sg_http1_feed(&g_h, (const uint8_t *)a + i, 1);
    return r;
}

/* both ways, the same */
static sg_http1_res_t both(const char *a)
{
    sg_http1_res_t x = all(a, strlen(a));
    sg_http1_t h = g_h;
    sg_http1_res_t y = bytes(a, strlen(a));
    if (x != y || (x == SG_HTTP1_DONE && (h.status != g_h.status || h.len != g_h.len))) {
        printf("FAIL in one piece %d, byte by byte %d: %.40s\n", x, y, a);
        g_fail++;
    }
    return x;
}

static unsigned s_x = 12345;
static unsigned rnd(void) { return s_x = s_x * 1103515245u + 12345u, s_x >> 8; }

int main(void)
{
    char req[SG_HTTP1_REQ_MAX];
    static const char host[] = "abcdefghijklmnopqrstuvwxyz234567abcdefghijklmnopqrstuvwx.onion";
    g_body = malloc(ROOM);

    /* ---- the request ---- */
    int n = sg_http1_request(req, "POST", host, "/v1/pair", 168);
    CHECK(n == (int)strlen(req) &&
          strcmp(req, "POST /v1/pair HTTP/1.1\r\nHost: abcdefghijklmnopqrstuvwxyz234567abcdefghijklmnopqrstuvwx.onion\r\n"
                      "Connection: close\r\nContent-Type: application/octet-stream\r\nContent-Length: 168\r\n\r\n") == 0,
          "request: a POST, nothing in it that names the device");
    CHECK(sg_http1_request(req, "GET", host, "/v1/upload/00", 0) > 0 && !strstr(req, "Content-"), "request: a GET without a body");
    CHECK(sg_http1_request(req, "POST", host, "/v1/x", 0) > 0 && strstr(req, "Content-Length: 0\r\n"), "request: an empty POST says so");
    CHECK(sg_http1_request(req, "PUT", host, "/p", 1048592) > 0 && strstr(req, "Content-Length: 1048592\r\n"), "request: a part of an upload");
    CHECK(sg_http1_request(req, "PATCH", host, "/p", 0) < 0 && !req[0], "request: another method refused");
    CHECK(sg_http1_request(req, "GET", host, "p", 0) < 0 && sg_http1_request(req, "GET", host, "/a b", 0) < 0 &&
          sg_http1_request(req, "GET", host, "/a\r\nX: y", 0) < 0 && sg_http1_request(req, "GET", host, "/\xC3\xA4", 0) < 0,
          "request: no path that could add a line");
    CHECK(sg_http1_request(req, "GET", "a.onion\r\nX: y", "/", 0) < 0 && sg_http1_request(req, "GET", "", "/", 0) < 0 &&
          sg_http1_request(req, "GET", "A.onion", "/", 0) < 0, "request: no host that could add a line");
    {
        char p[SG_HTTP1_PATH_MAX + 2];
        memset(p, 'a', sizeof(p));
        p[0] = '/'; p[SG_HTTP1_PATH_MAX] = 0;
        CHECK(sg_http1_request(req, "PUT", host, p, 4294967295u) > 0, "request: the longest path fits");
        p[SG_HTTP1_PATH_MAX] = 'a'; p[SG_HTTP1_PATH_MAX + 1] = 0;
        CHECK(sg_http1_request(req, "PUT", host, p, 0) < 0, "request: one more character refused");
    }

    /* ---- answers ---- */
    static const char good[] = "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\nDate: Fri, 01 Jan 2027 10:00:00 GMT\r\n"
                               "Content-Length: 5\r\nConnection: close\r\n\r\nhello";
    CHECK(both(good) == SG_HTTP1_DONE && g_h.status == 200 && g_h.len == 5 && memcmp(g_body, "hello\xEE", 6) == 0, "answer: 200 with a body");
    CHECK(both("HTTP/1.1 503 Service Unavailable\r\nContent-Length: 0\r\n\r\n") == SG_HTTP1_DONE && g_h.status == 503 && g_h.len == 0,
          "answer: 503 without one");
    CHECK(both("HTTP/1.1 200 \r\ncontent-LENGTH:\t 3 \r\n\r\nabc") == SG_HTTP1_DONE && g_h.len == 3, "answer: any case, spaces around the value");
    CHECK(both("HTTP/1.1 200\r\nContent-Length: 1\r\n\r\na") == SG_HTTP1_DONE, "answer: no words behind the number");
    CHECK(both("HTTP/1.1 204 No Content\r\n\r\n") == SG_HTTP1_DONE && g_h.len == 0, "answer: 204 needs no length");
    CHECK(both("HTTP/1.1 302 Found\r\nLocation: http://example.com/\r\nContent-Length: 2\r\n\r\nno") == SG_HTTP1_DONE && g_h.status == 302,
          "answer: a redirect is an answer, nothing follows it");
    int cut = 0;
    for (size_t k = 0; k < sizeof(good) - 1; k++) cut += all(good, k) == SG_HTTP1_MORE && bytes(good, k) == SG_HTTP1_MORE;
    CHECK(cut == (int)sizeof(good) - 1, "answer: cut at every byte, it is never whole");

    /* ---- refused ---- */
    static const struct { const char *why, *a; sg_http1_res_t r; } bad[] = {
        { "no length", "HTTP/1.1 200 OK\r\n\r\nabc", SG_HTTP1_BAD },
        { "chunked", "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nabc\r\n0\r\n\r\n", SG_HTTP1_BAD },
        { "chunked beside a length", "HTTP/1.1 200 OK\r\nContent-Length: 3\r\nTRANSFER-encoding: chunked\r\n\r\nabc", SG_HTTP1_BAD },
        { "a content coding", "HTTP/1.1 200 OK\r\nContent-Encoding: gzip\r\nContent-Length: 3\r\n\r\nabc", SG_HTTP1_BAD },
        { "two lengths", "HTTP/1.1 200 OK\r\nContent-Length: 3\r\nContent-Length: 3\r\n\r\nabc", SG_HTTP1_BAD },
        { "a length list", "HTTP/1.1 200 OK\r\nContent-Length: 3, 3\r\n\r\nabc", SG_HTTP1_BAD },
        { "a negative length", "HTTP/1.1 200 OK\r\nContent-Length: -3\r\n\r\nabc", SG_HTTP1_BAD },
        { "a length with a sign", "HTTP/1.1 200 OK\r\nContent-Length: +3\r\n\r\nabc", SG_HTTP1_BAD },
        { "an empty length", "HTTP/1.1 200 OK\r\nContent-Length: \r\n\r\n", SG_HTTP1_BAD },
        { "a length over 32 bits", "HTTP/1.1 200 OK\r\nContent-Length: 4294967299\r\n\r\nabc", SG_HTTP1_BAD },
        { "a length over 64 bits", "HTTP/1.1 200 OK\r\nContent-Length: 18446744073709551619\r\n\r\nabc", SG_HTTP1_BAD },
        { "a body over the room", "HTTP/1.1 200 OK\r\nContent-Length: 65\r\n\r\n", SG_HTTP1_TOO_LARGE },
        { "the largest length", "HTTP/1.1 200 OK\r\nContent-Length: 4294967280\r\n\r\n", SG_HTTP1_TOO_LARGE },
        { "bytes behind the body", "HTTP/1.1 200 OK\r\nContent-Length: 3\r\n\r\nabcd", SG_HTTP1_BAD },
        { "bytes behind no body", "HTTP/1.1 204 No Content\r\n\r\nx", SG_HTTP1_BAD },
        { "a folded line", "HTTP/1.1 200 OK\r\nX: a\r\n b\r\nContent-Length: 0\r\n\r\n", SG_HTTP1_BAD },
        { "a space before the colon", "HTTP/1.1 200 OK\r\nContent-Length : 0\r\n\r\n", SG_HTTP1_BAD },
        { "a line without a colon", "HTTP/1.1 200 OK\r\nContent-Length\r\n\r\n", SG_HTTP1_BAD },
        { "a line without a name", "HTTP/1.1 200 OK\r\n: 3\r\n\r\n", SG_HTTP1_BAD },
        { "only LF", "HTTP/1.1 200 OK\nContent-Length: 0\n\n", SG_HTTP1_BAD },
        { "a CR alone", "HTTP/1.1 200 OK\rContent-Length: 0\r\n\r\n", SG_HTTP1_BAD },
        { "a control character", "HTTP/1.1 200 OK\r\nX: \x01\r\nContent-Length: 0\r\n\r\n", SG_HTTP1_BAD },
        { "HTTP/1.0", "HTTP/1.0 200 OK\r\nContent-Length: 0\r\n\r\n", SG_HTTP1_BAD },
        { "HTTP/2", "HTTP/2 200\r\nContent-Length: 0\r\n\r\n", SG_HTTP1_BAD },
        { "an answer before the answer", "HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n", SG_HTTP1_BAD },
        { "a number of two digits", "HTTP/1.1 20 OK\r\nContent-Length: 0\r\n\r\n", SG_HTTP1_BAD },
        { "a number of four digits", "HTTP/1.1 2000 OK\r\nContent-Length: 0\r\n\r\n", SG_HTTP1_BAD },
        { "a number over 599", "HTTP/1.1 600 OK\r\nContent-Length: 0\r\n\r\n", SG_HTTP1_BAD },
        { "an empty first line", "\r\nHTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n", SG_HTTP1_BAD },
        { "another protocol", "SSH-2.0-OpenSSH_9.9\r\n", SG_HTTP1_BAD },
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        char name[96];
        snprintf(name, sizeof(name), "refused: %s", bad[i].why);
        CHECK(both(bad[i].a) == bad[i].r, name);
    }
    CHECK(sg_http1_feed(&g_h, (const uint8_t *)good, sizeof(good) - 1) == SG_HTTP1_BAD, "refused: and it stays refused");

    /* ---- the limits ---- */
    char *big = malloc(20000);
    for (int over = 0; over < 2; over++) {
        size_t o = (size_t)sprintf(big, "HTTP/1.1 200 OK\r\nX: ");
        memset(big + o, 'a', (size_t)(SG_HTTP1_LINE_MAX - 3 + over));
        o += (size_t)(SG_HTTP1_LINE_MAX - 3 + over);
        sprintf(big + o, "\r\nContent-Length: 0\r\n\r\n");
        CHECK(both(big) == (over ? SG_HTTP1_BAD : SG_HTTP1_DONE), over ? "limit: one byte more refused" : "limit: the longest line");
    }
    for (int over = 0; over < 2; over++) {
        size_t o = (size_t)sprintf(big, "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n");
        for (int i = 1; i < SG_HTTP1_FIELDS_MAX + over; i++) o += (size_t)sprintf(big + o, "X: %d\r\n", i);
        sprintf(big + o, "\r\n");
        CHECK(both(big) == (over ? SG_HTTP1_BAD : SG_HTTP1_DONE), over ? "limit: one field more refused" : "limit: the most fields");
    }
    for (int over = 0; over < 2; over++) {
        size_t o = (size_t)sprintf(big, "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n"), want = (size_t)(SG_HTTP1_HEAD_MAX - 2 + over);
        while (o < want) {
            size_t k = want - o > 400 + 10 ? 400 : want - o;
            o += (size_t)sprintf(big + o, "X: ");
            memset(big + o, 'b', k - 5);
            o += k - 5;
            o += (size_t)sprintf(big + o, "\r\n");
        }
        sprintf(big + o, "\r\n");
        CHECK(both(big) == (over ? SG_HTTP1_BAD : SG_HTTP1_DONE), over ? "limit: one byte of the head more refused" : "limit: the longest head");
    }

    /* ---- damage and noise ---- */
    int whole = 0, wrong = 0;
    for (int i = 0; i < 400000; i++) {
        size_t k = sizeof(good) - 1;
        memcpy(big, good, k);
        for (unsigned f = 1 + rnd() % 3; f && k > 1; f--) {
            size_t at = rnd() % k;
            switch (rnd() % 4) {
            case 0: big[at] = (char)rnd(); break;
            case 1: memmove(big + at, big + at + 1, k - at - 1); k--; break;
            case 2: memmove(big + at + 1, big + at, k - at); big[at] = "\r\n:0 9\t"[rnd() % 7]; k++; break;
            default: k = at + 1; break;
            }
        }
        memset(g_body, 0xEE, ROOM);
        sg_http1_begin(&g_h, g_body, ROOM);
        sg_http1_res_t r = SG_HTTP1_MORE;
        for (size_t o = 0; o < k;) {
            size_t step = 1 + rnd() % 40;
            if (step > k - o) step = k - o;
            r = sg_http1_feed(&g_h, (const uint8_t *)big + o, step);
            o += step;
        }
        if (r == SG_HTTP1_DONE) whole++, wrong += g_h.len > ROOM || g_h.got != g_h.len || g_h.status < 200;
    }
    for (int i = 0; i < 200000; i++) {
        size_t k = rnd() % 300;
        for (size_t o = 0; o < k; o++) big[o] = (char)rnd();
        if (rnd() & 1) memcpy(big, "HTTP/1.1 200 OK\r\n", 17), k = k < 17 ? 17 : k;
        wrong += all(big, k) == SG_HTTP1_DONE;
    }
    printf("     %d damaged answers still whole\n", whole);
    CHECK(wrong == 0, "damage and noise: nothing whole that is not");

    free(big);
    free(g_body);
    printf("%s (%d failed)\n", g_fail ? "FAIL" : "PASS", g_fail);
    return g_fail ? 1 : 0;
}
