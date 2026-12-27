/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 *
 * nx2-flow games: the parsers, scan, sync and delete with two local folders,
 * then the FTP client against our own FTP server over 127.0.0.1.
 */
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "../source/core/strutil.h"
#include "../source/engine/plan.h"
#include "../source/engine/sync.h"
#include "../source/model/config.h"
#include "../source/model/flow.h"
#include "../source/model/game.h"
#include "../source/model/manifest.h"
#include "../source/net/ftpd.h"
#include "../source/vfs/vfs.h"
#include "test.h"

extern char g_tmp[256];

#define FTP_TEST_PORT 21221
#define T1            0x0100000000001000ull
#define T1HEX         "0100000000001000"
#define T2            0x0100000000002000ull
#define T2HEX         "0100000000002000"

static gs_vfs *s_fs[2];
static gs_game_list s_list;

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void wr64(uint8_t *p, uint64_t v)
{
    wr32(p, (uint32_t)v);
    wr32(p + 4, (uint32_t)(v >> 32));
}

/* META header with an ACI0 block holding the program id. */
static size_t make_npdm(uint8_t *out, uint64_t tid)
{
    memset(out, 0, 0xC0);
    memcpy(out, "META", 4);
    wr32(out + 0x70, 0x80);
    wr32(out + 0x74, 0x40);
    memcpy(out + 0x80, "ACI0", 4);
    wr64(out + 0x90, tid);
    return 0xC0;
}

/* One package (a game) with facts NPDM, icon and title. */
static uint8_t *make_nup(uint64_t tid, bool with_tid, const char *title, size_t *size)
{
    static const uint8_t jpg[] = {0xFF, 0xD8, 0xFF, 0xE0, 1, 2, 3, 4, 0xFF, 0xD9};
    uint8_t npdm[0xC0], *b = calloc(1, 4096);
    size_t meta_at = 0x80 + 0x70, at;
    size_t tl = strlen(title) + 1;

    make_npdm(npdm, tid);
    memcpy(b, "NUP\x01", 4);
    wr64(b + 8, 0x80);
    wr64(b + 16, 0x70);
    wr32(b + 0x48, 1);
    memcpy(b + 0x80, "TOC\x01", 4);
    wr64(b + 0x80 + 0x30, with_tid ? tid : 0);
    b[0x80 + 0x30 + 0x18] = 0; /* a game */
    wr64(b + 0x80 + 0x30 + 0x20, meta_at);
    at = meta_at;
    b[at] = 0;
    wr32(b + at + 4, sizeof(npdm));
    memcpy(b + at + 8, npdm, sizeof(npdm));
    at += 8 + sizeof(npdm);
    b[at] = 2;
    wr32(b + at + 4, sizeof(jpg));
    memcpy(b + at + 8, jpg, sizeof(jpg));
    at += 8 + sizeof(jpg);
    b[at] = 4;
    wr32(b + at + 4, (uint32_t)tl);
    memcpy(b + at + 8, title, tl);
    at += 8 + tl;
    wr32(b + 0x80 + 0x30 + 0x28, (uint32_t)(at - meta_at));
    *size = at + 1000; /* some "content" after the facts */
    return b;
}

static void put(gs_vfs *fs, const char *path, const void *data, size_t size)
{
    CHECK_INT(gs_vfs_write_all(fs, path, data, size), GS_OK);
}

static void put_text(gs_vfs *fs, const char *path, const char *text)
{
    put(fs, path, text, strlen(text));
}

static void put_bytes(gs_vfs *fs, const char *path, size_t size, uint8_t seed)
{
    uint8_t *b = malloc(size);
    size_t i;

    for (i = 0; i < size; i++)
        b[i] = (uint8_t)(i * 31 + seed);
    put(fs, path, b, size);
    free(b);
}

/* ---- parsers ---------------------------------------------------------------- */

