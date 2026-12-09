/*
 * log.c - see log.h.
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#include "log.h"

#include <stdio.h>
#include <string.h>

slog2_buffer_t g_log;

int log_init(const char *proc)
{
    static char name[64];
    slog2_buffer_set_config_t cfg;
    memset(&cfg, 0, sizeof cfg);
    snprintf(name, sizeof name, "canary_%s", proc);
    cfg.num_buffers = 1;
    cfg.buffer_set_name = name;
    cfg.verbosity_level = SLOG2_INFO;
    cfg.buffer_config[0].buffer_name = "main";
    cfg.buffer_config[0].num_pages = 16;
    if (slog2_register(&cfg, &g_log, 0) == -1) {
        return -1;
    }
    slog2_set_default_buffer(g_log);
    return 0;
}
