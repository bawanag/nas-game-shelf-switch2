/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 *
 * Headless check of the background worker against a real SMB server:
 * liveness probe, folder moved away and back, game added remotely, bad
 * address, download and upload through the worker (requirements 6.1a, 11).
 *
 *   GS_URL='\\host\share\scratch' GS_USER=... GS_PASS=... workercheck <local dir>
 *
 * GS_URL must be a scratch folder: it is filled with fake games and emptied
 * again at the end.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "../source/app/worker.h"
#include "../source/core/log.h"
#include "../source/core/strutil.h"
#include "../source/vfs/vfs.h"
#include "../tests/fakegame.h"

static int s_fail;

#define EXPECT(cond, ...)                                                                          \
    do {                                                                                           \
        if (cond) {                                                                                \
            printf("  ok   ");                                                                     \
        } else {                                                                                   \
            printf("  FAIL ");                                                                     \
            s_fail++;                                                                              \
        }                                                                                          \
        printf(__VA_ARGS__);                                                                       \
        printf("\n");                                                                              \
        fflush(stdout);                                                                            \
    } while (0)

static void snapshot(gs_app *app, gs_remote_state *st, size_t *remote_games, size_t *games, char *reason)
{
    size_t i;

    pthread_mutex_lock(&app->lock);
    *st = app->remote_state;
    *games = app->list.count;
    *remote_games = 0;
    for (i = 0; i < app->list.count; i++)
        *remote_games += app->list.items[i].side[GS_SIDE_REMOTE].state != GS_STATE_ABSENT;
    if (reason)
        strcpy(reason, app->remote_reason);
    pthread_mutex_unlock(&app->lock);
}

/* Polls until pred holds or timeout_s passes; returns the elapsed seconds or -1. */
typedef bool (*pred_fn)(gs_app *app, void *arg);

static double wait_for(gs_app *app, pred_fn pred, void *arg, int timeout_s)
{
    uint64_t start = gs_now_ms();

    while (gs_now_ms() - start < (uint64_t)timeout_s * 1000) {
        if (pred(app, arg))
            return (double)(gs_now_ms() - start) / 1000.0;
        usleep(100 * 1000);
    }
    return -1;
}

static bool is_state(gs_app *app, void *arg)
{
    gs_remote_state st;
    size_t r, g;

    snapshot(app, &st, &r, &g, NULL);
    return st == *(gs_remote_state *)arg;
}

static bool remote_has(gs_app *app, void *arg)
{
    gs_game *g;
    bool ok;

    pthread_mutex_lock(&app->lock);
    g = gs_game_list_find(&app->list, arg);
    ok = g && g->side[GS_SIDE_REMOTE].state == GS_STATE_COMPLETE;
    pthread_mutex_unlock(&app->lock);
    return ok;
}

static bool sync_done(gs_app *app, void *arg)
{
    bool done;

    (void)arg;
    pthread_mutex_lock(&app->lock);
    done = app->sync.phase == GS_SYNC_DONE;
    pthread_mutex_unlock(&app->lock);
    return done;
}

static bool test_done(gs_app *app, void *arg)
{
    bool done;

    (void)arg;
    pthread_mutex_lock(&app->lock);
    done = app->test.done;
    pthread_mutex_unlock(&app->lock);
    return done;
}

static bool icon_ready(gs_app *app, void *arg)
{
    gs_game *g;
    bool ok;

    pthread_mutex_lock(&app->lock);
    g = gs_game_list_find(&app->list, arg);
    ok = g && g->title[0];
    pthread_mutex_unlock(&app->lock);
    return ok;
}

static int run_sync(gs_app *app, const char *name, gs_plan plan, gs_game_result *res)
{
    double t;
    int rc;

    pthread_mutex_lock(&app->lock);
    {
        gs_game *g = gs_game_list_find(&app->list, name);

        if (!g || !gs_app_set_plan_locked(app, g, plan)) {
            pthread_mutex_unlock(&app->lock);
            return GS_EINVAL;
        }
    }
    pthread_mutex_unlock(&app->lock);
    gs_app_sync(app, false);
    t = wait_for(app, sync_done, NULL, 120);
    pthread_mutex_lock(&app->lock);
    rc = t < 0 ? GS_ECANCELED : app->sync.rc;
    if (app->sync.nresults && res)
        *res = app->sync.results[0];
    pthread_mutex_unlock(&app->lock);
    gs_app_sync_ack(app);
    return rc;
}

