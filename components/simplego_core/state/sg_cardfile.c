/**
 * SimpleGo - sg_cardfile.c
 * Files on the card that must survive a power cut (sg_cardfile.h)
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "sg_cardfile.h"
#include "smp_storage.h"        /* smp_storage_sd_available */

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <io.h>
#define fsync(fd) _commit(fd)       /* the host tests */
#define ftruncate(fd, n) _chsize(fd, (long)(n))
#else
#include <unistd.h>
#endif
#include "esp_heap_caps.h"
#include "sodium.h"

#define STEP 4096u
#define SMALL 16384u            /* sg_cardfile_destroy overwrites all of it */

int sg_cardfile_is(const char *path, uint32_t *size)
{
    struct stat st;
    errno = 0;
    if (stat(path, &st) == 0) {
        if (size) *size = (uint32_t)st.st_size;
        return 1;
    }
    if (size) *size = 0;
    /* without a card there is no file system behind the path, and the VFS
     * says the same as for a missing file */
    return errno == ENOENT && smp_storage_sd_available() ? 0 : -1;
}

bool sg_cardfile_sync(FILE *f)
{
    return fflush(f) == 0 && fsync(fileno(f)) == 0;
}

bool sg_cardfile_put(const char *path, const void *buf, size_t n)
{
    uint32_t old = 0;
    int there = sg_cardfile_is(path, &old);
    if (there < 0) return false;
    FILE *f = fopen(path, there ? "r+b" : "wb");
    if (!f) return false;
    bool ok = fwrite(buf, 1, n, f) == n && fflush(f) == 0;
    if (ok && old > n) ok = ftruncate(fileno(f), (long)n) == 0;
    if (ok) ok = fsync(fileno(f)) == 0;
    if (fclose(f) != 0) ok = false;
    return ok;
}

int sg_cardfile_get(const char *path, size_t max, uint8_t **buf, size_t *n)
{
    *buf = NULL;
    *n = 0;
    uint32_t size = 0;
    int there = sg_cardfile_is(path, &size);
    if (there != 1) return there;
    if (size > max) return -1;
    FILE *f = fopen(path, "rb");
    uint8_t *b = f ? malloc(size ? size : 1) : NULL;
    bool ok = b && fread(b, 1, size, f) == size;
    if (f) fclose(f);
    if (!ok) {
        free(b);
        return -1;
    }
    *buf = b;
    *n = size;
    return 1;
}

bool sg_cardfile_destroy(const char *path)
{
    uint32_t size = 0;
    int there = sg_cardfile_is(path, &size);
    if (there == 0) return true;
    if (there < 0) return false;
    if (size) {
        FILE *f = fopen(path, "r+b");
        if (!f) return false;
        uint8_t junk[512];
        randombytes_buf(junk, sizeof(junk));
        memcpy(junk, SG_CARDFILE_GONE, SG_CARDFILE_GONE_LEN);
        size_t k = size < sizeof(junk) ? size : sizeof(junk);
        bool ok = fwrite(junk, 1, k, f) == k && sg_cardfile_sync(f);
        /* a small file goes as a whole */
        for (uint32_t p = (uint32_t)k; ok && size <= SMALL && p < size; p += (uint32_t)k) {
            randombytes_buf(junk, sizeof(junk));
            k = size - p < sizeof(junk) ? size - p : sizeof(junk);
            ok = fwrite(junk, 1, k, f) == k;
        }
        if (ok) ok = fflush(f) == 0;
        if (fclose(f) != 0) ok = false;
        if (!ok) return false;
    }
    return remove(path) == 0;
}

int sg_cardfile_twins(const char *a, const char *b)
{
    uint32_t na = 0, nb = 0;
    int ta = sg_cardfile_is(a, &na), tb = sg_cardfile_is(b, &nb);
    if (ta < 0 || tb < 0) return -1;
    if (!ta || !tb || nb == 0 || nb > na) return 0;
    FILE *fa = fopen(a, "rb"), *fb = fopen(b, "rb");
    uint8_t *w = heap_caps_malloc(2 * STEP, MALLOC_CAP_SPIRAM);
    int rc = fa && fb && w ? 1 : -1;
    for (uint32_t p = 0; rc == 1 && p < nb;) {
        size_t k = nb - p < STEP ? nb - p : STEP;
        if (fread(w, 1, k, fa) != k || fread(w + STEP, 1, k, fb) != k) rc = -1;
        else if (memcmp(w, w + STEP, k) != 0) rc = 0;
        p += (uint32_t)k;
    }
    if (fa) fclose(fa);
    if (fb) fclose(fb);
    if (w) heap_caps_free(w);
    return rc;
}

/* The copy in the spare file ends with this and its length: written with
 * the rest, so it is there only when all of it is. */
static const uint8_t s_end[8] = { 'S', 'G', 'S', 'P', 'A', 'R', 'E', 1 };
#define END_LEN (sizeof(s_end) + 4)

