/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 *
 * FTP backend placeholder. The interface is fixed by vfs.h; a passive-mode
 * client (USER/PASS, TYPE I, PASV/EPSV, MLSD with LIST fallback, REST + RETR,
 * APPE/STOR, RNFR/RNTO, MKD, DELE, RMD) will be added here later.
 */
#include <stdio.h>

#include "../model/config.h"
#include "vfs.h"

gs_vfs *gs_vfs_ftp_create(const gs_remote_config *cfg, int *err, char *detail, size_t detail_size)
{
    (void)cfg;
    if (detail && detail_size)
        snprintf(detail, detail_size, "FTP is not supported yet, please use SMB");
    *err = GS_ENOTSUP;
    return NULL;
}
