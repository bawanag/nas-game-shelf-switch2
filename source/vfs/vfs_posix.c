/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 *
 * Local backend over the C library: the SD card ("sdmc:") on the console,
 * or a directory on a PC for tests.
 */
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include "../core/strutil.h"
#include "vfs.h"

typedef struct posix_fs {
    gs_vfs base;
    char root[GS_PATH_MAX];
} posix_fs;

typedef struct posix_file {
    gs_file base;
    FILE *fp;
} posix_file;

static int map_errno(int e)
{
    switch (e) {
    case ENOENT:
    case ENOTDIR: return GS_ENOENT;
    case EEXIST:
    case ENOTEMPTY: return GS_EEXIST;
    case EACCES:
    case EPERM:
    case EROFS: return GS_EACCES;
    case ENOSPC: return GS_ENOSPC;
    case ENOMEM: return GS_ENOMEM;
    case EINVAL: return GS_EINVAL;
    default: return GS_EIO;
    }
}

static int full_path(posix_fs *fs, const char *path, char *out, size_t size)
{
    /* No root: path is a host path as is ("sdmc:/...", "/tmp/..."). */
    if (!fs->root[0])
        return gs_strlcpy(out, path, size);
    /* "sdmc:" + "/" + path, or "<dir>/" + path. */
    if (fs->root[strlen(fs->root) - 1] == ':')
        return snprintf(out, size, "%s/%s", fs->root, path) < (int)size ? GS_OK : GS_EINVAL;
    return gs_path_join(out, size, fs->root, path);
}

static int p_stat(gs_vfs *v, const char *path, gs_dirent *out)
{
    posix_fs *fs = (posix_fs *)v;
    char full[GS_PATH_MAX];
    struct stat st;

    if (full_path(fs, path, full, sizeof(full)))
        return GS_EINVAL;
    if (stat(full, &st))
        return map_errno(errno);
    memset(out, 0, sizeof(*out));
    gs_strlcpy(out->name, gs_path_base(path), sizeof(out->name));
    out->is_dir = S_ISDIR(st.st_mode);
    out->size = out->is_dir ? 0 : (uint64_t)st.st_size;
    out->mtime = (int64_t)st.st_mtime;
    return GS_OK;
}

static int p_list(gs_vfs *v, const char *dir, gs_list_cb cb, void *user)
{
    posix_fs *fs = (posix_fs *)v;
    char full[GS_PATH_MAX], child[GS_PATH_MAX * 2];
    struct dirent *de;
    DIR *d;
    int rc = GS_OK;

    if (full_path(fs, dir, full, sizeof(full)))
        return GS_EINVAL;
    d = opendir(full);
    if (!d)
        return map_errno(errno);
    while ((de = readdir(d)) != NULL) {
        gs_dirent e;
        struct stat st;

        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
            continue;
        memset(&e, 0, sizeof(e));
        if (gs_strlcpy(e.name, de->d_name, sizeof(e.name)))
            continue;
        snprintf(child, sizeof(child), "%s/%s", full, de->d_name);
        if (stat(child, &st) == 0) {
            e.is_dir = S_ISDIR(st.st_mode);
            e.size = e.is_dir ? 0 : (uint64_t)st.st_size;
            e.mtime = (int64_t)st.st_mtime;
        }
        rc = cb(user, &e);
        if (rc)
            break;
    }
    closedir(d);
    return rc;
}

static int p_open(gs_vfs *v, const char *path, const char *mode, uint64_t offset, gs_file **out)
{
    posix_fs *fs = (posix_fs *)v;
    char full[GS_PATH_MAX];
    posix_file *f;
    FILE *fp;

    if (full_path(fs, path, full, sizeof(full)))
        return GS_EINVAL;
    fp = fopen(full, mode);
    if (!fp)
        return map_errno(errno);
    if (offset && fseeko(fp, (off_t)offset, SEEK_SET)) {
        int e = errno;

        fclose(fp);
        return map_errno(e);
    }
    f = calloc(1, sizeof(*f));
    if (!f) {
        fclose(fp);
        return GS_ENOMEM;
    }
    /* Larger stdio buffers make SD card writes faster. */
    setvbuf(fp, NULL, _IOFBF, 256 * 1024);
    f->base.fs = v;
    f->fp = fp;
    *out = &f->base;
    return GS_OK;
}

static int p_open_read(gs_vfs *v, const char *path, uint64_t offset, gs_file **out)
{
    return p_open(v, path, "rb", offset, out);
}

