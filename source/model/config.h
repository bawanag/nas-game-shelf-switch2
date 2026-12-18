/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 *
 * The remote settings and their file, config/nasgameshelf/config.json.
 */
#ifndef GS_CONFIG_H
#define GS_CONFIG_H

#include <stdbool.h>

#include "../core/gs_common.h"

typedef enum gs_remote_type {
    GS_REMOTE_SMB = 0,
    GS_REMOTE_FTP = 1,
} gs_remote_type;

/* The remote as the user typed it, plus the parsed parts. */
struct gs_remote_config {
    gs_remote_type type;
    char url[GS_PATH_MAX];      /* \\host\share\path, smb://host/share/path or ftp://host[:port]/path */
    char username[128];
    char password[128];         /* plain text in memory only */

    /* Filled by gs_remote_parse_url. */
    char host[128];
    unsigned port;              /* 0 = protocol default */
    char share[128];            /* SMB only */
    char path[GS_PATH_MAX];     /* root on the server, without leading/trailing "/" */
};
typedef struct gs_remote_config gs_remote_config;

typedef struct gs_config {
    bool configured;            /* a remote was saved */
    gs_remote_config remote;
    char device_id[40];         /* random, identifies this console in the remote lock */
    bool strict_verify;         /* read back after writing (off by default) */
} gs_config;

/* Parses cfg->url for cfg->type into host, port, share and path. */
int gs_remote_parse_url(gs_remote_config *cfg);

/* Loads path; a missing file gives defaults (not configured) and GS_ENOENT. */
int gs_config_load(gs_config *cfg, const char *path);
/* Writes path atomically. The password is stored obfuscated, not encrypted. */
int gs_config_save(const gs_config *cfg, const char *path);
void gs_config_defaults(gs_config *cfg);

/* Exposed for tests. */
int gs_obfuscate(const char *plain, char *out, size_t out_size);
int gs_deobfuscate(const char *text, char *out, size_t out_size);

#endif /* GS_CONFIG_H */
