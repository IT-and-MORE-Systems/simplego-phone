/**
 * SimpleGo - sg_card.h
 * The memory card while the core runs: gone, back, or another one.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_CARD_H
#define SG_CARD_H

#include <stdbool.h>
#include "sg_platform.h"

typedef enum {
    CARD_SAME = 0,      /* nothing new */
    CARD_AWAY,          /* there is none, or it does not answer (or the other of the two): sg_card_state */
    CARD_BACK,          /* it is there again, and what is on it was read anew */
} card_news_t;

/** App Task, each turn. Asks the card now and then whether it answers;
 *  forgets everything known of its files when it does not; sets it up again
 *  after a pause that grows. chats: the chats are loaded (not before Tor's
 *  start), so its files are opened when it comes back. */
card_news_t card_tick(bool chats);

/** What the user is told. SG_SD_OK also while a card that just stopped
 *  answering has not been asked a second time. Any task. */
sg_sd_state_t card_state(void);

#endif /* SG_CARD_H */
