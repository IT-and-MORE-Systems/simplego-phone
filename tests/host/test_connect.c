/* Host test for a relay connection's way through smp_server_connect()
 * (components/simplego_core/net/smp_network.c, Phone 39), with a stand-in
 * transport, TLS and task. Built and run by tests/host/build.sh.
 *
 *   results   what a failed open means and when the next try comes; every try
 *             asks the one transport of the mode for the one host
 *   priority  raised for the handshake only, and back after it whatever happened
 * SPDX-License-Identifier: AGPL-3.0 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../components/simplego_core/net/smp_network.c"

static int s_ok, s_fail;
static void check(bool ok, const char *name)
{
    printf("  %-4s %s\n", ok ? "ok" : "FAIL", name);
    if (ok) s_ok++; else s_fail++;
}

/* ---- the task ---- */

static TickType_t s_tick;
static UBaseType_t s_base = 1, s_inherited;

TickType_t xTaskGetTickCount(void) { return s_tick; }
void vTaskDelay(TickType_t t) { s_tick += t; }
UBaseType_t uxTaskPriorityGet(TaskHandle_t t) { (void)t; return s_inherited > s_base ? s_inherited : s_base; }
void vTaskPrioritySet(TaskHandle_t t, UBaseType_t prio) { (void)t; s_base = prio; }
void vTaskGetInfo(TaskHandle_t t, TaskStatus_t *st, BaseType_t mark, eTaskState state)
{
    (void)mark;
    (void)state;
    st->uxCurrentPriority = uxTaskPriorityGet(t);
    st->uxBasePriority = s_base;
}

/* ---- the transport ---- */

static int s_open_rc, s_opens;
static char s_host[128];
static UBaseType_t s_open_prio;
static int s_stream;

static int t_open(const char *host, uint16_t port, const sg_stream_opts_t *opts, sg_stream_t **out)
{
    (void)port;
    (void)opts;
    s_opens++;
    snprintf(s_host, sizeof(s_host), "%s", host);
    s_open_prio = uxTaskPriorityGet(NULL);
    *out = s_open_rc == SG_STREAM_OK ? (sg_stream_t *)&s_stream : NULL;
    return s_open_rc;
}
static void t_close(sg_stream_t *s) { (void)s; }
static const sg_transport_t s_net = { .api_version = 1, .name = "test", .open = t_open, .close = t_close };

const sg_transport_t *sg_core_net(void) { return &s_net; }
void sg_core_isolation(sg_stream_isolation_t *iso, const uint8_t relay_id[SG_RELAY_ID_LEN],
                       sg_stream_purpose_t purpose, int slot)
{
    sg_stream_isolation_init(iso, relay_id, purpose, (int16_t)slot, 0);
}

/* ---- TLS: a relay's hello, or a failure at a chosen step ---- */

static int s_want;                  /* what the device asks for */
int sg_platform_handshake_priority(void) { return s_want; }
static bool s_stopping;             /* the core was asked to stop */
bool smp_tasks_stopping(void) { return s_stopping; }

typedef enum {
    F_NONE, F_TLS, F_LOCK, F_NO_HELLO, F_SHORT_HELLO, F_BAD_HELLO, F_SESSION, F_IDENTITY, F_VERSION, F_WRITE
} fail_t;
static fail_t s_failing;
static UBaseType_t s_tls_prio, s_read_prio, s_write_prio;
static int s_tls_closed;
static uint8_t s_hello[SMP_BLOCK_SIZE];
static size_t s_hello_at;
static const uint8_t CA[8] = { 0x30, 0x82, 0x00, 0x04, 1, 2, 3, 4 };

int sg_sha256(const uint8_t *in, size_t len, uint8_t out[32])
{
    memset(out, 0, 32);
    for (size_t i = 0; i < len; i++) out[i % 32] = (uint8_t)(out[i % 32] * 31 + in[i] + 1);
    return 0;
}

static void hello_make(void)
{
    memset(s_hello, '#', sizeof(s_hello));
    s_hello_at = 0;
    int n = SMP_HELLO_CERTS_START + 2 * (int)sizeof(CA);
    s_hello[0] = (uint8_t)(n >> 8);
    s_hello[1] = (uint8_t)n;
    uint8_t *h = s_hello + 2;
    h[0] = 0; h[1] = s_failing == F_VERSION ? 1 : 6;
    h[2] = 0; h[3] = s_failing == F_VERSION ? 2 : 19;
    h[4] = s_failing == F_BAD_HELLO ? 31 : 32;
    memset(h + 5, s_failing == F_SESSION ? 8 : 7, 32);
    memcpy(h + SMP_HELLO_CERTS_START, CA, sizeof(CA));
    memcpy(h + SMP_HELLO_CERTS_START + sizeof(CA), CA, sizeof(CA));
    if (s_failing == F_IDENTITY) h[SMP_HELLO_CERTS_START + sizeof(CA) + 7] ^= 1;
    if (s_failing == F_SHORT_HELLO) s_hello[0] = 0, s_hello[1] = 9;
}

