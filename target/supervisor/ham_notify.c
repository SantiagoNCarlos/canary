/* HAM-2 placeholder: no notification yet (the supervisor still detects every
 * failure itself, in the same tick). Copyright 2026 The Canary authors.
 * SPDX-License-Identifier: Apache-2.0 */
#include "ham_notify.h"

void ham_notify_init(void) {}
int ham_notify_attach(int slot, const char *ver, int chid)
{
    (void)slot;
    (void)ver;
    (void)chid;
    return -1;
}
void ham_notify_detach(int slot) { (void)slot; }
void ham_notify_fini(void) {}
