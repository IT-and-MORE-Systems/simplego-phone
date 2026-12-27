/**
 * SimpleGo - ui_app_px.h
 * Apps 18: the P4's pixel engine (PPA) for an App's page (SDK 3, pixels())
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef UI_APP_PX_H
#define UI_APP_PX_H

#include <stdbool.h>
#include <stdint.h>
#include "sg_app.h"

/** One job, or NULL: wait for those put off. False: not done. LVGL task. */
bool ui_app_px(const sg_app_pixels_t *job);

/** The page goes: waits for what runs and gives the engine back */
void ui_app_px_close(void);

/** Test builds: jobs and the time spent on them since the last call */
void ui_app_px_stats(uint32_t *jobs, uint32_t *us);

#endif /* UI_APP_PX_H */
