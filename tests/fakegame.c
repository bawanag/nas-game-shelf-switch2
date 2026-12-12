/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 */
#include "fakegame.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../source/core/strutil.h"

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void wr64(uint8_t *p, uint64_t v)
{
    wr32(p, (uint32_t)v);
    wr32(p + 4, (uint32_t)(v >> 32));
}

uint8_t *fake_nro(const char *title, const char *version, size_t *size)
{
    const size_t image = 0x1000, aset = 0x38, icon = 64, nacp = 0x4000;
    size_t total = image + aset + icon + nacp;
    uint8_t *b = calloc(1, total);

    memcpy(b + 0x10, "NRO0", 4);
    wr32(b + 0x18, (uint32_t)image);
    memcpy(b + image, "ASET", 4);
    wr64(b + image + 0x08, aset);
    wr64(b + image + 0x10, icon);
    wr64(b + image + 0x18, aset + icon);
    wr64(b + image + 0x20, nacp);
    b[image + aset] = 0xFF;
    b[image + aset + 1] = 0xD8;
    /* Title in American English only, to exercise the language fallback. */
    strncpy((char *)b + image + aset + icon, title, 0x1FF);
    strncpy((char *)b + image + aset + icon + 0x3060, version, 0x0F);
    *size = total;
    return b;
}

int fake_game(gs_vfs *fs, const char *name, int parts, size_t part_size)
{
    char p[GS_PATH_MAX];
    uint8_t *buf;
    size_t n;
    int i, rc;

    buf = fake_nro(name, "1.0.0", &n);
    snprintf(p, sizeof(p), "%s/%s%s", GS_DIR_NRO, name, GS_NRO_EXT);
    rc = gs_vfs_write_all(fs, p, buf, n);
    free(buf);
    if (rc)
        return rc;
    buf = malloc(part_size ? part_size : 1);
    for (n = 0; n < part_size; n++)
        buf[n] = (uint8_t)(n * 7 + (unsigned char)name[0]);
    for (i = 0; i < (parts ? parts : 1); i++) {
        if (parts)
            snprintf(p, sizeof(p), "%s/%s/romfs.bin.%02d", GS_DIR_DATA, name, i);
        else
            snprintf(p, sizeof(p), "%s/%s/romfs.bin", GS_DIR_DATA, name);
        rc = gs_vfs_write_all(fs, p, buf, part_size);
        if (rc)
            break;
    }
    free(buf);
    if (rc)
        return rc;
    snprintf(p, sizeof(p), "%s/%s/save/slot0.bin", GS_DIR_DATA, name);
    rc = gs_vfs_write_all(fs, p, "SAVE", 4);
    if (rc)
        return rc;
    snprintf(p, sizeof(p), "%s/%s/log.txt", GS_DIR_DATA, name);
    return gs_vfs_write_all(fs, p, "log\n", 4);
}
