/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 */
#include "sync.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "../../third_party/cjson/cJSON.h"
#include "../core/log.h"
#include "../core/md5.h"
#include "../core/strutil.h"
#include "../model/flow.h"

#define COPY_RETRIES      3
#define RETRY_WAIT_MS     5000
#define MAX_FAILS_IN_ROW  2
#define LOCK_MAX_AGE_S    (24 * 3600)
#define REPORT_EVERY_MS   100

static const char *k_manifest_dir[GS_SIDES] = {GS_LOCAL_MANIFESTS, GS_REMOTE_MANIFESTS};

static void sleep_ms(unsigned ms)
{
    struct timespec ts = {ms / 1000, (long)(ms % 1000) * 1000000L};

    nanosleep(&ts, NULL);
}

static bool is_net_err(int rc)
{
    return rc == GS_ENET || rc == GS_EHOST || rc == GS_EIO;
}

static bool canceled(const gs_sync_ctx *ctx)
{
    return ctx->cancel && atomic_load(ctx->cancel);
}

static void report(gs_sync_ctx *ctx, bool force)
{
    uint64_t now = gs_now_ms(), elapsed;

    if (!ctx->progress || (!force && now - ctx->last_report_ms < REPORT_EVERY_MS))
        return;
    ctx->last_report_ms = now;
    elapsed = now - ctx->start_ms;
    if (elapsed > 500 && ctx->prog.done_bytes) {
        ctx->prog.bytes_per_s = ctx->prog.done_bytes * 1000 / elapsed;
        ctx->prog.eta_s = ctx->prog.bytes_per_s
                              ? (ctx->prog.total_bytes - GS_MIN(ctx->prog.done_bytes, ctx->prog.total_bytes)) /
                                    ctx->prog.bytes_per_s
                              : 0;
    }
    ctx->progress(ctx->user, &ctx->prog);
}

static bool path_is_save(const char *path)
{
    return gs_path_is_save(path);
}

static bool path_is_nro(const char *path)
{
    return !strncasecmp(path, GS_DIR_NRO "/", strlen(GS_DIR_NRO) + 1);
}

static int trash_move(gs_sync_ctx *ctx, const char *path)
{
    char to[GS_PATH_MAX];
    int rc, i;

    for (i = 0; i < 100; i++) {
        if (i == 0)
            snprintf(to, sizeof(to), "%s/%s/%s", GS_REMOTE_TRASH, ctx->stamp, path);
        else
            snprintf(to, sizeof(to), "%s/%s/%s.%d", GS_REMOTE_TRASH, ctx->stamp, path, i);
        rc = gs_vfs_move(ctx->fs[GS_SIDE_REMOTE], path, to);
        if (rc != GS_EEXIST)
            return rc;
    }
    return GS_EEXIST;
}

/* Moves a remote path into this run's trash folder. A path that is already
 * gone is fine; "not found" alone is not trusted, the path is looked at. */
static int trash_remote(gs_sync_ctx *ctx, const char *path)
{
    gs_vfs *fs = ctx->fs[GS_SIDE_REMOTE];
    gs_dirent st;
    int rc = trash_move(ctx, path);

    if (rc == GS_EINUSE || is_net_err(rc)) {
        /* Our own handles go with the old connection; one left open by a
         * dropped connection of an earlier run does not (it keeps the file
         * until the NAS ends that session). */
        GS_LOGW("trash %s: %s, reconnecting and trying again", path, gs_strerror(rc));
        if (gs_vfs_reconnect(fs) == GS_OK)
            rc = trash_move(ctx, path);
    }
    if (rc == GS_ENOENT) {
        int src = gs_vfs_stat(fs, path, &st);

        if (src == GS_ENOENT)
            return GS_OK;
        rc = src == GS_OK ? GS_EIO : src;
    }
    if (rc)
        GS_LOGE("trash %s: %s", path, gs_strerror(rc));
    return rc;
}

/* Keeps an old local save file in config/nasgameshelf/save_backup. The
 * saves of an nx2-flow game keep their place under nx2-flow/<tid>/
 * (save/, saves/<slot>/, ... hold files of the same name). */
static int backup_local(gs_sync_ctx *ctx, const char *game, const char *path)
{
    char to[GS_PATH_MAX], dir[GS_PATH_MAX];
    const char *rel = gs_path_base(path);
    int rc;

    gs_flow_data_dir_of(dir, sizeof(dir), path);
    if (dir[0])
        rel = path + strlen(dir) + 1;
    snprintf(to, sizeof(to), "%s/%s/%s/%s", GS_LOCAL_SAVE_BACKUP, game, ctx->stamp, rel);
    rc = gs_vfs_move(ctx->fs[GS_SIDE_LOCAL], path, to);
    if (rc == GS_EEXIST) {
        gs_vfs_remove(ctx->fs[GS_SIDE_LOCAL], to);
        rc = gs_vfs_rename(ctx->fs[GS_SIDE_LOCAL], path, to);
    }
    return rc == GS_ENOENT ? GS_OK : rc;
}

/* Gets rid of an old file or folder on a side: trash on the remote,
 * delete locally (saves are backed up first). */
static int discard(gs_sync_ctx *ctx, int side, const char *game, const char *path)
{
    if (side == GS_SIDE_REMOTE)
        return trash_remote(ctx, path);
    if (path_is_save(path))
        return backup_local(ctx, game, path);
    return gs_vfs_rmtree(ctx->fs[GS_SIDE_LOCAL], path);
}

static int journal_save(gs_sync_ctx *ctx)
{
    int rc = gs_journal_save(ctx->fs[GS_SIDE_LOCAL], &ctx->journal);

    if (rc)
        GS_LOGE("journal: save failed: %s", gs_strerror(rc));
    return rc;
}

/* ---- one file ---------------------------------------------------------- */

static int hash_file(gs_sync_ctx *ctx, gs_vfs *fs, const char *path, char out[33])
{
    gs_file *f;
    gs_md5 m;
    uint8_t d[16];
    int64_t n;
    int rc = gs_vfs_open_read(fs, path, 0, &f);

    if (rc)
        return rc;
    gs_md5_init(&m);
    while ((n = gs_file_read(f, ctx->buf, ctx->buf_size)) > 0)
        gs_md5_update(&m, ctx->buf, (size_t)n);
    gs_file_close(f);
    if (n < 0)
        return (int)n;
    gs_md5_final(&m, d);
    gs_md5_hex(d, out);
    return GS_OK;
}

