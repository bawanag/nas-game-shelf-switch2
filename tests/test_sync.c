/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 *
 * Sync engine tests with two local folders standing in for the SD card
 * and the NAS.
 */
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "../source/core/strutil.h"
#include "../source/engine/journal.h"
#include "../source/engine/plan.h"
#include "../source/engine/sync.h"
#include "../source/model/game.h"
#include "fakegame.h"
#include "test.h"

extern char g_tmp[256];

static gs_vfs *g_fs[2];
static gs_game_list g_list;
static bool g_strict = true;

static void rescan(void)
{
    CHECK_INT(gs_scan_side(&g_list, GS_SIDE_LOCAL, g_fs[0], GS_LOCAL_MANIFESTS), GS_OK);
    CHECK_INT(gs_scan_side(&g_list, GS_SIDE_REMOTE, g_fs[1], GS_REMOTE_MANIFESTS), GS_OK);
}

static gs_state st(const char *name, int side)
{
    gs_game *g = gs_game_list_find(&g_list, name);

    return g ? g->side[side].state : GS_STATE_ABSENT;
}

static void set_plan(const char *name, gs_plan p)
{
    static uint64_t seq;
    gs_game *g = gs_game_list_find(&g_list, name);

    CHECK(g != NULL);
    if (g) {
        g->plan = p;
        g->plan_seq = ++seq;
    }
}

struct cancel_at {
    atomic_int flag;
    uint64_t after;
};

static void cancel_cb(void *user, const gs_progress *p)
{
    struct cancel_at *c = user;

    if (c->after && p->done_bytes >= c->after)
        atomic_store(&c->flag, 1);
}

static int run(gs_game_result *res, size_t max, struct cancel_at *c, size_t *njobs)
{
    gs_plan_set ps;
    gs_sync_ctx ctx;
    int rc;

    CHECK_INT(gs_plan_build(&g_list, &ps), GS_OK);
    *njobs = ps.count;
    CHECK(ps.count <= max);
    memset(&ctx, 0, sizeof(ctx));
    ctx.fs[0] = g_fs[0];
    ctx.fs[1] = g_fs[1];
    ctx.device_id = "testdevice";
    ctx.strict_verify = g_strict;
    ctx.cancel = c ? &c->flag : NULL;
    ctx.progress = c ? cancel_cb : NULL;
    ctx.user = c;
    rc = gs_sync_run(&ctx, &ps, res);
    gs_plan_free(&ps);
    return rc;
}

static int count_tmp_cb(void *user, const gs_dirent *e)
{
    (void)e;
    (*(int *)user)++;
    return 0;
}

static int count_entries(gs_vfs *fs, const char *dir)
{
    int n = 0;

    gs_vfs_list(fs, dir, count_tmp_cb, &n);
    return n;
}

/* Fault injection: a file system that corrupts what is written to save
 * files, to check that a bad save copy is never committed. */
static gs_vfs_ops s_bad_ops;
static const gs_vfs_ops *s_real_ops;
static gs_file *s_bad_file;

static int bad_open_write(gs_vfs *fs, const char *path, uint64_t offset, gs_file **out)
{
    int rc = s_real_ops->open_write(fs, path, offset, out);

    if (!rc && strstr(path, "/save/"))
        s_bad_file = *out;
    return rc;
}

static int bad_write(gs_file *f, const void *buf, size_t size)
{
    if (f == s_bad_file && size) {
        uint8_t tmp[64];
        size_t n = size < sizeof(tmp) ? size : sizeof(tmp);
        int rc;

        memcpy(tmp, buf, n);
        tmp[0] ^= 0x5a;
        rc = s_real_ops->write(f, tmp, n);
        return rc || n == size ? rc : s_real_ops->write(f, (const uint8_t *)buf + n, size - n);
    }
    return s_real_ops->write(f, buf, size);
}

static int bad_close(gs_file *f)
{
    if (f == s_bad_file)
        s_bad_file = NULL;
    return s_real_ops->close(f);
}

static void corrupt_saves(gs_vfs *fs, bool on)
{
    if (on) {
        s_real_ops = fs->ops;
        s_bad_ops = *fs->ops;
        s_bad_ops.open_write = bad_open_write;
        s_bad_ops.write = bad_write;
        s_bad_ops.close = bad_close;
        fs->ops = &s_bad_ops;
    } else if (s_real_ops) {
        fs->ops = s_real_ops;
        s_bad_file = NULL;
    }
}

static int first_entry_cb(void *user, const gs_dirent *e)
{
    gs_strlcpy(user, e->name, GS_NAME_MAX);
    return 1;
}

/* True if path exists under the first (only) .trash/<stamp>/ folder. */
static bool in_trash(const char *path)
{
    char stamp[GS_NAME_MAX] = "", p[GS_PATH_MAX];

    gs_vfs_list(g_fs[1], GS_REMOTE_TRASH, first_entry_cb, stamp);
    snprintf(p, sizeof(p), "%s/%s/%s", GS_REMOTE_TRASH, stamp, path);
    return stamp[0] && gs_vfs_exists(g_fs[1], p);
}