/* n bytes of from behind skip as the new file to; with_end: and the mark */
static bool copy(const char *from, uint32_t skip, const char *to, uint32_t n, bool with_end)
{
    FILE *in = fopen(from, "rb"), *out = in ? fopen(to, "wb") : NULL;
    uint8_t *w = heap_caps_malloc(STEP, MALLOC_CAP_SPIRAM);
    bool ok = in && out && w && fseek(in, (long)skip, SEEK_SET) == 0;
    for (uint32_t p = 0; ok && p < n;) {
        size_t k = n - p < STEP ? n - p : STEP;
        ok = fread(w, 1, k, in) == k && fwrite(w, 1, k, out) == k;
        p += (uint32_t)k;
    }
    if (ok && with_end) {
        uint8_t e[END_LEN];
        memcpy(e, s_end, sizeof(s_end));
        for (int i = 0; i < 4; i++) e[sizeof(s_end) + (size_t)i] = (uint8_t)(n >> (8 * i));
        ok = fwrite(e, 1, sizeof(e), out) == sizeof(e);
    }
    if (in) fclose(in);
    if (out) {
        if (ok) ok = sg_cardfile_sync(out);
        if (fclose(out) != 0) ok = false;
    }
    if (w) {
        sodium_memzero(w, STEP);
        heap_caps_free(w);
    }
    return ok;
}

bool sg_cardfile_copy(const char *from, uint32_t skip, const char *to)
{
    uint32_t n = 0;
    return sg_cardfile_is(from, &n) == 1 && n >= skip && copy(from, skip, to, n - skip, false);
}

bool sg_cardfile_part_finish(const char *main, const char *const *twin, int ntwin, const char *spare)
{
    uint32_t n = 0;
    int there = sg_cardfile_is(spare, &n);
    if (there <= 0) return there == 0;
    bool whole = false;
    if (n > END_LEN) {
        FILE *f = fopen(spare, "rb");
        if (!f) return false;
        uint8_t e[END_LEN];
        bool got = fseek(f, (long)(n - END_LEN), SEEK_SET) == 0 && fread(e, 1, sizeof(e), f) == sizeof(e);
        fclose(f);
        if (!got) return false;
        uint32_t l = 0;
        for (int i = 3; i >= 0; i--) l = (l << 8) | e[sizeof(s_end) + (size_t)i];
        whole = memcmp(e, s_end, sizeof(s_end)) == 0 && l == n - END_LEN;
    }
    if (whole) {
        /* the names go one right after the other: the clusters are free
         * after the first, and nothing may take them before the last went */
        for (int i = 0; i < ntwin; i++) {
            if (sg_cardfile_is(twin[i], NULL) == 1 && remove(twin[i]) != 0) return false;
        }
        if (sg_cardfile_is(main, NULL) == 1 && remove(main) != 0) return false;
        if (!copy(spare, 0, main, n - END_LEN, false)) return false;
    }
    return remove(spare) == 0;
}

#define SECTOR 512u
#define LOST_IN_A_ROW 8         /* sectors: then the rest is out of reach */

bool sg_cardfile_rescue(const char *main, const char *spare, uint32_t *lost)
{
    uint32_t size = 0;
    *lost = 0;
    if (sg_cardfile_is(main, &size) != 1) return false;
    FILE *out = fopen(spare, "wb"), *in = NULL;
    uint8_t *w = heap_caps_malloc(STEP, MALLOC_CAP_SPIRAM);
    bool ok = out && w;
    uint32_t p = 0, bad = 0, n = 0;
    while (ok && p < size && bad < LOST_IN_A_ROW) {
        /* a file that gave an error once gives nothing more: opened again */
        if (!in) {
            in = fopen(main, "rb");
            if (in && fseek(in, (long)p, SEEK_SET) != 0) {
                fclose(in);
                in = NULL;
            }
        }
        size_t want = size - p < STEP ? size - p : STEP;
        if (bad && want > SECTOR) want = SECTOR;
        size_t got = in ? fread(w, 1, want, in) : 0;
        if (got) {
            /* zeros for what was passed over */
            static const uint8_t none[64];
            for (; ok && n < p; n += sizeof(none)) ok = fwrite(none, 1, sizeof(none), out) == sizeof(none);
            ok = ok && fwrite(w, 1, got, out) == got;
            p += (uint32_t)got;
            n = p;
            bad = 0;
        }
        if (got < want) {
            if (in) fclose(in);
            in = NULL;
            uint32_t next = (p / SECTOR + 1) * SECTOR;
            if (next > size) next = size;
            *lost += next - p;
            p = next;
            bad++;
        }
    }
    if (in) fclose(in);
    if (ok && n < size) {
        /* so that what reads it sees that something is missing */
        static const uint8_t end[3] = { 0xff, 0xff, 0xff };
        *lost += size - p;
        ok = fwrite(end, 1, sizeof(end), out) == sizeof(end);
        n += sizeof(end);
    }
    uint8_t e[END_LEN];
    memcpy(e, s_end, sizeof(s_end));
    for (int i = 0; i < 4; i++) e[sizeof(s_end) + (size_t)i] = (uint8_t)(n >> (8 * i));
    ok = ok && fwrite(e, 1, sizeof(e), out) == sizeof(e) && sg_cardfile_sync(out);
    if (out && fclose(out) != 0) ok = false;
    if (w) {
        sodium_memzero(w, STEP);
        heap_caps_free(w);
    }
    if (!ok) {
        remove(spare);          /* the card does not take this either */
        return false;
    }
    return sg_cardfile_part_finish(main, NULL, 0, spare);
}

bool sg_cardfile_part(const char *main, const char *const *twin, int ntwin, const char *spare)
{
    uint32_t n = 0;
    if (sg_cardfile_is(main, &n) != 1) return false;
    return copy(main, 0, spare, n, true) && sg_cardfile_part_finish(main, twin, ntwin, spare);
}