/* Streams src to dst_tmp, resuming after network errors. */
static int transfer(gs_sync_ctx *ctx, int src_side, const char *src, const char *tmp, uint64_t size,
                    bool may_cancel, char md5_out[33])
{
    gs_vfs *sfs = ctx->fs[src_side], *dfs = ctx->fs[!src_side];
    gs_vfs *remote = ctx->fs[GS_SIDE_REMOTE];
    size_t chunk = GS_MIN(ctx->buf_size, GS_MIN(sfs->io_size, dfs->io_size));
    uint64_t done = 0;
    gs_md5 m;
    uint8_t d[16];
    int attempt = 0, rc;

    gs_md5_init(&m);
    for (;;) {
        gs_file *in = NULL, *out = NULL;

        rc = gs_vfs_open_read(sfs, src, done, &in);
        if (!rc)
            rc = gs_vfs_open_write(dfs, tmp, done, &out);
        while (!rc && done < size) {
            size_t want = (size_t)GS_MIN((uint64_t)chunk, size - done);
            int64_t n = gs_file_read(in, ctx->buf, want);

            if (n <= 0) {
                rc = n < 0 ? (int)n : GS_EIO; /* source shrank */
                break;
            }
            rc = gs_file_write(out, ctx->buf, (size_t)n);
            if (rc)
                break;
            gs_md5_update(&m, ctx->buf, (size_t)n);
            done += (uint64_t)n;
            ctx->prog.done_bytes += (uint64_t)n;
            ctx->prog.game_done += (uint64_t)n;
            report(ctx, false);
            if (may_cancel && canceled(ctx)) {
                rc = GS_ECANCELED;
                break;
            }
        }
        if (in)
            gs_file_close(in);
        if (out) {
            int crc = gs_file_close(out);

            if (!rc)
                rc = crc;
        }
        if (!rc || !is_net_err(rc) || attempt >= COPY_RETRIES)
            break;
        attempt++;
        GS_LOGW("copy %s: %s, reconnecting (%d/%d) at %llu", src, gs_strerror(rc), attempt, COPY_RETRIES,
                (unsigned long long)done);
        sleep_ms(RETRY_WAIT_MS);
        if (gs_vfs_reconnect(remote) != GS_OK)
            continue;
        /* MD5 covers bytes [0, done) which were written successfully. */
    }
    if (rc)
        return rc;
    gs_md5_final(&m, d);
    gs_md5_hex(d, md5_out);
    return GS_OK;
}

/* Copies one file atomically to dst_path (requirements 7.3). */
static int copy_file(gs_sync_ctx *ctx, const char *game, int src_side, const gs_ufile *f,
                     const char *dst_path, const char *expected_md5, bool may_cancel, char md5_out[33])
{
    int dst_side = !src_side;
    gs_vfs *dfs = ctx->fs[dst_side];
    char tmp[GS_PATH_MAX], parent[GS_PATH_MAX];
    gs_dirent st;
    bool existed;
    int rc = GS_OK, round;

    if (snprintf(tmp, sizeof(tmp), "%s%s", dst_path, GS_TMP_EXT) >= (int)sizeof(tmp))
        return GS_EINVAL;
    existed = gs_vfs_stat(dfs, dst_path, &st) == GS_OK;
    gs_journal_add_created(&ctx->journal, tmp);
    if (!existed)
        gs_journal_add_created(&ctx->journal, dst_path);
    rc = journal_save(ctx);
    if (rc)
        return rc;
    gs_path_dir(parent, sizeof(parent), dst_path);
    rc = gs_vfs_mkdirs(dfs, parent);
    if (rc)
        return rc;

    gs_strlcpy(ctx->prog.file, f->path, sizeof(ctx->prog.file));
    ctx->prog.phase = "copy";
    report(ctx, true);
    for (round = 0; round < 2; round++) {
        uint64_t before = ctx->prog.done_bytes, game_before = ctx->prog.game_done;

        rc = transfer(ctx, src_side, f->path, tmp, f->size, may_cancel, md5_out);
        if (rc)
            return rc;
        rc = gs_vfs_stat(dfs, tmp, &st);
        if (rc)
            return rc;
        if (st.size != f->size) {
            GS_LOGE("copy %s: size %llu, expected %llu", dst_path, (unsigned long long)st.size,
                    (unsigned long long)f->size);
            rc = GS_EVERIFY;
        } else if (expected_md5 && expected_md5[0] && gs_strcasecmp(expected_md5, md5_out)) {
            GS_LOGE("copy %s: md5 %s, manifest says %s", f->path, md5_out, expected_md5);
            rc = GS_EVERIFY;
        } else if (ctx->strict_verify || path_is_save(f->path)) {
            /* Saves are always read back: they are the one thing that
             * cannot be downloaded again. */
            char back[33];

            ctx->prog.phase = "verify";
            report(ctx, true);
            rc = hash_file(ctx, dfs, tmp, back);
            if (!rc && strcmp(back, md5_out)) {
                GS_LOGE("copy %s: read back md5 %s, wrote %s", dst_path, back, md5_out);
                rc = GS_EVERIFY;
            }
        }
        if (rc != GS_EVERIFY)
            break;
        /* Retransmit once (requirements 7.3 step 3). */
        ctx->prog.done_bytes = before;
        ctx->prog.game_done = game_before;
    }
    if (rc)
        return rc;

    if (existed) {
        rc = discard(ctx, dst_side, game, dst_path);
        if (rc)
            return rc;
    }
    return gs_vfs_rename(dfs, tmp, dst_path);
}

/* ---- one game ---------------------------------------------------------- */

/* Removes the now empty folders above path, stopping at the top folders
 * (rmdir fails on anything that still has files). */
static void prune_parents(gs_vfs *fs, const char *path)
{
    char dir[GS_PATH_MAX];

    gs_path_dir(dir, sizeof(dir), path);
    while (dir[0] && gs_strcasecmp(dir, GS_DIR_DATA) && gs_strcasecmp(dir, GS_DIR_NRO) &&
           gs_strcasecmp(dir, GS_FLOW_GAMES) &&
           strchr(dir, '/') && gs_vfs_rmdir(fs, dir) == GS_OK) {
        char up[GS_PATH_MAX];

        gs_path_dir(up, sizeof(up), dir);
        gs_strlcpy(dir, up, sizeof(dir));
    }
}

static void rollback(gs_sync_ctx *ctx, int side)
{
    gs_vfs *fs = ctx->fs[side];
    size_t i;

    ctx->prog.phase = "cleanup";
    report(ctx, true);
    /* Newest first so the NRO, written last, goes first. */
    for (i = ctx->journal.ncreated; i-- > 0;) {
        int rc = gs_vfs_remove(fs, ctx->journal.created[i]);

        if (rc && rc != GS_ENOENT)
            GS_LOGW("rollback: cannot remove %s: %s", ctx->journal.created[i], gs_strerror(rc));
        prune_parents(fs, ctx->journal.created[i]);
    }
}

/* Checks that every file in m exists on side with the recorded size. */
static int verify_copy(gs_sync_ctx *ctx, int side, const gs_manifest *m)
{
    size_t i;

    ctx->prog.phase = "verify";
    report(ctx, true);
    for (i = 0; i < m->count; i++) {
        gs_dirent st;
        int rc = gs_vfs_stat(ctx->fs[side], m->files[i].path, &st);

        if (rc)
            return rc == GS_ENOENT ? GS_EVERIFY : rc;
        if (st.is_dir || st.size != m->files[i].size)
            return GS_EVERIFY;
    }
    return GS_OK;
}