static void test_flow_parsers(void)
{
    gs_flow_part pt;
    uint8_t npdm[0xC0], nsp[256];
    uint64_t tid;
    char title[64], out[GS_NAME_MAX];

    CHECK(gs_flow_part_name("Game.nup.001", &pt) == 1);
    CHECK_INT(pt.kind, GS_FLOW_PART_NUMBER);
    CHECK_INT(pt.index, 1);
    CHECK_INT(pt.type, GS_FLOW_FILE_NUP);
    CHECK(gs_flow_part_name("Game.part2.nup", &pt) == 1);
    CHECK_INT(pt.kind, GS_FLOW_PART_MIDWORD);
    CHECK_INT(pt.index, 2);
    CHECK(gs_flow_part_name("Game.nsp.part1", &pt) == 1);
    CHECK_INT(pt.kind, GS_FLOW_PART_WORD);
    CHECK_INT(pt.type, GS_FLOW_FILE_NSP);
    CHECK(gs_flow_part_name("Game.nu0", &pt) == 1);
    CHECK_INT(pt.kind, GS_FLOW_PART_NUX);
    CHECK(gs_flow_part_name("Game.nup", &pt) == 0);
    CHECK_INT(gs_flow_file_type("a.XCI"), GS_FLOW_FILE_XCI);
    CHECK_INT(gs_flow_file_type("a.txt"), GS_FLOW_FILE_NONE);

    CHECK(gs_flow_id_in_name("Zelda [0100ABCD00000000][v0].nsp") == 0x0100ABCD00000000ull);
    CHECK(gs_flow_id_in_name("Zelda [0100ABCD000000].nsp") == 0);
    gs_flow_plain_name(out, sizeof(out), "Zelda [0100ABCD00000000] (v2).nsp");
    CHECK_STR(out, "Zelda");
    CHECK(gs_flow_base_id(0x0100ABCD00000800ull) == 0x0100ABCD00000000ull);
    CHECK(gs_flow_base_id(0x0100ABCD00001001ull) == 0x0100ABCD00000000ull);
    CHECK(gs_flow_base_id(0x0100ABCD00000000ull) == 0x0100ABCD00000000ull);

    make_npdm(npdm, T1);
    CHECK(gs_flow_npdm_id(npdm, sizeof(npdm)) == T1);
    CHECK(gs_flow_npdm_id(npdm, 0x90) == 0);
    {
        static const char info[] = "title = Foo Game \r\ntitle_id=0x" T1HEX "\r\n";

        gs_flow_parse_info(info, 30, &tid, title, sizeof(title));
        CHECK(tid == 0); /* cut inside the title id */
        gs_flow_parse_info(info, sizeof(info) - 1, &tid, title, sizeof(title));
    }
    CHECK(tid == T1);
    CHECK_STR(title, "Foo Game");

    memset(nsp, 0, sizeof(nsp));
    memcpy(nsp, "PFS0", 4);
    wr32(nsp + 4, 2);
    wr32(nsp + 8, 64);
    strcpy((char *)nsp + 16 + 48, "x.nca");
    strcpy((char *)nsp + 16 + 48 + 6, "0100abcd000000000000000000000004.tik");
    CHECK(gs_flow_nsp_id(nsp, sizeof(nsp)) == 0x0100ABCD00000000ull);
    CHECK(gs_flow_nsp_id(nsp, 40) == 0);

    CHECK(gs_path_is_save("nx2-relink/A/save/x.bin"));
    CHECK(gs_path_is_save("nx2-flow/" T1HEX "/save/x.bin"));
    CHECK(gs_path_is_save("nx2-flow/" T1HEX "/saves/1/x.bin"));
    CHECK(gs_path_is_save("nx2-flow/" T1HEX "/lfs-save/u/x.bin"));
    CHECK(gs_path_is_save("nx2-flow/" T1HEX "/lfs-saves/1/u/x.bin"));
    CHECK(!gs_path_is_save("nx2-flow/" T1HEX "/mods/save/x.bin"));
    CHECK(!gs_path_is_save("nx2-flow/games/save/x.bin"));
    CHECK(gs_flow_path_is_content("nx2-flow/games/Foo/romfs.bin"));
    CHECK(!gs_flow_path_is_content("nx2-flow/" T1HEX "/mods/a.txt"));
    CHECK(!gs_flow_path_is_content("nx2-flow/" T1HEX "/save/a.bin"));
    CHECK(gs_manifest_is_content("nx2-flow/games/Foo/info.txt"));
    CHECK(!gs_manifest_is_content("nx2-flow/" T1HEX "/log.txt"));
    CHECK(gs_flow_is_tid_dir(T1HEX));
    CHECK(!gs_flow_is_tid_dir("games"));
}

/* ---- sync -------------------------------------------------------------------- */

static void rescan(void)
{
    CHECK_INT(gs_scan_side(&s_list, GS_SIDE_LOCAL, s_fs[0], GS_LOCAL_MANIFESTS), GS_OK);
    CHECK_INT(gs_scan_side(&s_list, GS_SIDE_REMOTE, s_fs[1], GS_REMOTE_MANIFESTS), GS_OK);
}

