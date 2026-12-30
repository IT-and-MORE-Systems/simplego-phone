/**
 * SimpleGo - sg_rec_form.h
 * The form of a sealed profile record (Phone 39): filled up to one of a few
 * lengths before it is sealed, so that its length does not tell its kind.
 *
 * Until Phone 38 a record was its data plus 40 bytes. Kinds that exist once
 * per profile had a length of their own, and one that was there twice, or the
 * 76 bytes of the emergency calculation's record, told whoever read the flash
 * that there is an emergency profile.
 *
 * Inside the seal: the data's length (2 bytes, little endian), the data,
 * zeros. In flash: nonce 24 | ciphertext | tag 16, together one of the
 * lengths below. The associated data of this form is "2:" and the stored
 * name, that of the old one the stored name alone, so neither can be taken
 * for the other. A record of the old form is read as before.
 *
 * The lengths were chosen by what a contact takes, because a contact's
 * records are the many (docs/security/profiles-and-keys.md, section 7): small
 * ones, addresses, ratchet and handshake, a post-quantum public key or
 * ciphertext, its secret key; then what is there once per profile. A length is
 * a multiple of 32, the entry of an NVS page.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_REC_FORM_H
#define SG_REC_FORM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define SG_REC_SEAL     (24 + 16)       /* nonce and tag */
#define SG_REC_LEN      2
#define SG_REC_DATA_MAX 0xffffu
#define SG_REC_AD       "2:"            /* before the stored name */

/** The stored length of a record of len bytes of data. */
static inline size_t sg_rec_size(size_t len)
{
    static const uint16_t to[] = { 96, 352, 608, 1216, 1824, 3072 };
    size_t n = SG_REC_SEAL + SG_REC_LEN + len;
    for (size_t i = 0; i < sizeof(to) / sizeof(to[0]); i++) {
        if (n <= to[i]) return to[i];
    }
    return (n + 1023) / 1024 * 1024;
}

/** true if n is a length this form gives (a record of the old form may have
 *  such a length by chance: then it tells nothing either). */
static inline bool sg_rec_size_ok(size_t n)
{
    return n > SG_REC_SEAL + SG_REC_LEN && sg_rec_size(n - SG_REC_SEAL - SG_REC_LEN) == n;
}

/** What is sealed, into p (sg_rec_size(len) - SG_REC_SEAL bytes). */
static inline void sg_rec_fill(uint8_t *p, const void *data, size_t len)
{
    size_t all = sg_rec_size(len) - SG_REC_SEAL;
    memmove(p + SG_REC_LEN, data, len);
    p[0] = (uint8_t)len;
    p[1] = (uint8_t)(len >> 8);
    memset(p + SG_REC_LEN + len, 0, all - SG_REC_LEN - len);
}

/** The data in what was sealed (n bytes); NULL if its length cannot be. */
static inline uint8_t *sg_rec_data(uint8_t *p, size_t n, size_t *len)
{
    if (n < SG_REC_LEN) return NULL;
    size_t l = (size_t)p[0] | (size_t)p[1] << 8;
    if (l > n - SG_REC_LEN) return NULL;
    *len = l;
    return p + SG_REC_LEN;
}

#endif /* SG_REC_FORM_H */
