/*
 * canary_cmd - send a lifecycle command to the supervisor (test helper; the
 * shell interface is /dev/canary/deploy and /dev/canary/rollback, MM-1/MM-2).
 *
 * Usage: canary_cmd shadow <ver>     evaluate canary/ai/<ver> in shadow
 *        canary_cmd rollback         roll the active model back
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdio.h>
#include <string.h>

#include "canary_msg.h"
#include "ipc.h"

int main(int argc, char **argv)
{
    int e;
    if (argc == 3 && strcmp(argv[1], "shadow") == 0) {
        e = ipc_sup_cmd(CANARY_SUP_CMD_SET_SHADOW, argv[2]);
    } else if (argc == 2 && strcmp(argv[1], "rollback") == 0) {
        e = ipc_sup_cmd(CANARY_SUP_CMD_ROLLBACK, NULL);
    } else {
        fprintf(stderr, "usage: canary_cmd shadow <ver> | rollback\n");
        return 2;
    }
    if (e) {
        fprintf(stderr, "canary_cmd: %s\n", strerror(e));
        return 1;
    }
    printf("ok\n");
    return 0;
}