static gs_state st(const char *name, int side)
{
    gs_game *g = gs_game_list_find(&s_list, name);

    return g ? g->side[side].state : GS_STATE_ABSENT;
}

static void set_plan(const char *name, gs_plan p)
{
    static uint64_t seq;
    gs_game *g = gs_game_list_find(&s_list, name);

    CHECK(g != NULL);
    if (g) {
        g->plan = p;
        g->plan_seq = ++seq;
    }
}

static int run(size_t *njobs)
{
    gs_game_result res[8];
    gs_plan_set ps;
    gs_sync_ctx ctx;
    size_t i;
    int rc;

    CHECK_INT(gs_plan_build(&s_list, &ps), GS_OK);
    *njobs = ps.count;
    CHECK(ps.count <= 8);
    memset(&ctx, 0, sizeof(ctx));
    ctx.fs[0] = s_fs[0];
    ctx.fs[1] = s_fs[1];
    ctx.device_id = "testdevice";
    ctx.strict_verify = true;
    rc = gs_sync_run(&ctx, &ps, res);
    for (i = 0; rc && i < ps.count; i++)
        if (res[i].kind == GS_RESULT_FAILED)
            fprintf(stderr, "flow sync: %s: %s\n", res[i].name, res[i].msg);
    gs_plan_free(&ps);
    return rc;
}

static bool same_file(const char *path)
{
    uint8_t *a = NULL, *b = NULL;
    size_t na = 0, nb = 0;
    bool same;

    if (gs_vfs_read_all(s_fs[0], path, 1 << 20, &a, &na) || gs_vfs_read_all(s_fs[1], path, 1 << 20, &b, &nb)) {
        free(a);
        return false;
    }
    same = na == nb && !memcmp(a, b, na);
    free(a);
    free(b);
    return same;
}

static void make_flow_games(gs_vfs *fs)
{
    uint8_t npdm[0xC0], *nup;
    size_t nup_size;

    make_npdm(npdm, T1);
    put(fs, "nx2-flow/games/Foo/exefs/main.npdm", npdm, sizeof(npdm));
    put_bytes(fs, "nx2-flow/games/Foo/romfs.bin", 30000, 1);
    put_text(fs, "nx2-flow/games/Foo/info.txt", "title=Foo Game\n");
    put_bytes(fs, "nx2-flow/" T1HEX "/save/slot0.bin", 3000, 2);
    put_bytes(fs, "nx2-flow/" T1HEX "/saves/1/slot0.bin", 3000, 3);
    put_bytes(fs, "nx2-flow/" T1HEX "/lfs-save/0001/data.bin", 500, 4);
    put_text(fs, "nx2-flow/" T1HEX "/mods/a.txt", "mod");
    put_text(fs, "nx2-flow/" T1HEX "/log.txt", "log");
    put_bytes(fs, "nx2-flow/" T1HEX "/cache/0/big.bin", 5000, 5);

    nup = make_nup(T2, true, "Bar Title", &nup_size);
    put(fs, "nx2-flow/games/Bar.nup", nup, nup_size);
    free(nup);
}

/* The whole round: upload both, keep one remote only, bring it back,
 * delete it; LayeredFS blocks everything. */