void test_sync(void)
{
    char a[300], b[300];
    gs_game_result res[8];
    size_t n;
    int rc;

    snprintf(a, sizeof(a), "%s/sync_sd", g_tmp);
    snprintf(b, sizeof(b), "%s/sync_nas", g_tmp);
    mkdir(a, 0777);
    mkdir(b, 0777);
    g_fs[0] = gs_vfs_posix_create(a);
    g_fs[1] = gs_vfs_posix_create(b);
    g_fs[1]->is_remote = true;
    g_fs[0]->io_size = g_fs[1]->io_size = 4096; /* many chunks */

    fake_game(g_fs[0], "Alpha", 3, 20000);
    fake_game(g_fs[0], "Beta", 0, 30000);
    fake_game(g_fs[1], "Remote1", 2, 10000);
    rescan();

    /* Upload, download + trash remote, upload + delete local. */
    set_plan("Alpha", GS_PLAN_BOTH);
    set_plan("Remote1", GS_PLAN_LOCAL);
    set_plan("Beta", GS_PLAN_REMOTE);
    rc = run(res, 8, NULL, &n);
    CHECK_INT(rc, GS_OK);
    CHECK_INT(n, 3);
    /* Beta frees local space, so it runs first; then the download. */
    CHECK_STR(res[0].name, "Beta");
    CHECK_STR(res[1].name, "Remote1");
    CHECK_STR(res[2].name, "Alpha");
    rescan();
    CHECK_INT(st("Alpha", 0), GS_STATE_COMPLETE);
    CHECK_INT(st("Alpha", 1), GS_STATE_COMPLETE);
    CHECK(gs_game_list_find(&g_list, "Alpha")->side[1].manifest != NULL);
    CHECK(gs_game_list_find(&g_list, "Alpha")->side[0].manifest != NULL);
    CHECK_INT(st("Remote1", 0), GS_STATE_COMPLETE);
    CHECK_INT(st("Remote1", 1), GS_STATE_ABSENT);
    /* "Remote only" keeps the save on the console too. */
    CHECK_INT(st("Beta", 0), GS_STATE_RESIDUAL);
    CHECK_INT(st("Beta", 1), GS_STATE_COMPLETE);
    CHECK(gs_vfs_exists(g_fs[1], ".trash"));
    CHECK(!gs_vfs_exists(g_fs[1], GS_REMOTE_LOCK));
    CHECK(!gs_vfs_exists(g_fs[0], "config/nasgameshelf/journal.json"));
    CHECK(!gs_vfs_exists(g_fs[0], "switch/nx2-relink/Beta.nro"));
    CHECK(!gs_vfs_exists(g_fs[0], "nx2-relink/Beta/romfs.bin"));
    CHECK(!gs_vfs_exists(g_fs[0], "nx2-relink/Beta/log.txt"));
    CHECK(gs_vfs_exists(g_fs[0], "nx2-relink/Beta/save/slot0.bin"));
    CHECK(gs_vfs_exists(g_fs[1], "nx2-relink/Beta/save/slot0.bin"));
    CHECK(gs_game_plan_allowed(gs_game_list_find(&g_list, "Beta"), GS_PLAN_BOTH, true));
    /* "Local only" moves the whole remote copy, save included, to the trash. */
    CHECK(in_trash("switch/nx2-relink/Remote1.nro"));
    CHECK(in_trash("nx2-relink/Remote1/save/slot0.bin"));
    CHECK(!gs_vfs_exists(g_fs[1], "nx2-relink/Remote1"));

    /* Bringing Beta back: the remote save wins, a different kept local save
     * is backed up rather than lost. */
    gs_vfs_write_all(g_fs[0], "nx2-relink/Beta/save/slot0.bin", "LOCALX", 6);
    rescan();
    set_plan("Beta", GS_PLAN_BOTH);
    rc = run(res, 8, NULL, &n);
    CHECK_INT(rc, GS_OK);
    rescan();
    CHECK_INT(st("Beta", 0), GS_STATE_COMPLETE);
    {
        uint8_t *d, *e;
        size_t sz, sz2;

        CHECK_INT(gs_vfs_read_all(g_fs[0], "nx2-relink/Beta/save/slot0.bin", 100, &d, &sz), GS_OK);
        CHECK_INT(gs_vfs_read_all(g_fs[1], "nx2-relink/Beta/save/slot0.bin", 100, &e, &sz2), GS_OK);
        CHECK(sz == sz2 && !memcmp(d, e, sz));
        free(d);
        free(e);
    }
    CHECK(gs_vfs_exists(g_fs[0], GS_LOCAL_SAVE_BACKUP "/Beta"));
    set_plan("Beta", GS_PLAN_REMOTE);
    CHECK_INT(run(res, 8, NULL, &n), GS_OK);
    rescan();

    /* "Remote only" with damaged local game files but a newer local save:
     * the save is uploaded (local wins) and checked before the local game
     * files go; the save stays on the console as well. */
    set_plan("Beta", GS_PLAN_BOTH);
    CHECK_INT(run(res, 8, NULL, &n), GS_OK);
    gs_vfs_remove(g_fs[0], "nx2-relink/Beta/romfs.bin");
    gs_vfs_write_all(g_fs[0], "nx2-relink/Beta/save/slot0.bin", "NEWEST", 6);
    rescan();
    CHECK_INT(st("Beta", 0), GS_STATE_DAMAGED);
    CHECK_INT(st("Beta", 1), GS_STATE_COMPLETE);
    set_plan("Beta", GS_PLAN_REMOTE);
    CHECK_INT(run(res, 8, NULL, &n), GS_OK);
    CHECK_INT(res[0].kind, GS_RESULT_OK);
    rescan();
    CHECK_INT(st("Beta", 0), GS_STATE_RESIDUAL);
    CHECK_INT(st("Beta", 1), GS_STATE_COMPLETE);
    {
        uint8_t *d;
        size_t sz;

        CHECK_INT(gs_vfs_read_all(g_fs[1], "nx2-relink/Beta/save/slot0.bin", 100, &d, &sz), GS_OK);
        CHECK(sz == 6 && !memcmp(d, "NEWEST", 6));
        free(d);
        CHECK_INT(gs_vfs_read_all(g_fs[0], "nx2-relink/Beta/save/slot0.bin", 100, &d, &sz), GS_OK);
        CHECK(sz == 6 && !memcmp(d, "NEWEST", 6));
        free(d);
    }

    /* Nothing pending: no jobs. */
    set_plan("Alpha", GS_PLAN_BOTH);
    rc = run(res, 8, NULL, &n);
    CHECK_INT(n, 0);

    /* Changing a local save and syncing again moves the old remote save to
     * the trash and copies only what changed. */
    gs_vfs_write_all(g_fs[0], "nx2-relink/Alpha/save/slot0.bin", "SAVE2", 5);
    rescan();
    {
        gs_game *g = gs_game_list_find(&g_list, "Alpha");
        gs_plan_set ps;

        CHECK(!g->conflict); /* saves do not make a conflict */
        g->plan = GS_PLAN_REMOTE;
        gs_plan_build(&g_list, &ps);
        CHECK_INT(ps.count, 1);
        /* The remote copy is complete: only the save goes up. */
        CHECK_INT(ps.jobs[0].transfer_bytes, 5);
        gs_plan_free(&ps);
    }
    /* A save that does not arrive intact fails the job; the local copy,
     * which was to be deleted, stays. */
    corrupt_saves(g_fs[1], true);
    g_strict = false; /* saves are checked even without strict verify */
    rc = run(res, 8, NULL, &n);
    g_strict = true;
    corrupt_saves(g_fs[1], false);
    CHECK_INT(rc, GS_EVERIFY);
    CHECK_INT(res[0].kind, GS_RESULT_FAILED);
    rescan();
    CHECK_INT(st("Alpha", 0), GS_STATE_COMPLETE);
    {
        uint8_t *d;
        size_t sz;

        CHECK_INT(gs_vfs_read_all(g_fs[0], "nx2-relink/Alpha/save/slot0.bin", 100, &d, &sz), GS_OK);
        CHECK(sz == 5 && !memcmp(d, "SAVE2", 5));
        free(d);
        CHECK_INT(gs_vfs_read_all(g_fs[1], "nx2-relink/Alpha/save/slot0.bin", 100, &d, &sz), GS_OK);
        CHECK(sz != 5 || memcmp(d, "SAVE2", 5)); /* old remote save untouched */
        free(d);
    }

    /* A NAS game file with the wrong size: nothing is removed locally. */
    {
        uint8_t *keep;
        size_t ksz;

        CHECK_INT(gs_vfs_read_all(g_fs[1], "nx2-relink/Alpha/romfs.bin.01", 1 << 20, &keep, &ksz), GS_OK);
        gs_vfs_write_all(g_fs[1], "nx2-relink/Alpha/romfs.bin.01", "short", 5);
        set_plan("Alpha", GS_PLAN_REMOTE);
        rc = run(res, 8, NULL, &n);
        CHECK_INT(rc, GS_EVERIFY);
        CHECK_INT(res[0].kind, GS_RESULT_FAILED);
        CHECK(gs_vfs_exists(g_fs[0], "nx2-relink/Alpha/romfs.bin.01"));
        CHECK(gs_vfs_exists(g_fs[0], "switch/nx2-relink/Alpha.nro"));
        gs_vfs_write_all(g_fs[1], "nx2-relink/Alpha/romfs.bin.01", keep, ksz);
        free(keep);
        rescan();
        CHECK_INT(st("Alpha", 0), GS_STATE_COMPLETE);
        CHECK_INT(st("Alpha", 1), GS_STATE_COMPLETE);
    }

    set_plan("Alpha", GS_PLAN_REMOTE);
    rc = run(res, 8, NULL, &n);
    CHECK_INT(rc, GS_OK);
    CHECK(strstr(res[0].msg, "matched on the NAS by size") != NULL);
    rescan();
    CHECK_INT(st("Alpha", 0), GS_STATE_RESIDUAL);
    CHECK_INT(st("Alpha", 1), GS_STATE_COMPLETE);
    {
        uint8_t *d;
        size_t sz;

        CHECK_INT(gs_vfs_read_all(g_fs[1], "nx2-relink/Alpha/save/slot0.bin", 100, &d, &sz), GS_OK);
        CHECK(sz == 5 && !memcmp(d, "SAVE2", 5));
        free(d);
    }

    /* Cancel in the middle of a download: nothing is left behind locally. */
    set_plan("Alpha", GS_PLAN_BOTH);
    {
        struct cancel_at c = {0};

        c.after = 30000;
        rc = run(res, 8, &c, &n);
        CHECK_INT(rc, GS_ECANCELED);
        CHECK_INT(res[0].kind, GS_RESULT_CANCELED);
    }
    rescan();
    CHECK_INT(st("Alpha", 0), GS_STATE_RESIDUAL); /* the kept save survives the rollback */
    CHECK(gs_vfs_exists(g_fs[0], "nx2-relink/Alpha/save/slot0.bin"));
    CHECK(!gs_vfs_exists(g_fs[0], "nx2-relink/Alpha/romfs.bin.00.gshelf.tmp"));
    CHECK(!gs_vfs_exists(g_fs[0], "nx2-relink/Alpha/romfs.bin.00"));
    CHECK(!gs_vfs_exists(g_fs[0], "switch/nx2-relink/Alpha.nro"));
    CHECK_INT(st("Alpha", 1), GS_STATE_COMPLETE);
    CHECK(!gs_vfs_exists(g_fs[1], GS_REMOTE_LOCK));

    /* A crash during a copy is rolled back on the next start. */
    {
        gs_journal j = {0}, pend;

        j.active = true;
        gs_strlcpy(j.game, "Alpha", sizeof(j.game));
        j.dst_side = GS_SIDE_LOCAL;
        j.del_side = -1;
        gs_vfs_write_all(g_fs[0], "nx2-relink/Alpha/romfs.bin.00.gshelf.tmp", "x", 1);
        gs_journal_add_created(&j, "nx2-relink/Alpha/romfs.bin.00.gshelf.tmp");
        gs_journal_add_created(&j, "nx2-relink/Alpha/romfs.bin.00");
        j.pending = calloc(1, sizeof(*j.pending));
        gs_strlcpy(j.pending[0].name, "Alpha", GS_NAME_MAX);
        j.pending[0].plan = GS_PLAN_BOTH;
        j.npending = 1;
        CHECK_INT(gs_journal_save(g_fs[0], &j), GS_OK);
        gs_journal_free(&j);
        CHECK_INT(gs_sync_recover(g_fs[0], g_fs[1], &pend), GS_OK);
        CHECK(!gs_vfs_exists(g_fs[0], "nx2-relink/Alpha/romfs.bin.00.gshelf.tmp"));
        CHECK_INT(pend.npending, 1);
        gs_journal_free(&pend);
        CHECK(!gs_vfs_exists(g_fs[0], "config/nasgameshelf/journal.json"));
    }

    /* Another console holds the lock. */
    gs_vfs_write_all(g_fs[1], GS_REMOTE_LOCK, "{\"device\":\"other\",\"time\":9999999999}", 37);
    rescan();
    set_plan("Alpha", GS_PLAN_BOTH);
    rc = run(res, 8, NULL, &n);
    CHECK_INT(rc, GS_EBUSY);
    gs_vfs_remove(g_fs[1], GS_REMOTE_LOCK);

    /* Space check. */
    {
        gs_plan_set ps;
        gs_space_report r;
        uint64_t free_b[2] = {(2 * GS_GIB) + 100, UINT64_MAX};

        gs_plan_build(&g_list, &ps);
        gs_plan_check_space(&ps, free_b, GS_RESERVE_BYTES, &r);
        CHECK(!r.ok);
        CHECK(r.short_by[0] > 0);
        CHECK(r.unknown[1]);
        free_b[0] = (3 * GS_GIB);
        gs_plan_check_space(&ps, free_b, GS_RESERVE_BYTES, &r);
        CHECK(r.ok);
        gs_plan_free(&ps);
    }
    (void)count_entries;

    gs_game_list_free(&g_list);
    gs_vfs_destroy(g_fs[0]);
    gs_vfs_destroy(g_fs[1]);
}

