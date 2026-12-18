/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 *
 * Backend-independent helpers.
 */
#include "vfs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../core/strutil.h"
#include "../model/config.h"

int64_t gs_file_read(gs_file *f, void *buf, size_t size)
{
    return f->fs->ops->read(f, buf, size);
}

int gs_file_write(gs_file *f, const void *buf, size_t size)
{
    return f->fs->ops->write(f, buf, size);
}

int gs_file_close(gs_file *f)
{
    return f ? f->fs->ops->close(f) : GS_OK;
}

void gs_vfs_destroy(gs_vfs *fs)
{
    if (fs)
        fs->ops->destroy(fs);
}

gs_vfs *gs_vfs_remote_create(const gs_remote_config *cfg, int *err, char *detail, size_t detail_size)
{
    if (detail && detail_size)
        detail[0] = '\0';
    switch (cfg->type) {
    case GS_REMOTE_SMB:
        return gs_vfs_smb_create(cfg, err, detail, detail_size);
    case GS_REMOTE_FTP:
        return gs_vfs_ftp_create(cfg, err, detail, detail_size);
    }
    *err = GS_EINVAL;
    return NULL;
}

bool gs_vfs_exists(gs_vfs *fs, const char *path)
{
    gs_dirent st;

    return gs_vfs_stat(fs, path, &st) == GS_OK;
}

int gs_vfs_mkdirs(gs_vfs *fs, const char *path)
{
    char buf[GS_PATH_MAX];
    gs_dirent st;
    char *p;
    int rc;

    if (gs_strlcpy(buf, path, sizeof(buf)))
        return GS_EINVAL;
    if (!buf[0])
        return GS_OK;
    if (gs_vfs_stat(fs, buf, &st) == GS_OK)
        return st.is_dir ? GS_OK : GS_EEXIST;
    for (p = buf + 1; *p; p++) {
        if (*p != '/')
            continue;
        *p = '\0';
        if (gs_vfs_stat(fs, buf, &st) != GS_OK) {
            rc = gs_vfs_mkdir(fs, buf);
            if (rc && rc != GS_EEXIST)
                return rc;
        }
        *p = '/';
    }
    rc = gs_vfs_mkdir(fs, buf);
    return rc == GS_EEXIST ? GS_OK : rc;
}

struct name_list {
    gs_dirent *items;
    size_t count, cap;
};

static int collect_cb(void *user, const gs_dirent *e)
{
    struct name_list *l = user;

    if (!strcmp(e->name, ".") || !strcmp(e->name, ".."))
        return 0;
    if (l->count == l->cap) {
        size_t cap = l->cap ? l->cap * 2 : 16;
        gs_dirent *n = realloc(l->items, cap * sizeof(*n));

        if (!n)
            return GS_ENOMEM;
        l->items = n;
        l->cap = cap;
    }
    l->items[l->count++] = *e;
    return 0;
}

int gs_vfs_rmtree(gs_vfs *fs, const char *path)
{
    struct name_list l = {0};
    gs_dirent st;
    size_t i;
    int rc;

    rc = gs_vfs_stat(fs, path, &st);
    if (rc == GS_ENOENT)
        return GS_OK;
    if (rc)
        return rc;
    if (!st.is_dir)
        return gs_vfs_remove(fs, path);

    rc = gs_vfs_list(fs, path, collect_cb, &l);
    for (i = 0; rc == GS_OK && i < l.count; i++) {
        char child[GS_PATH_MAX];

        if (gs_path_join(child, sizeof(child), path, l.items[i].name)) {
            rc = GS_EINVAL;
            break;
        }
        rc = l.items[i].is_dir ? gs_vfs_rmtree(fs, child) : gs_vfs_remove(fs, child);
        if (rc == GS_ENOENT)
            rc = GS_OK;
    }
    free(l.items);
    if (rc)
        return rc;
    rc = gs_vfs_rmdir(fs, path);
    return rc == GS_ENOENT ? GS_OK : rc;
}

int gs_vfs_move(gs_vfs *fs, const char *path, const char *to)
{
    char parent[GS_PATH_MAX];
    int rc;

    if (gs_path_dir(parent, sizeof(parent), to))
        return GS_EINVAL;
    rc = gs_vfs_mkdirs(fs, parent);
    if (rc)
        return rc;
    return gs_vfs_rename(fs, path, to);
}

int gs_vfs_read_all(gs_vfs *fs, const char *path, size_t max, uint8_t **data, size_t *size)
{
    gs_dirent st;
    gs_file *f;
    uint8_t *buf;
    size_t got = 0;
    int rc;

    *data = NULL;
    *size = 0;
    rc = gs_vfs_stat(fs, path, &st);
    if (rc)
        return rc;
    if (st.is_dir || st.size > max)
        return GS_EINVAL;
    buf = malloc((size_t)st.size + 1);
    if (!buf)
        return GS_ENOMEM;
    rc = gs_vfs_open_read(fs, path, 0, &f);
    if (rc) {
        free(buf);
        return rc;
    }
    while (got < st.size) {
        int64_t n = gs_file_read(f, buf + got, (size_t)st.size - got);

        if (n <= 0) {
            rc = n < 0 ? (int)n : GS_EIO;
            break;
        }
        got += (size_t)n;
    }
    gs_file_close(f);
    if (rc) {
        free(buf);
        return rc;
    }
    buf[got] = '\0';
    *data = buf;
    *size = got;
    return GS_OK;
}

int gs_vfs_read_at(gs_vfs *fs, const char *path, uint64_t offset, void *buf, size_t size)
{
    gs_file *f;
    size_t got = 0;
    int rc = gs_vfs_open_read(fs, path, offset, &f);

    if (rc)
        return rc;
    while (got < size) {
        int64_t n = gs_file_read(f, (uint8_t *)buf + got, size - got);

        if (n <= 0) {
            rc = n < 0 ? (int)n : GS_EIO;
            break;
        }
        got += (size_t)n;
    }
    gs_file_close(f);
    return rc;
}

int gs_vfs_write_all(gs_vfs *fs, const char *path, const void *data, size_t size)
{
    char tmp[GS_PATH_MAX], parent[GS_PATH_MAX];
    gs_file *f;
    int rc, crc;

    if (snprintf(tmp, sizeof(tmp), "%s%s", path, GS_TMP_EXT) >= (int)sizeof(tmp))
        return GS_EINVAL;
    if (gs_path_dir(parent, sizeof(parent), path) == GS_OK && parent[0]) {
        rc = gs_vfs_mkdirs(fs, parent);
        if (rc)
            return rc;
    }
    rc = gs_vfs_open_write(fs, tmp, 0, &f);
    if (rc)
        return rc;
    rc = size ? gs_file_write(f, data, size) : GS_OK;
    crc = gs_file_close(f);
    if (!rc)
        rc = crc;
    if (rc) {
        gs_vfs_remove(fs, tmp);
        return rc;
    }
    /* Not every backend replaces on rename: remove the old file first. A
     * crash in between leaves only the .gshelf.tmp, which readers check. */
    gs_vfs_remove(fs, path);
    rc = gs_vfs_rename(fs, tmp, path);
    if (rc)
        gs_vfs_remove(fs, tmp);
    return rc;
}