static int verify_side(gs_sync_ctx *ctx, int side, const gs_side *s)
{
    size_t i;

    if (s->state != GS_STATE_COMPLETE)
        return GS_EVERIFY;
    for (i = 0; i < s->nfiles; i++) {
        gs_dirent st;
        int rc = gs_vfs_stat(ctx->fs[side], s->files[i].path, &st);

        if (rc)
            return rc == GS_ENOENT ? GS_EVERIFY : rc;
        if (st.size != s->files[i].size)
            return GS_EVERIFY;
    }
    return GS_OK;
}

/* Before the local game files go without a copy: every local game file
 * (NRO, romfs, modules, mods) must be on the remote with the same size. */
static int match_remote_sizes(gs_sync_ctx *ctx, const gs_game *g, size_t *count, char *msg,
                              size_t msg_size)
{
    const gs_side *l = &g->side[GS_SIDE_LOCAL], *r = &g->side[GS_SIDE_REMOTE];
    size_t i, n = 0;

    ctx->prog.phase = "verify";
    report(ctx, true);
    for (i = 0; i < l->nfiles; i++) {
        const gs_ufile *f = &l->files[i];
        char rp[GS_PATH_MAX];
        gs_dirent st;
        int rc;

        if (!gs_manifest_is_content(f->path))
            continue;
        gs_plan_dst_path(rp, sizeof(rp), l, r, g->name, f->path);
        rc = gs_vfs_stat(ctx->fs[GS_SIDE_REMOTE], rp, &st);
        if (rc == GS_ENOENT || (rc == GS_OK && st.size != f->size)) {
            snprintf(msg, msg_size, "%.100s on the NAS: %s", gs_path_base(f->path),
                     rc ? "missing" : "size differs from the console");
            return GS_EVERIFY;
        }
        if (rc) {
            snprintf(msg, msg_size, "checking %.100s on the NAS: %s", gs_path_base(f->path), gs_strerror(rc));
            return rc;
        }
        n++;
    }
    GS_LOGI("verify %s: %zu game file(s) on the NAS match the console by size", g->name, n);
    *count = n;
    return GS_OK;
}

/* The final check of the save files (always, independent of strict
 * verify): source and committed destination files are hashed again and
 * must both match the MD5 recorded while copying. */
static int verify_saves(gs_sync_ctx *ctx, const gs_game *g, int src, const gs_manifest *m, size_t *count,
                        char *msg, size_t msg_size)
{
    const gs_side *s = &g->side[src], *d = &g->side[!src];
    size_t i;

    *count = 0;
    ctx->prog.phase = "verify";
    for (i = 0; i < s->nfiles; i++) {
        const gs_ufile *f = &s->files[i];
        const gs_mfile *mf;
        char dp[GS_PATH_MAX], hs[33], hd[33];
        int rc;

        if (!path_is_save(f->path))
            continue;
        gs_plan_dst_path(dp, sizeof(dp), s, d, g->name, f->path);
        mf = gs_manifest_find(m, dp);
        gs_strlcpy(ctx->prog.file, f->path, sizeof(ctx->prog.file));
        report(ctx, true);
        rc = hash_file(ctx, ctx->fs[src], f->path, hs);
        if (!rc)
            rc = hash_file(ctx, ctx->fs[!src], dp, hd);
        if (rc) {
            snprintf(msg, msg_size, "save check %s: %s", gs_path_base(f->path), gs_strerror(rc));
            return rc;
        }
        if (!mf || gs_strcasecmp(hs, mf->md5) || gs_strcasecmp(hd, mf->md5)) {
            GS_LOGE("save check %s: source %s, copy %s, recorded %s", dp, hs, hd, mf ? mf->md5 : "-");
            snprintf(msg, msg_size, "save file %s: MD5 mismatch", gs_path_base(f->path));
            return GS_EVERIFY;
        }
        GS_LOGI("save check %s: md5 %s ok", dp, hd);
        (*count)++;
    }
    return GS_OK;
}

static bool maps_to(const gs_game *g, int src, const char *dst_path)
{
    const gs_side *s = &g->side[src], *d = &g->side[!src];
    size_t i;

    for (i = 0; i < s->nfiles; i++) {
        char dp[GS_PATH_MAX];

        gs_plan_dst_path(dp, sizeof(dp), s, d, g->name, s->files[i].path);
        if (!gs_strcasecmp(dp, dst_path))
            return true;
    }
    return false;
}

static int copy_game(gs_sync_ctx *ctx, gs_job *job, char *msg, size_t msg_size)
{
    gs_game *g = job->game;
    int src = job->copy_from, dst = !src;
    const gs_side *s = &g->side[src], *d = &g->side[dst];
    gs_manifest *m = gs_manifest_new(g->name), *sm = NULL;
    const gs_ufile *nro = NULL;
    bool content_changes = false;
    size_t i, nsaves = 0;
    int pass, rc = GS_OK;

    if (!m)
        return GS_ENOMEM;
    gs_strlcpy(m->source, src == GS_SIDE_LOCAL ? "upload" : "download", sizeof(m->source));
    if (gs_game_is_flow(g))
        gs_strlcpy(m->title, s->label[0] ? s->label : g->title, sizeof(m->title));
    if (!s->manifest)
        sm = gs_manifest_new(g->name);

    for (i = 0; i < s->nfiles; i++) {
        char dp[GS_PATH_MAX];

        gs_plan_dst_path(dp, sizeof(dp), s, d, g->name, s->files[i].path);
        if (gs_manifest_is_content(s->files[i].path) && gs_plan_needs_copy(s, d, &s->files[i], dp))
            content_changes = true;
    }
    /* The NRO marks a complete copy: take the old one away while the content
     * under it changes. */
    if (content_changes && d->nro[0]) {
        char p[GS_PATH_MAX];

        snprintf(p, sizeof(p), "%s/%s", GS_DIR_NRO, d->nro);
        rc = discard(ctx, dst, g->name, p);
    }

    /* Pass 0: data files except saves (cancellable). Pass 1: saves. Then
     * stale files, then the NRO. */
    for (pass = 0; rc == GS_OK && pass < 3; pass++) {
        for (i = 0; rc == GS_OK && i < s->nfiles; i++) {
            const gs_ufile *f = &s->files[i];
            const gs_mfile *mf = s->manifest ? gs_manifest_find(s->manifest, f->path) : NULL;
            /* A recorded MD5 is only trusted for content files of the
             * recorded size. */
            const char *expect = mf && gs_manifest_is_content(f->path) && mf->size == f->size ? mf->md5 : NULL;
            char dp[GS_PATH_MAX], md5[33] = "";
            bool is_nro = path_is_nro(f->path), is_save = path_is_save(f->path);

            if (is_nro)
                nro = f;
            if ((pass == 0 && (is_nro || is_save)) || (pass == 1 && !is_save) || (pass == 2 && !is_nro))
                continue;
            gs_plan_dst_path(dp, sizeof(dp), s, d, g->name, f->path);
            if (gs_plan_needs_copy(s, d, f, dp) || (is_nro && content_changes)) {
                rc = copy_file(ctx, g->name, src, f, dp, expect, pass == 0, md5);
                if (rc) {
                    snprintf(msg, msg_size, "%s: %s", gs_path_base(f->path), gs_strerror(rc));
                    break;
                }
            } else {
                gs_strlcpy(md5, mf ? mf->md5 : "", sizeof(md5));
            }
            gs_manifest_set(m, dp, f->size, md5);
            if (sm)
                gs_manifest_set(sm, f->path, f->size, md5);
        }
        if (rc == GS_OK && pass == 1) {
            /* Files the destination has but the source does not. */
            for (i = 0; rc == GS_OK && i < d->nfiles; i++) {
                if (path_is_nro(d->files[i].path) || maps_to(g, src, d->files[i].path))
                    continue;
                rc = discard(ctx, dst, g->name, d->files[i].path);
            }
            if (rc == GS_OK && canceled(ctx))
                rc = GS_ECANCELED;
        }
    }
    (void)nro;

    if (rc == GS_OK)
        rc = verify_copy(ctx, dst, m);
    if (rc == GS_OK)
        rc = verify_saves(ctx, g, src, m, &nsaves, msg, msg_size);
    if (rc == GS_OK)
        rc = gs_manifest_save(ctx->fs[dst], k_manifest_dir[dst], m);
    if (rc == GS_OK && nsaves)
        snprintf(msg, msg_size, "%zu save file(s) verified by MD5", nsaves);
    if (rc == GS_OK && sm)
        gs_manifest_save(ctx->fs[src], k_manifest_dir[src], sm); /* best effort */
    if (rc && !msg[0])
        snprintf(msg, msg_size, "%s", gs_strerror(rc));
    gs_manifest_free(m);
    gs_manifest_free(sm);
    return rc;
}