static bool deleted_flag(const char *name, int side)
{
    gs_game *g = gs_game_list_find(&g_list, name);

    return g && g->side[side].manifest && g->side[side].manifest->deleted;
}

/* "Delete game on both side": game files go, saves stay, the game hides. */
void test_delete(void)
{
    char a[300], b[300];
    gs_game_result res[8];
    size_t n;
    int rc;

    snprintf(a, sizeof(a), "%s/del_sd", g_tmp);
    snprintf(b, sizeof(b), "%s/del_nas", g_tmp);
    mkdir(a, 0777);
    mkdir(b, 0777);
    g_fs[0] = gs_vfs_posix_create(a);
    g_fs[1] = gs_vfs_posix_create(b);
    g_fs[1]->is_remote = true;
    g_fs[0]->io_size = g_fs[1]->io_size = 4096;
    memset(&g_list, 0, sizeof(g_list));

    fake_game(g_fs[0], "Gamma", 2, 9000);
    fake_game(g_fs[1], "Delta", 0, 7000);
    fake_game(g_fs[0], "Eps", 0, 5000);
    rescan();
    set_plan("Gamma", GS_PLAN_BOTH);
    set_plan("Eps", GS_PLAN_BOTH);
    CHECK_INT(run(res, 8, NULL, &n), GS_OK);
    rescan();
    CHECK_INT(st("Gamma", 1), GS_STATE_COMPLETE);
    /* Not offered offline, nor for a game without game files. */
    CHECK(!gs_game_plan_allowed(gs_game_list_find(&g_list, "Gamma"), GS_PLAN_DELETE, false));
    CHECK(gs_game_plan_allowed(gs_game_list_find(&g_list, "Gamma"), GS_PLAN_DELETE, true));

    /* Local save newer than the NAS one: it wins and is kept on both. */
    gs_vfs_write_all(g_fs[0], "nx2-relink/Gamma/save/slot0.bin", "GSAVE2", 6);
    rescan();
    {
        gs_plan_set ps;

        set_plan("Gamma", GS_PLAN_DELETE);
        CHECK_INT(gs_plan_build(&g_list, &ps), GS_OK);
        CHECK_INT(ps.count, 1);
        CHECK_INT(ps.jobs[0].transfer_bytes, 6);
        gs_plan_free(&ps);
    }
    /* A save that does not reach the NAS intact: nothing is deleted. */
    corrupt_saves(g_fs[1], true);
    rc = run(res, 8, NULL, &n);
    corrupt_saves(g_fs[1], false);
    CHECK_INT(rc, GS_EVERIFY);
    CHECK_INT(res[0].kind, GS_RESULT_FAILED);
    CHECK(gs_vfs_exists(g_fs[0], "switch/nx2-relink/Gamma.nro"));
    CHECK(gs_vfs_exists(g_fs[1], "switch/nx2-relink/Gamma.nro"));
    CHECK(gs_vfs_exists(g_fs[0], "nx2-relink/Gamma/romfs.bin.01"));
    rescan();
    CHECK_INT(st("Gamma", 0), GS_STATE_COMPLETE);
    CHECK_INT(st("Gamma", 1), GS_STATE_COMPLETE);

    /* Cancelled before it starts: nothing is deleted. */
    {
        struct cancel_at c = {0};

        atomic_store(&c.flag, 1);
        set_plan("Gamma", GS_PLAN_DELETE);
        rc = run(res, 8, &c, &n);
        CHECK_INT(rc, GS_ECANCELED);
        CHECK(gs_vfs_exists(g_fs[0], "switch/nx2-relink/Gamma.nro"));
        CHECK(gs_vfs_exists(g_fs[1], "switch/nx2-relink/Gamma.nro"));
    }
    rescan();

    /* Both sides. */
    set_plan("Gamma", GS_PLAN_DELETE);
    rc = run(res, 8, NULL, &n);
    CHECK_INT(rc, GS_OK);
    CHECK_INT(res[0].kind, GS_RESULT_OK);
    CHECK(!gs_vfs_exists(g_fs[0], "switch/nx2-relink/Gamma.nro"));
    CHECK(!gs_vfs_exists(g_fs[0], "nx2-relink/Gamma/romfs.bin.00"));
    CHECK(!gs_vfs_exists(g_fs[0], "nx2-relink/Gamma/log.txt"));
    CHECK(!gs_vfs_exists(g_fs[1], "switch/nx2-relink/Gamma.nro"));
    CHECK(!gs_vfs_exists(g_fs[1], "nx2-relink/Gamma/romfs.bin.00"));
    CHECK(in_trash("switch/nx2-relink/Gamma.nro"));
    CHECK(in_trash("nx2-relink/Gamma/romfs.bin.01"));
    {
        uint8_t *d;
        size_t sz;

        CHECK_INT(gs_vfs_read_all(g_fs[0], "nx2-relink/Gamma/save/slot0.bin", 100, &d, &sz), GS_OK);
        CHECK(sz == 6 && !memcmp(d, "GSAVE2", 6));
        free(d);
        CHECK_INT(gs_vfs_read_all(g_fs[1], "nx2-relink/Gamma/save/slot0.bin", 100, &d, &sz), GS_OK);
        CHECK(sz == 6 && !memcmp(d, "GSAVE2", 6));
        free(d);
    }
    rescan();
    CHECK_INT(st("Gamma", 0), GS_STATE_RESIDUAL);
    CHECK_INT(st("Gamma", 1), GS_STATE_RESIDUAL);
    CHECK(deleted_flag("Gamma", 0));
    CHECK(deleted_flag("Gamma", 1));
    CHECK(gs_game_is_deleted(gs_game_list_find(&g_list, "Gamma")));
    CHECK_INT(gs_game_current_plan(gs_game_list_find(&g_list, "Gamma")), GS_PLAN_DELETE);
    CHECK(!gs_game_plan_allowed(gs_game_list_find(&g_list, "Gamma"), GS_PLAN_DELETE, true));
    CHECK(!gs_game_plan_allowed(gs_game_list_find(&g_list, "Gamma"), GS_PLAN_BOTH, true));
    /* Only the saves are listed in the records. */
    CHECK_INT(gs_game_list_find(&g_list, "Gamma")->side[1].manifest->count, 1);
    /* Hidden while the NAS is offline too. */
    gs_game_list_drop_side(&g_list, GS_SIDE_REMOTE);
    CHECK(gs_game_is_deleted(gs_game_list_find(&g_list, "Gamma")));
    rescan();

    /* One side only (NAS). */
    set_plan("Delta", GS_PLAN_DELETE);
    CHECK_INT(run(res, 8, NULL, &n), GS_OK);
    CHECK(!gs_vfs_exists(g_fs[1], "switch/nx2-relink/Delta.nro"));
    CHECK(gs_vfs_exists(g_fs[1], "nx2-relink/Delta/save/slot0.bin"));
    CHECK(!gs_vfs_exists(g_fs[0], "nx2-relink/Delta"));
    rescan();
    CHECK_INT(st("Delta", 0), GS_STATE_ABSENT);
    CHECK_INT(st("Delta", 1), GS_STATE_RESIDUAL);
    CHECK(gs_game_is_deleted(gs_game_list_find(&g_list, "Delta")));

    /* The game comes back: it shows again and the old record is dropped. */
    fake_game(g_fs[0], "Gamma", 2, 9000);
    gs_vfs_write_all(g_fs[0], "nx2-relink/Gamma/save/slot0.bin", "GSAVE2", 6);
    rescan();
    CHECK_INT(st("Gamma", 0), GS_STATE_COMPLETE);
    CHECK(!gs_game_is_deleted(gs_game_list_find(&g_list, "Gamma")));
    CHECK(!deleted_flag("Gamma", 0));
    CHECK(gs_game_current_plan(gs_game_list_find(&g_list, "Gamma")) != GS_PLAN_DELETE);
    CHECK(gs_game_plan_allowed(gs_game_list_find(&g_list, "Gamma"), GS_PLAN_BOTH, true));

    /* A crash during the deletion is finished on the next start. */
    {
        gs_journal j = {0}, pend;

        j.active = true;
        gs_strlcpy(j.game, "Eps", sizeof(j.game));
        j.phase = GS_JPHASE_DELETE_GAME;
        j.dst_side = GS_SIDE_REMOTE;
        j.del_side = GS_SIDE_REMOTE;
        /* The console side was already done. */
        gs_vfs_remove(g_fs[0], "switch/nx2-relink/Eps.nro");
        gs_vfs_remove(g_fs[0], "nx2-relink/Eps/romfs.bin");
        CHECK_INT(gs_journal_save(g_fs[0], &j), GS_OK);
        gs_journal_free(&j);
        CHECK_INT(gs_sync_recover(g_fs[0], g_fs[1], &pend), GS_OK);
        gs_journal_free(&pend);
        CHECK(!gs_vfs_exists(g_fs[1], "switch/nx2-relink/Eps.nro"));
        CHECK(gs_vfs_exists(g_fs[1], "nx2-relink/Eps/save/slot0.bin"));
        CHECK(gs_vfs_exists(g_fs[0], "nx2-relink/Eps/save/slot0.bin"));
        CHECK(!gs_vfs_exists(g_fs[0], "nx2-relink/Eps/log.txt"));
        rescan();
        CHECK(gs_game_is_deleted(gs_game_list_find(&g_list, "Eps")));
    }

    gs_game_list_free(&g_list);
    gs_vfs_destroy(g_fs[0]);
    gs_vfs_destroy(g_fs[1]);
}

