/**
 * SimpleGo - cut_world.h
 * Power cut test: the device's core around one contact, a relay that
 * delivers a message until it is acknowledged, and the contact itself (the
 * device's own ratchet from the other side, post-quantum on). cut_world.c.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef CUT_WORLD_H
#define CUT_WORLD_H

#include "cut_env.h"
#include "smp_history.h"

#define SLOT 5
#define OTHER 6                     /* a second contact, only a place to send to (Phone 38b) */
#define SNAP_MAX HISTORY_MAX_LOAD
#define IDS_MAX 4

/* one line of a chat as it is loaded */
typedef struct {
    char id[32];
    uint8_t dir, st, flags;
    char re[HISTORY_REACT_MAX], own[HISTORY_REACT_MAX];
    int32_t ttl;
    int64_t ts;
    uint64_t hash;
    char head[28];
} line_t;
typedef struct { bool open; int n; uint16_t total; line_t l[SNAP_MAX]; } snap_t;

/* a message the relay holds for the device */
typedef struct {
    uint8_t rid[24];
    int64_t ts;
    uint8_t *env;                   /* what is left of it after the queue's encryption */
    size_t len;
    uint64_t snd_id;
    int nids;                       /* the lines it makes in the chat */
    char ids[IDS_MAX][32];
    bool acked;
    int tries;
} rmsg_t;

/* what the relay took from the device */
typedef struct { char tag[40]; uint8_t *ct; size_t n; bool read; } omsg_t;

typedef struct {
    rmsg_t q[24];
    int qn, qh;                     /* queued, the first not acknowledged */
    omsg_t o[64];
    int on;
    uint8_t *mem;                   /* bytes of q and o */
    size_t mem_n, mem_cap;
    uint8_t peer[8192];             /* the contact's ratchet_state_t */
    uint64_t peer_snd;              /* its message counter */
    bool peer_bad;                  /* a message of the device did not decrypt */
    bool relay_up;                  /* the contact's relay can be reached */
    bool offline;
    bool old_device;                /* no start with this firmware yet (sg_profile_has_copies) */
    uint32_t seq;
    int notices;                    /* messages shown to the user interface */
    int payloads;
    bool up_pull;                   /* the next file stops reading: the card is on its way out, not noticed yet */
    int ups;                        /* files that went to a server */
    uint8_t up_first;               /* the first byte of the last one, its size */
    uint64_t up_size;
    int file_msgs;                  /* messages about files to the contact */
    /* Phone 38b */
    int active;                     /* the chat on the screen */
    uint32_t gen[OTHER + 1];        /* sg_core_slot_generation */
    int other_n;                    /* what went to the second contact */
    char other[8][32];
    int told_failed;                /* the screen was told so often that a text is not sent */
} world_t;
extern world_t *W, *W0;             /* now, and as it was before the step under test */

void world_new(void);               /* a new card, a contact, both ratchets */
void world_boot(void);              /* the device starts */
void world_base(void);
void world_rollback(void);

/* the contact writes: json is the body, ids the chat ids it makes */
void peer_say(const char *json, size_t padded, int nids, const char *const *ids);
void peer_text(const char *id, const char *text);
/* an agent message that is no chat message (a delivery receipt) */
void peer_raw(const uint8_t *inner, size_t n);
/* the relay delivers until its queue is empty or it was refused too often */
void relay_pump(void);
bool relay_empty(void);
/* the contact reads what the relay holds for it */
void peer_read(void);

/* the user of the device */
void user_text(const char *text);   /* typed, stored, its line, sent: all at once */
bool user_types(const char *text);  /* only typed: typed_step() stores it (Phone 38b) */
bool user_file(uint32_t item, char id[17]);     /* sends a file of the Vault */
/* a file of 9,000 bytes: the contact offers it, the device loads it */
void descr_json(char *o);
void file_msg(const char *id, const char *name);
void file_bytes(uint8_t *b, uint8_t v);
int download(const char *id, uint8_t v);
void user_reads(void);              /* opens the chat */
void app_turn(void);                /* a turn of the App Task: outbox, timers, a cleared chat */
void app_settle(void);              /* turns until nothing waits */

void snap_take(snap_t *s);
int snap_find(const snap_t *s, const char *id, int from);
int outbox_waiting(void);
bool ratchet_same_as_stored(char *why, size_t cap);
void snap_print(const char *t, const snap_t *s);

#endif