struct keep_save {
    gs_vfs *fs;
    const char *dir;
    bool flow;
    int rc;
};

/* The save folders in a data folder: save/, or for nx2-flow save/, saves/,
 * lfs-save/ and lfs-saves/. */
static bool is_save_dir(bool flow, const char *name)
{
    return flow ? gs_flow_is_save_dir(name) : !gs_strcasecmp(name, "save");
}

static bool has_save_dir(gs_vfs *fs, const char *dir, bool flow)
{
    static const char *const names[] = {"save", "saves", "lfs-save", "lfs-saves"};
    char p[GS_PATH_MAX];
    size_t i;

    for (i = 0; i < (flow ? 4u : 1u); i++)
        if (!gs_path_join(p, sizeof(p), dir, names[i]) && gs_vfs_exists(fs, p))
            return true;
    return false;
}

static int remove_but_save_cb(void *user, const gs_dirent *e)
{
    struct keep_save *k = user;
    char p[GS_PATH_MAX];
    int rc;

    if (is_save_dir(k->flow, e->name))
        return 0;
    snprintf(p, sizeof(p), "%s/%s", k->dir, e->name);
    rc = gs_vfs_rmtree(k->fs, p);
    if (rc && rc != GS_ENOENT)
        k->rc = rc;
    return 0;
}

/* Empties a local data folder except its save/ folder (requirements 7.4:
 * "remote only" keeps the saves on the console as well). */
static int remove_local_data(gs_sync_ctx *ctx, const char *dir, bool flow)
{
    struct keep_save k = {ctx->fs[GS_SIDE_LOCAL], dir, flow, GS_OK};
    int rc;

    if (!has_save_dir(k.fs, dir, flow))
        return gs_vfs_rmtree(k.fs, dir);
    rc = gs_vfs_list(k.fs, dir, remove_but_save_cb, &k);
    if (rc == GS_OK)
        rc = k.rc;
    if (rc == GS_OK)
        GS_LOGI("delete: %s emptied, saves kept on this console", dir);
    return rc;
}

/* Before the local copy goes, every local save must have an identical copy
 * on the remote (MD5 of both files, read now). */
static int confirm_remote_saves(gs_sync_ctx *ctx, const gs_game *g, char *msg, size_t msg_size)
{
    const gs_side *l = &g->side[GS_SIDE_LOCAL], *r = &g->side[GS_SIDE_REMOTE];
    size_t i, n = 0;

    ctx->prog.phase = "verify";
    for (i = 0; i < l->nfiles; i++) {
        const gs_ufile *f = &l->files[i];
        char rp[GS_PATH_MAX], hl[33], hr[33];
        int rc;

        if (!path_is_save(f->path))
            continue;
        gs_plan_dst_path(rp, sizeof(rp), l, r, g->name, f->path);
        gs_strlcpy(ctx->prog.file, f->path, sizeof(ctx->prog.file));
        report(ctx, true);
        rc = hash_file(ctx, ctx->fs[GS_SIDE_LOCAL], f->path, hl);
        if (!rc)
            rc = hash_file(ctx, ctx->fs[GS_SIDE_REMOTE], rp, hr);
        if (rc == GS_ENOENT || (!rc && gs_strcasecmp(hl, hr))) {
            GS_LOGE("save check %s: local %s, remote %s", f->path, hl, rc ? "missing" : hr);
            snprintf(msg, msg_size, "save file %s: remote copy %s", gs_path_base(f->path),
                     rc ? "missing" : "differs (MD5)");
            return GS_EVERIFY;
        }
        if (rc) {
            snprintf(msg, msg_size, "save check %s: %s", gs_path_base(f->path), gs_strerror(rc));
            return rc;
        }
        n++;
    }
    if (n)
        GS_LOGI("save check %s: %zu file(s) identical on both sides", g->name, n);
    return GS_OK;
}

/* "Remote only" while the local game files are damaged: the local saves
 * are still the newest ones, so they go to the remote first (local wins)
 * and replace the remote saves there; the old ones land in .trash. */
static int upload_saves(gs_sync_ctx *ctx, gs_game *g, char *msg, size_t msg_size)
{
    const gs_side *l = &g->side[GS_SIDE_LOCAL], *r = &g->side[GS_SIDE_REMOTE];
    gs_manifest *m = NULL;
    size_t i, n = 0;
    int rc;

    /* Without a remote manifest there is nothing to update: a partial one
     * would make the remote copy look incomplete. */
    rc = gs_manifest_load(ctx->fs[GS_SIDE_REMOTE], GS_REMOTE_MANIFESTS, g->name, &m);
    if (rc && rc != GS_ENOENT)
        return rc;
    rc = GS_OK;
    for (i = 0; rc == GS_OK && i < l->nfiles; i++) {
        const gs_ufile *f = &l->files[i];
        char dp[GS_PATH_MAX], md5[33] = "";

        if (!path_is_save(f->path))
            continue;
        gs_plan_dst_path(dp, sizeof(dp), l, r, g->name, f->path);
        rc = copy_file(ctx, g->name, GS_SIDE_LOCAL, f, dp, NULL, false, md5);
        if (rc) {
            snprintf(msg, msg_size, "uploading save %s: %s", gs_path_base(f->path), gs_strerror(rc));
            break;
        }
        if (m)
            rc = gs_manifest_set(m, dp, f->size, md5);
        n++;
    }
    if (rc == GS_OK && n && m)
        rc = gs_manifest_save(ctx->fs[GS_SIDE_REMOTE], GS_REMOTE_MANIFESTS, m);
    if (rc == GS_OK && n)
        GS_LOGI("save upload %s: %zu file(s) sent before removing the local copy", g->name, n);
    gs_manifest_free(m);
    return rc;
}

