/*
 * Host test, Apps 19: an App's request over Tor (net/sg_app_http.c), on real
 * threads against a transport that does what it is told.
 *
 *  - a request arrives as it was given, its answer comes back; the next one
 *    gets a stream of its own, and every App and every server an isolation
 *    identity of its own;
 *  - in direct mode and with bad arguments nothing is opened;
 *  - a stop at any moment (a slow open, in the middle of the body, while the
 *    answer is awaited) gives the caller its task back within 50 ms, and
 *    afterwards its memory is never touched again: it is overwritten and
 *    freed at once. The address and thread sanitizers watch that;
 *  - with both tasks held up by slow opens the third request is refused, and
 *    later they are free again; sg_app_http_end() ends all of it;
 *  - the name of an onion service and its key.
 *
 * SPDX-License-Identifier: AGPL-3.0
 */
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "sg_app_http.h"
#include "sg_app_http_int.h"
#include "sg_transport.h"

static int g_fail;
#define CHECK(cond, name) do { \
    if (cond) printf("ok   %s\n", name); \
    else { printf("FAIL %s\n", name); g_fail++; } \
} while (0)

/* ---- FreeRTOS on threads ---- */

int64_t esp_timer_get_time(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}
static void sleep_ms(int ms)
{
    struct timespec t = { ms / 1000, ms % 1000 * 1000000L };
    nanosleep(&t, NULL);
}
struct sem { pthread_mutex_t m; pthread_cond_t c; bool up; };
SemaphoreHandle_t xSemaphoreCreateBinary(void)
{
    SemaphoreHandle_t s = calloc(1, sizeof(*s));
    pthread_mutex_init(&s->m, NULL);
    pthread_cond_init(&s->c, NULL);
    return s;
}
BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t ms)
{
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    int64_t ns = t.tv_nsec + (int64_t)(ms % 1000) * 1000000;
    t.tv_sec += (time_t)(ms / 1000 + (unsigned)(ns / 1000000000));
    t.tv_nsec = (long)(ns % 1000000000);
    pthread_mutex_lock(&s->m);
    int rc = 0;
    while (!s->up && rc == 0) rc = ms == portMAX_DELAY ? pthread_cond_wait(&s->c, &s->m) : pthread_cond_timedwait(&s->c, &s->m, &t);
    bool got = s->up;
    s->up = false;
    pthread_mutex_unlock(&s->m);
    return got;
}
void xSemaphoreGive(SemaphoreHandle_t s)
{
    pthread_mutex_lock(&s->m);
    s->up = true;
    pthread_cond_signal(&s->c);
    pthread_mutex_unlock(&s->m);
}
void vSemaphoreDelete(SemaphoreHandle_t s)
{
    pthread_mutex_lock(&s->m);
    pthread_mutex_unlock(&s->m);
    free(s);
}
struct task { pthread_t t; void (*fn)(void *); void *arg; };
static void *task_run(void *a) { struct task *t = a; t->fn(t->arg); return NULL; }
BaseType_t xTaskCreatePinnedToCoreWithCaps(void (*fn)(void *), const char *name, unsigned stack, void *arg, unsigned prio,
                                           TaskHandle_t *out, int core, unsigned caps)
{
    (void)name, (void)stack, (void)prio, (void)core, (void)caps;
    struct task *t = calloc(1, sizeof(*t));
    t->fn = fn, t->arg = arg;
    *out = t;
    return pthread_create(&t->t, NULL, task_run, t) == 0;
}
void vTaskDeleteWithCaps(TaskHandle_t t) { pthread_join(t->t, NULL); free(t); }
void vTaskSuspend(TaskHandle_t t) { (void)t; pthread_exit(NULL); }
void vTaskDelay(TickType_t ms) { sleep_ms((int)ms); }

/* ---- SHA3-256 and SHA-256's place (the core's own are tested elsewhere) ---- */