/* Both sides have the game but the NAS copy is damaged: "Both" and
 * "Remote only" upload the missing or wrong files again. */
void test_reupload(void)
{
    char a[300], b[300];
    gs_game_result res[8];
    size_t n;

    snprintf(a, sizeof(a), "%s/reup_sd", g_tmp);
    snprintf(b, sizeof(b), "%s/reup_nas", g_tmp);
    mkdir(a, 0777);
    mkdir(b, 0777);
    g_fs[0] = gs_vfs_posix_create(a);
    g_fs[1] = gs_vfs_posix_create(b);
    g_fs[1]->is_remote = true;
    g_fs[0]->io_size = g_fs[1]->io_size = 4096;
    memset(&g_list, 0, sizeof(g_list));

    fake_game(g_fs[0], "Zeta", 3, 8000);
    fake_game(g_fs[0], "Eta", 0, 6000);
    rescan();
    set_plan("Zeta", GS_PLAN_BOTH);
    set_plan("Eta", GS_PLAN_BOTH);
    CHECK_INT(run(res, 8, NULL, &n), GS_OK);
    rescan();

    /* A romfs part missing, another one cut short, the NRO gone. */
    gs_vfs_remove(g_fs[1], "nx2-relink/Zeta/romfs.bin.01");
    gs_vfs_write_all(g_fs[1], "nx2-relink/Zeta/romfs.bin.02", "cut", 3);
    gs_vfs_remove(g_fs[1], "switch/nx2-relink/Eta.nro");
    rescan();
    CHECK_INT(st("Zeta", 0), GS_STATE_COMPLETE);
    CHECK_INT(st("Zeta", 1), GS_STATE_DAMAGED);
    CHECK_INT(st("Eta", 1), GS_STATE_DAMAGED);
    CHECK(gs_game_plan_allowed(gs_game_list_find(&g_list, "Zeta"), GS_PLAN_BOTH, true));

    set_plan("Zeta", GS_PLAN_BOTH);
    set_plan("Eta", GS_PLAN_REMOTE);
    CHECK_INT(run(res, 8, NULL, &n), GS_OK);
    CHECK_INT(n, 2);
    rescan();
    CHECK_INT(st("Zeta", 0), GS_STATE_COMPLETE);
    CHECK_INT(st("Zeta", 1), GS_STATE_COMPLETE);
    CHECK_INT(st("Eta", 0), GS_STATE_RESIDUAL);
    CHECK_INT(st("Eta", 1), GS_STATE_COMPLETE);
    {
        gs_dirent d;

        CHECK_INT(gs_vfs_stat(g_fs[1], "nx2-relink/Zeta/romfs.bin.02", &d), GS_OK);
        CHECK(d.size == 8000);
        CHECK(gs_vfs_exists(g_fs[1], "nx2-relink/Zeta/romfs.bin.01"));
        CHECK(gs_vfs_exists(g_fs[1], "switch/nx2-relink/Eta.nro"));
    }

    gs_game_list_free(&g_list);
    gs_vfs_destroy(g_fs[0]);
    gs_vfs_destroy(g_fs[1]);
}