/* The files and folders of an nx2-flow game in nx2-flow/games. */
static int remove_flow_entries(gs_sync_ctx *ctx, const gs_side *s, int side)
{
    size_t i;
    int rc = GS_OK;

    for (i = 0; rc == GS_OK && i < s->nentries; i++) {
        rc = side == GS_SIDE_REMOTE ? trash_remote(ctx, s->entries[i]) : gs_vfs_rmtree(ctx->fs[side], s->entries[i]);
        if (rc == GS_ENOENT)
            rc = GS_OK;
        if (rc == GS_OK)
            prune_parents(ctx->fs[side], s->entries[i]);
    }
    return rc;
}

static int delete_copy(gs_sync_ctx *ctx, gs_game *g, int side)
{
    const gs_side *s = &g->side[side];
    char p[GS_PATH_MAX];
    int rc = GS_OK;

    ctx->prog.phase = "delete";
    report(ctx, true);
    if (gs_game_is_flow(g)) {
        /* The game first so nx2-flow stops listing it. */
        rc = remove_flow_entries(ctx, s, side);
        /* The local nx2-flow/<tid>/ is nx2-flow's own (saves, game.cfg,
         * logs) and stays; the remote one only has the synced saves. */
        if (rc == GS_OK && s->dir[0] && side == GS_SIDE_REMOTE) {
            gs_side_data_dir(g, s, p, sizeof(p));
            rc = trash_remote(ctx, p);
        }
        if (rc == GS_OK)
            rc = gs_manifest_delete(ctx->fs[side], k_manifest_dir[side], g->name);
        return rc;
    }
    /* NRO first so hbmenu stops listing the game. */
    if (s->nro[0]) {
        snprintf(p, sizeof(p), "%s/%s", GS_DIR_NRO, s->nro);
        rc = side == GS_SIDE_REMOTE ? trash_remote(ctx, p) : gs_vfs_rmtree(ctx->fs[side], p);
    }
    /* The remote copy goes to the trash whole, saves included; the local
     * one keeps its saves. */
    if (rc == GS_OK && s->dir[0]) {
        snprintf(p, sizeof(p), "%s/%s", GS_DIR_DATA, s->dir);
        rc = side == GS_SIDE_REMOTE ? trash_remote(ctx, p) : remove_local_data(ctx, p, false);
    }
    if (rc == GS_OK)
        rc = gs_manifest_delete(ctx->fs[side], k_manifest_dir[side], g->name);
    return rc;
}

/* ---- delete on both sides --------------------------------------------- */

struct names {
    char (*items)[GS_NAME_MAX];
    size_t count;
    bool flow;
};

static int names_cb(void *user, const gs_dirent *e)
{
    struct names *n = user;
    char (*grown)[GS_NAME_MAX];

    if (is_save_dir(n->flow, e->name))
        return 0;
    grown = realloc(n->items, (n->count + 1) * sizeof(*grown));
    if (!grown)
        return GS_ENOMEM;
    n->items = grown;
    gs_strlcpy(n->items[n->count++], e->name, GS_NAME_MAX);
    return 0;
}

/* Moves everything in a remote data folder except save/ to the trash. The
 * names are collected first: the folder is not changed while listing. */
static int trash_remote_but_save(gs_sync_ctx *ctx, const char *dir, bool flow)
{
    struct names n = {NULL, 0, flow};
    char p[GS_PATH_MAX];
    size_t i;
    int rc;

    if (!has_save_dir(ctx->fs[GS_SIDE_REMOTE], dir, flow))
        return trash_remote(ctx, dir);
    rc = gs_vfs_list(ctx->fs[GS_SIDE_REMOTE], dir, names_cb, &n);
    for (i = 0; rc == GS_OK && i < n.count; i++) {
        rc = gs_path_join(p, sizeof(p), dir, n.items[i]) ? GS_EINVAL : trash_remote(ctx, p);
    }
    free(n.items);
    return rc;
}

/* Game files of one side, NRO first; the saves stay. */
static int remove_game_files(gs_sync_ctx *ctx, const gs_game *g, const gs_side *s, int side)
{
    char p[GS_PATH_MAX];
    int rc = GS_OK;

    if (!ctx->fs[side])
        return GS_ENET;
    if (gs_game_is_flow(g)) {
        rc = remove_flow_entries(ctx, s, side);
        if (rc == GS_OK && s->dir[0] && side == GS_SIDE_REMOTE) {
            gs_side_data_dir(g, s, p, sizeof(p));
            if (!gs_vfs_exists(ctx->fs[side], p))
                return GS_OK;
            rc = trash_remote_but_save(ctx, p, true);
        }
        return rc;
    }
    if (s->nro[0]) {
        snprintf(p, sizeof(p), "%s/%s", GS_DIR_NRO, s->nro);
        rc = side == GS_SIDE_REMOTE ? trash_remote(ctx, p) : gs_vfs_rmtree(ctx->fs[side], p);
        if (rc == GS_ENOENT)
            rc = GS_OK;
    }
    if (rc == GS_OK && s->dir[0]) {
        snprintf(p, sizeof(p), "%s/%s", GS_DIR_DATA, s->dir);
        if (!gs_vfs_exists(ctx->fs[side], p))
            return GS_OK;
        rc = side == GS_SIDE_REMOTE ? trash_remote_but_save(ctx, p, false) : remove_local_data(ctx, p, false);
    }
    return rc;
}

/* Rewrites the manifest of one side with the saves that are left and the
 * deleted mark, or removes it when nothing is left. */
static int mark_deleted(gs_sync_ctx *ctx, const gs_game *g, int side)
{
    const gs_side *s = &g->side[side], *o = &g->side[!side];
    gs_manifest *m = gs_manifest_new(g->name);
    size_t i;
    int pass, rc = GS_OK;

    if (!m)
        return GS_ENOMEM;
    m->deleted = true;
    gs_strlcpy(m->source, "delete", sizeof(m->source));
    gs_format_iso_time(m->deleted_at, sizeof(m->deleted_at), time(NULL));
    gs_strlcpy(m->title, g->title, sizeof(m->title));
    /* Pass 0: this side's saves. Pass 1: saves uploaded from the console. */
    for (pass = 0; rc == GS_OK && pass < (side == GS_SIDE_REMOTE ? 2 : 1); pass++) {
        const gs_side *from = pass ? o : s;

        for (i = 0; rc == GS_OK && i < from->nfiles; i++) {
            char p[GS_PATH_MAX];
            gs_dirent st;

            if (!path_is_save(from->files[i].path))
                continue;
            if (pass)
                gs_plan_dst_path(p, sizeof(p), o, s, g->name, from->files[i].path);
            else
                gs_strlcpy(p, from->files[i].path, sizeof(p));
            if (gs_vfs_stat(ctx->fs[side], p, &st) == GS_OK && !st.is_dir)
                rc = gs_manifest_set(m, p, st.size, "");
        }
    }
    if (rc == GS_OK)
        rc = m->count ? gs_manifest_save(ctx->fs[side], k_manifest_dir[side], m)
                      : gs_manifest_delete(ctx->fs[side], k_manifest_dir[side], g->name);
    gs_manifest_free(m);
    return rc;
}

