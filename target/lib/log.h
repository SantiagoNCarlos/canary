/*
 * log.h - slog2 logging for Canary processes. Each process registers a buffer
 * set named "canary_<proc>" so `make logs` (slog2info) can filter on it.
 *
 * slog2_register() / slog2f():
 *   https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/s/slog2_register.html
 *   https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/s/slog2f.html
 * slog2 writes into a shared-memory ring without blocking on I/O, so it is the
 * only logging allowed inside the 10 ms loop (and only for events, not every tick).
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef CANARY_LOG_H
#define CANARY_LOG_H

#include <sys/slog2.h>

/* Register "canary_<proc>" (one 16-page buffer). 0 on success. */
int log_init(const char *proc);

extern slog2_buffer_t g_log;

#define LOGI(...) slog2f(g_log, 0, SLOG2_INFO, __VA_ARGS__)
#define LOGW(...) slog2f(g_log, 0, SLOG2_WARNING, __VA_ARGS__)
#define LOGE(...) slog2f(g_log, 0, SLOG2_ERROR, __VA_ARGS__)

#endif /* CANARY_LOG_H */