static uint64_t rol(uint64_t v, int n) { return n ? v << n | v >> (64 - n) : v; }
int crypto_hash_sha3256(unsigned char *out, const unsigned char *in, unsigned long long len)
{
    uint64_t s[25] = { 0 }, c[5];
    uint8_t block[136] = { 0 };
    memcpy(block, in, (size_t)len);             /* one block is enough here */
    block[len] ^= 6, block[135] ^= 0x80;
    for (int i = 0; i < 136; i++) s[i / 8] ^= (uint64_t)block[i] << (8 * (i % 8));
    unsigned lfsr = 1;
    for (int r = 0; r < 24; r++) {
        for (int x = 0; x < 5; x++) c[x] = s[x] ^ s[x + 5] ^ s[x + 10] ^ s[x + 15] ^ s[x + 20];
        for (int i = 0; i < 25; i++) s[i] ^= c[(i + 4) % 5] ^ rol(c[(i + 1) % 5], 1);
        uint64_t last = s[1];
        for (int t = 0, x = 1, y = 0; t < 24; t++) {
            int nx = y, ny = (2 * x + 3 * y) % 5;
            x = nx, y = ny;
            uint64_t k = s[x + 5 * y];
            s[x + 5 * y] = rol(last, (t + 1) * (t + 2) / 2 % 64);
            last = k;
        }
        for (int y = 0; y < 25; y += 5) {
            memcpy(c, s + y, sizeof(c));
            for (int x = 0; x < 5; x++) s[y + x] = c[x] ^ (~c[(x + 1) % 5] & c[(x + 2) % 5]);
        }
        for (int j = 0; j < 7; j++) {
            if (lfsr & 1) s[0] ^= 1ull << ((1 << j) - 1);
            lfsr = lfsr << 1 ^ (lfsr >> 7) * 0x171;
        }
    }
    for (int i = 0; i < 32; i++) out[i] = (uint8_t)(s[i / 8] >> (8 * (i % 8)));
    return 0;
}
/* not a hash, but every input gives another 32 bytes */
int sg_sha256(const uint8_t *in, size_t len, uint8_t out[32])
{
    uint64_t h[4] = { 1, 2, 3, 4 };
    for (size_t i = 0; i < len; i++) for (int k = 0; k < 4; k++) h[k] = (h[k] ^ in[i]) * (1099511628211ull + 2 * (unsigned)k);
    memcpy(out, h, 32);
    return 0;
}

/* ---- the transport ---- */

static sg_transport_mode_t g_mode = SG_TRANSPORT_TOR_STRICT;
sg_transport_mode_t simplego_core_transport_mode(void) { return g_mode; }

struct sg_stream { size_t in_n, out_at; char in[20000]; };
static struct {
    atomic_int opens, live, open_ms, answer_ms, step, fail_open, break_at;
    _Atomic(const char *) answer;
    char in[20000], host[80];           /* of the last stream that ended */
    size_t in_n;
    sg_stream_isolation_t iso[64];
    pthread_mutex_t m;
} N = { .m = PTHREAD_MUTEX_INITIALIZER };