/* ---- space check and job order ---------------------------------------- */

static void fake_side(gs_side *d, gs_state state, gs_ufile *files, size_t n)
{
    size_t i;

    d->state = state;
    d->files = files;
    d->nfiles = n;
    d->bytes = 0;
    for (i = 0; i < n; i++)
        d->bytes += files[i].size;
}

/* Local deletes first, then upload + local delete, then downloads, then
 * uploads; downloads must fit in free + freed - reserve; local saves kept
 * by "remote only" do not count as freed. */
void test_space_plan(void)
{
    static gs_ufile dl[] = {{"switch/nx2-relink/DL.nro", 7 * GS_GIB}};
    static gs_ufile up[] = {{"switch/nx2-relink/UP.nro", 1 * GS_GIB}};
    static gs_ufile del[] = {{"switch/nx2-relink/DEL.nro", 3 * GS_GIB}};
    static gs_ufile mv[] = {{"switch/nx2-relink/MV.nro", 2 * GS_GIB},
                            {"nx2-relink/MV/save/slot0.bin", 100 * 1024 * 1024}};
    gs_game g[4];
    gs_game_list l = {g, 4, 4, false};
    gs_plan_set ps;
    gs_space_report r;
    uint64_t free_b[2] = {4 * GS_GIB, 100 * GS_GIB};

    memset(g, 0, sizeof(g));
    gs_strlcpy(g[0].name, "DL", GS_NAME_MAX);
    fake_side(&g[0].side[1], GS_STATE_COMPLETE, dl, 1);
    g[0].plan = GS_PLAN_LOCAL;
    g[0].plan_seq = 1;
    gs_strlcpy(g[1].name, "UP", GS_NAME_MAX);
    fake_side(&g[1].side[0], GS_STATE_COMPLETE, up, 1);
    g[1].plan = GS_PLAN_BOTH;
    g[1].plan_seq = 2;
    gs_strlcpy(g[2].name, "DEL", GS_NAME_MAX);
    fake_side(&g[2].side[0], GS_STATE_COMPLETE, del, 1);
    g[2].plan = GS_PLAN_DELETE;
    g[2].plan_seq = 3;
    gs_strlcpy(g[3].name, "MV", GS_NAME_MAX);
    fake_side(&g[3].side[0], GS_STATE_COMPLETE, mv, 2);
    g[3].plan = GS_PLAN_REMOTE;
    g[3].plan_seq = 4;

    CHECK_INT(gs_plan_build(&l, &ps), GS_OK);
    CHECK_INT(ps.count, 4);
    if (ps.count == 4) {
        CHECK_STR(ps.jobs[0].game->name, "DEL");
        CHECK_STR(ps.jobs[1].game->name, "MV");
        CHECK_STR(ps.jobs[2].game->name, "DL");
        CHECK_STR(ps.jobs[3].game->name, "UP");
    }
    /* 7 GB download, 4 GB free + 5 GB deleted (save kept) - 2 GB reserve. */
    gs_plan_check_space(&ps, free_b, GS_RESERVE_BYTES, &r);
    CHECK(r.ok);
    CHECK(r.need[0] == 7 * GS_GIB);
    CHECK(r.freed[0] == 5 * GS_GIB);
    CHECK(r.peak[0] == 2 * GS_GIB);
    CHECK(r.need[1] == 3 * GS_GIB + 100 * 1024 * 1024);
    CHECK(r.freed[1] == 0);
    free_b[0] = 4 * GS_GIB - 1;
    gs_plan_check_space(&ps, free_b, GS_RESERVE_BYTES, &r);
    CHECK(!r.ok);
    CHECK(r.short_by[0] == 1);
    CHECK(r.short_by[1] == 0);
    /* The NAS side is checked too (remote deletes only go to the trash). */
    free_b[0] = 100 * GS_GIB;
    free_b[1] = 5 * GS_GIB;
    gs_plan_check_space(&ps, free_b, GS_RESERVE_BYTES, &r);
    CHECK(!r.ok);
    CHECK(r.short_by[1] == 100 * 1024 * 1024);
    gs_plan_free(&ps);
}