static void flow_round(const char *what)
{
    gs_game *g;
    size_t n;
    int rc;

    gs_game_list_free(&s_list);
    make_flow_games(s_fs[0]);
    rescan();
    CHECK_INT(st("flow/" T1HEX, 0), GS_STATE_COMPLETE);
    CHECK_INT(st("flow/" T1HEX, 1), GS_STATE_ABSENT);
    CHECK_INT(st("flow/" T2HEX, 0), GS_STATE_COMPLETE);
    g = gs_game_list_find(&s_list, "flow/" T1HEX);
    CHECK(g && gs_game_is_flow(g));
    if (g) {
        CHECK_STR(g->side[0].label, "Foo Game");
        CHECK_INT(g->side[0].nentries, 1);
    }
    g = gs_game_list_find(&s_list, "flow/" T2HEX);
    if (g)
        CHECK_STR(g->side[0].label, "Bar Title");
    {
        char t[GS_PATH_MAX];

        g = gs_game_list_find(&s_list, "flow/" T1HEX);
        CHECK(g && gs_flow_launch_target(&g->side[0], t, sizeof(t)) == GS_OK && !strcmp(t, "nx2-flow/games/Foo"));
        g = gs_game_list_find(&s_list, "flow/" T2HEX);
        CHECK(g && gs_flow_launch_target(&g->side[0], t, sizeof(t)) == GS_OK && !strcmp(t, "nx2-flow/games/Bar.nup"));
    }

    /* 1. Upload both. The cache stays on the console. */
    set_plan("flow/" T1HEX, GS_PLAN_BOTH);
    set_plan("flow/" T2HEX, GS_PLAN_BOTH);
    rc = run(&n);
    CHECK_INT(rc, GS_OK);
    CHECK_INT(n, 2);
    rescan();
    CHECK_INT(st("flow/" T1HEX, 1), GS_STATE_COMPLETE);
    CHECK_INT(st("flow/" T2HEX, 1), GS_STATE_COMPLETE);
    CHECK(same_file("nx2-flow/games/Foo/romfs.bin"));
    CHECK(same_file("nx2-flow/games/Foo/exefs/main.npdm"));
    CHECK(same_file("nx2-flow/games/Bar.nup"));
    CHECK(same_file("nx2-flow/" T1HEX "/save/slot0.bin"));
    CHECK(same_file("nx2-flow/" T1HEX "/saves/1/slot0.bin"));
    CHECK(same_file("nx2-flow/" T1HEX "/lfs-save/0001/data.bin"));
    /* Only games and saves: mods, settings, logs and cache stay local. */
    CHECK(!gs_vfs_exists(s_fs[1], "nx2-flow/" T1HEX "/mods"));
    CHECK(!gs_vfs_exists(s_fs[1], "nx2-flow/" T1HEX "/log.txt"));
    CHECK(!gs_vfs_exists(s_fs[1], "nx2-flow/" T1HEX "/cache"));
    CHECK(gs_vfs_exists(s_fs[1], GS_REMOTE_MANIFESTS "/flow/" T1HEX ".json"));
    CHECK(gs_vfs_exists(s_fs[0], GS_LOCAL_MANIFESTS "/flow/" T1HEX ".json"));
    CHECK(!gs_vfs_exists(s_fs[1], GS_REMOTE_LOCK));
    g = gs_game_list_find(&s_list, "flow/" T1HEX);
    CHECK(g && !g->conflict);

    /* 2. A save changed on the console does not make the copies differ. */
    put_text(s_fs[0], "nx2-flow/" T1HEX "/saves/1/slot0.bin", "newer save");
    rescan();
    g = gs_game_list_find(&s_list, "flow/" T1HEX);
    CHECK(g && !g->conflict);

    /* 3. "Remote only": the newest saves go up first, then the game leaves
     * the console; its saves stay. */
    set_plan("flow/" T1HEX, GS_PLAN_REMOTE);
    set_plan("flow/" T2HEX, GS_PLAN_NONE);
    CHECK_INT(run(&n), GS_OK);
    rescan();
    CHECK(!gs_vfs_exists(s_fs[0], "nx2-flow/games/Foo"));
    CHECK(gs_vfs_exists(s_fs[0], "nx2-flow/games"));
    CHECK(gs_vfs_exists(s_fs[0], "nx2-flow/" T1HEX "/save/slot0.bin"));
    CHECK(gs_vfs_exists(s_fs[0], "nx2-flow/" T1HEX "/saves/1/slot0.bin"));
    CHECK(gs_vfs_exists(s_fs[0], "nx2-flow/" T1HEX "/lfs-save/0001/data.bin"));
    CHECK(gs_vfs_exists(s_fs[0], "nx2-flow/" T1HEX "/mods/a.txt"));
    CHECK(gs_vfs_exists(s_fs[0], "nx2-flow/" T1HEX "/log.txt"));
    CHECK_INT(st("flow/" T1HEX, 0), GS_STATE_RESIDUAL);
    {
        uint8_t *d = NULL;
        size_t sz = 0;

        CHECK_INT(gs_vfs_read_all(s_fs[1], "nx2-flow/" T1HEX "/saves/1/slot0.bin", 100, &d, &sz), GS_OK);
        CHECK(sz == 10 && d && !memcmp(d, "newer save", 10));
        free(d);
    }
    CHECK_INT(st("flow/" T1HEX, 1), GS_STATE_COMPLETE);

    /* 4. Back to the console. */
    set_plan("flow/" T1HEX, GS_PLAN_BOTH);
    CHECK_INT(run(&n), GS_OK);
    rescan();
    CHECK_INT(st("flow/" T1HEX, 0), GS_STATE_COMPLETE);
    CHECK(same_file("nx2-flow/games/Foo/romfs.bin"));
    CHECK(same_file("nx2-flow/" T1HEX "/saves/1/slot0.bin"));
    CHECK(gs_vfs_exists(s_fs[0], "nx2-flow/" T1HEX "/mods/a.txt"));

    /* 5. "Local only" for Bar: the remote copy goes to the trash. */
    set_plan("flow/" T2HEX, GS_PLAN_LOCAL);
    CHECK_INT(run(&n), GS_OK);
    rescan();
    CHECK(!gs_vfs_exists(s_fs[1], "nx2-flow/games/Bar.nup"));
    CHECK(gs_vfs_exists(s_fs[0], "nx2-flow/games/Bar.nup"));
    CHECK_INT(st("flow/" T2HEX, 1), GS_STATE_ABSENT);

    /* 6. LayeredFS: nothing of nx2-flow is synced, not even a game that
     * only the remote has. */
    put_text(s_fs[0], GS_FLOW_LAYERED, "");
    put_text(s_fs[1], "nx2-flow/games/Remote [0100000000003000].nsp", "not really an nsp");
    rescan();
    g = gs_game_list_find(&s_list, "flow/" T1HEX);
    CHECK(g && gs_game_blocked_reason(g) != NULL);
    CHECK(g && !gs_game_plan_allowed(g, GS_PLAN_BOTH, true));
    g = gs_game_list_find(&s_list, "flow/0100000000003000");
    CHECK(g != NULL);
    CHECK(g && !gs_game_plan_allowed(g, GS_PLAN_LOCAL, true));
    CHECK_INT(gs_vfs_remove(s_fs[0], GS_FLOW_LAYERED), GS_OK);
    rescan();
    g = gs_game_list_find(&s_list, "flow/0100000000003000");
    CHECK(g && gs_game_plan_allowed(g, GS_PLAN_LOCAL, true));
    CHECK_INT(gs_vfs_remove(s_fs[1], "nx2-flow/games/Remote [0100000000003000].nsp"), GS_OK);
    rescan();

    /* 7. Delete on both sides: the game files go, every save stays. */
    set_plan("flow/" T1HEX, GS_PLAN_DELETE);
    CHECK_INT(run(&n), GS_OK);
    rescan();
    CHECK(!gs_vfs_exists(s_fs[0], "nx2-flow/games/Foo"));
    CHECK(!gs_vfs_exists(s_fs[1], "nx2-flow/games/Foo"));
    CHECK(gs_vfs_exists(s_fs[0], "nx2-flow/" T1HEX "/saves/1/slot0.bin"));
    CHECK(gs_vfs_exists(s_fs[1], "nx2-flow/" T1HEX "/saves/1/slot0.bin"));
    CHECK(gs_vfs_exists(s_fs[1], "nx2-flow/" T1HEX "/lfs-save/0001/data.bin"));
    CHECK(gs_vfs_exists(s_fs[0], "nx2-flow/" T1HEX "/log.txt"));
    g = gs_game_list_find(&s_list, "flow/" T1HEX);
    CHECK(g && gs_game_is_deleted(g));
    if (g_failures)
        fprintf(stderr, "flow round (%s) had failures\n", what);
}

