/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 */
#include "strutil.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "gs_common.h"

const char *gs_strerror(int err)
{
    switch (err) {
    case GS_OK: return "OK";
    case GS_ENOENT: return "Not found";
    case GS_EEXIST: return "Already exists";
    case GS_EACCES: return "Permission denied";
    case GS_EAUTH: return "Authentication failed (wrong username or password)";
    case GS_EHOST: return "Host unreachable";
    case GS_ENET: return "Network connection lost";
    case GS_ENOSPC: return "No space left";
    case GS_EIO: return "I/O error";
    case GS_ENOTSUP: return "Not supported";
    case GS_EINVAL: return "Invalid argument";
    case GS_ENOMEM: return "Out of memory";
    case GS_ECANCELED: return "Cancelled";
    case GS_EVERIFY: return "Verification failed";
    case GS_EBUSY: return "Locked by another device";
    case GS_ENOSHARE: return "Share or path not found";
    case GS_EINUSE: return "File in use on the NAS";
    default: return "Error";
    }
}

int gs_strlcpy(char *dst, const char *src, size_t size)
{
    size_t len = strlen(src);

    if (size == 0)
        return GS_EINVAL;
    if (len >= size) {
        memcpy(dst, src, size - 1);
        dst[size - 1] = '\0';
        return GS_EINVAL;
    }
    memcpy(dst, src, len + 1);
    return GS_OK;
}

int gs_path_join(char *dst, size_t size, const char *a, const char *b)
{
    size_t la, lb;
    char tmp[GS_PATH_MAX * 2];

    while (*b == '/')
        b++;
    la = strlen(a);
    while (la > 0 && a[la - 1] == '/')
        la--;
    lb = strlen(b);
    if (la + lb + 2 > sizeof(tmp))
        return GS_EINVAL;
    memcpy(tmp, a, la);
    if (la && lb)
        tmp[la++] = '/';
    memcpy(tmp + la, b, lb);
    tmp[la + lb] = '\0';
    return gs_strlcpy(dst, tmp, size);
}

const char *gs_path_base(const char *path)
{
    const char *slash = strrchr(path, '/');

    return slash ? slash + 1 : path;
}

int gs_path_dir(char *dst, size_t size, const char *path)
{
    const char *slash = strrchr(path, '/');
    size_t len = slash ? (size_t)(slash - path) : 0;

    if (len >= size)
        return GS_EINVAL;
    memcpy(dst, path, len);
    dst[len] = '\0';
    return GS_OK;
}

int gs_strcasecmp(const char *a, const char *b)
{
    for (;; a++, b++) {
        int ca = tolower((unsigned char)*a);
        int cb = tolower((unsigned char)*b);

        if (ca != cb || !ca)
            return ca - cb;
    }
}

int gs_has_suffix_ci(const char *s, const char *suffix)
{
    size_t ls = strlen(s), lx = strlen(suffix);

    return ls >= lx && gs_strcasecmp(s + ls - lx, suffix) == 0;
}

void gs_str_lower(char *s)
{
    for (; *s; s++)
        *s = (char)tolower((unsigned char)*s);
}

void gs_format_size(char *dst, size_t size, uint64_t bytes)
{
    static const char *const units[] = {"B", "KB", "MB", "GB", "TB", "PB"};
    double v = (double)bytes;
    unsigned u = 0;

    while (v >= 1000.0 && u + 1 < GS_ARRAY_LEN(units)) {
        v /= 1000.0;
        u++;
    }
    if (u == 0)
        snprintf(dst, size, "%llu B", (unsigned long long)bytes);
    else
        snprintf(dst, size, "%.1f %s", v, units[u]);
}

void gs_format_duration(char *dst, size_t size, uint64_t seconds)
{
    unsigned h = (unsigned)(seconds / 3600), m = (unsigned)(seconds / 60 % 60),
             s = (unsigned)(seconds % 60);

    if (h)
        snprintf(dst, size, "%u:%02u:%02u", h, m, s);
    else
        snprintf(dst, size, "%02u:%02u", m, s);
}

void gs_format_iso_time(char *dst, size_t size, time_t t)
{
    struct tm tm;

    gmtime_r(&t, &tm);
    strftime(dst, size, "%Y-%m-%dT%H:%M:%SZ", &tm);
}

void gs_format_stamp(char *dst, size_t size, time_t t)
{
    struct tm tm;

    gmtime_r(&t, &tm);
    strftime(dst, size, "%Y%m%d-%H%M%S", &tm);
}

uint64_t gs_now_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}