/* Runtime recheck: a download that no longer fits is skipped, the rest of
 * the sync goes on. */
static gs_vfs_ops s_small_ops;
static const gs_vfs_ops *s_small_real;

static int small_df(gs_vfs *fs, uint64_t *f, uint64_t *t)
{
    (void)fs;
    *f = GS_GIB;
    *t = 32 * GS_GIB;
    return GS_OK;
}

void test_space_runtime(void)
{
    char a[300], b[300];
    gs_game_result res[8];
    size_t n;
    int rc;

    snprintf(a, sizeof(a), "%s/space_sd", g_tmp);
    snprintf(b, sizeof(b), "%s/space_nas", g_tmp);
    mkdir(a, 0777);
    mkdir(b, 0777);
    g_fs[0] = gs_vfs_posix_create(a);
    g_fs[1] = gs_vfs_posix_create(b);
    g_fs[1]->is_remote = true;
    memset(&g_list, 0, sizeof(g_list));

    fake_game(g_fs[1], "Down1", 1, 5000);
    fake_game(g_fs[1], "Down2", 0, 5000);
    fake_game(g_fs[0], "Up1", 0, 5000);
    rescan();
    set_plan("Down1", GS_PLAN_LOCAL);
    set_plan("Down2", GS_PLAN_BOTH);
    set_plan("Up1", GS_PLAN_BOTH);

    s_small_real = g_fs[0]->ops;
    s_small_ops = *g_fs[0]->ops;
    s_small_ops.df = small_df;
    g_fs[0]->ops = &s_small_ops;
    rc = run(res, 8, NULL, &n);
    g_fs[0]->ops = s_small_real;

    CHECK_INT(rc, GS_ENOSPC);
    CHECK_INT(n, 3);
    CHECK_STR(res[0].name, "Down1");
    CHECK_INT(res[0].kind, GS_RESULT_FAILED);
    CHECK(strstr(res[0].msg, "not enough space on the console") != NULL);
    CHECK_INT(res[1].kind, GS_RESULT_FAILED);
    CHECK_STR(res[2].name, "Up1");
    CHECK_INT(res[2].kind, GS_RESULT_OK);
    rescan();
    CHECK_INT(st("Down1", 0), GS_STATE_ABSENT);
    CHECK_INT(st("Down1", 1), GS_STATE_COMPLETE);
    CHECK_INT(st("Down2", 0), GS_STATE_ABSENT);
    CHECK_INT(st("Up1", 1), GS_STATE_COMPLETE);
    CHECK(!gs_vfs_exists(g_fs[1], GS_REMOTE_LOCK));
    CHECK(!gs_vfs_exists(g_fs[0], "config/nasgameshelf/journal.json"));

    gs_game_list_free(&g_list);
    gs_vfs_destroy(g_fs[0]);
    gs_vfs_destroy(g_fs[1]);
}