static void test_flow_sync(void)
{
    char a[300], b[300];

    snprintf(a, sizeof(a), "%s/flow_sd", g_tmp);
    snprintf(b, sizeof(b), "%s/flow_nas", g_tmp);
    mkdir(a, 0777);
    mkdir(b, 0777);
    s_fs[0] = gs_vfs_posix_create(a);
    s_fs[1] = gs_vfs_posix_create(b);
    s_fs[1]->is_remote = true;
    s_fs[0]->io_size = s_fs[1]->io_size = 4096;
    flow_round("posix");
    gs_game_list_free(&s_list);
    gs_vfs_destroy(s_fs[0]);
    gs_vfs_destroy(s_fs[1]);
}

/* ---- delete when the NAS refuses the move ---------------------------------- */

/* The remote is a posix folder whose rename fails for the games: like an SMB
 * server where an old connection still holds the file open. */
static const gs_vfs_ops *s_posix_ops;
static gs_vfs_ops s_faulty_ops;
static int s_rename_err;

static int faulty_rename(gs_vfs *fs, const char *from, const char *to)
{
    if (s_rename_err && !strncmp(from, "nx2-flow/games/", 15))
        return s_rename_err;
    return s_posix_ops->rename(fs, from, to);
}

static void test_flow_delete_refused(void)
{
    char a[300], b[300];
    size_t n;
    int rc;

    snprintf(a, sizeof(a), "%s/flowdel_sd", g_tmp);
    snprintf(b, sizeof(b), "%s/flowdel_nas", g_tmp);
    mkdir(a, 0777);
    mkdir(b, 0777);
    s_fs[0] = gs_vfs_posix_create(a);
    s_fs[1] = gs_vfs_posix_create(b);
    s_fs[1]->is_remote = true;
    s_fs[0]->io_size = s_fs[1]->io_size = 4096;
    s_posix_ops = s_fs[1]->ops;
    s_faulty_ops = *s_posix_ops;
    s_faulty_ops.rename = faulty_rename;
    s_fs[1]->ops = &s_faulty_ops;

    gs_game_list_free(&s_list);
    make_flow_games(s_fs[0]);
    rescan();
    set_plan("flow/" T2HEX, GS_PLAN_BOTH);
    CHECK_INT(run(&n), GS_OK);
    rescan();
    CHECK_INT(st("flow/" T2HEX, 1), GS_STATE_COMPLETE);

    /* "Not found" while the file is there (libsmb2 used to report an old NT
     * status): not taken for "already gone". */
    s_rename_err = GS_ENOENT;
    set_plan("flow/" T2HEX, GS_PLAN_DELETE);
    rc = run(&n);
    CHECK(rc != GS_OK);
    CHECK(gs_vfs_exists(s_fs[1], "nx2-flow/games/Bar.nup"));

    /* Sharing violation: the delete fails and says so. */
    s_rename_err = GS_EINUSE;
    rescan();
    set_plan("flow/" T2HEX, GS_PLAN_DELETE);
    rc = run(&n);
    CHECK(rc != GS_OK);
    CHECK(gs_vfs_exists(s_fs[1], "nx2-flow/games/Bar.nup"));

    /* The NAS lets go: the next delete finishes. */
    s_rename_err = 0;
    rescan();
    set_plan("flow/" T2HEX, GS_PLAN_DELETE);
    CHECK_INT(run(&n), GS_OK);
    CHECK(!gs_vfs_exists(s_fs[1], "nx2-flow/games/Bar.nup"));
    CHECK(!gs_vfs_exists(s_fs[0], "nx2-flow/games/Bar.nup"));
    rescan();
    CHECK(st("flow/" T2HEX, 1) != GS_STATE_COMPLETE);

    s_fs[1]->ops = s_posix_ops;
    gs_game_list_free(&s_list);
    gs_vfs_destroy(s_fs[0]);
    gs_vfs_destroy(s_fs[1]);
}

