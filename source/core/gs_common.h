/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 *
 * Definitions shared by every module: error codes, limits and small macros.
 */
#ifndef GS_COMMON_H
#define GS_COMMON_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define GS_APP_NAME    "NAS Game Shelf for Switch 2"
#define GS_APP_VERSION "1.0.1"

/* Longest path handled, relative to a backend root, in bytes (UTF-8). */
#define GS_PATH_MAX 512
/* Longest single path component (file or game name). */
#define GS_NAME_MAX 256

/* Layout of nx2-relink on both sides, relative to the side's root. */
#define GS_DIR_NRO   "switch/nx2-relink"
#define GS_DIR_DATA  "nx2-relink"
#define GS_NRO_EXT   ".nro"
#define GS_TMP_EXT   ".gshelf.tmp"

/* Remote-only bookkeeping, relative to the remote root. */
#define GS_REMOTE_META      ".gameshelf"
#define GS_REMOTE_MANIFESTS ".gameshelf/manifests"
#define GS_REMOTE_LOCK      ".gameshelf/lock"
#define GS_REMOTE_TRASH     ".trash"

/* Local bookkeeping, relative to the SD card root. */
#define GS_LOCAL_HOME        "config/nasgameshelf"
#define GS_LOCAL_MANIFESTS   "config/nasgameshelf/manifests"
#define GS_LOCAL_SAVE_BACKUP "config/nasgameshelf/save_backup"

/* Error codes. Functions return 0 on success or a negative gs_err. */
typedef enum gs_err {
    GS_OK = 0,
    GS_ERR = -1,          /* unspecified failure */
    GS_ENOENT = -2,       /* file or directory does not exist */
    GS_EEXIST = -3,       /* target already exists */
    GS_EACCES = -4,       /* permission denied */
    GS_EAUTH = -5,        /* wrong user name or password */
    GS_EHOST = -6,        /* host unreachable or connection refused */
    GS_ENET = -7,         /* connection lost or timed out */
    GS_ENOSPC = -8,       /* no space left on the target */
    GS_EIO = -9,          /* read/write error */
    GS_ENOTSUP = -10,     /* not implemented by this backend */
    GS_EINVAL = -11,      /* invalid argument or malformed data */
    GS_ENOMEM = -12,      /* out of memory */
    GS_ECANCELED = -13,   /* the user cancelled the operation */
    GS_EVERIFY = -14,     /* checksum or size mismatch */
    GS_EBUSY = -15,       /* locked by another device */
    GS_ENOSHARE = -16,    /* SMB share or remote path not found */
    GS_EINUSE = -17,      /* a file is held open elsewhere (SMB sharing violation) */
} gs_err;

const char *gs_strerror(int err);

#define GS_ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))
#define GS_MIN(a, b)    ((a) < (b) ? (a) : (b))
#define GS_MAX(a, b)    ((a) > (b) ? (a) : (b))

#define GS_GIB (1024ull * 1024ull * 1024ull)
#define GS_MIB (1024ull * 1024ull)

#endif /* GS_COMMON_H */
