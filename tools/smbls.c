/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 *
 * Lists a remote folder tree with sizes through the project's VFS.
 *   GS_URL=... GS_USER=... GS_PASS=... smbls [subdir] [depth]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../source/core/strutil.h"
#include "../source/model/config.h"
#include "../source/vfs/vfs.h"

struct walk { gs_vfs *fs; int depth, max; const char *dir; uint64_t total; };

static int cb(void *user, const gs_dirent *e)
{
    struct walk *w = user;
    char sz[32], child[GS_PATH_MAX];

    gs_format_size(sz, sizeof(sz), e->size);
    printf("%*s%s%s  %s\n", w->depth * 2, "", e->name, e->is_dir ? "/" : "", e->is_dir ? "" : sz);
    w->total += e->size;
    if (e->is_dir && w->depth < w->max) {
        struct walk sub = *w;

        gs_path_join(child, sizeof(child), w->dir, e->name);
        sub.dir = child;
        sub.depth++;
        sub.total = 0;
        gs_vfs_list(w->fs, child, cb, &sub);
        w->total += sub.total;
    }
    return 0;
}

int main(int argc, char **argv)
{
    gs_remote_config c;
    char detail[200], sz[32];
    struct walk w;
    int err;

    memset(&c, 0, sizeof(c));
    c.type = GS_REMOTE_SMB;
    gs_strlcpy(c.url, getenv("GS_URL") ? getenv("GS_URL") : "", sizeof(c.url));
    gs_strlcpy(c.username, getenv("GS_USER") ? getenv("GS_USER") : "", sizeof(c.username));
    gs_strlcpy(c.password, getenv("GS_PASS") ? getenv("GS_PASS") : "", sizeof(c.password));
    if (gs_remote_parse_url(&c))
        return 2;
    memset(&w, 0, sizeof(w));
    w.fs = gs_vfs_remote_create(&c, &err, detail, sizeof(detail));
    if (!w.fs) {
        fprintf(stderr, "%s: %s\n", gs_strerror(err), detail);
        return 1;
    }
    w.dir = argc > 1 ? argv[1] : "";
    w.max = argc > 2 ? atoi(argv[2]) : 3;
    err = gs_vfs_list(w.fs, w.dir, cb, &w);
    gs_format_size(sz, sizeof(sz), w.total);
    printf("total %s (%s)\n", sz, gs_strerror(err));
    gs_vfs_destroy(w.fs);
    return err ? 1 : 0;
}
