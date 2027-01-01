/*
 * Host test, Apps 19: the Vault's files for an App (state/sg_app_files.c), on
 * real threads, with files in memory and the real cleaning (util/sg_meta.c).
 *
 *  - a photo with a place, a camera and a comment: what the App reads, in
 *    pieces of any length from any offset, is byte for byte the clean copy,
 *    and nothing of the details is in it; its length is known before;
 *  - as it is when it is asked for that way, and always for a file that has
 *    no details;
 *  - gone: deleted, shorter than asked for, damaged, or a photo that cannot
 *    be cleaned (never sent as it is); not now: no card, not looked at yet,
 *    a stop, and the stop comes back at once;
 *  - every reader is closed.
 *
 * SPDX-License-Identifier: AGPL-3.0
 */
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "threads.h"
#include "sg_app_files.h"
#include "sg_files.h"
#include "sg_meta.h"
#include "sodium.h"

#ifdef SODIUM_IS_A_STUB
/* only sg_meta_content_hash() hashes, and nobody asks for that here */
int crypto_hash_sha256_init(crypto_hash_sha256_state *s) { (void)s; abort(); }
int crypto_hash_sha256_update(crypto_hash_sha256_state *s, const unsigned char *in, unsigned long long n) { (void)s, (void)in, (void)n; abort(); }
int crypto_hash_sha256_final(crypto_hash_sha256_state *s, unsigned char *out) { (void)s, (void)out; abort(); }
#endif

static int g_fail;
#define CHECK(cond, name) do { \
    if (cond) printf("ok   %s\n", name); \
    else { printf("FAIL %s\n", name); g_fail++; } \
} while (0)

/* ---- the Vault ---- */

typedef struct { sg_files_node_t n; const uint8_t *b; size_t stored; } file_t;
static file_t F[8];
static int g_files;
static atomic_int g_open, g_no_card, g_slow_ms, g_wrong;   /* g_wrong: as many reads do not open, as after a bit read wrongly */
struct sg_files_reader { const file_t *f; size_t pos; };

static file_t *by_id(uint32_t id)
{
    for (int i = 0; i < g_files; i++) if (F[i].n.id == id) return &F[i];
    return NULL;
}
int sg_files_get(uint32_t id, sg_files_node_t *out)
{
    file_t *f = by_id(id);
    if (g_no_card) return SG_FILES_ERR_CLOSED;
    if (!f) return SG_FILES_ERR_NOT_FOUND;
    *out = f->n;
    return 0;
}
int sg_files_recent_files(sg_files_node_t *out, int cap)
{
    int n = 0;
    for (; n < g_files && n < cap; n++) out[n] = F[n].n;
    return n;
}
int sg_files_reader_open(uint32_t id, sg_files_reader_t **r, uint64_t *size)
{
    (void)size;
    file_t *f = by_id(id);
    if (!f) return SG_FILES_ERR_NOT_FOUND;
    *r = calloc(1, sizeof(**r));
    (*r)->f = f;
    g_open++;
    return 0;
}
int sg_files_reader_read(sg_files_reader_t *r, uint8_t *b, size_t cap, size_t *got)
{
    if (g_slow_ms) sleep_ms(g_slow_ms);
    if (g_no_card) return SG_FILES_ERR_IO;
    if (g_wrong && g_wrong-- > 0) return SG_FILES_ERR_AUTH;
    size_t left = r->f->stored - r->pos;
    *got = left < cap ? left : cap;
    if (*got > 4074) *got = 4074;               /* a block of the store */
    memcpy(b, r->f->b + r->pos, *got);
    r->pos += *got;
    return 0;
}
int sg_files_reader_rewind(sg_files_reader_t *r) { r->pos = 0; return 0; }
void sg_files_reader_close(sg_files_reader_t *r) { free(r); g_open--; }

static void add(uint32_t id, int ftype, int mark, const uint8_t *b, size_t n)
{
    F[g_files] = (file_t){ .b = b, .stored = n };
    F[g_files].n.id = id;
    F[g_files].n.ftype = (uint8_t)ftype;
    F[g_files].n.mark = (uint8_t)mark;
    F[g_files].n.size = n;
    snprintf(F[g_files].n.name, sizeof(F[g_files].n.name), "file %u.jpg", (unsigned)id);
    g_files++;
}

/* ---- a photo ---- */