static int n_open(const char *host, uint16_t port, const sg_stream_opts_t *o, sg_stream_t **out)
{
    (void)port;
    int at = atomic_fetch_add(&N.opens, 1);
    pthread_mutex_lock(&N.m);
    N.iso[at % 64] = o->isolation;
    snprintf(N.host, sizeof(N.host), "%s", host);
    pthread_mutex_unlock(&N.m);
    sleep_ms(N.open_ms);
    if (N.fail_open) return SG_STREAM_ERR_UNREACHABLE;
    atomic_fetch_add(&N.live, 1);
    *out = calloc(1, sizeof(**out));
    return SG_STREAM_OK;
}
static int n_write(sg_stream_t *s, const uint8_t *b, size_t n, uint32_t ms)
{
    (void)ms;
    static atomic_uint turn;
    if (atomic_fetch_add(&turn, 1) % 5 == 4) return SG_STREAM_TIMEOUT;      /* progress comes in steps */
    if (N.step && n > (size_t)N.step) n = (size_t)N.step;
    if (N.break_at && s->in_n >= (size_t)N.break_at) return SG_STREAM_ERR_IO;
    size_t k = n < sizeof(s->in) - s->in_n ? n : sizeof(s->in) - s->in_n;
    memcpy(s->in + s->in_n, b, k);
    s->in_n += k;
    return (int)n;
}
static int n_read(sg_stream_t *s, uint8_t *b, size_t n, uint32_t ms)
{
    int wait = N.answer_ms < (int)ms ? N.answer_ms : (int)ms;
    if (wait > 0) {
        sleep_ms(wait);
        atomic_fetch_sub(&N.answer_ms, wait);
        return SG_STREAM_TIMEOUT;
    }
    const char *a = N.answer;
    size_t left = strlen(a) - s->out_at;
    if (!left) return SG_STREAM_CLOSED;
    if (N.step && n > (size_t)N.step) n = (size_t)N.step;
    if (n > left) n = left;
    memcpy(b, a + s->out_at, n);
    s->out_at += n;
    return (int)n;
}
static void n_close(sg_stream_t *s)
{
    pthread_mutex_lock(&N.m);
    memcpy(N.in, s->in, s->in_n);
    N.in_n = s->in_n;
    pthread_mutex_unlock(&N.m);
    free(s);
    atomic_fetch_sub(&N.live, 1);
}
static const sg_transport_t k_net = { .open = n_open, .read = n_read, .write = n_write, .close = n_close };
const sg_transport_t *sg_core_net(void) { return &k_net; }

/* ---- the caller ---- */

typedef struct { uint8_t *data; atomic_bool stop; int64_t stop_at; int fail_at; } caller_t;
static int give(void *ctx, size_t off, uint8_t *buf, size_t n)
{
    caller_t *c = ctx;
    if (c->fail_at && (int)off >= c->fail_at) return -1;
    memcpy(buf, c->data + off, n);
    return 0;
}
static bool stop(void *ctx)
{
    caller_t *c = ctx;
    return atomic_load(&c->stop) || (c->stop_at && esp_timer_get_time() >= c->stop_at);
}

static uint8_t g_key[32] = { 7 };
#define OK_HEAD "HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\n"

/* One request of len bytes, everything of the caller's on the heap and gone
 * right after it. late: how long after the stop it came back, in ms. */
static int once(const char *app, size_t len, int stop_ms, int fail_at, char got[65], int *late)
{
    caller_t *c = calloc(1, sizeof(*c));
    uint8_t *resp = malloc(64), *data = malloc(len ? len : 1);
    size_t *n = malloc(sizeof(*n));
    int *status = malloc(sizeof(*status));
    for (size_t i = 0; i < len; i++) data[i] = (uint8_t)('a' + i % 23);
    *c = (caller_t){ .data = data, .fail_at = fail_at, .stop_at = stop_ms >= 0 ? esp_timer_get_time() + stop_ms * 1000 : 0 };
    *status = 0;
    sg_app_http_req_t *r = calloc(1, sizeof(*r));
    *r = (sg_app_http_req_t){ .app_id = app, .onion = g_key, .port = 80, .method = "POST", .path = "/v1/x", .body = give, .ctx = c,
                              .len = len, .resp = resp, .resp_cap = 64, .resp_len = n, .status = status, .stop = stop, .stop_ctx = c };
    int rc = sg_app_http(r);
    if (late) *late = c->stop_at ? (int)((esp_timer_get_time() - c->stop_at) / 1000) : 0;
    if (got) memcpy(got, resp, *n), got[*n] = 0;
    if (rc == 0 && *status != 200) rc = 1000 + *status;
    memset(data, 0xDD, len), memset(resp, 0xDD, 64), memset(c, 0xDD, sizeof(*c));
    free(data), free(resp), free(n), free(status), free(c), free(r);
    return rc;
}

static void quiet(void) { while (N.live) sleep_ms(2); }

