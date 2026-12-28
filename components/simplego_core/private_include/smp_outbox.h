/**
 * SimpleGo - smp_outbox.h
 * The device's own messages on their way to their contact's relay
 * (Phone 18t, Phone 38, Phone 38b)
 *
 * Every typed message goes through here in the same order, so a power cut
 * between two steps loses nothing (Phone 38):
 *   1. it is stored here, by a task that does nothing else (outbox_put,
 *      smp_typed.c): while the App Task connects or sends, a text would
 *      wait in the RAM (Phone 38b);
 *   2. it gets its line in the chat, PENDING (the clock);
 *   3. it is sent, if the relay is there and nothing older waits;
 *   4. its line says sent or failed;
 *   5. it leaves the outbox.
 * So PENDING in the chat means that it lies here, and what went out is in
 * the chat. A message whose line the card does not take is not sent before
 * it does. After a start outbox_lines() gives a stored message without a
 * line its line; one whose line says sent, failed or removed goes.
 *
 * A message that cannot be sent because the connection is not there,
 * before anything of it was encrypted (the ratchet did not move for it),
 * waits here. It is sent after the next successful connection to the
 * contact's relay, oldest first.
 *
 * Storage: the open profile's sealed records (smp_storage, like the rest of
 * the profile's secret state): an index per contact slot "obx_XX" (the
 * order) and one record per message "obm_XXYY" (Phone 23b: a reply or a
 * forwarded message as its own record kind with the quoted id and the
 * mark; a plain message as before). Nothing of a message stays in RAM.
 *
 * At most OUTBOX_MAX messages per contact, and (Phone 27) at most
 * OUTBOX_BYTES_MAX bytes of waiting text over all contacts, so long texts
 * cannot fill the device's key store: the next one is refused at once (the
 * caller shows it as failed), never dropped or cut silently. A message
 * that goes out at once may stand above that while it does (Phone 38).
 *
 * A message written before the clock was set has no time yet
 * (sg_stamp.h). Once the clock is set, its record gets the time and then
 * its line (Phone 38b); a power cut between the two: the next look at the
 * line takes it from the record.
 *
 * App Task only, except outbox_put.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SMP_OUTBOX_H
#define SMP_OUTBOX_H

#include <stdbool.h>
#include <stdint.h>
#include "simplego_core.h"      /* SG_TEXT_MAX */

#define OUTBOX_MAX       32     /* pending messages per contact */
#define OUTBOX_TEXT_MAX  (SG_TEXT_MAX + 1)  /* a whole text (NUL included), Phone 27 */
#define OUTBOX_BYTES_MAX 65536u /* waiting text, all contacts together (Phone 27) */
#define OUTBOX_ID_MAX    17     /* chat message id (16 characters + NUL) */
#define OUTBOX_QUOTE_MAX 32     /* Phone 23b: a quoted message's id + NUL (= HISTORY_MSG_ID_MAX) */

/* Phone 23b: what a message carries besides its text (stored with it) */
typedef struct {
    char quote_id[OUTBOX_QUOTE_MAX]; /* a reply: the quoted message's id, "" none */
    bool forwarded;                  /* marked forwarded */
} outbox_extra_t;

typedef struct {
    uint32_t ui_seq;                 /* the UI's number; valid only in this run (session) */
    uint32_t session;                /* sg_stamp_session(); 0: timestamp was corrected (Phone 38b) */
    int64_t  timestamp;              /* when it was written (sg_stamp.h) */
    char     msg_id[OUTBOX_ID_MAX];  /* the chat message id it will be sent with */
    outbox_extra_t extra;
    char     text[OUTBOX_TEXT_MAX];
} outbox_msg_t;

typedef enum {
    OUTBOX_OK = 0,
    OUTBOX_FULL = -1,                /* OUTBOX_MAX wait already, or OUTBOX_BYTES_MAX would be passed */
    OUTBOX_ERR = -2,                 /* not stored (storage, arguments) */
    OUTBOX_GONE = -3,                /* its contact was deleted meanwhile (Phone 38b) */
} outbox_result_t;

/** Read every slot's index (the counts) of the open profile, once. The
 *  first outbox_put() or outbox_lines() does it: it takes some 150 ms, for
 *  which the chat list shall not wait. After outbox_set_ops(), with the
 *  profile open. */
void outbox_load(void);

/** Pending messages of a slot (0 if none or not a slot). */
int outbox_count(int slot);

/** Bytes of waiting text, all slots (Phone 27). */
uint32_t outbox_bytes(void);

/** The message msg_id waits for slot (Phone 38). */
bool outbox_has(int slot, const char *msg_id);

/** The user removed the waiting message msg_id from the chat: it is not
 *  sent any more, and its text goes (Phone 38). */
