/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 *
 * Reads the title, version and icon from a homebrew NRO's asset section
 * (ASET) without reading the whole file.
 */
#ifndef GS_NRO_H
#define GS_NRO_H

#include <stddef.h>
#include <stdint.h>

#include "../vfs/vfs.h"

#define GS_NRO_ICON_MAX (512 * 1024)

typedef struct gs_nro_info {
    char title[0x201];
    char author[0x101];
    char version[0x11];
    uint8_t *icon;        /* JPEG, malloc'd, may be NULL */
    size_t icon_size;
} gs_nro_info;

/* Parses an NRO in memory (tests) or on a file system. GS_EINVAL if it is
 * not an NRO; a missing ASET section is not an error (fields stay empty). */
int gs_nro_parse_header(const uint8_t *head, size_t size, uint64_t *nro_size);
int gs_nro_read(gs_vfs *fs, const char *path, gs_nro_info *out);
void gs_nro_info_free(gs_nro_info *info);

#endif /* GS_NRO_H */
