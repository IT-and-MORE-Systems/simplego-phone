/**
 * SimpleGo - smp_chat_rx.h
 * What the device does with the chat messages of a contact: messages and
 * info lines into the chat and the SD history, edits, deletions and
 * reactions applied to stored messages, the peer's display name, calls
 * declined. App Task only.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#ifndef SMP_CHAT_RX_H
#define SMP_CHAT_RX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "smp_history.h"

/** Once at start: the JSON parser allocates from PSRAM. */
void chat_rx_init(void);

/** What the relay says about the message it delivers (Phone 38) */
typedef struct {
    int64_t ts;                     /* when it took it (Unix s), 0 not known */
    uint8_t relay_id[HISTORY_RELAY_ID_MAX];     /* the same when it delivers it again */
    uint8_t relay_id_len;
} smp_rx_meta_t;

/** What is to be sent for a message, once it and the ratchet are stored */
#define CHAT_RX_CALLS 2
typedef struct {
    bool receipt;                   /* the sender expects one: a new message, call or
                                     * group invitation */
    int ncalls;                     /* calls to decline */
    char calls[CHAT_RX_CALLS][65];
} chat_rx_out_t;

/**
 * The msgBody of an A_MSG from contact_idx: everything it brings is stored
 * when this returns true. False: something was not (no card, a failed
 * write); the relay has to deliver the message again, and what was stored
 * already is not stored twice. rx NULL: not from a relay.
 *
 * A second delivery after a power cut: a text, file offer, call or group
 * invitation is known by the relay's message id and its place in the
 * message; an edit, deletion, reaction, profile or a file's description
 * says the same twice; an App can get its payload twice (sg_app_payload.h).
 */
bool chat_rx_msg_body(int contact_idx, const uint8_t *body, size_t len, const smp_rx_meta_t *rx, chat_rx_out_t *out);

/** After the message and the ratchet are stored: calls are declined. */
void chat_rx_after(int contact_idx, const chat_rx_out_t *out);

/** A message of contact_idx that cannot be read: a line in the chat says
 *  so, one for all in a row. False: not stored, ask again. */
bool chat_rx_unreadable(int contact_idx, const smp_rx_meta_t *rx);

/** The connInfo of the peer's confirmation ('I'): its profile. */
void chat_rx_conn_info(int contact_idx, const uint8_t *info, size_t len);

/**
 * Turn a stored message into the text the chat shows: "Message deleted",
 * the "(forwarded)" and "(edited)" marks and the reaction marks. In place,
 * for display only.
 */
void chat_rx_display_text(history_message_t *m);

/**
 * The stored reactions, the peer's and (Phone 23b) the device's own (one
 * code each, CHAT_REACT_*), as the batch carries them to a UI without
 * display marks: emoji, space separated, "?" for one outside SimpleX's set
 * (simplego_core.h, history_message_t). In place.
 */
void chat_rx_reactions_emoji(history_message_t *m);

/** A notice of the device itself (SG_INFO_RENEGOTIATED or
 *  SG_INFO_RENEG_FAILED) into the chat and the SD history, as an info
 *  record. */
void chat_rx_info(int contact_idx, sg_info_type_t type);

/** A new random chat message id (12 bytes, base64url, 16 chars + NUL).
 *  False when the entropy pool fails: out is "" and must not be sent. */
bool chat_rx_new_msg_id(char out[17]);

#endif /* SMP_CHAT_RX_H */
