/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 *
 * SMB2/3 backend over libsmb2's synchronous API. One context per backend;
 * the context is not thread-safe, so all calls come from the sync worker.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>

#include <stdint.h>
#include <sys/types.h>

#include <smb2/smb2.h>
#include <smb2/libsmb2.h>
#include <smb2/smb2-errors.h>

#include "../core/log.h"
#include "../core/strutil.h"
#include "../model/config.h"
#include "vfs.h"

#define SMB_CONNECT_TIMEOUT_S 8
#define SMB_TIMEOUT_S 30
#define SMB_IO_MAX    (1024 * 1024)

#define SMB_DISCONNECT_TIMEOUT_S 2

typedef struct smb_fs {
    gs_vfs base;
    struct smb2_context *ctx;
    gs_remote_config cfg;
    uint32_t max_read, max_write;
    unsigned gen; /* bumped whenever ctx goes: older handles are dead */
} smb_fs;

typedef struct smb_file {
    gs_file base;
    struct smb2fh *fh;
    uint64_t pos;
    unsigned gen;
} smb_file;

static void smb_drop(smb_fs *fs);

/* libsmb2 keeps the NT status of the last failed request that set one,
 * and not every request sets it (stat, rename, mkdir, ... do not): clear it
 * before each call so an old "not found" is not taken for a new error. */
static void begin(smb_fs *fs)
{
    smb2_set_error(fs->ctx, "");
}

/* NT statuses after which the connection cannot be trusted any more. */
static bool nt_is_transport(uint32_t nt)
{
    switch (nt) {
    case SMB2_STATUS_IO_TIMEOUT:
    case SMB2_STATUS_CANCELLED:
    case SMB2_STATUS_CONNECTION_DISCONNECTED:
    case SMB2_STATUS_CONNECTION_RESET:
    case SMB2_STATUS_CONNECTION_INVALID:
    case SMB2_STATUS_CONNECTION_ABORTED:
    case SMB2_STATUS_NETWORK_NAME_DELETED:
    case SMB2_STATUS_INVALID_NETWORK_RESPONSE:
    case SMB2_STATUS_USER_SESSION_DELETED: return true;
    default: return false;
    }
}

/* Maps a negative errno from libsmb2, refined by the NT status. */
static int map_err(smb_fs *fs, int rc)
{
    uint32_t nt = (uint32_t)smb2_get_nterror(fs->ctx);

    switch (nt) {
    case SMB2_STATUS_LOGON_FAILURE:
    case SMB2_STATUS_WRONG_PASSWORD:
    case SMB2_STATUS_WRONG_PASSWORD_CORE:
    case SMB2_STATUS_ACCOUNT_DISABLED: return GS_EAUTH;
    case SMB2_STATUS_BAD_NETWORK_NAME: return GS_ENOSHARE;
    case SMB2_STATUS_OBJECT_NAME_NOT_FOUND:
    case SMB2_STATUS_OBJECT_PATH_NOT_FOUND:
    case SMB2_STATUS_NOT_A_DIRECTORY: return GS_ENOENT;
    case SMB2_STATUS_OBJECT_NAME_COLLISION:
    case SMB2_STATUS_DIRECTORY_NOT_EMPTY: return GS_EEXIST;
    case SMB2_STATUS_ACCESS_DENIED:
    case SMB2_STATUS_NETWORK_ACCESS_DENIED: return GS_EACCES;
    case SMB2_STATUS_DISK_FULL: return GS_ENOSPC;
    case SMB2_STATUS_SHARING_VIOLATION:
    case SMB2_STATUS_FILE_LOCK_CONFLICT:
    case SMB2_STATUS_LOCK_NOT_GRANTED: return GS_EINUSE;
    default: break;
    }
    if (nt_is_transport(nt))
        return GS_ENET;
    switch (-rc) {
    case ENOENT:
    case ENOTDIR: return GS_ENOENT;
    case EEXIST:
    case ENOTEMPTY: return GS_EEXIST;
    case EACCES: return GS_EACCES;
    /* A dropped connection comes with an NT status (see wait_for_reply). */
    case EPERM: return GS_EACCES;
    case ENOSPC: return GS_ENOSPC;
    case ENOMEM: return GS_ENOMEM;
    case ETXTBSY:
    case EDEADLK: return GS_EINUSE;
    case ECONNREFUSED:
    case EHOSTUNREACH:
    case ENETUNREACH: return GS_EHOST;
    case ETIMEDOUT:
    case ECONNRESET:
    case ENETRESET:
    case ENETDOWN:
    case EPIPE:
    case ENOTCONN: return GS_ENET;
    default: return GS_EIO;
    }
}