int main(void)
{
    char got[65];
    int late;
    N.answer = OK_HEAD "hello";

    /* ---- a request ---- */
    CHECK(once("a.app", 10000, -1, 0, got, NULL) == 0 && strcmp(got, "hello") == 0, "a request and its answer");
    quiet();
    const char *b = strstr(N.in, "\r\n\r\n");
    int same = b != NULL;
    for (int i = 0; b && i < 10000; i++) same &= b[4 + i] == (char)('a' + i % 23);
    CHECK(same && N.in_n == (size_t)(b + 4 - N.in) + 10000, "the body arrives whole and in order");
    CHECK(strncmp(N.in, "POST /v1/x HTTP/1.1\r\nHost: ", 27) == 0 && strncmp(N.in + 27, N.host, 62) == 0, "its head names the service");
    N.step = 7;
    CHECK(once("a.app", 3000, -1, 0, got, NULL) == 0 && strcmp(got, "hello") == 0, "the same in steps of 7 bytes");
    N.step = 0;
    CHECK(once("a.app", 0, -1, 0, got, NULL) == 0, "without a body");
    N.answer = "HTTP/1.1 503 Service Unavailable\r\nContent-Length: 0\r\n\r\n";
    CHECK(once("a.app", 5, -1, 0, NULL, NULL) == 1503, "another status is an answer");

    /* ---- isolation ---- */
    N.answer = OK_HEAD "hello";
    int at = N.opens;
    once("a.app", 1, -1, 0, NULL, NULL), once("a.app", 1, -1, 0, NULL, NULL), once("b.app", 1, -1, 0, NULL, NULL);
    g_key[5] = 9;
    once("a.app", 1, -1, 0, NULL, NULL);
    CHECK(sg_stream_isolation_equal(&N.iso[at], &N.iso[at + 1]), "isolation: one App and one server, one identity");
    CHECK(!sg_stream_isolation_equal(&N.iso[at], &N.iso[at + 2]) && !sg_stream_isolation_equal(&N.iso[at], &N.iso[at + 3]),
          "isolation: another App and another server have others");

    /* ---- nothing opened ---- */
    at = N.opens;
    g_mode = SG_TRANSPORT_DIRECT;
    CHECK(once("a.app", 5, -1, 0, NULL, NULL) == SG_APP_HTTP_E_DIRECT && N.opens == at, "direct mode: nothing is opened");
    g_mode = SG_TRANSPORT_TOR_STRICT;
    size_t n;
    int st;
    sg_app_http_req_t r = { .app_id = "a", .onion = g_key, .port = 80, .method = "TRACE", .path = "/", .resp_len = &n, .status = &st };
    CHECK(sg_app_http(&r) == SG_APP_HTTP_E_ARG && N.opens == at, "a method it does not know: nothing is opened");
    r.method = "GET", r.path = "/a\r\nb";
    CHECK(sg_app_http(&r) == SG_APP_HTTP_E_ARG && N.opens == at, "a path with a line in it: nothing is opened");
    r.path = "/", r.onion = NULL;
    CHECK(sg_app_http(&r) == SG_APP_HTTP_E_ARG, "no service");
    CHECK(once("a.app", 5, 0, 0, NULL, NULL) == SG_APP_HTTP_E_STOPPED && N.opens == at, "stopped before it began: nothing is opened");

    /* ---- no answer ---- */
    N.fail_open = 1;
    CHECK(once("a.app", 5, -1, 0, NULL, NULL) == SG_APP_HTTP_E_NO_ANSWER, "not reached");
    N.fail_open = 0;
    N.break_at = 5000;
    CHECK(once("a.app", 12000, -1, 0, NULL, NULL) == SG_APP_HTTP_E_NO_ANSWER, "broken off in the body");
    N.break_at = 0;
    N.answer = OK_HEAD "hel";
    CHECK(once("a.app", 5, -1, 0, NULL, NULL) == SG_APP_HTTP_E_NO_ANSWER, "an answer cut off");
    N.answer = "HTTP/1.1 200 OK\r\nContent-Length: 65\r\n\r\n";
    CHECK(once("a.app", 5, -1, 0, NULL, NULL) == SG_APP_HTTP_E_TOO_LARGE, "an answer over the room");
    N.answer = OK_HEAD "hello";
    CHECK(once("a.app", 12000, -1, 5000, NULL, NULL) == SG_APP_HTTP_E_STOPPED, "the body cannot be read any more");

    /* ---- stops ---- */
    N.open_ms = 300;
    int rc = once("a.app", 5, 30, 0, NULL, &late);
    CHECK(rc == SG_APP_HTTP_E_STOPPED && late < 50, "stopped while it opens: back within 50 ms");
    rc = once("a.app", 5, 30, 0, NULL, &late);
    CHECK(rc == SG_APP_HTTP_E_STOPPED && late < 50, "and once more: the other task takes it");
    CHECK(once("a.app", 5, -1, 0, NULL, NULL) == SG_APP_HTTP_E_BUSY, "both held up: refused, not waited for");
    N.open_ms = 0;
    sleep_ms(700);
    CHECK(once("a.app", 5, -1, 0, got, NULL) == 0 && strcmp(got, "hello") == 0, "free again when they have ended");
    N.answer_ms = 100000;
    rc = once("a.app", 5, 60, 0, NULL, &late);
    CHECK(rc == SG_APP_HTTP_E_STOPPED && late < 50, "stopped while the answer is awaited: back within 50 ms");
    quiet();
    N.answer_ms = 0;
    int slow = 0, bad = 0, whole = 0;
    for (int i = 0; i < 400; i++) {
        N.step = 300;
        N.answer_ms = 6;
        rc = once("a.app", 15000, i % 12, 0, got, &late);
        slow += rc == SG_APP_HTTP_E_STOPPED && late >= 50;
        bad += rc != 0 && rc != SG_APP_HTTP_E_STOPPED && rc != SG_APP_HTTP_E_BUSY;
        whole += rc == 0;
    }
    printf("     400 stops at any moment: %d were too late for it\n", whole);
    CHECK(!slow && !bad, "400 stops at any moment: each within 50 ms");
    quiet();

    /* ---- the end ---- */
    N.step = 0;
    N.answer_ms = 100000;
    once("a.app", 5, 20, 0, NULL, NULL);
    CHECK(sg_app_http_end(3000) && !N.live, "the core resets: the tasks end, no stream is left");
    N.answer_ms = 0;
    CHECK(once("a.app", 5, -1, 0, got, NULL) == 0, "and a request after it has new ones");
    CHECK(sg_app_http_end(3000), "ended again");

    /* ---- onion names ---- */
    static const char *const real[] = { "duckduckgogg42xjoc72x3sjasowoarfbgcmvfimaftt6twagswzczad.onion",
                                        "2gzyxa5ihm7nsggfxnu52rck2vv4rvmdlkiu3zzui5du4xyclen53wid.onion" };
    for (int i = 0; i < 2; i++) {
        uint8_t k[32];
        char back[SG_ONION_NAME_MAX];
        bool ok = sg_onion_key(real[i], k);
        if (ok) sg_onion_name(k, back);
        CHECK(ok && strcmp(back, real[i]) == 0, "onion: a real name gives its key, the key its name");
        char x[64];
        snprintf(x, sizeof(x), "%s", real[i]);
        x[20] = x[20] == 'a' ? 'b' : 'a';
        CHECK(!sg_onion_key(x, k), "onion: one wrong character is seen");
    }
    uint8_t k[32];
    CHECK(!sg_onion_key("example.com", k) && !sg_onion_key("127.0.0.1", k) && !sg_onion_key(NULL, k) &&
          !sg_onion_key("expyuzz4wqqyqhjn.onion", k), "onion: a DNS name, an address, an old name are none");

    printf("%s (%d failed)\n", g_fail ? "FAIL" : "PASS", g_fail);
    return g_fail ? 1 : 0;
}