void outbox_remove(int slot, const char *msg_id);

/** The contact of slot was deleted, or its chat cleared: every pending
 *  message goes. False: the key store did not take all of it, call again
 *  (Phone 38b: before the slot gets another contact). */
bool outbox_delete(int slot);

/** Forget the counts in RAM (the core stops; the records stay stored). */
void outbox_reset(void);

/* ---- What the core does with a typed message (App Task) ---- */

typedef enum {
    OUTBOX_SEND_OK = 0,
    OUTBOX_SEND_NO_CONNECTION,    /* nothing of it encrypted or written: it may wait */
    OUTBOX_SEND_FAILED,           /* refused, or failed after it was encrypted */
} outbox_send_t;

/* a message's line in its chat (Phone 38) */
typedef enum {
    OUTBOX_LINE_ERR = -1,         /* the card did not say */
    OUTBOX_LINE_NONE = 0,         /* there is none */
    OUTBOX_LINE_WAITS,            /* PENDING */
    OUTBOX_LINE_DONE,             /* sent, delivered or failed */
    OUTBOX_LINE_REMOVED,          /* the user removed it from the chat */
} outbox_line_t;

/* what the screen is told about a message of this run */
typedef enum {
    OUTBOX_TOLD_WAITS = 0,
    OUTBOX_TOLD_SENT,
    OUTBOX_TOLD_FAILED,
    OUTBOX_TOLD_FULL,             /* refused: OUTBOX_MAX wait already, or the waiting text
                                   * would pass OUTBOX_BYTES_MAX */
} outbox_told_t;

/* The core's side (smp_own_msg.c; the host test has its own) */
typedef struct {
    /* send text to slot's contact now with the chat message id msg_id; x:
     * what it carries besides its text (Phone 23b), never NULL */
    outbox_send_t (*send)(int slot, const char *text, const char *msg_id, const outbox_extra_t *x);
    /* the message's line in the chat. One without a time takes m's, if m
     * has one (Phone 38b) */
    outbox_line_t (*line)(int slot, const outbox_msg_t *m);
    /* write its line, PENDING; false: the card did not take it */
    bool (*note)(int slot, const outbox_msg_t *m);
    /* its line says sent or failed; waited: it was not sent at once, so the
     * open chat shows its old state. False: the card did not take it */
    bool (*done)(int slot, const char *msg_id, bool sent, bool waited);
    /* the message goes, its line has no time yet: noted, so that it gets
     * one when the clock is set. False: not noted (Phone 38b) */
    bool (*later)(int slot, const char *msg_id);
    /* the screen's mark, receipts (seq 0: typed in an earlier run). Of a
     * refused one from the task that stores */
    void (*told)(int slot, uint32_t seq, outbox_told_t what);
    bool (*new_msg_id)(char out[OUTBOX_ID_MAX]);
    int64_t (*now_ms)(void);      /* monotonic */
    /* 1 yes, 0 it is gone (its messages go, too), -1 it cannot be read now */
    int (*contact_active)(int slot);
    /* another number when the slot gets another contact (Phone 38b) */
    uint32_t (*contact_gen)(int slot);
} outbox_ops_t;

/** The first call of all; no other task uses the outbox yet. */
void outbox_set_ops(const outbox_ops_t *ops);

/** After the history was started: every waiting message has its line in
 *  the chat (Phone 38: a power cut may have come between the two), and its
 *  time, once the clock is set (Phone 38b). True if a line was added. */
bool outbox_lines(void);

/** Any task (Phone 38b): a message typed for the contact that slot had in
 *  generation gen (contact_gen), written at `written` (sg_stamp_now), with
 *  what it carries (x NULL: nothing), is stored behind the others. Only the
 *  key store is written. offline: no relay connection now, so it will wait.
 *  Not OUTBOX_OK: refused, told() said so, nothing is stored. */
outbox_result_t outbox_put(int slot, uint32_t gen, uint32_t seq, const char *text, const outbox_extra_t *x,
                           int64_t written, bool offline);

/** What outbox_put() stored since the last call: each gets its line in the
 *  chat, then it is sent at once, or (no relay connection, offline, or
 *  older messages of its contact still wait) it waits. */
void outbox_typed(bool offline);

/** Once per App Task turn: the oldest waiting message of the next contact,
 *  if its pause is over (5 s doubling to 60 s after a relay that was not
 *  reachable). Offline nothing is sent; lines the card did not take are
 *  tried again (the same pauses). */
void outbox_flush(bool offline);

/** A new relay connection: waiting messages are tried at once. */
void outbox_connected(void);

#define OUTBOX_RETRY_FIRST_MS   5000u
#define OUTBOX_RETRY_MAX_MS    60000u

#endif /* SMP_OUTBOX_H */
