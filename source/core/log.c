/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 */
#include "log.h"

#include <pthread.h>
#include <stdio.h>
#include <time.h>

#include "gs_common.h"

static FILE *s_file;
static gs_log_level s_level = GS_LOG_INFO;
static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;

int gs_log_open(const char *path, const char *prev_path)
{
    pthread_mutex_lock(&s_lock);
    if (s_file && s_file != stderr)
        fclose(s_file);
    s_file = NULL;
    if (path) {
        if (prev_path) {
            remove(prev_path);
            rename(path, prev_path);
        }
        s_file = fopen(path, "w");
    }
    pthread_mutex_unlock(&s_lock);
    return (path && !s_file) ? GS_EIO : GS_OK;
}

void gs_log_close(void)
{
    pthread_mutex_lock(&s_lock);
    if (s_file && s_file != stderr)
        fclose(s_file);
    s_file = NULL;
    pthread_mutex_unlock(&s_lock);
}

void gs_log_set_level(gs_log_level level)
{
    s_level = level;
}

void gs_log(gs_log_level level, const char *fmt, ...)
{
    static const char *const names[] = {"D", "I", "W", "E"};
    char stamp[32];
    time_t now;
    struct tm tm;
    va_list ap;
    FILE *out;

    if (level < s_level)
        return;
    now = time(NULL);
    gmtime_r(&now, &tm);
    strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S", &tm);

    pthread_mutex_lock(&s_lock);
    out = s_file ? s_file : stderr;
    fprintf(out, "%s [%s] ", stamp, names[level]);
    va_start(ap, fmt);
    vfprintf(out, fmt, ap);
    va_end(ap);
    fputc('\n', out);
    fflush(out);
    pthread_mutex_unlock(&s_lock);
}
