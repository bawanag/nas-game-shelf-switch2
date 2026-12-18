/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 *
 * Integration check of the SMB backend against a real server. Credentials
 * come from the environment so they never appear on the command line:
 *   GS_URL='\\host\share\scratch/dir' GS_USER=... GS_PASS=... smbcheck
 * The folder must exist and should be a scratch folder: the check creates
 * and deletes "gs_smbcheck" below it.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../source/core/md5.h"
#include "../source/core/strutil.h"
#include "../source/model/config.h"
#include "../source/vfs/vfs.h"

static int g_fail;

#define EXPECT(cond, what)                                   \
    do {                                                     \
        int _ok = (cond);                                    \
        printf("[%s] %s\n", _ok ? " ok " : "FAIL", what);    \
        if (!_ok)                                            \
            g_fail++;                                        \
    } while (0)

static int count_cb(void *user, const gs_dirent *e)
{
    (*(int *)user)++;
    printf("       %s %-20s %llu\n", e->is_dir ? "d" : "-", e->name, (unsigned long long)e->size);
    return 0;
}

static int try_connect(const gs_remote_config *base, const char *user, const char *pass,
                       const char *url, char *detail)
{
    gs_remote_config c = *base;
    gs_vfs *fs;
    int err;

    if (user)
        gs_strlcpy(c.username, user, sizeof(c.username));
    if (pass)
        gs_strlcpy(c.password, pass, sizeof(c.password));
    if (url) {
        gs_strlcpy(c.url, url, sizeof(c.url));
        if (gs_remote_parse_url(&c))
            return GS_EINVAL;
    }
    fs = gs_vfs_remote_create(&c, &err, detail, 200);
    gs_vfs_destroy(fs);
    return err;
}

