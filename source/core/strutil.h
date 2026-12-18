/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 *
 * String, path and formatting helpers.
 */
#ifndef GS_STRUTIL_H
#define GS_STRUTIL_H

#include <stddef.h>
#include <stdint.h>
#include <time.h>

/* Copies src into dst (size bytes) and always terminates it. Returns 0, or
 * GS_EINVAL if src was truncated. */
int gs_strlcpy(char *dst, const char *src, size_t size);

/* dst = a "/" b, without duplicate separators. Either part may be empty.
 * Returns GS_EINVAL if the result does not fit. */
int gs_path_join(char *dst, size_t size, const char *a, const char *b);

/* Returns the last component of path. */
const char *gs_path_base(const char *path);

/* Writes the directory part of path into dst ("" for a bare name). */
int gs_path_dir(char *dst, size_t size, const char *path);

/* ASCII case-insensitive comparisons (game names follow FAT/SMB rules). */
int gs_strcasecmp(const char *a, const char *b);
int gs_has_suffix_ci(const char *s, const char *suffix);

/* Lowercases ASCII letters in place. */
void gs_str_lower(char *s);

/* "12.3 GB" style, with base 1000 units as the requirement shows. */
void gs_format_size(char *dst, size_t size, uint64_t bytes);

/* "1:02:03" or "02:03". */
void gs_format_duration(char *dst, size_t size, uint64_t seconds);

/* ISO 8601 UTC ("2026-12-11T10:00:00Z") and the trash folder stamp
 * ("20261211-100000"). */
void gs_format_iso_time(char *dst, size_t size, time_t t);
void gs_format_stamp(char *dst, size_t size, time_t t);

/* Monotonic milliseconds. */
uint64_t gs_now_ms(void);

#endif /* GS_STRUTIL_H */
