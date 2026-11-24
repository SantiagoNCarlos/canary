/* HAM liveness for ctrl_ai (HAM-1), see ham_hb.c.
 * Copyright 2026 The Canary authors. SPDX-License-Identifier: Apache-2.0 */
#ifndef CANARY_HAM_HB_H
#define CANARY_HAM_HB_H

#include <stdint.h>

/* Self-attach as canary_ai_<ver> with a heartbeat of hb_ns (>= HAMHBEATMIN),
 * restart on death with restart_line, SIGKILL after miss_high missed beats.
 * Returns 0 on a fresh attach, 1 if this instance replaced a previous one
 * (it was restarted by HAM), -1 if HAM is not reachable (errno set). */
int ham_hb_attach(const char *ver, const char *restart_line, uint64_t hb_ns, int miss_low, int miss_high);

/* Send one heartbeat (no-op when not attached). */
void ham_hb_beat(void);

/* Clean detach (a stopped instance must not be restarted). */
void ham_hb_detach(void);

#endif /* CANARY_HAM_HB_H */
