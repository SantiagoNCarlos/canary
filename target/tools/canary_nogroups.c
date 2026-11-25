/*
 * canary_nogroups - run a command with an empty supplementary group list.
 *
 * Used to start HAM (ISO-1): HAM restarts a ctrl_ai with the instance's uid but
 * with HAM's own supplementary groups, and a root shell has group 0. Started
 * through this wrapper, HAM (still root) has no supplementary group, so a
 * restarted instance has none either.
 *
 * Usage: canary_nogroups <absolute path> [args...]
 *
 * Copyright 2026 The Canary authors. SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: canary_nogroups <path> [args...]\n");
        return 2;
    }
    if (setgroups(0, NULL) == -1) {
        fprintf(stderr, "canary_nogroups: setgroups: %s\n", strerror(errno));
        return 1;
    }
    execv(argv[1], argv + 1);
    fprintf(stderr, "canary_nogroups: %s: %s\n", argv[1], strerror(errno));
    return 127;
}