/* map_err for a failed call on a connected context. A dropped or timed out
 * connection is let go at once: libsmb2 still has the request queued, and
 * a late answer would be written into a buffer the caller already reused.
 * Every later call then fails with GS_ENET until the owner reconnects. */
static int fail(smb_fs *fs, int rc)
{
    int err = map_err(fs, rc);

    if (err == GS_ENET) {
        GS_LOGW("smb: connection lost: %s", smb2_get_error(fs->ctx));
        smb_drop(fs);
    }
    return err;
}

/* Path on the share: "<root>/<path>" without a leading "/". */
static int share_path(smb_fs *fs, const char *path, char *out, size_t size)
{
    return gs_path_join(out, size, fs->cfg.path, path);
}

static int smb_connect(smb_fs *fs, char *detail, size_t detail_size)
{
    int rc;

    fs->ctx = smb2_init_context();
    if (!fs->ctx)
        return GS_ENOMEM;
    smb2_set_security_mode(fs->ctx, SMB2_NEGOTIATE_SIGNING_ENABLED);
    smb2_set_timeout(fs->ctx, SMB_CONNECT_TIMEOUT_S);
    smb2_set_user(fs->ctx, fs->cfg.username);
    smb2_set_password(fs->ctx, fs->cfg.password);
    rc = smb2_connect_share(fs->ctx, fs->cfg.host, fs->cfg.share, fs->cfg.username);
    if (rc < 0) {
        /* Without an NT status the server never answered: libsmb2 then
         * reports -1 or a socket errno. */
        uint32_t nt = (uint32_t)smb2_get_nterror(fs->ctx);
        int err = nt && !nt_is_transport(nt) ? map_err(fs, rc) : GS_EHOST;

        char msg[200];
        size_t n;

        /* libsmb2 messages never contain the password. */
        gs_strlcpy(msg, smb2_get_error(fs->ctx), sizeof(msg));
        n = strlen(msg);
        while (n && (msg[n - 1] == '\n' || msg[n - 1] == ' '))
            msg[--n] = '\0';
        if (detail && detail_size)
            snprintf(detail, detail_size, "%s", msg);
        GS_LOGW("smb: connect %s/%s failed: %s", fs->cfg.host, fs->cfg.share, msg);
        smb2_destroy_context(fs->ctx);
        fs->ctx = NULL;
        return err;
    }
    smb2_set_timeout(fs->ctx, SMB_TIMEOUT_S);
    fs->max_read = smb2_get_max_read_size(fs->ctx);
    fs->max_write = smb2_get_max_write_size(fs->ctx);
    if (!fs->max_read || fs->max_read > SMB_IO_MAX)
        fs->max_read = SMB_IO_MAX;
    if (!fs->max_write || fs->max_write > SMB_IO_MAX)
        fs->max_write = SMB_IO_MAX;
    fs->base.io_size = GS_MIN(fs->max_read, fs->max_write);
    snprintf(fs->base.info, sizeof(fs->base.info), "SMB %.48s\\%.48s, I/O %u KiB",
             fs->cfg.host, fs->cfg.share, (unsigned)(fs->base.io_size / 1024));
    return GS_OK;
}

/* Lets a dead connection go without talking to the server. */
static void smb_drop(smb_fs *fs)
{
    if (!fs->ctx)
        return;
    smb2_destroy_context(fs->ctx);
    fs->ctx = NULL;
    fs->gen++;
}

static void smb_disconnect(smb_fs *fs)
{
    if (!fs->ctx)
        return;
    /* Not the full timeout when the network is gone. */
    smb2_set_timeout(fs->ctx, SMB_DISCONNECT_TIMEOUT_S);
    begin(fs);
    smb2_disconnect_share(fs->ctx);
    smb_drop(fs);
}

static int s_stat(gs_vfs *v, const char *path, gs_dirent *out)
{
    smb_fs *fs = (smb_fs *)v;
    char full[GS_PATH_MAX];
    struct smb2_stat_64 st;
    int rc;

    if (!fs->ctx)
        return GS_ENET;
    if (share_path(fs, path, full, sizeof(full)))
        return GS_EINVAL;
    begin(fs);
    rc = smb2_stat(fs->ctx, full, &st);
    if (rc < 0)
        return fail(fs, rc);
    memset(out, 0, sizeof(*out));
    gs_strlcpy(out->name, gs_path_base(path), sizeof(out->name));
    out->is_dir = st.smb2_type == SMB2_TYPE_DIRECTORY;
    out->size = out->is_dir ? 0 : st.smb2_size;
    out->mtime = (int64_t)st.smb2_mtime;
    return GS_OK;
}

