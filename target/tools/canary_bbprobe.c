/*
 * canary_bbprobe - try to map the black box ring read-only and print its head;
 * exit 0 if it could. Used by test_bb.sh to show that an unprivileged uid
 * cannot open /canary_bb (0600 root).
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "canary_bb.h"
#include "canary_msg.h"

int main(void)
{
    int fd = shm_open(CANARY_SHM_BB, O_RDONLY, 0);
    if (fd == -1) {
        printf("canary_bbprobe: shm_open(%s): %s\n", CANARY_SHM_BB, strerror(errno));
        return 1;
    }
    const canary_bb_t *bb = mmap(NULL, BB_SHM_SIZE(BB_RECORDS), PROT_READ, MAP_SHARED, fd, 0);
    close(fd);
    if (bb == MAP_FAILED) {
        printf("canary_bbprobe: mmap: %s\n", strerror(errno));
        return 1;
    }
    printf("canary_bbprobe: head %llu\n", (unsigned long long)atomic_load(&((canary_bb_t *)bb)->head));
    return 0;
}
