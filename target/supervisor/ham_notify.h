/* HAM-2: HAM notifies the supervisor by pulse when an AI instance dies or
 * misses its heartbeat (see ham_notify.c).
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0 */
#ifndef CANARY_HAM_NOTIFY_H
#define CANARY_HAM_NOTIFY_H

void ham_notify_init(void);
/* Attach the notification for the entity canary_ai_<ver>: pulse `code` on
 * channel `chid` of this process, value slot | kind << 8 (1 death, 2 heartbeat). 0 on success, -1 if HAM or the entity is not there yet. */
int ham_notify_attach(int slot, const char *ver, int chid, int code);
void ham_notify_detach(int slot);
void ham_notify_fini(void);

#endif
