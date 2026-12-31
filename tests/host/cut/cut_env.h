/**
 * SimpleGo - cut_env.h
 * Power cut test: the device's surroundings (cut_env.c). A RAM disk with
 * ESP-IDF's FatFs, the sealed records (one write each), and a power supply
 * that ends at a chosen write, or a card that reports an error there.
 *
 * Everything the test keeps over a restart is in *H, on the host's heap.
 * A restart puts every static variable of the program back to what it was
 * at the start (cut_boot), so no module of the device keeps its RAM.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef CUT_ENV_H
#define CUT_ENV_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

typedef enum {
    CUT_NONE = 0,
    CUT_WHOLE,          /* the power goes after write k */
    CUT_HALF,           /* the power goes in the middle of write k: half a sector, a record not at all */
    CUT_ERR_ONE,        /* write k fails, the later ones work */
    CUT_ERR_ALL,        /* from write k on every write fails (card and key store) */
    CUT_ERR_CARD,       /* from write k on every write to the card fails */
    CUT_ERR_SAME,       /* the sector of write k takes no write any more, until "refused" is 0
                         * again: this write fails every time (Phone 39b) */
    /* no write is touched: record k (in kv0) does not read during the step */
    CUT_RD_ERR,         /* the flash does not answer */
    CUT_RD_MEM,         /* no memory for it */
    CUT_RD_GONE,        /* a bit is wrong: NVS drops it */
} cut_mode_t;

typedef enum { STEP_SECTOR, STEP_RECORD, STEP_NET } cut_step_t;

#define KV_MAX 512
/* gone: its checksum is wrong. NVS drops it at the first read and says "not
 * found"; the size is known until the second one */
typedef struct { char k[16]; uint32_t n; uint8_t *v; uint8_t gone; } kv_t;
typedef enum { RD_GOOD = 0, RD_ONCE, RD_ALWAYS, RD_NOMEM } rd_t;

typedef struct {
    /* the plan */
    cut_mode_t mode;
    long at;                        /* the write it happens at */
    long steps;                     /* writes so far */
    long n_sector, n_record, n_net; /* the same by kind */
    bool armed;                     /* a cut may jump */
    void *jb[5];
    /* the disk: 64 KB pages, made at the first write */
    uint8_t **pg, **pg2;            /* pg2: of the other card (env_other_card) */
    struct { uint32_t s; uint8_t old[512]; } *undo;
    size_t nundo, cundo;
    bool rec;
    bool no_card;                   /* none is mounted */
    bool card_gone;                 /* it was mounted and does not answer any more */
    bool tells;                     /* the device says so (sg_platform_t.sd_state) and mounts it again */
    bool lost, may_init;            /* tells: as devices/esp32p4_common/platform/p4_sd.c */
    bool fresh, mounted;
    uint32_t bad_sec[4];            /* sectors that give an error, 0: none */
    uint32_t refused;               /* CUT_ERR_SAME: the sector that takes no write, 0: none */
    /* the records */
    kv_t kv[KV_MAX], kv0[KV_MAX];
    uint8_t *va;                    /* their bytes */
    size_t va_n, va_mark, va_cap;
    bool other_side;                /* the peer's ratchet works: nothing of it is stored */
    /* reading a record: rd_key fails ("": every one), also over a restart */
    rd_t rd;
    char rd_key[16];
    bool rd_all;
    long rd_failed;
    /* a reproducible run */
    uint64_t rng;
    long card_reads;                /* sectors read from the card */
    int64_t now;
    bool verbose;
    bool stopping;
    /* Phone 38b: another task's work, done at point pt_at of this one: before
     * every read and write of a record or the card, and where the outbox's
     * lock is taken or given after one; while the lock is held it waits for
     * its end */
    void (*second)(void);
    long pt, pt_at;
    bool moved;                     /* something was read or written since the last point */
    int depth;
    bool pending, in_second;
    /* Phone 38b: the clock is not set; `now` is the true time all the same */
    bool unset;
    int64_t booted;                 /* the start of the chip */
    int64_t wrong;                  /* the clock is set, and off by this */
    uint32_t starts;
} cut_env_t;
extern cut_env_t *HE;

void env_init(void);                /* once, before the first static state is made */
void env_statics_keep(void);        /* what a restart goes back to */
void env_format(void);              /* a new card and no records */
void env_boot(void);                /* a restart: statics, heap, card mounted */
bool env_step(cut_step_t kind, bool *half);   /* one write: false = it fails; half: write half, then env_cut() */
void env_cut(void);
void env_point(void);               /* a point at which the other task may run */
int64_t env_wall(void);             /* the clock, 0: not set */
void env_base(void);                /* from here on rollback() comes back to this state */
void env_rollback(void);

/* the card, read behind the device's back */
typedef struct { int files, shared, freed, shorter, lost; char what[160]; } fsck_t;
void env_fsck(fsck_t *r);
/* names of the files whose content holds the marker; 0 none */
int env_scan(const char *marker, char *names, size_t cap);
/* records that hold it */
int env_scan_records(const char *marker);
long env_file_size(const char *name83);
/* damage: the clusters of a file marked as free (what an old power cut
 * did); the sector at offset off of a file neither reads nor writes */
void env_free_chain(const char *name83);
/* this record does not read from now on (all: none does); RD_GOOD ends it */
void env_unread(rd_t how, const char *key, bool all);
/* one wrong bit in the record: NVS drops it when it is read */
bool env_damage(const char *key);
bool env_has(const char *key);
void env_bad_sector(const char *name83, uint32_t off, int which);
int env_list(char (*out)[13], int cap);
/* the card is pulled and the other one of two put in; the second one is made
 * at the first call, with somebody else's file on it */
void env_other_card(void);

#endif
