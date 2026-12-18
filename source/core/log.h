/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 *
 * Line-based log file. Every line is flushed so that the log survives a
 * crash. Never pass passwords to these functions.
 */
#ifndef GS_LOG_H
#define GS_LOG_H

#include <stdarg.h>

typedef enum gs_log_level {
    GS_LOG_DEBUG,
    GS_LOG_INFO,
    GS_LOG_WARN,
    GS_LOG_ERROR,
} gs_log_level;

/* Opens path for writing; an existing file is first renamed to prev_path.
 * Either may be NULL: a NULL path logs to stderr. */
int gs_log_open(const char *path, const char *prev_path);
void gs_log_close(void);
void gs_log_set_level(gs_log_level level);

void gs_log(gs_log_level level, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

#define GS_LOGD(...) gs_log(GS_LOG_DEBUG, __VA_ARGS__)
#define GS_LOGI(...) gs_log(GS_LOG_INFO, __VA_ARGS__)
#define GS_LOGW(...) gs_log(GS_LOG_WARN, __VA_ARGS__)
#define GS_LOGE(...) gs_log(GS_LOG_ERROR, __VA_ARGS__)

#endif /* GS_LOG_H */
