/**
 * SimpleGo - sg_app_http_int.h
 * Apps 19: the core's side of sg_app_http.h.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_APP_HTTP_INT_H
#define SG_APP_HTTP_INT_H

#include <stdbool.h>
#include <stdint.h>

/** The core resets (a lock): every stream is shut down already; the tasks
 *  end and their memory goes. False: one did not end in time. */
bool sg_app_http_end(uint32_t timeout_ms);

#endif /* SG_APP_HTTP_INT_H */