static int s_list(gs_vfs *v, const char *dir, gs_list_cb cb, void *user)
{
    smb_fs *fs = (smb_fs *)v;
    char full[GS_PATH_MAX];
    struct smb2dir *d;
    struct smb2dirent *de;
    int rc = GS_OK;

    if (!fs->ctx)
        return GS_ENET;
    if (share_path(fs, dir, full, sizeof(full)))
        return GS_EINVAL;
    begin(fs);
    d = smb2_opendir(fs->ctx, full);
    if (!d)
        return fail(fs, -ENOENT);
    while ((de = smb2_readdir(fs->ctx, d)) != NULL) {
        gs_dirent e;

        if (!strcmp(de->name, ".") || !strcmp(de->name, ".."))
            continue;
        memset(&e, 0, sizeof(e));
        if (gs_strlcpy(e.name, de->name, sizeof(e.name)))
            continue;
        e.is_dir = de->st.smb2_type == SMB2_TYPE_DIRECTORY;
        e.size = e.is_dir ? 0 : de->st.smb2_size;
        e.mtime = (int64_t)de->st.smb2_mtime;
        rc = cb(user, &e);
        if (rc)
            break;
    }
    smb2_closedir(fs->ctx, d);
    return rc;
}

static int s_open(gs_vfs *v, const char *path, int flags, uint64_t offset, gs_file **out)
{
    smb_fs *fs = (smb_fs *)v;
    char full[GS_PATH_MAX];
    struct smb2fh *fh;
    smb_file *f;

    if (!fs->ctx)
        return GS_ENET;
    if (share_path(fs, path, full, sizeof(full)))
        return GS_EINVAL;
    begin(fs);
    fh = smb2_open(fs->ctx, full, flags);
    if (!fh)
        return fail(fs, -EIO);
    f = calloc(1, sizeof(*f));
    if (!f) {
        smb2_close(fs->ctx, fh);
        return GS_ENOMEM;
    }
    f->base.fs = v;
    f->fh = fh;
    f->pos = offset;
    f->gen = fs->gen;
    *out = &f->base;
    return GS_OK;
}

static int s_open_read(gs_vfs *v, const char *path, uint64_t offset, gs_file **out)
{
    return s_open(v, path, O_RDONLY, offset, out);
}

static int s_open_write(gs_vfs *v, const char *path, uint64_t offset, gs_file **out)
{
    return s_open(v, path, offset ? O_WRONLY : (O_WRONLY | O_CREAT | O_TRUNC), offset, out);
}

static int64_t s_read(gs_file *gf, void *buf, size_t size)
{
    smb_file *f = (smb_file *)gf;
    smb_fs *fs = (smb_fs *)gf->fs;
    uint32_t count = (uint32_t)GS_MIN(size, (size_t)fs->max_read);
    int rc;

    if (!fs->ctx || f->gen != fs->gen)
        return GS_ENET;
    begin(fs);
    rc = smb2_pread(fs->ctx, f->fh, buf, count, f->pos);
    if (rc < 0)
        return fail(fs, rc);
    f->pos += (uint64_t)rc;
    return rc;
}

static int s_write(gs_file *gf, const void *buf, size_t size)
{
    smb_file *f = (smb_file *)gf;
    smb_fs *fs = (smb_fs *)gf->fs;
    const uint8_t *p = buf;

    while (size) {
        uint32_t count = (uint32_t)GS_MIN(size, (size_t)fs->max_write);
        int rc;

        if (!fs->ctx || f->gen != fs->gen)
            return GS_ENET;
        begin(fs);
        rc = smb2_pwrite(fs->ctx, f->fh, p, count, f->pos);
        if (rc < 0)
            return fail(fs, rc);
        if (rc == 0)
            return GS_EIO;
        f->pos += (uint64_t)rc;
        p += rc;
        size -= (size_t)rc;
    }
    return GS_OK;
}

static int s_close(gs_file *gf)
{
    smb_file *f = (smb_file *)gf;
    smb_fs *fs = (smb_fs *)gf->fs;
    int rc = GS_OK;

    /* After a reconnect the handle belonged to the old context, which
     * freed it: the server closed it with the session. */
    if (fs->ctx && f->fh && f->gen == fs->gen) {
        int r;

        begin(fs);
        r = smb2_close(fs->ctx, f->fh);
        if (r < 0)
            rc = fail(fs, r);
    } else if (f->fh) {
        rc = GS_ENET;
    }
    free(f);
    return rc;
}

