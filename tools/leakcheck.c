/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 *
 * Read-only: scans the nx2-flow games of a real SMB remote and reads the
 * title and icon of every NUP, then keeps the connection open for
 * GS_HOLD_S seconds so the server's open-file table can be looked at.
 *   GS_URL='\\host\share\dir' GS_USER=... GS_PASS=... leakcheck
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../source/core/strutil.h"
#include "../source/model/config.h"
#include "../source/model/flow.h"
#include "../source/vfs/vfs.h"

int main(void)
{
    const char *url = getenv("GS_URL"), *user = getenv("GS_USER"), *pass = getenv("GS_PASS");
    const char *hold = getenv("GS_HOLD_S");
    gs_remote_config cfg;
    gs_flow_items items;
    char detail[200];
    gs_vfs *fs;
    size_t i;
    int err, rc;

    if (!url || !user || !pass)
        return 2;
    memset(&cfg, 0, sizeof(cfg));
    cfg.type = GS_REMOTE_SMB;
    gs_strlcpy(cfg.url, url, sizeof(cfg.url));
    gs_strlcpy(cfg.username, user, sizeof(cfg.username));
    gs_strlcpy(cfg.password, pass, sizeof(cfg.password));
    if (gs_remote_parse_url(&cfg))
        return 2;
    fs = gs_vfs_remote_create(&cfg, &err, detail, sizeof(detail));
    if (!fs) {
        fprintf(stderr, "connect: %s %s\n", gs_strerror(err), detail);
        return 1;
    }
    rc = gs_flow_find_items(fs, &items);
    printf("find_items: %s, %zu item(s)\n", gs_strerror(rc), rc ? 0 : items.count);
    for (i = 0; rc == GS_OK && i < items.count; i++) {
        const gs_flow_item *it = &items.items[i];
        gs_flow_part_file part;
        uint8_t *icon = NULL;
        size_t icon_size = 0;
        uint64_t tid = 0;
        char title[GS_NAME_MAX] = "";
        int r;

        printf("  %s dir=%d size=%llu tid=%016llx\n", it->path, it->is_dir, (unsigned long long)it->size,
               (unsigned long long)it->tid);
        if (it->is_dir || gs_flow_file_type(gs_path_base(it->path)) != GS_FLOW_FILE_NUP)
            continue;
        gs_strlcpy(part.path, it->path, sizeof(part.path));
        part.size = it->size;
        r = gs_flow_nup_read(fs, &part, 1, &tid, title, sizeof(title), &icon, &icon_size);
        printf("    nup_read: %s title=\"%s\" icon=%zu\n", gs_strerror(r), title, icon_size);
        free(icon);
    }
    if (rc == GS_OK)
        gs_flow_items_free(&items);
    printf("holding\n");
    fflush(stdout);
    sleep(hold ? (unsigned)atoi(hold) : 25);
    gs_vfs_destroy(fs);
    return 0;
}
