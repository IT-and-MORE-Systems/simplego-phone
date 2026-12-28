/**
 * SimpleGo - p4_pictures.h
 * Phone 38c: the pictures of the Store's App pages outside the program, in the
 * "pictures" partition (tools/gen_pictures_partition.py). Only the file the
 * program was built with is taken. On a board without the partition every
 * picture is in the program and nothing here is used.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#pragma once

#include <stdint.h>

/** A picture: in the program (start, end), or in the partition's file
 *  (start NULL, offset and length). */
typedef struct {
    const uint8_t *start, *end;
    uint32_t off, len;
} p4_pic_src_t;

/** The file of the partition, mapped, if it is the one of this build; NULL if
 *  the partition is missing, cannot be read or holds another file (the log
 *  says which). Checked once, at the first call (at the start, p4_main.c).
 *  With the LVGL lock held. */
const uint8_t *p4_pictures_file(void);
