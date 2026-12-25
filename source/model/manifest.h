/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 *
 * Per-copy integrity record: every file of a game with its size and MD5,
 * written while the copy is transferred.
 */
#ifndef GS_MANIFEST_H
#define GS_MANIFEST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "../vfs/vfs.h"

typedef struct gs_mfile {
    char path[GS_PATH_MAX]; /* relative to the root, e.g. "nx2-relink/x/romfs.bin" */
    uint64_t size;
    char md5[33];           /* lowercase hex, "" if unknown */
} gs_mfile;

typedef struct gs_manifest {
    char name[GS_NAME_MAX];
    char updated[32];       /* ISO 8601 UTC */
    char source[16];        /* "upload", "download" or "scan" */
    bool deleted;           /* game deleted on both sides, only saves listed */
    char deleted_at[32];    /* ISO 8601 UTC */
    char title[GS_NAME_MAX]; /* deleted games: title from the NRO, "" if unknown */
    gs_mfile *files;
    size_t count, cap;
} gs_manifest;

gs_manifest *gs_manifest_new(const char *name);
void gs_manifest_free(gs_manifest *m);
/* Adds or replaces the entry for path (case-insensitive). */
int gs_manifest_set(gs_manifest *m, const char *path, uint64_t size, const char *md5);
const gs_mfile *gs_manifest_find(const gs_manifest *m, const char *path);
void gs_manifest_remove(gs_manifest *m, const char *path);

/* Files whose content defines the game: the NRO, romfs, modules.bin and mods
 * (nx2-flow: everything in nx2-flow/games). Saves and logs
 * change on every run and are only copied. */
bool gs_manifest_is_content(const char *path);

char *gs_manifest_to_json(const gs_manifest *m);
gs_manifest *gs_manifest_from_json(const char *text, size_t size);

/* "<dir>/<lowercase name>.json" */
int gs_manifest_path(char *dst, size_t size, const char *dir, const char *name);
/* GS_ENOENT if there is none. */
int gs_manifest_load(gs_vfs *fs, const char *dir, const char *name, gs_manifest **out);
int gs_manifest_save(gs_vfs *fs, const char *dir, const gs_manifest *m);
int gs_manifest_delete(gs_vfs *fs, const char *dir, const char *name);

/* True if the content files of a and b are the same (by size and MD5). */
bool gs_manifest_same_content(const gs_manifest *a, const gs_manifest *b);

#endif /* GS_MANIFEST_H */
