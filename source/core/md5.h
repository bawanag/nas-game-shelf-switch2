/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 *
 * MD5 (RFC 1321), used to check transferred files. Not for security.
 */
#ifndef GS_MD5_H
#define GS_MD5_H

#include <stddef.h>
#include <stdint.h>

typedef struct gs_md5 {
    uint32_t state[4];
    uint64_t length;      /* bytes hashed so far */
    uint8_t buffer[64];
} gs_md5;

void gs_md5_init(gs_md5 *ctx);
void gs_md5_update(gs_md5 *ctx, const void *data, size_t size);
void gs_md5_final(gs_md5 *ctx, uint8_t digest[16]);

/* Writes 32 lowercase hex digits and a terminator to out. */
void gs_md5_hex(const uint8_t digest[16], char out[33]);

#endif /* GS_MD5_H */