/* Once the deletion started it is finished (also by gs_sync_recover). */
static int finish_delete(gs_sync_ctx *ctx, const gs_game *g, char *msg, size_t msg_size)
{
    int side, rc = GS_OK;

    ctx->prog.phase = "delete";
    report(ctx, true);
    /* Local first so hbmenu stops listing the game. */
    for (side = 0; rc == GS_OK && side < GS_SIDES; side++) {
        if (g->side[side].state == GS_STATE_ABSENT)
            continue;
        rc = remove_game_files(ctx, g, &g->side[side], side);
        if (rc && msg)
            snprintf(msg, msg_size, "removing the %s game files: %s%s", side ? "NAS" : "console", gs_strerror(rc),
                     rc == GS_EINUSE ? " (an old connection still holds it; restart the NAS SMB service or wait)"
                                     : "");
    }
    for (side = 0; rc == GS_OK && side < GS_SIDES; side++) {
        if (g->side[side].state == GS_STATE_ABSENT && side == GS_SIDE_LOCAL)
            continue;
        rc = mark_deleted(ctx, g, side);
        if (rc && msg)
            snprintf(msg, msg_size, "writing the %s record: %s", side ? "NAS" : "console", gs_strerror(rc));
    }
    if (rc == GS_OK)
        GS_LOGI("delete: %s removed on both sides, saves kept", g->name);
    return rc;
}

/* Reads every save of one side once, so a broken one is found before the
 * game files go. */
static int read_saves(gs_sync_ctx *ctx, const gs_game *g, int side, char *msg, size_t msg_size)
{
    const gs_side *s = &g->side[side];
    size_t i, n = 0;

    ctx->prog.phase = "verify";
    for (i = 0; i < s->nfiles; i++) {
        char h[33];
        int rc;

        if (!path_is_save(s->files[i].path))
            continue;
        gs_strlcpy(ctx->prog.file, s->files[i].path, sizeof(ctx->prog.file));
        report(ctx, true);
        rc = hash_file(ctx, ctx->fs[side], s->files[i].path, h);
        if (rc) {
            snprintf(msg, msg_size, "save check %s: %s", gs_path_base(s->files[i].path), gs_strerror(rc));
            return rc;
        }
        n++;
    }
    if (n)
        GS_LOGI("save check %s: %zu file(s) readable on the %s", g->name, n, side ? "NAS" : "console");
    return GS_OK;
}

static int delete_game(gs_sync_ctx *ctx, gs_job *job, char *msg, size_t msg_size)
{
    gs_game *g = job->game;
    bool lp = g->side[GS_SIDE_LOCAL].state != GS_STATE_ABSENT, rp = g->side[GS_SIDE_REMOTE].state != GS_STATE_ABSENT;
    int rc;

    /* 1. The saves: local wins and goes to the NAS, then both are compared. */
    if (lp && rp) {
        rc = upload_saves(ctx, g, msg, msg_size);
        if (rc) {
            rollback(ctx, GS_SIDE_REMOTE);
            return rc;
        }
        rc = confirm_remote_saves(ctx, g, msg, msg_size);
    } else {
        rc = read_saves(ctx, g, lp ? GS_SIDE_LOCAL : GS_SIDE_REMOTE, msg, msg_size);
    }
    if (rc)
        return rc;
    if (canceled(ctx))
        return GS_ECANCELED;
    /* 2.-4. Game files on both sides, then the records. */
    ctx->journal.phase = GS_JPHASE_DELETE_GAME;
    ctx->journal.del_side = GS_SIDE_REMOTE;
    rc = journal_save(ctx);
    if (rc)
        return rc;
    return finish_delete(ctx, g, msg, msg_size);
}

static int run_job(gs_sync_ctx *ctx, gs_job *job, gs_game_result *res)
{
    gs_game *g = job->game;
    size_t matched = 0;
    bool size_checked = false;
    int rc = GS_OK;

    ctx->journal.ncreated = 0;
    gs_strlcpy(ctx->journal.game, g->name, sizeof(ctx->journal.game));
    ctx->journal.phase = GS_JPHASE_COPY;
    ctx->journal.dst_side = job->copy_from >= 0 ? !job->copy_from : GS_SIDE_REMOTE;
    ctx->journal.del_side = -1;
    rc = journal_save(ctx);
    if (rc)
        return rc;

    if (job->plan == GS_PLAN_DELETE)
        return delete_game(ctx, job, res->msg, sizeof(res->msg));
    if (job->copy_from >= 0) {
        rc = copy_game(ctx, job, res->msg, sizeof(res->msg));
        if (rc) {
            int dst = !job->copy_from;

            rollback(ctx, dst);
            /* A data folder this run created holds nothing worth keeping. */
            if (!g->side[dst].dir[0] && g->side[job->copy_from].dir[0]) {
                char p[GS_PATH_MAX];

                gs_side_data_dir(g, &g->side[job->copy_from], p, sizeof(p));
                gs_vfs_rmtree(ctx->fs[dst], p);
            }
            return rc;
        }
    }
    if (job->delete_side >= 0) {
        /* The copy that stays must be complete before anything is removed. */
        int keep = !job->delete_side;

        if (job->copy_from < 0) {
            rc = verify_side(ctx, keep, &g->side[keep]);
            if (rc) {
                snprintf(res->msg, sizeof(res->msg), "the %s copy is not complete",
                         keep == GS_SIDE_LOCAL ? "local" : "remote");
                return rc;
            }
        }
        if (job->delete_side == GS_SIDE_LOCAL && job->copy_from < 0 &&
            g->side[GS_SIDE_LOCAL].state == GS_STATE_COMPLETE) {
            rc = match_remote_sizes(ctx, g, &matched, res->msg, sizeof(res->msg));
            if (rc)
                return rc;
            size_checked = true;
        }
        if (job->delete_side == GS_SIDE_LOCAL && job->copy_from < 0) {
            rc = upload_saves(ctx, g, res->msg, sizeof(res->msg));
            if (rc) {
                rollback(ctx, GS_SIDE_REMOTE);
                return rc;
            }
        }
        if (job->delete_side == GS_SIDE_LOCAL) {
            rc = confirm_remote_saves(ctx, g, res->msg, sizeof(res->msg));
            if (rc)
                return rc;
        }
        ctx->journal.phase = GS_JPHASE_DELETE;
        ctx->journal.del_side = job->delete_side;
        rc = journal_save(ctx);
        if (!rc)
            rc = delete_copy(ctx, g, job->delete_side);
        if (rc)
            snprintf(res->msg, sizeof(res->msg), "removing the %s copy: %s",
                     job->delete_side == GS_SIDE_LOCAL ? "local" : "remote", gs_strerror(rc));
        else if (size_checked)
            snprintf(res->msg, sizeof(res->msg), "%zu game file(s) matched on the NAS by size, local copy removed",
                     matched);
    }
    return rc;
}