/* ---- FTP client ------------------------------------------------------------- */

static int count_cb(void *user, const gs_dirent *e)
{
    (void)e;
    (*(int *)user)++;
    return 0;
}

static gs_vfs *ftp_open(const char *path, int *err)
{
    gs_remote_config cfg;
    char detail[200];

    memset(&cfg, 0, sizeof(cfg));
    cfg.type = GS_REMOTE_FTP;
    snprintf(cfg.url, sizeof(cfg.url), "ftp://127.0.0.1:%d/%s", FTP_TEST_PORT, path);
    CHECK_INT(gs_remote_parse_url(&cfg), GS_OK);
    gs_strlcpy(cfg.username, "tester", sizeof(cfg.username));
    gs_strlcpy(cfg.password, "secret", sizeof(cfg.password));
    return gs_vfs_ftp_create(&cfg, err, detail, sizeof(detail));
}

static void test_ftp_client(void)
{
    char root[300], p[400];
    gs_ftpd *srv = NULL;
    gs_vfs *fs;
    gs_dirent e;
    gs_file *f, *g;
    uint8_t *data;
    size_t size;
    char buf[64];
    int err, n;
    uint64_t fr, tot;

    snprintf(root, sizeof(root), "%s/ftpnas", g_tmp);
    mkdir(root, 0777);
    snprintf(p, sizeof(p), "%s/shelf", root);
    mkdir(p, 0777);
    CHECK_INT(gs_ftpd_start(&srv, root, FTP_TEST_PORT, NULL), GS_OK);
    if (!srv)
        return;

    fs = ftp_open("missing", &err);
    CHECK(fs == NULL);
    CHECK_INT(err, GS_ENOSHARE);
    fs = ftp_open("shelf", &err);
    CHECK_INT(err, GS_OK);
    if (!fs) {
        gs_ftpd_stop(srv);
        return;
    }
    CHECK_STR(fs->kind, "ftp");
    CHECK(fs->is_remote);

    /* Files and folders. */
    CHECK_INT(gs_vfs_mkdirs(fs, "a/b c/d"), GS_OK);
    CHECK_INT(gs_vfs_mkdir(fs, "a"), GS_EEXIST);
    CHECK_INT(gs_vfs_write_all(fs, "a/b c/d/hello.txt", "hello world", 11), GS_OK);
    CHECK_INT(gs_vfs_stat(fs, "a/b c/d/hello.txt", &e), GS_OK);
    CHECK(!e.is_dir && e.size == 11 && e.mtime > 0);
    CHECK_STR(e.name, "hello.txt");
    CHECK_INT(gs_vfs_stat(fs, "a/b c", &e), GS_OK);
    CHECK(e.is_dir);
    CHECK_INT(gs_vfs_stat(fs, "a/nope", &e), GS_ENOENT);
    CHECK_INT(gs_vfs_read_all(fs, "a/b c/d/hello.txt", 100, &data, &size), GS_OK);
    CHECK(size == 11 && !memcmp(data, "hello world", 11));
    free(data);
    CHECK_INT(gs_vfs_read_at(fs, "a/b c/d/hello.txt", 6, buf, 5), GS_OK);
    CHECK(!memcmp(buf, "world", 5));
    n = 0;
    CHECK_INT(gs_vfs_list(fs, "a/b c/d", count_cb, &n), GS_OK);
    CHECK_INT(n, 1);
    n = 0;
    CHECK_INT(gs_vfs_list(fs, "", count_cb, &n), GS_OK);
    CHECK_INT(n, 1);
    CHECK_INT(gs_vfs_list(fs, "a/none", count_cb, &n), GS_ENOENT);
    snprintf(p, sizeof(p), "%s/shelf/a/b c/d/hello.txt", root);
    {
        struct stat sb;

        CHECK(stat(p, &sb) == 0 && sb.st_size == 11);
    }

    /* Rename never replaces. */
    CHECK_INT(gs_vfs_write_all(fs, "a/other.txt", "x", 1), GS_OK);
    CHECK_INT(gs_vfs_rename(fs, "a/other.txt", "a/b c/d/hello.txt"), GS_EEXIST);
    CHECK_INT(gs_vfs_rename(fs, "a/other.txt", "a/moved.txt"), GS_OK);
    CHECK(!gs_vfs_exists(fs, "a/other.txt"));
    CHECK_INT(gs_vfs_rename(fs, "a/none.txt", "a/x.txt"), GS_ENOENT);
    CHECK_INT(gs_vfs_rmdir(fs, "a"), GS_EEXIST);
    CHECK_INT(gs_vfs_remove(fs, "a/none.txt"), GS_ENOENT);

    /* Resumed upload, and a command between reads of an open file. */
    CHECK_INT(gs_vfs_open_write(fs, "a/part.bin", 0, &f), GS_OK);
    CHECK_INT(gs_file_write(f, "01234", 5), GS_OK);
    CHECK_INT(gs_file_close(f), GS_OK);
    CHECK_INT(gs_vfs_open_write(fs, "a/part.bin", 5, &f), GS_OK);
    CHECK_INT(gs_file_write(f, "567", 3), GS_OK);
    CHECK_INT(gs_vfs_stat(fs, "a/moved.txt", &e), GS_OK); /* ends the STOR */
    CHECK_INT(gs_file_write(f, "89", 2), GS_OK);          /* goes on with APPE */
    CHECK_INT(gs_file_close(f), GS_OK);
    CHECK_INT(gs_vfs_read_all(fs, "a/part.bin", 100, &data, &size), GS_OK);
    CHECK(size == 10 && !memcmp(data, "0123456789", 10));
    free(data);
    CHECK_INT(gs_vfs_open_read(fs, "a/part.bin", 2, &f), GS_OK);
    CHECK_INT(gs_file_read(f, buf, 3), 3);
    CHECK(!memcmp(buf, "234", 3));
    CHECK_INT(gs_vfs_open_read(fs, "a/moved.txt", 0, &g), GS_OK);
    CHECK_INT(gs_file_read(g, buf, 10), 1);
    CHECK_INT(gs_file_read(g, buf, 10), 0);
    CHECK_INT(gs_file_close(g), GS_OK);
    {
        size_t got = 0;
        int64_t r;

        while ((r = gs_file_read(f, buf + got, sizeof(buf) - got)) > 0)
            got += (size_t)r;
        CHECK_INT(r, 0);
        CHECK_INT(got, 5);
        CHECK(!memcmp(buf, "56789", 5));
    }
    CHECK_INT(gs_file_close(f), GS_OK);
    CHECK_INT(gs_vfs_open_read(fs, "a/none.bin", 0, &f), GS_ENOENT);
    CHECK_INT(gs_vfs_df(fs, &fr, &tot), GS_ENOTSUP);

    CHECK_INT(gs_vfs_rmtree(fs, "a"), GS_OK);
    CHECK(!gs_vfs_exists(fs, "a"));
    CHECK_INT(gs_vfs_reconnect(fs), GS_OK);
    CHECK(gs_vfs_exists(fs, ""));

    /* The whole nx2-flow round with the FTP server as the NAS. */
    {
        char a[300];

        snprintf(a, sizeof(a), "%s/flow_sd_ftp", g_tmp);
        mkdir(a, 0777);
        s_fs[0] = gs_vfs_posix_create(a);
        s_fs[1] = fs;
        flow_round("ftp");
        snprintf(p, sizeof(p), "%s/shelf/nx2-flow/" T1HEX "/saves/1/slot0.bin", root);
        {
            struct stat sb;

            CHECK(stat(p, &sb) == 0);
        }
        gs_game_list_free(&s_list);
        gs_vfs_destroy(s_fs[0]);
    }
    gs_vfs_destroy(fs);
    gs_ftpd_stop(srv);
}