int smp_tls_open(const sg_transport_t *tr, sg_stream_t *stream, const char *host,
                 const uint8_t key_hash[SMP_TLS_KEY_HASH_LEN], uint32_t io_timeout_ms,
                 smp_tls_t **out, smp_tls_reason_t *reason)
{
    (void)tr; (void)stream; (void)host; (void)key_hash; (void)io_timeout_ms;
    s_tls_prio = uxTaskPriorityGet(NULL);
    *reason = SMP_TLS_REASON_NONE;
    if (s_failing == F_TLS) return SMP_TLS_ERR_HANDSHAKE;
    hello_make();
    *out = (smp_tls_t *)&s_stream;
    return SMP_TLS_OK;
}
int smp_tls_read(smp_tls_t *t, uint8_t *buf, size_t len)
{
    (void)t;
    s_read_prio = uxTaskPriorityGet(NULL);
    if (s_failing == F_LOCK) return SMP_TLS_CLOSED;         /* a lock shut the stream down */
    if (s_failing == F_NO_HELLO) { s_tick += 1000; return SMP_TLS_WANT_IO; }
    if (len > 5000) len = 5000;
    memcpy(buf, s_hello + s_hello_at, len);
    s_hello_at += len;
    return (int)len;
}
int smp_tls_write(smp_tls_t *t, const uint8_t *buf, size_t len)
{
    (void)t; (void)buf;
    s_write_prio = uxTaskPriorityGet(NULL);
    return s_failing == F_WRITE ? SMP_TLS_ERR_IO : (int)len;
}
int smp_tls_binding(const smp_tls_t *t, uint8_t out[SMP_TLS_BINDING_LEN])
{
    (void)t;
    memset(out, 7, SMP_TLS_BINDING_LEN);
    return SMP_TLS_OK;
}
void smp_tls_set_smp_version(smp_tls_t *t, uint16_t version) { (void)t; (void)version; }
uint16_t smp_tls_smp_version(const smp_tls_t *t) { (void)t; return 19; }
void smp_tls_note_command(smp_tls_t *t) { (void)t; }
void smp_tls_close(smp_tls_t *t) { if (t) s_tls_closed++; }
const char *smp_tls_reason_str(smp_tls_reason_t r) { (void)r; return "-"; }

/* ---- */

static uint8_t s_key[32], s_block[SMP_BLOCK_SIZE];

static int connect_to(const char *host, const uint8_t key[32])
{
    smp_session_t s;
    int rc = smp_server_connect(host, 5223, key, SG_PURPOSE_MAIN, -1, s_block, &s);
    if (rc == SMP_CONN_OK) smp_server_disconnect(&s);
    return rc;
}

static void test_results(void)
{
    static const struct { int stream, conn; const char *what; uint32_t tor, direct; } T[] = {
        { SG_STREAM_ERR_RESOLVE, SMP_CONN_ERR_NAME, "the name does not exist", 60000, 5000 },
        { SG_STREAM_ERR_REFUSED, SMP_CONN_ERR_REFUSED, "refused", 5000, 5000 },
        { SG_STREAM_ERR_UNREACHABLE, SMP_CONN_ERR_UNREACHABLE, "no exit", 30000, 5000 },
        { SG_STREAM_ERR_IO, SMP_CONN_ERR_TCP, "a network failure", 5000, 5000 },
        { SG_STREAM_TIMEOUT, SMP_CONN_ERR_TIMEOUT, "our own time ran out", 5000, 5000 },
    };
    const smp_preset_t *known = smp_preset_get(0);
    uint8_t kh[32];
    smp_preset_key_hash(known, kh);
    smp_set_onion_allowed(true);
    for (size_t i = 0; i < sizeof(T) / sizeof(T[0]); i++) {
        char name[160];
        s_open_rc = T[i].stream;
        s_opens = 0;
        bool ok = connect_to("relay.example", s_key) == T[i].conn && s_opens == 1 && strcmp(s_host, "relay.example") == 0;
        snprintf(name, sizeof(name), "%s: its own result, one open, the name goes to the transport as text", T[i].what);
        check(ok, name);
        /* the next tries: later each time, at most 5 min */
        uint32_t p = 0, first = 0;
        bool grows = true;
        for (int k = 0; k < 12; k++) {
            uint32_t n = smp_conn_retry_ms(p, T[i].conn, true);
            if (!k) first = n;
            if (n < p || n > SMP_RETRY_MAX_MS || (n == p && n != SMP_RETRY_MAX_MS)) grows = false;
            p = n;
        }
        snprintf(name, sizeof(name), "%s: over Tor the next try after %u s, then later, at most 5 min", T[i].what,
                 (unsigned)(first / 1000));
        check(first == T[i].tor && grows && p == SMP_RETRY_MAX_MS && smp_conn_retry_ms(0, T[i].conn, false) == T[i].direct,
              name);
        /* a relay whose onion host is known: after every failure again the
         * onion host, never the public name */
        bool never = true;
        for (int k = 0; k < 3; k++) {
            connect_to(known->host, kh);
            if (strcmp(s_host, known->onion) != 0) never = false;
        }
        snprintf(name, sizeof(name), "%s: a relay with a known onion host is never tried by its name", T[i].what);
        check(never, name);
    }
    check(smp_conn_retry_ms(0, SMP_CONN_ERR_VERSION, true) == SMP_RETRY_MAX_MS &&
          smp_conn_retry_ms(10000, SMP_CONN_ERR_VERSION, false) == SMP_RETRY_MAX_MS, "a version refused: 5 min at once");
    s_open_rc = SG_STREAM_NOT_READY;
    check(connect_to("relay.example", s_key) == SMP_CONN_ERR_NOT_READY, "Tor not ready: no failed attempt");
    s_open_rc = SG_STREAM_CANCELLED;
    check(connect_to("relay.example", s_key) == SMP_CONN_ERR_CANCELLED, "cancelled: no failed attempt");
    smp_set_onion_allowed(false);
    s_open_rc = SG_STREAM_OK;
    s_opens = 0;
    check(connect_to(known->onion, kh) == SMP_CONN_ERR_UNREACHABLE && s_opens == 0, "an onion host without Tor: no open at all");
    for (int e = SMP_CONN_ERR_TIMEOUT; e < SMP_CONN_OK; e++)
        if (strcmp(smp_conn_strerror(e), "unknown error") == 0) check(false, "every result has a text");
}