int gs_sync_discard_broken(gs_sync_ctx *ctx, gs_game *g, int side)
{
    const gs_side *s = &g->side[side];
    int rc;

    if (s->state != GS_STATE_DAMAGED && s->state != GS_STATE_RESIDUAL)
        return GS_EINVAL;
    if (!ctx->stamp[0])
        gs_format_stamp(ctx->stamp, sizeof(ctx->stamp), time(NULL));
    /* Saves are the one thing in a broken copy worth keeping. */
    if (side == GS_SIDE_LOCAL && s->dir[0]) {
        static const char *const names[] = {"save", "saves", "lfs-save", "lfs-saves"};
        bool flow = gs_game_is_flow(g);
        char dir[GS_PATH_MAX], from[GS_PATH_MAX], to[GS_PATH_MAX];
        size_t i;

        gs_side_data_dir(g, s, dir, sizeof(dir));
        for (i = 0; i < (flow ? 4u : 1u); i++) {
            if (gs_path_join(from, sizeof(from), dir, names[i]))
                return GS_EINVAL;
            snprintf(to, sizeof(to), "%s/%s/%s/%s", GS_LOCAL_SAVE_BACKUP, g->name, ctx->stamp, names[i]);
            if (gs_vfs_exists(ctx->fs[side], from)) {
                rc = gs_vfs_move(ctx->fs[side], from, to);
                if (rc)
                    return rc;
            }
        }
    }
    GS_LOGI("sync: discarding the %s %s copy of %s", gs_state_name(s->state),
            side == GS_SIDE_LOCAL ? "local" : "remote", g->name);
    return delete_copy(ctx, g, side);
}

/* ---- lock -------------------------------------------------------------- */

int gs_lock_acquire(gs_vfs *remote, const char *device_id, char *holder, size_t holder_size)
{
    uint8_t *data;
    size_t size;
    char iso[32], *text;
    cJSON *root;
    int rc;

    if (holder && holder_size)
        holder[0] = '\0';
    if (gs_vfs_read_all(remote, GS_REMOTE_LOCK, 4096, &data, &size) == GS_OK) {
        cJSON *j = cJSON_ParseWithLength((const char *)data, size);

        free(data);
        if (j) {
            const cJSON *dev = cJSON_GetObjectItemCaseSensitive(j, "device");
            const cJSON *t = cJSON_GetObjectItemCaseSensitive(j, "time");
            bool other = cJSON_IsString(dev) && strcmp(dev->valuestring, device_id);
            bool fresh = cJSON_IsNumber(t) && (double)time(NULL) - t->valuedouble < LOCK_MAX_AGE_S;

            if (other && fresh) {
                if (holder && holder_size) {
                    const cJSON *iso_it = cJSON_GetObjectItemCaseSensitive(j, "since");

                    snprintf(holder, holder_size, "%s since %s", dev->valuestring,
                             cJSON_IsString(iso_it) ? iso_it->valuestring : "?");
                }
                cJSON_Delete(j);
                return GS_EBUSY;
            }
            cJSON_Delete(j);
        }
    }
    root = cJSON_CreateObject();
    if (!root)
        return GS_ENOMEM;
    gs_format_iso_time(iso, sizeof(iso), time(NULL));
    cJSON_AddStringToObject(root, "device", device_id);
    cJSON_AddNumberToObject(root, "time", (double)time(NULL));
    cJSON_AddStringToObject(root, "since", iso);
    text = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!text)
        return GS_ENOMEM;
    rc = gs_vfs_write_all(remote, GS_REMOTE_LOCK, text, strlen(text));
    cJSON_free(text);
    return rc;
}

void gs_lock_release(gs_vfs *remote, const char *device_id)
{
    uint8_t *data;
    size_t size;

    if (gs_vfs_read_all(remote, GS_REMOTE_LOCK, 4096, &data, &size) != GS_OK)
        return;
    if (strstr((const char *)data, device_id))
        gs_vfs_remove(remote, GS_REMOTE_LOCK);
    free(data);
}

/* ---- run --------------------------------------------------------------- */

static void fmt_gb(char *out, size_t size, uint64_t b)
{
    if (b >= GS_GIB)
        snprintf(out, size, "%.1f GB", (double)b / (double)GS_GIB);
    else
        snprintf(out, size, "%.1f MB", (double)b / (1024.0 * 1024.0));
}

/* Rechecks the free space right before a job that writes: an earlier
 * delete may have failed, or something else filled the disk. Returns
 * false (and fills res) if the job must be skipped. */
static bool job_space_ok(gs_sync_ctx *ctx, const gs_job *job, gs_game_result *res)
{
    int s;

    for (s = 0; s < GS_SIDES; s++) {
        uint64_t f = 0, t = 0;
        char need[24], have[24];

        if (!job->write_bytes[s] || !ctx->fs[s] || gs_vfs_df(ctx->fs[s], &f, &t) != GS_OK)
            continue;
        if (job->write_bytes[s] + GS_RESERVE_BYTES <= f)
            continue;
        fmt_gb(need, sizeof(need), job->write_bytes[s]);
        fmt_gb(have, sizeof(have), f);
        snprintf(res->msg, sizeof(res->msg), "not enough space %s: needs %s + 2.0 GB reserve, free %s",
                 s == GS_SIDE_LOCAL ? "on the console" : "on the NAS", need, have);
        return false;
    }
    return true;
}

