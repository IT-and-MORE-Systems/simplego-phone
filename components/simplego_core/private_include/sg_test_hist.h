/**
 * SimpleGo - sg_test_hist.h
 * Phone 38, test builds: what is stored, for a comparison with the other
 * side (core/sg_test_hist.c).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_TEST_HIST_H
#define SG_TEST_HIST_H

#include <stdbool.h>

/** True if line was one of "hist ...", "note ...", "edit ...", "del ...",
 *  "react ...", "clear ..." */
bool sg_test_hist_line(const char *line);

/** App Task: a "hist" that was asked for */
void sg_test_hist_run(void);

#endif /* SG_TEST_HIST_H */
