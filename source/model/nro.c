/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 *
 * Layout (switchbrew "NRO"): the header has "NRO0" at 0x10 and the image
 * size at 0x18. The asset header follows the image:
 *   0x00 "ASET", 0x04 version, 0x08 icon {u64 offset, u64 size},
 *   0x18 nacp {offset, size}, 0x28 romfs {offset, size}
 * with offsets relative to the asset header. The NACP starts with 16 title
 * entries of 0x300 bytes (name 0x200, author 0x100); the display version is
 * at 0x3060.
 */
#include "nro.h"

#include <stdlib.h>
#include <string.h>

#include "../core/strutil.h"

#define NRO_HEADER_SIZE 0x80
#define ASET_HEADER_SIZE 0x38
#define NACP_SIZE 0x4000
#define NACP_ENTRY_SIZE 0x300
#define NACP_VERSION_OFF 0x3060

/* Preferred NACP languages: Simplified Chinese, Traditional Chinese,
 * American English, then whatever is present. */
static const int k_lang_order[] = {14, 13, 0, 1};

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint64_t rd64(const uint8_t *p)
{
    return (uint64_t)rd32(p) | (uint64_t)rd32(p + 4) << 32;
}

int gs_nro_parse_header(const uint8_t *head, size_t size, uint64_t *nro_size)
{
    if (size < NRO_HEADER_SIZE || memcmp(head + 0x10, "NRO0", 4))
        return GS_EINVAL;
    *nro_size = rd32(head + 0x18);
    return *nro_size >= NRO_HEADER_SIZE ? GS_OK : GS_EINVAL;
}

static void copy_field(char *dst, size_t dst_size, const uint8_t *src, size_t src_size)
{
    size_t n = strnlen((const char *)src, src_size);

    if (n >= dst_size)
        n = dst_size - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static void parse_nacp(const uint8_t *nacp, gs_nro_info *out)
{
    size_t i;
    int lang;

    for (i = 0; i < GS_ARRAY_LEN(k_lang_order) && !out->title[0]; i++) {
        const uint8_t *e = nacp + k_lang_order[i] * NACP_ENTRY_SIZE;

        copy_field(out->title, sizeof(out->title), e, 0x200);
        copy_field(out->author, sizeof(out->author), e + 0x200, 0x100);
    }
    for (lang = 0; lang < 16 && !out->title[0]; lang++) {
        const uint8_t *e = nacp + lang * NACP_ENTRY_SIZE;

        copy_field(out->title, sizeof(out->title), e, 0x200);
        copy_field(out->author, sizeof(out->author), e + 0x200, 0x100);
    }
    copy_field(out->version, sizeof(out->version), nacp + NACP_VERSION_OFF, 0x10);
}

int gs_nro_read(gs_vfs *fs, const char *path, gs_nro_info *out)
{
    uint8_t head[NRO_HEADER_SIZE], aset[ASET_HEADER_SIZE];
    uint64_t nro_size, icon_off, icon_size, nacp_off, nacp_size;
    gs_dirent st;
    int rc;

    memset(out, 0, sizeof(*out));
    rc = gs_vfs_stat(fs, path, &st);
    if (rc)
        return rc;
    rc = gs_vfs_read_at(fs, path, 0, head, sizeof(head));
    if (rc)
        return rc == GS_EIO ? GS_EINVAL : rc;
    rc = gs_nro_parse_header(head, sizeof(head), &nro_size);
    if (rc)
        return rc;
    if (nro_size + ASET_HEADER_SIZE > st.size)
        return GS_OK; /* no assets */
    rc = gs_vfs_read_at(fs, path, nro_size, aset, sizeof(aset));
    if (rc)
        return rc;
    if (memcmp(aset, "ASET", 4))
        return GS_OK;
    icon_off = rd64(aset + 0x08);
    icon_size = rd64(aset + 0x10);
    nacp_off = rd64(aset + 0x18);
    nacp_size = rd64(aset + 0x20);

    if (nacp_size >= NACP_SIZE && nro_size + nacp_off + NACP_SIZE <= st.size) {
        uint8_t *nacp = malloc(NACP_SIZE);

        if (!nacp)
            return GS_ENOMEM;
        rc = gs_vfs_read_at(fs, path, nro_size + nacp_off, nacp, NACP_SIZE);
        if (rc == GS_OK)
            parse_nacp(nacp, out);
        free(nacp);
        if (rc)
            return rc;
    }
    if (icon_size > 0 && icon_size <= GS_NRO_ICON_MAX && nro_size + icon_off + icon_size <= st.size) {
        out->icon = malloc((size_t)icon_size);
        if (!out->icon)
            return GS_ENOMEM;
        rc = gs_vfs_read_at(fs, path, nro_size + icon_off, out->icon, (size_t)icon_size);
        if (rc) {
            gs_nro_info_free(out);
            return rc;
        }
        out->icon_size = (size_t)icon_size;
    }
    return GS_OK;
}

void gs_nro_info_free(gs_nro_info *info)
{
    free(info->icon);
    info->icon = NULL;
    info->icon_size = 0;
}