/* A side with these entries (NULL ends) and these files (NULL ends). */
static void target_of(const char *const *entries, const char *const *files, char *out, size_t size, int *rc)
{
    static char e[8][GS_PATH_MAX];
    static gs_ufile f[16];
    gs_side s;
    size_t i;

    memset(&s, 0, sizeof(s));
    for (i = 0; entries[i]; i++)
        gs_strlcpy(e[i], entries[i], sizeof(e[i]));
    s.entries = e;
    s.nentries = i;
    for (i = 0; files[i]; i++) {
        gs_strlcpy(f[i].path, files[i], sizeof(f[i].path));
        f[i].size = 1;
    }
    s.files = f;
    s.nfiles = i;
    *rc = gs_flow_launch_target(&s, out, size);
}

static void test_flow_target(void)
{
    char t[GS_PATH_MAX];
    int rc;

    {
        const char *e[] = {"nx2-flow/games/A b.nup", NULL}, *f[] = {"nx2-flow/games/A b.nup", NULL};
        target_of(e, f, t, sizeof(t), &rc);
        CHECK_INT(rc, GS_OK);
        CHECK_STR(t, "nx2-flow/games/A b.nup");
    }
    {
        const char *e[] = {"nx2-flow/games/G.nup.01", "nx2-flow/games/G.nup.00", NULL};
        target_of(e, e, t, sizeof(t), &rc);
        CHECK_INT(rc, GS_OK);
        CHECK_STR(t, "nx2-flow/games/G.nup.00");
    }
    {
        const char *e[] = {"nx2-flow/games/G.nup", NULL};
        const char *f[] = {"nx2-flow/games/G.nup/01", "nx2-flow/games/G.nup/00", NULL};
        target_of(e, f, t, sizeof(t), &rc);
        CHECK_INT(rc, GS_OK);
        CHECK_STR(t, "nx2-flow/games/G.nup/00");
    }
    {
        /* A NUP before a game folder, a game folder before an NSP. */
        const char *e[] = {"nx2-flow/games/X [0100000000001000].nsp", "nx2-flow/games/Foo", NULL};
        const char *f[] = {"nx2-flow/games/X [0100000000001000].nsp", "nx2-flow/games/Foo/exefs/main",
                           "nx2-flow/games/Foo/romfs.bin", NULL};
        target_of(e, f, t, sizeof(t), &rc);
        CHECK_INT(rc, GS_OK);
        CHECK_STR(t, "nx2-flow/games/Foo");
    }
    {
        const char *e[] = {"nx2-flow/games/X.xci", NULL};
        target_of(e, e, t, sizeof(t), &rc);
        CHECK_STR(t, "nx2-flow/games/X.xci");
    }
    {
        const char *e[] = {NULL};
        target_of(e, e, t, sizeof(t), &rc);
        CHECK_INT(rc, GS_ENOENT);
        CHECK_STR(t, "");
    }
}

void test_flow(void)
{
    test_flow_parsers();
    test_flow_target();
    test_flow_sync();
    test_flow_delete_refused();
    test_ftp_client();
}
