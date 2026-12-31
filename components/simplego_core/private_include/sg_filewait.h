/**
 * SimpleGo - sg_filewait.h
 * Files that were offered and whose description is not complete yet.
 *
 * A contact's app sends a file's description behind the file's message, in
 * one or more messages of their own. Each is acknowledged when it was
 * handled, so what came so far has to outlive a lock and a power cut
 * (Phone 38): xftp_rx.c stores every part here before its message is
 * acknowledged, and asks for them when a further part comes for a file it
 * does not know.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_FILEWAIT_H
#define SG_FILEWAIT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "sg_xftp.h"

/** How a part's storing ended. Not stored: the message must come again;
 *  CARD: the card did not take the write, and will be asked until it does. */
enum { SG_FILEWAIT_STORED = 0, SG_FILEWAIT_NOT, SG_FILEWAIT_CARD };

/** Store part no of the file's description (part 0 with what the message
 *  said about the file; preview may be NULL). */
int sg_filewait_part(int contact, const char *msg_id, int no, const char *text, size_t len,
                      const sg_xftp_rx_info_t *info, const uint8_t *preview, size_t preview_len);

/** How many parts of this file are stored, 0: it does not wait, -1: that
 *  cannot be read now. */
int sg_filewait_parts(int contact, const char *msg_id);

/** Part no into a new buffer (free it, zeroed); part 0 fills info and the
 *  preview as well. 1, 0: it is not on this card or damaged, -1: it does not
 *  read now. */
int sg_filewait_load(int contact, const char *msg_id, int no, char **text, size_t *len, sg_xftp_rx_info_t *info,
                      uint8_t **preview, size_t *preview_len);

/** The file is offered, cancelled or refused: nothing of it waits. msg_id
 *  NULL: every file of the contact (a cleared chat, a deleted contact). */
void sg_filewait_done(int contact, const char *msg_id);

/** The names of its files on the card (sg_profile.c), -1: not known. */
int sg_filewait_own_files(char (*out)[13], int cap);

#endif /* SG_FILEWAIT_H */
