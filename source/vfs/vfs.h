/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 *
 * A small file system interface implemented by the local SD card (POSIX),
 * SMB and FTP backends. Paths are relative to the backend's root, use "/"
 * and are UTF-8. A backend object is not thread-safe: use it from one thread.
 */
#ifndef GS_VFS_H
#define GS_VFS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "../core/gs_common.h"

typedef struct gs_vfs gs_vfs;
typedef struct gs_file gs_file;

typedef struct gs_dirent {
    char name[GS_NAME_MAX];
    bool is_dir;
    uint64_t size;
    int64_t mtime; /* seconds since the epoch, 0 if unknown */
} gs_dirent;

/* Return non-zero to stop listing; list() then returns that value. */
typedef int (*gs_list_cb)(void *user, const gs_dirent *entry);

typedef struct gs_vfs_ops {
    int (*stat)(gs_vfs *fs, const char *path, gs_dirent *out);
    int (*list)(gs_vfs *fs, const char *dir, gs_list_cb cb, void *user);
    /* Opens for reading at offset. */
    int (*open_read)(gs_vfs *fs, const char *path, uint64_t offset, gs_file **out);
    /* offset 0 creates or truncates; offset > 0 continues an existing file at
     * that position (resume). */
    int (*open_write)(gs_vfs *fs, const char *path, uint64_t offset, gs_file **out);
    /* Returns bytes read (0 at the end) or a negative gs_err. */
    int64_t (*read)(gs_file *f, void *buf, size_t size);
    int (*write)(gs_file *f, const void *buf, size_t size);
    int (*close)(gs_file *f);
    /* Fails with GS_EEXIST if to exists. */
    int (*rename)(gs_vfs *fs, const char *from, const char *to);
    int (*mkdir)(gs_vfs *fs, const char *path);
    int (*remove)(gs_vfs *fs, const char *path);
    int (*rmdir)(gs_vfs *fs, const char *path);
    /* Free and total bytes. GS_ENOTSUP if the backend cannot tell. */
    int (*df)(gs_vfs *fs, uint64_t *free_bytes, uint64_t *total_bytes);
    /* Drops and reopens the connection (network backends). */
    int (*reconnect)(gs_vfs *fs);
    /* Per-request timeout in seconds (network backends, optional). */
    void (*set_timeout)(gs_vfs *fs, int seconds);
    void (*destroy)(gs_vfs *fs);
} gs_vfs_ops;

struct gs_vfs {
    const gs_vfs_ops *ops;
    const char *kind;    /* "local", "smb", "ftp" */
    bool is_remote;
    size_t io_size;      /* preferred transfer chunk in bytes */
    char info[128];      /* server details for "Test connection" */
};

/* Thin wrappers. */
static inline int gs_vfs_stat(gs_vfs *fs, const char *p, gs_dirent *o) { return fs->ops->stat(fs, p, o); }
static inline int gs_vfs_list(gs_vfs *fs, const char *d, gs_list_cb cb, void *u) { return fs->ops->list(fs, d, cb, u); }
static inline int gs_vfs_open_read(gs_vfs *fs, const char *p, uint64_t off, gs_file **o) { return fs->ops->open_read(fs, p, off, o); }
static inline int gs_vfs_open_write(gs_vfs *fs, const char *p, uint64_t off, gs_file **o) { return fs->ops->open_write(fs, p, off, o); }
static inline int gs_vfs_rename(gs_vfs *fs, const char *a, const char *b) { return fs->ops->rename(fs, a, b); }
static inline int gs_vfs_mkdir(gs_vfs *fs, const char *p) { return fs->ops->mkdir(fs, p); }
static inline int gs_vfs_remove(gs_vfs *fs, const char *p) { return fs->ops->remove(fs, p); }
static inline int gs_vfs_rmdir(gs_vfs *fs, const char *p) { return fs->ops->rmdir(fs, p); }
static inline int gs_vfs_df(gs_vfs *fs, uint64_t *f, uint64_t *t) { return fs->ops->df(fs, f, t); }
static inline int gs_vfs_reconnect(gs_vfs *fs) { return fs->ops->reconnect ? fs->ops->reconnect(fs) : GS_OK; }
static inline void gs_vfs_set_timeout(gs_vfs *fs, int s) { if (fs->ops->set_timeout) fs->ops->set_timeout(fs, s); }
int64_t gs_file_read(gs_file *f, void *buf, size_t size);
int gs_file_write(gs_file *f, const void *buf, size_t size);
int gs_file_close(gs_file *f);
void gs_vfs_destroy(gs_vfs *fs);

/* Helpers built on the operations. */
bool gs_vfs_exists(gs_vfs *fs, const char *path);
/* Creates path and its missing parents. */
int gs_vfs_mkdirs(gs_vfs *fs, const char *path);
/* Deletes a directory tree (or a file). Missing is not an error. */
int gs_vfs_rmtree(gs_vfs *fs, const char *path);
/* Moves path to to, creating to's parents. */
int gs_vfs_move(gs_vfs *fs, const char *path, const char *to);
/* Reads a whole small file (at most max bytes) into a malloc'd buffer. */
int gs_vfs_read_all(gs_vfs *fs, const char *path, size_t max, uint8_t **data, size_t *size);
/* Reads exactly size bytes at offset. */
int gs_vfs_read_at(gs_vfs *fs, const char *path, uint64_t offset, void *buf, size_t size);
/* Writes a whole small file atomically: path.gshelf.tmp, then rename. */
int gs_vfs_write_all(gs_vfs *fs, const char *path, const void *data, size_t size);

/* Every file object starts with this. */
struct gs_file {
    gs_vfs *fs;
};

/* Backends. */
/* root is a host path prefix, e.g. "sdmc:" on the console or a directory. */
gs_vfs *gs_vfs_posix_create(const char *root);

typedef struct gs_remote_config gs_remote_config;
/* Connects to the remote described by cfg. On failure *err is set and NULL
 * returned; detail (optional) gets a human readable reason. */
gs_vfs *gs_vfs_smb_create(const gs_remote_config *cfg, int *err, char *detail, size_t detail_size);
gs_vfs *gs_vfs_ftp_create(const gs_remote_config *cfg, int *err, char *detail, size_t detail_size);

/* Creates the backend for cfg->type. */
gs_vfs *gs_vfs_remote_create(const gs_remote_config *cfg, int *err, char *detail, size_t detail_size);


#endif /* GS_VFS_H */
