/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 *
 * Checks moving files to the trash on a real SMB server, also while the file
 * is open (the case "delete on both sides" ran into). Credentials come from
 * the environment:
 *   GS_URL='\\host\share\dir' GS_USER=... GS_PASS=... renamecheck
 * Works in <dir>/.trash/_renamecheck only and removes it at the end.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../source/core/strutil.h"
#include "../source/model/config.h"
#include "../source/vfs/vfs.h"

#define D "x-renamecheck"

static int g_fail;

#define EXPECT(cond, what)                                                    \
    do {                                                                      \
        int _ok = (cond);                                                     \
        printf("[%s] %s\n", _ok ? " ok " : "FAIL", what);                     \
        if (!_ok)                                                             \
            g_fail++;                                                         \
    } while (0)

static gs_vfs *open_fs(const gs_remote_config *cfg)
{
    char detail[200];
    int err;
    gs_vfs *fs = gs_vfs_remote_create(cfg, &err, detail, sizeof(detail));

    if (!fs)
        fprintf(stderr, "connect: %s %s\n", gs_strerror(err), detail);
    return fs;
}

/* "probe <path>": tries the move of a real file to the trash and back. */
static int probe(gs_vfs *fs, const char *path)
{
    char to[GS_PATH_MAX];
    gs_dirent st;
    int rc;

    rc = gs_vfs_stat(fs, path, &st);
    printf("       stat %s: %s size %llu\n", path, gs_strerror(rc), (unsigned long long)st.size);
    snprintf(to, sizeof(to), ".trash/" D "/probe/%s", path);
    if (getenv("GS_STALE")) {
        gs_file *f;
        /* A failed open first: libsmb2 keeps its NT status. */
        rc = gs_vfs_open_read(fs, ".trash/" D "/missing", 0, &f);
        printf("       open a missing file: %s\n", gs_strerror(rc));
    }
    rc = gs_vfs_move(fs, path, to);
    printf("       move to the trash: %s (%d)\n", gs_strerror(rc), rc);
    if (rc == GS_OK) {
        rc = gs_vfs_rename(fs, to, path);
        printf("       moved back: %s\n", gs_strerror(rc));
        if (rc)
            return 1;
    }
    gs_vfs_rmtree(fs, ".trash/" D);
    return 0;
}

int main(int argc, char **argv)
{
    const char *url = getenv("GS_URL"), *user = getenv("GS_USER"), *pass = getenv("GS_PASS");
    gs_remote_config cfg;
    gs_vfs *fs, *fs2;
    gs_file *f;
    int rc;

    setvbuf(stdout, NULL, _IONBF, 0);
    if (!url || !user || !pass) {
        fprintf(stderr, "set GS_URL, GS_USER and GS_PASS\n");
        return 2;
    }
    memset(&cfg, 0, sizeof(cfg));
    cfg.type = GS_REMOTE_SMB;
    gs_strlcpy(cfg.url, url, sizeof(cfg.url));
    gs_strlcpy(cfg.username, user, sizeof(cfg.username));
    gs_strlcpy(cfg.password, pass, sizeof(cfg.password));
    if (gs_remote_parse_url(&cfg))
        return 2;
    fs = open_fs(&cfg);
    fs2 = open_fs(&cfg);
    if (!fs || !fs2)
        return 1;
    if (argc == 3 && !strcmp(argv[1], "probe")) {
        rc = probe(fs, argv[2]);
        gs_vfs_destroy(fs);
        gs_vfs_destroy(fs2);
        return rc;
    }

    gs_vfs_rmtree(fs, ".trash/" D);
    rc = gs_vfs_write_all(fs, ".trash/" D "/games/a b [0100].nup", "hello", 5);
    EXPECT(rc == GS_OK, "write test file");

    rc = gs_vfs_move(fs, ".trash/" D "/games/a b [0100].nup", ".trash/" D "/t1/nx2-flow/games/a b [0100].nup");
    printf("       plain move: %s\n", gs_strerror(rc));
    EXPECT(rc == GS_OK, "move a closed file");
    gs_vfs_rename(fs, ".trash/" D "/t1/nx2-flow/games/a b [0100].nup", ".trash/" D "/games/a b [0100].nup");

    rc = gs_vfs_open_read(fs, ".trash/" D "/games/a b [0100].nup", 0, &f);
    EXPECT(rc == GS_OK, "open it (same connection)");
    rc = gs_vfs_move(fs, ".trash/" D "/games/a b [0100].nup", ".trash/" D "/t2/nx2-flow/games/a b [0100].nup");
    printf("       move while open (same conn): %s\n", gs_strerror(rc));
    EXPECT(rc == GS_OK, "move a file open on the same connection");
    if (rc == GS_OK)
        gs_vfs_rename(fs, ".trash/" D "/t2/nx2-flow/games/a b [0100].nup", ".trash/" D "/games/a b [0100].nup");
    gs_file_close(f);

    rc = gs_vfs_open_read(fs2, ".trash/" D "/games/a b [0100].nup", 0, &f);
    EXPECT(rc == GS_OK, "open it (other connection)");
    rc = gs_vfs_move(fs, ".trash/" D "/games/a b [0100].nup", ".trash/" D "/t3/nx2-flow/games/a b [0100].nup");
    printf("       move while open (other conn): %s\n", gs_strerror(rc));
    EXPECT(rc == GS_OK, "move a file open on another connection");
    gs_file_close(f);

    rc = gs_vfs_rmtree(fs, ".trash/" D);
    EXPECT(rc == GS_OK, "clean up");
    gs_vfs_destroy(fs);
    gs_vfs_destroy(fs2);
    printf("%s\n", g_fail ? "FAILED" : "all ok");
    return g_fail ? 1 : 0;
}