#define SCAN 90000
static size_t photo(uint8_t *b)
{
    static const uint8_t head[] = {
        0xFF, 0xD8, 0xFF, 0xE1, 0, 2 + 6 + 8 + 2 + 4 + 12, 'E', 'x', 'i', 'f', 0, 0, 'I', 'I', 42, 0, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        'T', 'H', 'E', '-', 'P', 'L', 'A', 'C', 'E', '-', '1', '2', 0xFF, 0xFE, 0, 2 + 9, 'T', 'H', 'E', '-', 'N', 'A', 'M', 'E', '!',
        0xFF, 0xDB, 0, 5, 0, 1, 2, 0xFF, 0xC0, 0, 6, 8, 0, 8, 0, 0xFF, 0xDA, 0, 4, 1, 0 };
    memcpy(b, head, sizeof(head));
    size_t n = sizeof(head);
    for (int i = 0; i < SCAN; i++) b[n++] = (uint8_t)((i * 131 + i / 255) % 255);
    b[n++] = 0xFF, b[n++] = 0xD9;
    return n;
}
static int mem_write(void *ctx, const uint8_t *d, size_t n)
{
    uint8_t **p = ctx;
    memcpy(*p, d, n);
    *p += n;
    return 0;
}
static bool holds(const uint8_t *b, size_t n, const char *w)
{
    for (size_t i = 0; i + strlen(w) <= n; i++) if (memcmp(b + i, w, strlen(w)) == 0) return true;
    return false;
}

static int64_t g_stop_at;
static bool stop(void *ctx) { (void)ctx; return g_stop_at && esp_timer_get_time() >= g_stop_at; }
static unsigned s_x = 7;
static unsigned rnd(void) { return s_x = s_x * 1103515245u + 12345u, s_x >> 8; }