int gs_sync_run(gs_sync_ctx *ctx, gs_plan_set *p, gs_game_result *results)
{
    size_t i;
    int fails = 0, rc = GS_OK, stop = GS_OK;
    char holder[96];

    memset(&ctx->prog, 0, sizeof(ctx->prog));
    memset(&ctx->journal, 0, sizeof(ctx->journal));
    for (i = 0; i < p->count; i++) {
        memset(&results[i], 0, sizeof(results[i]));
        gs_strlcpy(results[i].name, p->jobs[i].game->name, sizeof(results[i].name));
    }
    if (!ctx->fs[GS_SIDE_REMOTE])
        return GS_ENET;
    ctx->buf_size = 1024 * 1024;
    ctx->buf = malloc(ctx->buf_size);
    if (!ctx->buf)
        return GS_ENOMEM;
    gs_format_stamp(ctx->stamp, sizeof(ctx->stamp), time(NULL));

    rc = gs_lock_acquire(ctx->fs[GS_SIDE_REMOTE], ctx->device_id, holder, sizeof(holder));
    if (rc) {
        GS_LOGE("sync: remote lock: %s %s", gs_strerror(rc), holder);
        free(ctx->buf);
        ctx->buf = NULL;
        return rc;
    }

    ctx->journal.active = true;
    gs_strlcpy(ctx->journal.stamp, ctx->stamp, sizeof(ctx->journal.stamp));
    ctx->journal.del_side = -1;
    ctx->journal.pending = calloc(p->count ? p->count : 1, sizeof(*ctx->journal.pending));
    for (i = 0; ctx->journal.pending && i < p->count; i++) {
        gs_strlcpy(ctx->journal.pending[i].name, p->jobs[i].game->name, GS_NAME_MAX);
        ctx->journal.pending[i].plan = p->jobs[i].plan;
    }
    ctx->journal.npending = ctx->journal.pending ? p->count : 0;

    ctx->prog.game_count = p->count;
    ctx->prog.total_bytes = p->transfer_bytes;
    ctx->start_ms = gs_now_ms();
    GS_LOGI("sync: %zu game(s), %llu bytes, trash %s", p->count, (unsigned long long)p->transfer_bytes,
            ctx->stamp);

    for (i = 0; i < p->count; i++) {
        gs_job *job = &p->jobs[i];
        gs_game_result *res = &results[i];

        if (stop || canceled(ctx)) {
            res->kind = GS_RESULT_CANCELED;
            gs_strlcpy(res->msg, stop ? "not started: sync stopped after errors" : "canceled",
                       sizeof(res->msg));
            continue;
        }
        ctx->prog.game_index = i;
        gs_strlcpy(ctx->prog.game, job->game->name, sizeof(ctx->prog.game));
        ctx->prog.game_done = 0;
        ctx->prog.game_total = job->transfer_bytes;
        ctx->prog.file[0] = '\0';
        report(ctx, true);

        if (!job_space_ok(ctx, job, res)) {
            /* Skip only this game; later jobs may still fit. */
            res->kind = GS_RESULT_FAILED;
            res->err = GS_ENOSPC;
            GS_LOGE("sync: %s skipped: %s", job->game->name, res->msg);
            ctx->prog.done_bytes += job->transfer_bytes;
            journal_save(ctx);
            continue;
        }
        rc = run_job(ctx, job, res);
        res->err = rc;
        if (rc == GS_OK) {
            res->kind = GS_RESULT_OK;
            fails = 0;
            GS_LOGI("sync: %s done", job->game->name);
        } else if (rc == GS_ECANCELED) {
            res->kind = GS_RESULT_CANCELED;
            gs_strlcpy(res->msg, "canceled, changes rolled back", sizeof(res->msg));
            GS_LOGI("sync: %s canceled", job->game->name);
        } else {
            res->kind = GS_RESULT_FAILED;
            if (!res->msg[0])
                gs_strlcpy(res->msg, gs_strerror(rc), sizeof(res->msg));
            GS_LOGE("sync: %s failed: %s", job->game->name, res->msg);
            if (++fails >= MAX_FAILS_IN_ROW || rc == GS_ENOSPC || rc == GS_ENOSHARE || rc == GS_EAUTH)
                stop = rc;
        }
        ctx->journal.game[0] = '\0';
        ctx->journal.ncreated = 0;
        ctx->journal.del_side = -1;
        if (res->kind == GS_RESULT_OK)
            gs_journal_remove_pending(&ctx->journal, job->game->name);
        journal_save(ctx);
    }

    gs_lock_release(ctx->fs[GS_SIDE_REMOTE], ctx->device_id);
    gs_journal_delete(ctx->fs[GS_SIDE_LOCAL]);
    gs_journal_free(&ctx->journal);
    free(ctx->buf);
    ctx->buf = NULL;
    ctx->prog.phase = "done";
    report(ctx, true);

    if (stop)
        return stop;
    for (i = 0; i < p->count; i++) {
        if (results[i].kind == GS_RESULT_FAILED)
            return results[i].err;
        if (results[i].kind == GS_RESULT_CANCELED)
            return GS_ECANCELED;
    }
    return GS_OK;
}

/* ---- recovery ---------------------------------------------------------- */

int gs_sync_recover(gs_vfs *local, gs_vfs *remote, gs_journal *pending)
{
    gs_journal j;
    gs_vfs *fs[GS_SIDES] = {local, remote};
    int rc = gs_journal_load(local, &j);
    size_t i;

    if (pending)
        memset(pending, 0, sizeof(*pending));
    if (rc == GS_ENOENT)
        return GS_OK;
    if (rc) {
        GS_LOGW("recover: journal unreadable (%s), removed", gs_strerror(rc));
        gs_journal_delete(local);
        return GS_OK;
    }
    if (j.game[0]) {
        int side = j.phase == GS_JPHASE_DELETE ? j.del_side : j.dst_side;

        if (side < 0 || side >= GS_SIDES)
            side = GS_SIDE_REMOTE;
        if (!fs[side]) {
            gs_journal_free(&j);
            return GS_ENET;
        }
        if (j.phase == GS_JPHASE_COPY) {
            GS_LOGI("recover: rolling back %s on %s (%zu files)", j.game, side ? "remote" : "local",
                    j.ncreated);
            for (i = j.ncreated; i-- > 0;) {
                gs_vfs_remove(fs[side], j.created[i]);
                prune_parents(fs[side], j.created[i]);
            }
        } else if (j.phase == GS_JPHASE_DELETE_GAME) {
            gs_sync_ctx ctx;
            gs_game_list l = {0};
            gs_game *g;

            GS_LOGI("recover: finishing the deletion of %s on both sides", j.game);
            if (!local) {
                gs_journal_free(&j);
                return GS_ENET;
            }
            memset(&ctx, 0, sizeof(ctx));
            ctx.fs[0] = local;
            ctx.fs[1] = remote;
            gs_strlcpy(ctx.stamp, j.stamp[0] ? j.stamp : "recovered", sizeof(ctx.stamp));
            rc = gs_scan_side(&l, GS_SIDE_LOCAL, local, k_manifest_dir[GS_SIDE_LOCAL]);
            if (!rc)
                rc = gs_scan_side(&l, GS_SIDE_REMOTE, remote, k_manifest_dir[GS_SIDE_REMOTE]);
            g = rc ? NULL : gs_game_list_find(&l, j.game);
            if (g)
                rc = finish_delete(&ctx, g, NULL, 0);
            gs_game_list_free(&l);
            if (rc) {
                gs_journal_free(&j);
                return rc;
            }
            gs_journal_remove_pending(&j, j.game);
        } else {
            gs_sync_ctx ctx;
            gs_game_list l = {0};
            gs_game *g;

            GS_LOGI("recover: finishing removal of %s on %s", j.game, side ? "remote" : "local");
            memset(&ctx, 0, sizeof(ctx));
            ctx.fs[0] = local;
            ctx.fs[1] = remote;
            gs_strlcpy(ctx.stamp, j.stamp[0] ? j.stamp : "recovered", sizeof(ctx.stamp));
            rc = gs_scan_side(&l, side, fs[side], k_manifest_dir[side]);
            if (rc) {
                gs_journal_free(&j);
                return rc;
            }
            g = gs_game_list_find(&l, j.game);
            if (g)
                rc = delete_copy(&ctx, g, side);
            gs_game_list_free(&l);
            if (rc) {
                gs_journal_free(&j);
                return rc;
            }
            /* The game is done; it is no longer pending. */
            gs_journal_remove_pending(&j, j.game);
        }
    }
    if (remote)
        gs_vfs_remove(remote, GS_REMOTE_LOCK);
    gs_journal_delete(local);
    if (pending)
        *pending = j;
    else
        gs_journal_free(&j);
    return GS_OK;
}
