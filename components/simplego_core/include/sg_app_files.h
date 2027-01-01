/**
 * SimpleGo - sg_app_files.h
 * Apps 19: the files of the Vault for an App: the list, and the bytes of one
 * at an offset, as they are or without the identifying details (sg_meta.h:
 * place, time, camera). Never a whole file in memory.
 *
 * One file is open at a time, where it was read last; reading on is cheap, an
 * offset further back begins at its start again. A clean copy is made while
 * it is read, on a task of its own, and is nowhere stored.
 *
 * Gone for good is another answer than "not now": a file that was deleted, is
 * damaged, got shorter or cannot be cleaned is gone; no card, a closing
 * profile or no memory is not now.
 *
 * Not on the UI's task but for the list.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_APP_FILES_H
#define SG_APP_FILES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    SG_APP_FILE_OK = 0,
    SG_APP_FILE_GONE = 1,
    SG_APP_FILE_NOT_NOW = -1,
} sg_app_file_res_t;

typedef struct {
    uint32_t id;                /* the Vault item's */
    uint64_t size;
    bool details;               /* a picture or a video with a place, a time or other details in it, or one
                                 * that was not looked at yet; "clean" leaves them out */
    char name[48];              /* a longer name loses its middle */
} sg_app_file_t;

/** The Vault's files, newest first, at most cap; the count. Notes are none. */
int sg_app_files_list(sg_app_file_t *out, int cap);

/** How long it is as it is read. clean: without the details (only pictures
 *  and videos have any; every other file is read as it is). stop is asked at
 *  least every 20 ms while this waits; true: NOT_NOW. */
int sg_app_file_size(uint32_t id, bool clean, uint64_t *size, bool (*stop)(void *ctx), void *ctx);
int sg_app_file_read(uint32_t id, bool clean, uint64_t off, uint8_t *buf, size_t n, bool (*stop)(void *ctx), void *ctx);

/** The open file is closed, its buffers are wiped */
void sg_app_file_close(void);

#ifdef __cplusplus
}
#endif

#endif /* SG_APP_FILES_H */
