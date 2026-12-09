/*
 * status.h - text status of the whole system from shared memory (plant,
 * supervisor, eval thread). Used by canary_stat and by model_mgr's
 * /dev/canary/status (MM-1), so both print the same thing.
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef CANARY_STATUS_H
#define CANARY_STATUS_H

#include <stddef.h>

/* Format the status into buf (always NUL-terminated). Returns the length. */
size_t status_format(char *buf, size_t n, int n_events);

const char *status_mode_name(unsigned mode);

#endif /* CANARY_STATUS_H */