int main(void)
{
    uint8_t *raw = malloc(SCAN + 400), *clean = malloc(SCAN + 400), *p = clean, *got = malloc(SCAN + 400);
    size_t n = photo(raw);
    sg_meta_src_t src;
    sg_meta_mem_t mem;
    sg_meta_src_mem(&src, &mem, raw, n);
    sg_meta_out_t out = { mem_write, &p };
    CHECK(sg_meta_clean(SG_FT_JPEG, &src, &out) == 0, "the photo can be cleaned");
    size_t cn = (size_t)(p - clean);
    CHECK(holds(raw, n, "THE-PLACE") && holds(raw, n, "THE-NAME") && !holds(clean, cn, "THE-"), "its place and its comment go");
    static const uint8_t text[] = "only words, and nothing else in it";
    add(1, SG_FT_JPEG, SG_MARK_LOCATION, raw, n);
    add(2, SG_FT_TEXT, SG_MARK_UNREADABLE, text, sizeof(text));
    add(3, SG_FT_HEIF, SG_MARK_UNREADABLE, raw, n);
    add(4, SG_FT_UNCHECKED, SG_MARK_UNCHECKED, raw, n);
    F[3].n.kind = SG_XFTP_KIND_IMAGE;
    add(5, SG_FT_JPEG, SG_MARK_LOCATION, raw, n);
    F[4].stored = 50000;                            /* damaged: shorter than it says */
    add(6, SG_FT_JPEG, SG_MARK_CLEAN, clean, cn);

    sg_app_file_t l[8];
    int k = sg_app_files_list(l, 8);
    CHECK(k == 6 && l[0].id == 1 && l[0].details && !l[1].details && l[2].details && l[3].details && !l[5].details &&
          strcmp(l[0].name, "file 1.jpg") == 0 && sg_app_files_list(l, 2) == 2, "the list says which have details");

    uint64_t size = 0;
    CHECK(sg_app_file_size(1, true, &size, NULL, NULL) == 0 && size == cn, "the clean length is known before it is read");
    CHECK(sg_app_file_size(1, false, &size, NULL, NULL) == 0 && size == n, "and the length as it is");
    static const size_t steps[] = { 1, 7, 1024, 4096, 16384, 65536 };
    for (int c = 0; c < 2; c++) {
        const uint8_t *want = c ? clean : raw;
        size_t wn = c ? cn : n;
        int bad = 0;
        for (size_t s = c ? 0 : 1; s < 6; s++) {
            memset(got, 0, wn);
            for (size_t o = 0; o < wn; o += steps[s]) {
                size_t m = wn - o < steps[s] ? wn - o : steps[s];
                bad += sg_app_file_read(1, c, o, got + o, m, stop, NULL) != 0;
            }
            bad += memcmp(got, want, wn) != 0;
        }
        CHECK(!bad, c ? "clean, in order, in pieces of 1 to 65536 bytes" : "as it is, in pieces of 7 to 65536 bytes");
        for (int i = 0; i < 400; i++) {
            size_t o = rnd() % wn, m = 1 + rnd() % 3000;
            if (o + m > wn) m = wn - o;
            bad += sg_app_file_read(1, c, o, got, m, NULL, NULL) != 0 || memcmp(got, want + o, m) != 0;
        }
        CHECK(!bad, c ? "clean, from 400 offsets here and there" : "as it is, from 400 offsets here and there");
        CHECK(sg_app_file_read(1, c, wn - 3, got, 4, NULL, NULL) == SG_APP_FILE_GONE, "a byte behind its end: it is not that file any more");
    }
    CHECK(sg_app_file_read(2, true, 0, got, sizeof(text), NULL, NULL) == 0 && memcmp(got, text, sizeof(text)) == 0, "a text is read as it is");
    CHECK(sg_app_file_size(6, true, &size, NULL, NULL) == 0 && size == cn && g_open <= 1, "a clean photo needs no run");

    /* ---- gone, and not now ---- */
    CHECK(sg_app_file_size(99, true, &size, NULL, NULL) == SG_APP_FILE_GONE && sg_app_file_read(99, false, 0, got, 1, NULL, NULL) == SG_APP_FILE_GONE, "gone: it was deleted");
    CHECK(sg_app_file_size(3, true, &size, NULL, NULL) == SG_APP_FILE_GONE, "a photo that cannot be cleaned is not given out");
    CHECK(sg_app_file_read(3, true, 0, got, 10, NULL, NULL) == SG_APP_FILE_GONE, "nor a byte of it");
    CHECK(sg_app_file_size(4, true, &size, NULL, NULL) == SG_APP_FILE_NOT_NOW, "not now: nobody looked at it yet");
    F[3].n.kind = SG_XFTP_KIND_FILE;                /* a photo sent as a file, in a list an older firmware wrote */
    CHECK(sg_app_file_size(4, true, &size, NULL, NULL) == SG_APP_FILE_NOT_NOW && sg_app_file_read(4, true, 0, got, 100, NULL, NULL) == SG_APP_FILE_NOT_NOW,
          "whatever it was sent as: never with its place");
    CHECK(sg_app_file_size(5, true, &size, NULL, NULL) == SG_APP_FILE_GONE && sg_app_file_read(5, false, 49000, got, 2000, NULL, NULL) == SG_APP_FILE_GONE, "gone: it is damaged");
    for (int c = 0; c < 2; c++) {
        bool same = true;
        for (int at = 0; at < 3 && same; at++) {
            sg_app_file_close();
            if (at) same = sg_app_file_read(1, c, 0, got, 5000, NULL, NULL) == 0;
            g_wrong = 1;
            same = same && sg_app_file_read(1, c, 5000, got, 30000, NULL, NULL) == 0 && memcmp(got, (c ? clean : raw) + 5000, 30000) == 0;
        }
        CHECK(same, c ? "read wrongly once: a second look, and the clean copy is right" : "read wrongly once: a second look, and every byte is right");
        g_wrong = 100000;
        CHECK(sg_app_file_read(1, c, 0, got, 5000, NULL, NULL) == SG_APP_FILE_GONE, "and gone only when the second look says the same");
        g_wrong = 0;
    }
    sg_app_file_close();
    g_wrong = 1;
    CHECK(sg_app_file_size(1, true, &size, NULL, NULL) == 0 && size == cn, "so it is with its length");
    g_wrong = 0;
    CHECK(sg_app_file_read(1, true, 0, got, 100, NULL, NULL) == 0, "(reading)");
    g_no_card = 1;
    CHECK(sg_app_file_read(1, true, 100, got, 40000, NULL, NULL) == SG_APP_FILE_NOT_NOW && sg_app_file_size(1, true, &size, NULL, NULL) == SG_APP_FILE_NOT_NOW, "not now: no card");
    g_no_card = 0;
    CHECK(sg_app_file_read(1, true, 100, got, 40000, NULL, NULL) == 0 && memcmp(got, clean + 100, 40000) == 0, "and it goes on when it is back");

    /* ---- stops ---- */
    int late = 0, wrong = 0, stopped = 0;
#ifdef _WIN32
    const int may = 100;        /* every wait ends at a tick of 15.6 ms, and there are four of them */
#else
    const int may = 50;
#endif
    sg_app_file_close();
    g_slow_ms = 2;
    for (int i = 0; i < 60; i++) {
        g_stop_at = esp_timer_get_time() + 1000 * (i % 30);
        int rc = i % 3 ? sg_app_file_read(1, i & 1, rnd() % 2000, got, 60000, stop, NULL) : (sg_app_file_close(), sg_app_file_size(1, true, &size, stop, NULL));
        int ms = rc ? (int)((esp_timer_get_time() - g_stop_at) / 1000) : 0;
        if (ms > late) late = ms;
        stopped += rc == SG_APP_FILE_NOT_NOW;
        wrong += rc != 0 && rc != SG_APP_FILE_NOT_NOW;
    }
    g_stop_at = 0;
    g_slow_ms = 0;
    printf("     %d of 60 were stopped, the latest %d ms after it\n", stopped, late);
    CHECK(late < may && !wrong && stopped > 20, "a stop at any moment: back within 50 ms (100 on Windows)");
    CHECK(sg_app_file_read(1, true, 0, got, cn, NULL, NULL) == 0 && memcmp(got, clean, cn) == 0, "and the next read is whole");
    sg_app_file_close();
    CHECK(g_open == 0, "every reader is closed");

    free(raw), free(clean), free(got);
    printf("%s (%d failed)\n", g_fail ? "FAIL" : "PASS", g_fail);
    return g_fail ? 1 : 0;
}