static int s_rename(gs_vfs *v, const char *from, const char *to)
{
    smb_fs *fs = (smb_fs *)v;
    char a[GS_PATH_MAX], b[GS_PATH_MAX];
    struct smb2_stat_64 st;
    int rc;

    if (!fs->ctx)
        return GS_ENET;
    if (share_path(fs, from, a, sizeof(a)) || share_path(fs, to, b, sizeof(b)))
        return GS_EINVAL;
    begin(fs);
    rc = smb2_stat(fs->ctx, b, &st);
    if (rc == 0)
        return GS_EEXIST;
    rc = map_err(fs, rc);
    if (rc != GS_ENOENT)
        return rc == GS_ENET ? fail(fs, -ENETRESET) : rc;
    begin(fs);
    rc = smb2_rename(fs->ctx, a, b);
    return rc < 0 ? fail(fs, rc) : GS_OK;
}

typedef int (*smb_path_fn)(struct smb2_context *, const char *);

static int s_path_op(gs_vfs *v, const char *path, smb_path_fn fn)
{
    smb_fs *fs = (smb_fs *)v;
    char full[GS_PATH_MAX];
    int rc;

    if (!fs->ctx)
        return GS_ENET;
    if (share_path(fs, path, full, sizeof(full)))
        return GS_EINVAL;
    begin(fs);
    rc = fn(fs->ctx, full);
    return rc < 0 ? fail(fs, rc) : GS_OK;
}

static int s_mkdir(gs_vfs *v, const char *path)
{
    return s_path_op(v, path, smb2_mkdir);
}

static int s_remove(gs_vfs *v, const char *path)
{
    return s_path_op(v, path, smb2_unlink);
}

static int s_rmdir(gs_vfs *v, const char *path)
{
    return s_path_op(v, path, smb2_rmdir);
}

static int s_df(gs_vfs *v, uint64_t *free_bytes, uint64_t *total_bytes)
{
    smb_fs *fs = (smb_fs *)v;
    struct smb2_statvfs sv;
    int rc;

    if (!fs->ctx)
        return GS_ENET;
    begin(fs);
    rc = smb2_statvfs(fs->ctx, fs->cfg.path[0] ? fs->cfg.path : "", &sv);
    if (rc < 0)
        return fail(fs, rc);
    *free_bytes = sv.f_bavail * sv.f_bsize;
    *total_bytes = sv.f_blocks * sv.f_bsize;
    return GS_OK;
}

static int s_reconnect(gs_vfs *v)
{
    smb_fs *fs = (smb_fs *)v;

    smb_disconnect(fs);
    return smb_connect(fs, NULL, 0);
}

static void s_set_timeout(gs_vfs *v, int seconds)
{
    smb_fs *fs = (smb_fs *)v;

    if (fs->ctx)
        smb2_set_timeout(fs->ctx, seconds > 0 ? seconds : SMB_TIMEOUT_S);
}

static void s_destroy(gs_vfs *v)
{
    smb_fs *fs = (smb_fs *)v;

    smb_disconnect(fs);
    memset(fs->cfg.password, 0, sizeof(fs->cfg.password));
    free(fs);
}

static const gs_vfs_ops k_smb_ops = {
    .stat = s_stat,
    .list = s_list,
    .open_read = s_open_read,
    .open_write = s_open_write,
    .read = s_read,
    .write = s_write,
    .close = s_close,
    .rename = s_rename,
    .mkdir = s_mkdir,
    .remove = s_remove,
    .rmdir = s_rmdir,
    .df = s_df,
    .reconnect = s_reconnect,
    .set_timeout = s_set_timeout,
    .destroy = s_destroy,
};

gs_vfs *gs_vfs_smb_create(const gs_remote_config *cfg, int *err, char *detail, size_t detail_size)
{
    smb_fs *fs;
    int rc;

    if (!cfg->host[0] || !cfg->share[0]) {
        *err = GS_EINVAL;
        return NULL;
    }
    fs = calloc(1, sizeof(*fs));
    if (!fs) {
        *err = GS_ENOMEM;
        return NULL;
    }
    fs->cfg = *cfg;
    fs->base.ops = &k_smb_ops;
    fs->base.kind = "smb";
    fs->base.is_remote = true;
    rc = smb_connect(fs, detail, detail_size);
    if (rc == GS_OK && fs->cfg.path[0]) {
        gs_dirent st;

        /* The configured folder must exist; we do not create the root. */
        rc = s_stat(&fs->base, "", &st);
        if (rc == GS_OK && !st.is_dir)
            rc = GS_ENOENT;
        if (rc == GS_ENOENT) {
            rc = GS_ENOSHARE;
            if (detail && detail_size)
                snprintf(detail, detail_size, "folder \"%s\" not found on share", fs->cfg.path);
        }
    }
    if (rc) {
        *err = rc;
        s_destroy(&fs->base);
        return NULL;
    }
    *err = GS_OK;
    return &fs->base;
}