static int p_open_write(gs_vfs *v, const char *path, uint64_t offset, gs_file **out)
{
    return p_open(v, path, offset ? "r+b" : "wb", offset, out);
}

static int64_t p_read(gs_file *gf, void *buf, size_t size)
{
    posix_file *f = (posix_file *)gf;
    size_t n = fread(buf, 1, size, f->fp);

    if (n == 0 && ferror(f->fp))
        return map_errno(errno);
    return (int64_t)n;
}

static int p_write(gs_file *gf, const void *buf, size_t size)
{
    posix_file *f = (posix_file *)gf;

    if (fwrite(buf, 1, size, f->fp) != size)
        return map_errno(errno);
    return GS_OK;
}

static int p_close(gs_file *gf)
{
    posix_file *f = (posix_file *)gf;
    int rc = fclose(f->fp) ? map_errno(errno) : GS_OK;

    free(f);
    return rc;
}

static int p_rename(gs_vfs *v, const char *from, const char *to)
{
    posix_fs *fs = (posix_fs *)v;
    char a[GS_PATH_MAX], b[GS_PATH_MAX];
    struct stat st;

    if (full_path(fs, from, a, sizeof(a)) || full_path(fs, to, b, sizeof(b)))
        return GS_EINVAL;
    if (stat(b, &st) == 0)
        return GS_EEXIST;
    return rename(a, b) ? map_errno(errno) : GS_OK;
}

static int p_mkdir(gs_vfs *v, const char *path)
{
    posix_fs *fs = (posix_fs *)v;
    char full[GS_PATH_MAX];

    if (full_path(fs, path, full, sizeof(full)))
        return GS_EINVAL;
    return mkdir(full, 0777) ? map_errno(errno) : GS_OK;
}

static int p_remove(gs_vfs *v, const char *path)
{
    posix_fs *fs = (posix_fs *)v;
    char full[GS_PATH_MAX];

    if (full_path(fs, path, full, sizeof(full)))
        return GS_EINVAL;
    return unlink(full) ? map_errno(errno) : GS_OK;
}

static int p_rmdir(gs_vfs *v, const char *path)
{
    posix_fs *fs = (posix_fs *)v;
    char full[GS_PATH_MAX];

    if (full_path(fs, path, full, sizeof(full)))
        return GS_EINVAL;
    return rmdir(full) ? map_errno(errno) : GS_OK;
}

#ifdef __SWITCH__
#include <switch.h>

static int p_df(gs_vfs *v, uint64_t *free_bytes, uint64_t *total_bytes)
{
    FsFileSystem *sd = fsdevGetDeviceFileSystem("sdmc");
    s64 f = 0, t = 0;

    (void)v;
    if (!sd || R_FAILED(fsFsGetFreeSpace(sd, "/", &f)) || R_FAILED(fsFsGetTotalSpace(sd, "/", &t)))
        return GS_ENOTSUP;
    *free_bytes = (uint64_t)f;
    *total_bytes = (uint64_t)t;
    return GS_OK;
}
#else
static int p_df(gs_vfs *v, uint64_t *free_bytes, uint64_t *total_bytes)
{
    posix_fs *fs = (posix_fs *)v;
    struct statvfs sv;

    if (statvfs(fs->root[0] ? fs->root : ".", &sv))
        return map_errno(errno);
    *free_bytes = (uint64_t)sv.f_bavail * sv.f_frsize;
    *total_bytes = (uint64_t)sv.f_blocks * sv.f_frsize;
    return GS_OK;
}
#endif

static void p_destroy(gs_vfs *v)
{
    free(v);
}

static const gs_vfs_ops k_posix_ops = {
    .stat = p_stat,
    .list = p_list,
    .open_read = p_open_read,
    .open_write = p_open_write,
    .read = p_read,
    .write = p_write,
    .close = p_close,
    .rename = p_rename,
    .mkdir = p_mkdir,
    .remove = p_remove,
    .rmdir = p_rmdir,
    .df = p_df,
    .reconnect = NULL,
    .destroy = p_destroy,
};

gs_vfs *gs_vfs_posix_create(const char *root)
{
    posix_fs *fs = calloc(1, sizeof(*fs));

    if (!fs)
        return NULL;
    if (gs_strlcpy(fs->root, root, sizeof(fs->root))) {
        free(fs);
        return NULL;
    }
    fs->base.ops = &k_posix_ops;
    fs->base.kind = "local";
    fs->base.is_remote = false;
    fs->base.io_size = 1024 * 1024;
    return &fs->base;
}
