/**
 * SimpleGo - sg_cardfile.h
 * Files on the card that must survive a power cut (Phone 38).
 *
 * What FatFs does and what follows from it:
 *   - The size of a file is in its directory entry, written last
 *     (f_sync). A cut before that leaves the old size, whatever was
 *     written behind it.
 *   - Overwriting inside a file touches only its own sectors. A cut leaves
 *     a mix of old and new, so the new content has to be complete
 *     somewhere else first.
 *   - A rename writes the new name and then takes the old one away, in two
 *     steps when the names lie in different sectors. A cut in between
 *     leaves two names on the same clusters. Deleting one of them frees
 *     the clusters under the other, and the next file is written over it.
 *
 * So nothing here is renamed, and no name is deleted before it is clear
 * that no other one leads to its clusters. The caller holds the storage
 * lock.
 *
 * Where a second name goes first and the file after it (sg_cardfile_part_
 * finish), the clusters are free for a moment. FatFs looks for a free one
 * behind the last it gave away, which is the spare copy's, so they are not
 * taken in that moment as long as there is room behind it.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_CARDFILE_H
#define SG_CARDFILE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/** 1: there (*size, may be NULL), 0: not there, -1: the card did not say */
int sg_cardfile_is(const char *path, uint32_t *size);

/** What was written to f is on the card. */
bool sg_cardfile_sync(FILE *f);

/** The file's content is buf, in place and without another file; a longer
 *  one is cut to n bytes. True: all of it is on the card. After a cut or
 *  false it may be a mix of old and new: only with another good copy. */
bool sg_cardfile_put(const char *path, const void *buf, size_t n);

/** The whole file into a new buffer (free()): 1, 0 not there, -1 not read
 *  or longer than max. */
int sg_cardfile_get(const char *path, size_t max, uint8_t **buf, size_t *n);

/** What is in from behind the first skip bytes, as the new file to. The
 *  name of to must not lead to from's clusters. */
bool sg_cardfile_copy(const char *from, uint32_t skip, const char *to);

/** Nobody can read it any more and its name is gone: the first sector (a
 *  salt, a nonce, a stream header) overwritten and on the card, of a small
 *  file (16 KB) the rest too, then the name. True also when it was not there. After a cut in between the file
 *  begins with SG_CARDFILE_GONE: destroy it again. */
bool sg_cardfile_destroy(const char *path);
#define SG_CARDFILE_GONE "SGGONE\0\0"      /* 8 bytes; random ones follow */
#define SG_CARDFILE_GONE_LEN 8

/** The two names lead to the same clusters (a rename of an older firmware
 *  that a cut stopped): b holds what a holds, byte for byte up to b's
 *  size. Only for files whose two versions always differ (a random nonce).
 *  1, 0 or -1 (not read). */
int sg_cardfile_twins(const char *a, const char *b);

/** main and one of twin[] lead to the same clusters: afterwards only main
 *  is left, on clusters of its own. A cut on the way is finished by
 *  sg_cardfile_part_finish. spare: a name nothing else uses. */
bool sg_cardfile_part(const char *main, const char *const *twin, int ntwin, const char *spare);

/** Before the first use of main after a start: finishes what a cut
 *  stopped. False: the card did not answer, ask again. */
bool sg_cardfile_part_finish(const char *main, const char *const *twin, int ntwin, const char *spare);

/** The card works and main does not, again and again: it lies on clusters
 *  an old power cut freed, or on a bad sector. What can be read of it goes
 *  to other clusters under the same name; what cannot is zeros, and a tail
 *  out of reach is left out and three bytes 0xFF put in its place. *lost:
 *  bytes that were not read. False: not done, main is as it was or
 *  sg_cardfile_part_finish goes on. */
bool sg_cardfile_rescue(const char *main, const char *spare, uint32_t *lost);

#endif /* SG_CARDFILE_H */