static void test_priority(void)
{
    static const struct { fail_t f; int rc; const char *what; } T[] = {
        { F_NONE, SMP_CONN_OK, "success" },
        { F_TLS, SMP_CONN_ERR_TLS, "the TLS handshake fails" },
        { F_LOCK, SMP_CONN_ERR_IO, "a lock shuts the stream down" },
        { F_NO_HELLO, SMP_CONN_ERR_HELLO, "no server hello in time" },
        { F_SHORT_HELLO, SMP_CONN_ERR_HELLO, "a server hello cut short" },
        { F_BAD_HELLO, SMP_CONN_ERR_HELLO, "a malformed server hello" },
        { F_SESSION, SMP_CONN_ERR_SESSION, "another TLS session" },
        { F_IDENTITY, SMP_CONN_ERR_IDENTITY, "another relay's certificate" },
        { F_VERSION, SMP_CONN_ERR_VERSION, "no common version" },
        { F_WRITE, SMP_CONN_ERR_IO, "the client hello is not sent" },
    };
    s_open_rc = SG_STREAM_OK;
    s_want = 3;
    for (size_t i = 0; i < sizeof(T) / sizeof(T[0]); i++) {
        char name[128];
        s_failing = T[i].f;
        s_base = 1;
        s_tls_closed = 0;
        s_open_prio = s_tls_prio = s_read_prio = 0;
        int rc = connect_to("relay.example", s_key);
        bool ok = rc == T[i].rc && s_open_prio == 1 && s_tls_prio == 3 && (T[i].f == F_TLS || s_read_prio == 3) &&
                  s_base == 1 && s_tls_closed == (T[i].f == F_TLS ? 0 : 1);
        snprintf(name, sizeof(name), "priority: the open at its own, the handshake raised, back after: %s", T[i].what);
        check(ok, name);
    }
    s_failing = F_NONE;
    s_open_rc = SG_STREAM_TIMEOUT;
    s_base = 1;
    connect_to("relay.example", s_key);
    check(s_open_prio == 1 && s_base == 1, "priority: a failed open changes nothing");
    s_open_rc = SG_STREAM_OK;
    s_base = 4;
    connect_to("relay.example", s_key);
    check(s_tls_prio == 4 && s_base == 4, "priority: a task that is higher is not lowered");
    s_base = 3;
    connect_to("relay.example", s_key);
    check(s_tls_prio == 3 && s_base == 3, "priority: a task that is there already stays");
    s_want = 0;
    s_base = 1;
    connect_to("relay.example", s_key);
    check(s_tls_prio == 1 && s_base == 1, "priority: nothing asked for (no Tor, DIRECT): unchanged");
    s_want = 99;
    connect_to("relay.example", s_key);
    check(s_tls_prio == 1 && s_base == 1, "priority: a value that is no priority: unchanged");
    s_want = 3;
    s_inherited = 2;                    /* another task waits for a mutex of ours */
    connect_to("relay.example", s_key);
    check(s_base == 1, "priority: an inherited one is not kept as its own");
    s_inherited = 0;
    s_stopping = true;                  /* a lock during the handshake: the task is on its way to wipe the keys */
    s_base = 1;
    connect_to("relay.example", s_key);
    check(s_base == 3, "priority: a lock meanwhile: it stays raised until the core has stopped");
    s_stopping = false;
    s_base = 1;
    s_want = 0;
}

int main(void)
{
    sg_sha256(CA, sizeof(CA), s_key);
    test_results();
    test_priority();
    printf("%d ok, %d failed\n", s_ok, s_fail);
    return s_fail ? 1 : 0;
}
