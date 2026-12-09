/* HAM-1 from outside the model process (see ham_ext.c).
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0 */
#ifndef CANARY_HAM_EXT_H
#define CANARY_HAM_EXT_H

#include <sys/types.h>

/* Watch instance `pid` as canary_ai_<ver>; on death HAM runs `line`. 0 or -1. */
int ham_ext_attach(const char *ver, pid_t pid, const char *line);

/* Stop watching canary_ai_<ver> (before a deliberate stop). */
void ham_ext_detach(const char *ver);

#endif