int main(int argc, char **argv)
{
    const char *url = getenv("GS_URL"), *user = getenv("GS_USER"), *pass = getenv("GS_PASS");
    gs_config cfg;
    gs_app app;
    gs_vfs *side = NULL, *root = NULL, *local;
    gs_remote_config rootcfg;
    gs_remote_state st;
    char reason[160], moved[GS_PATH_MAX], orig[GS_PATH_MAX];
    size_t rg, g;
    double t;
    int err;

    if (argc < 2 || !url || !user || !pass) {
        fprintf(stderr, "usage: GS_URL=... GS_USER=... GS_PASS=... %s <empty local dir>\n", argv[0]);
        return 2;
    }
    gs_log_open(NULL, NULL);
    gs_log_set_level(GS_LOG_WARN);

    gs_config_defaults(&cfg);
    cfg.remote.type = GS_REMOTE_SMB;
    gs_strlcpy(cfg.remote.url, url, sizeof(cfg.remote.url));
    gs_strlcpy(cfg.remote.username, user, sizeof(cfg.remote.username));
    gs_strlcpy(cfg.remote.password, pass, sizeof(cfg.remote.password));
    if (gs_remote_parse_url(&cfg.remote) || !cfg.remote.path[0]) {
        fprintf(stderr, "GS_URL must name a folder inside a share\n");
        return 2;
    }
    cfg.configured = true;

    /* A second connection plays "someone on a PC" changing the NAS. */
    rootcfg = cfg.remote;
    rootcfg.path[0] = '\0';
    root = gs_vfs_remote_create(&rootcfg, &err, NULL, 0);
    if (!root) {
        fprintf(stderr, "cannot connect: %s\n", gs_strerror(err));
        return 1;
    }
    gs_strlcpy(orig, cfg.remote.path, sizeof(orig));
    snprintf(moved, sizeof(moved), "%s.moved", orig);
    gs_vfs_rmtree(root, orig);
    gs_vfs_rmtree(root, moved);
    gs_vfs_mkdirs(root, orig);
    side = gs_vfs_remote_create(&cfg.remote, &err, NULL, 0);
    if (!side || fake_game(side, "alpha", 2, 300000)) {
        fprintf(stderr, "cannot prepare scratch folder\n");
        return 1;
    }
    local = gs_vfs_posix_create(argv[1]);
    fake_game(local, "localonly", 0, 200000);
    gs_vfs_destroy(local);

    printf("1. start and go online\n");
    if (gs_app_start(&app, &cfg, argv[1])) {
        fprintf(stderr, "start failed\n");
        return 1;
    }
    st = GS_REMOTE_ONLINE;
    t = wait_for(&app, is_state, &st, 20);
    EXPECT(t >= 0, "online after %.1f s", t);
    t = wait_for(&app, remote_has, "alpha", 10);
    snapshot(&app, &st, &rg, &g, reason);
    EXPECT(t >= 0 && rg == 1 && g == 2, "remote game listed (%zu games, %zu remote)", g, rg);
    t = wait_for(&app, icon_ready, "alpha", 10);
    EXPECT(t >= 0, "remote title/icon read (%.1f s)", t);

    printf("2. remote folder moved away\n");
    err = gs_vfs_rename(root, orig, moved);
    EXPECT(err == GS_OK, "renamed on the server (%s)", gs_strerror(err));
    st = GS_REMOTE_OFFLINE;
    t = wait_for(&app, is_state, &st, 12);
    snapshot(&app, &st, &rg, &g, reason);
    EXPECT(t >= 0 && t <= 10.5, "offline after %.1f s, reason \"%s\"", t, reason);
    EXPECT(rg == 0 && g == 1, "remote games removed, local kept (%zu games, %zu remote)", g, rg);

    printf("3. folder moved back\n");
    err = gs_vfs_rename(root, moved, orig);
    EXPECT(err == GS_OK, "renamed back (%s)", gs_strerror(err));
    st = GS_REMOTE_ONLINE;
    t = wait_for(&app, is_state, &st, 45);
    EXPECT(t >= 0, "online again after %.1f s", t);
    t = wait_for(&app, remote_has, "alpha", 10);
    EXPECT(t >= 0, "remote game back");

    printf("4. game added on the server\n");
    gs_vfs_destroy(side);
    side = gs_vfs_remote_create(&cfg.remote, &err, NULL, 0);
    EXPECT(side && fake_game(side, "beta", 0, 100000) == GS_OK, "beta copied to the server");
    t = wait_for(&app, remote_has, "beta", 35);
    EXPECT(t >= 0 && t <= 31, "beta listed after %.1f s", t);

    printf("5. sync through the worker\n");
    {
        gs_game_result res;
        gs_game *gm;
        bool both;

        memset(&res, 0, sizeof(res));
        err = run_sync(&app, "alpha", GS_PLAN_BOTH, &res);
        pthread_mutex_lock(&app.lock);
        gm = gs_game_list_find(&app.list, "alpha");
        both = gm && gm->side[0].state == GS_STATE_COMPLETE && gm->side[1].state == GS_STATE_COMPLETE &&
               gm->plan == GS_PLAN_NONE;
        pthread_mutex_unlock(&app.lock);
        EXPECT(err == GS_OK && res.kind == GS_RESULT_OK && both, "download alpha: %s %s", gs_strerror(err),
               res.msg);

        memset(&res, 0, sizeof(res));
        err = run_sync(&app, "localonly", GS_PLAN_REMOTE, &res);
        pthread_mutex_lock(&app.lock);
        gm = gs_game_list_find(&app.list, "localonly");
        /* The save stays on the console as well (requirements 7.4). */
        both = gm && gm->side[0].state == GS_STATE_RESIDUAL && gm->side[1].state == GS_STATE_COMPLETE;
        pthread_mutex_unlock(&app.lock);
        EXPECT(err == GS_OK && res.kind == GS_RESULT_OK && both, "move localonly to remote: %s %s",
               gs_strerror(err), res.msg);
    }

    printf("6. connection test and a bad address\n");
    {
        gs_remote_config bad = cfg.remote;

        gs_app_test(&app, &cfg.remote, false);
        wait_for(&app, test_done, NULL, 20);
        pthread_mutex_lock(&app.lock);
        EXPECT(app.test.rc == GS_OK && app.test.games == 3, "test ok: %s, %zu games, %s", app.test.msg,
               app.test.games, app.test.info);
        pthread_mutex_unlock(&app.lock);

        snprintf(bad.url, sizeof(bad.url), "\\\\%s\\%s\\%s.missing", cfg.remote.host, cfg.remote.share, orig);
        gs_app_test(&app, &bad, false);
        wait_for(&app, test_done, NULL, 20);
        pthread_mutex_lock(&app.lock);
        EXPECT(app.test.rc == GS_ENOSHARE && app.test.folder_missing, "missing folder: %s", app.test.msg);
        pthread_mutex_unlock(&app.lock);

        gs_strlcpy(bad.password, "wrong-password", sizeof(bad.password));
        gs_strlcpy(bad.url, url, sizeof(bad.url));
        gs_app_test(&app, &bad, false);
        wait_for(&app, test_done, NULL, 20);
        pthread_mutex_lock(&app.lock);
        EXPECT(app.test.rc == GS_EAUTH, "wrong password: %s", app.test.msg);
        pthread_mutex_unlock(&app.lock);

        {
            gs_config c2 = cfg;

            /* An address nobody answers: GS_BAD_HOST, default TEST-NET-1 (RFC 5737). */
            const char *bad_host = getenv("GS_BAD_HOST");

            snprintf(c2.remote.url, sizeof(c2.remote.url), "\\\\%s\\%s\\%s", bad_host ? bad_host : "192.0.2.1",
                     cfg.remote.share, orig);
            gs_remote_parse_url(&c2.remote);
            gs_app_set_config(&app, &c2);
            st = GS_REMOTE_OFFLINE;
            t = wait_for(&app, is_state, &st, 20);
            snapshot(&app, &st, &rg, &g, reason);
            EXPECT(t >= 0 && rg == 0, "new address unreachable after %.1f s: \"%s\", %zu remote", t, reason, rg);
            gs_app_set_config(&app, &cfg);
            st = GS_REMOTE_ONLINE;
            t = wait_for(&app, is_state, &st, 20);
            EXPECT(t >= 0, "back to the right address after %.1f s", t);
        }
    }

    gs_app_stop(&app);
    gs_vfs_destroy(side);
    err = gs_vfs_rmtree(root, orig);
    printf("cleanup: scratch folder removed (%s)\n", gs_strerror(err));
    gs_vfs_destroy(root);
    printf(s_fail ? "%d check(s) FAILED\n" : "all worker checks passed\n", s_fail);
    return s_fail ? 1 : 0;
}