int main(void)
{
    const char *url = getenv("GS_URL"), *user = getenv("GS_USER"), *pass = getenv("GS_PASS");
    gs_remote_config cfg;
    gs_vfs *fs;
    char detail[200], hex1[33], hex2[33], bad[GS_PATH_MAX];
    int err, n = 0;
    size_t size = 3 * 1024 * 1024 + 123, i;
    uint8_t *buf, d[16];
    gs_md5 m;

    if (!url || !user || !pass) {
        fprintf(stderr, "set GS_URL, GS_USER and GS_PASS\n");
        return 2;
    }
    memset(&cfg, 0, sizeof(cfg));
    cfg.type = GS_REMOTE_SMB;
    gs_strlcpy(cfg.url, url, sizeof(cfg.url));
    gs_strlcpy(cfg.username, user, sizeof(cfg.username));
    gs_strlcpy(cfg.password, pass, sizeof(cfg.password));
    if (gs_remote_parse_url(&cfg)) {
        fprintf(stderr, "bad GS_URL\n");
        return 2;
    }

    err = try_connect(&cfg, NULL, "wrong-password-x", NULL, detail);
    printf("       wrong password: %s (%s)\n", gs_strerror(err), detail);
    EXPECT(err == GS_EAUTH, "wrong password gives GS_EAUTH");
    snprintf(bad, sizeof(bad), "\\\\%s\\no_such_share_gs", cfg.host);
    err = try_connect(&cfg, NULL, NULL, bad, detail);
    EXPECT(err == GS_ENOSHARE, "missing share gives GS_ENOSHARE");
    snprintf(bad, sizeof(bad), "\\\\%s\\%s\\%s/no_such_dir_gs", cfg.host, cfg.share, cfg.path);
    err = try_connect(&cfg, NULL, NULL, bad, detail);
    EXPECT(err == GS_ENOSHARE, "missing folder gives GS_ENOSHARE");
    err = try_connect(&cfg, NULL, NULL, "\\\\192.0.2.1\\x", detail);
    printf("       unreachable host: %s (%s)\n", gs_strerror(err), detail);
    EXPECT(err == GS_EHOST || err == GS_ENET, "unreachable host gives GS_EHOST/GS_ENET");

    fs = gs_vfs_remote_create(&cfg, &err, detail, sizeof(detail));
    EXPECT(fs != NULL, "connect");
    if (!fs) {
        printf("       %s: %s\n", gs_strerror(err), detail);
        return 1;
    }
    printf("       %s\n", fs->info);
    {
        uint64_t f = 0, t = 0;
        char a[32], b[32];

        EXPECT(gs_vfs_df(fs, &f, &t) == GS_OK && t > 0, "df");
        gs_format_size(a, sizeof(a), f);
        gs_format_size(b, sizeof(b), t);
        printf("       free %s of %s\n", a, b);
    }

    gs_vfs_rmtree(fs, "gs_smbcheck");
    EXPECT(gs_vfs_mkdirs(fs, "gs_smbcheck/a/b") == GS_OK, "mkdirs");

    buf = malloc(size);
    for (i = 0; i < size; i++)
        buf[i] = (uint8_t)(i * 2654435761u >> 13);
    gs_md5_init(&m);
    gs_md5_update(&m, buf, size);
    gs_md5_final(&m, d);
    gs_md5_hex(d, hex1);
    {
        gs_file *f;

        EXPECT(gs_vfs_open_write(fs, "gs_smbcheck/a/b/big.bin.gshelf.tmp", 0, &f) == GS_OK, "open write");
        EXPECT(gs_file_write(f, buf, size / 2) == GS_OK, "write part 1");
        gs_file_close(f);
        /* Resume at an offset like an interrupted transfer would. */
        EXPECT(gs_vfs_open_write(fs, "gs_smbcheck/a/b/big.bin.gshelf.tmp", size / 2, &f) == GS_OK,
               "reopen write at offset");
        EXPECT(gs_file_write(f, buf + size / 2, size - size / 2) == GS_OK, "write part 2");
        EXPECT(gs_file_close(f) == GS_OK, "close");
    }
    EXPECT(gs_vfs_rename(fs, "gs_smbcheck/a/b/big.bin.gshelf.tmp", "gs_smbcheck/a/b/big.bin") == GS_OK, "rename");
    {
        gs_dirent st;

        EXPECT(gs_vfs_stat(fs, "gs_smbcheck/a/b/big.bin", &st) == GS_OK && st.size == size, "stat size");
    }
    {
        gs_file *f;
        uint8_t *rb = malloc(fs->io_size);
        int64_t r;

        gs_md5_init(&m);
        EXPECT(gs_vfs_open_read(fs, "gs_smbcheck/a/b/big.bin", 0, &f) == GS_OK, "open read");
        while ((r = gs_file_read(f, rb, fs->io_size)) > 0)
            gs_md5_update(&m, rb, (size_t)r);
        gs_file_close(f);
        gs_md5_final(&m, d);
        gs_md5_hex(d, hex2);
        EXPECT(r == 0 && !strcmp(hex1, hex2), "read back md5 matches");
        free(rb);
    }
    EXPECT(gs_vfs_write_all(fs, "gs_smbcheck/x.json", "{}", 2) == GS_OK, "write_all");
    EXPECT(gs_vfs_write_all(fs, "gs_smbcheck/x.json", "{\"a\":1}", 7) == GS_OK, "write_all replaces");
    EXPECT(gs_vfs_rename(fs, "gs_smbcheck/x.json", "gs_smbcheck/a/b/big.bin") == GS_EEXIST,
           "rename onto existing gives GS_EEXIST");
    EXPECT(gs_vfs_move(fs, "gs_smbcheck/a", "gs_smbcheck/.trash/20261211-000000/a") == GS_OK,
           "move dir into trash");
    EXPECT(gs_vfs_list(fs, "gs_smbcheck", count_cb, &n) == GS_OK && n == 2, "list");
    EXPECT(gs_vfs_reconnect(fs) == GS_OK, "reconnect");
    EXPECT(gs_vfs_exists(fs, "gs_smbcheck/x.json"), "usable after reconnect");
    EXPECT(gs_vfs_stat(fs, "gs_smbcheck/nope", &(gs_dirent){0}) == GS_ENOENT, "missing gives GS_ENOENT");
    EXPECT(gs_vfs_rmtree(fs, "gs_smbcheck") == GS_OK, "rmtree");
    EXPECT(!gs_vfs_exists(fs, "gs_smbcheck"), "cleaned up");
    free(buf);
    gs_vfs_destroy(fs);
    printf(g_fail ? "%d check(s) failed\n" : "all SMB checks passed\n", g_fail);
    return g_fail ? 1 : 0;
}
