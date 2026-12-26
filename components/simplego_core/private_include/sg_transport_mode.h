/**
 * SimpleGo - sg_transport_mode.h
 * Phone 38: the stored transport mode (device keys "tr_mode", "tr_mode2").
 *
 * The user's choice between DIRECT and Tor only. It is written down on every
 * device, DIRECT too, and twice. So a mode that is missing or cannot be read
 * is not DIRECT: it is unknown, and unknown never leads to a connection with
 * the device's own address.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_TRANSPORT_MODE_H
#define SG_TRANSPORT_MODE_H

#include <stdbool.h>
#include "sg_transport.h"

/** The stored mode in *m: true. False: not known, *m is TOR_STRICT, which
 *  opens nothing directly. A device of an older firmware that never chose
 *  one is DIRECT. */
bool sg_transport_mode_load(sg_transport_mode_t *m);

/** Store the mode the user chose. */
bool sg_transport_mode_save(sg_transport_mode_t m);

/** Before the first second copies of the key store are written
 *  (sg_profile.c, sg_profile_has_copies): the mode is written down.
 *  False: it is not, so they have to wait. */
bool sg_transport_mode_settle(void);

#endif /* SG_TRANSPORT_MODE_H */
