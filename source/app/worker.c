/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 */
#include "worker.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "../../third_party/cjson/cJSON.h"
#include "../core/log.h"
#include "../core/strutil.h"
#include "../engine/journal.h"
#include "../model/flow.h"
#include "../model/nro.h"
#include "../vfs/vfs.h"

#define PROBE_EVERY_MS   5000
#define RESCAN_EVERY_MS  30000
#define PROBE_TIMEOUT_S  5
#define ICON_CACHE_DIR   GS_LOCAL_HOME "/cache/icons"
#define ICON_META_MAX    4096
#define ICON_MAX         (512 * 1024)

static const unsigned k_backoff_ms[] = {2000, 5000, 10000, 30000};

/* ---- small helpers ------------------------------------------------------ */

static void notice_locked(gs_app *app, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

static void notice_locked(gs_app *app, const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(app->notice, sizeof(app->notice), fmt, ap);
    va_end(ap);
    app->notice_seq++;
}

static void set_busy(gs_app *app, const char *text)
{
    pthread_mutex_lock(&app->lock);
    gs_strlcpy(app->busy, text, sizeof(app->busy));
    pthread_mutex_unlock(&app->lock);
}

/* Errors after which the remote is treated as gone (requirements 6.1a). */
static bool remote_fatal(int rc)
{
    return rc == GS_ENET || rc == GS_EHOST || rc == GS_ENOSHARE || rc == GS_EAUTH || rc == GS_EIO;
}

const char *gs_remote_reason(int err)
{
    switch (err) {
    case GS_ENET: return "network lost";
    case GS_EHOST: return "host unreachable";
    case GS_ENOSHARE: return "folder not found";
    case GS_EAUTH: return "login failed";
    case GS_EACCES: return "access denied";
    case GS_ENOTSUP: return "protocol not supported";
    case GS_EINVAL: return "invalid address";
    default: return gs_strerror(err);
    }
}

void gs_remote_error_message(int err, const gs_remote_config *cfg, const char *detail, char *out,
                             size_t size)
{
    unsigned port = cfg->port ? cfg->port : (cfg->type == GS_REMOTE_FTP ? 21 : 445);

    switch (err) {
    case GS_EINVAL: snprintf(out, size, "Invalid URL format"); break;
    case GS_EHOST: snprintf(out, size, "Host unreachable: %s:%u", cfg->host, port); break;
    case GS_ENET: snprintf(out, size, "Connection to %s:%u lost or timed out", cfg->host, port); break;
    case GS_EAUTH: snprintf(out, size, "Authentication failed (wrong username or password)"); break;
    case GS_ENOSHARE:
        if (cfg->type == GS_REMOTE_SMB) {
            char path[GS_PATH_MAX];
            size_t i;

            gs_strlcpy(path, cfg->path, sizeof(path));
            for (i = 0; path[i]; i++)
                if (path[i] == '/')
                    path[i] = '\\';
            snprintf(out, size, "Share/path not found: %s%s%s", cfg->share, path[0] ? "\\" : "", path);
        } else
            snprintf(out, size, "Path not found: /%s", cfg->path);
        break;
    case GS_EACCES: snprintf(out, size, "No write permission on remote path"); break;
    case GS_ENOTSUP:
        snprintf(out, size, "%s", detail && detail[0] ? detail : "Not supported by this protocol");
        break;
    default:
        snprintf(out, size, "Remote error: %s%s%s", gs_strerror(err), detail && detail[0] ? " - " : "",
                 detail ? detail : "");
        break;
    }
}

static void make_label(const gs_config *cfg, char *out, size_t size)
{
    const gs_remote_config *r = &cfg->remote;

    if (!cfg->configured)
        snprintf(out, size, "not configured");
    else if (r->type == GS_REMOTE_SMB)
        snprintf(out, size, "SMB \\\\%s\\%s%s%s", r->host, r->share, r->path[0] ? "\\" : "", r->path);
    else
        snprintf(out, size, "FTP %s/%s", r->host, r->path);
}

static void update_df(gs_app *app, int side)
{
    gs_vfs *fs = side == GS_SIDE_LOCAL ? app->local : app->remote;
    uint64_t f = 0, t = 0;
    int rc = fs ? gs_vfs_df(fs, &f, &t) : GS_ENET;

    pthread_mutex_lock(&app->lock);
    app->df_known[side] = rc == GS_OK;
    app->df_free[side] = f;
    app->df_total[side] = t;
    pthread_mutex_unlock(&app->lock);
}

/* ---- remote state machine ---------------------------------------------- */

static void go_offline(gs_app *app, int err, const char *detail)
{
    size_t reset;
    unsigned wait = k_backoff_ms[GS_MIN(app->backoff, GS_ARRAY_LEN(k_backoff_ms) - 1)];

    if (app->remote) {
        gs_vfs_destroy(app->remote);
        app->remote = NULL;
    }
    app->backoff++;
    GS_LOGW("remote: unavailable (%s%s%s), retry in %u s", gs_remote_reason(err),
            detail && detail[0] ? ": " : "", detail ? detail : "", wait / 1000);

    pthread_mutex_lock(&app->lock);
    reset = gs_game_list_drop_side(&app->list, GS_SIDE_REMOTE);
    app->list_gen++;
    app->remote_state = GS_REMOTE_OFFLINE;
    app->remote_err = err;
    gs_strlcpy(app->remote_reason, gs_remote_reason(err), sizeof(app->remote_reason));
    app->retry_at_ms = gs_now_ms() + wait;
    app->df_known[GS_SIDE_REMOTE] = false;
    if (reset)
        notice_locked(app, "Remote unavailable: %zu pending change(s) involving the remote were reset", reset);
    pthread_mutex_unlock(&app->lock);
}

static int scan_remote(gs_app *app);

static int remote_connect(gs_app *app)
{
    char detail[200] = "";
    int err = GS_OK;
    gs_vfs *fs;

    if (!app->cfg.configured)
        return GS_EINVAL;
    GS_LOGI("remote: connecting");
    fs = gs_vfs_remote_create(&app->cfg.remote, &err, detail, sizeof(detail));
    if (!fs) {
        go_offline(app, err, detail);
        return err;
    }
    app->remote = fs;
    /* Same layout as the SD card; create what is missing (requirements 6.1). */
    gs_vfs_mkdirs(fs, GS_DIR_NRO);
    gs_vfs_mkdirs(fs, GS_DIR_DATA);
    gs_vfs_mkdirs(fs, GS_FLOW_GAMES);
    gs_vfs_mkdirs(fs, GS_REMOTE_MANIFESTS);
    app->backoff = 0;
    GS_LOGI("remote: online, %s", fs->info);
    pthread_mutex_lock(&app->lock);
    app->remote_state = GS_REMOTE_ONLINE;
    app->remote_err = GS_OK;
    app->remote_reason[0] = '\0';
    pthread_mutex_unlock(&app->lock);
    return scan_remote(app);
}

/* Cheap liveness check of the configured folder. */
static int probe_remote(gs_app *app)
{
    gs_dirent st;
    int rc;

    if (!app->remote)
        return GS_ENET;
    gs_vfs_set_timeout(app->remote, PROBE_TIMEOUT_S);
    rc = gs_vfs_stat(app->remote, "", &st);
    gs_vfs_set_timeout(app->remote, 0);
    if (rc == GS_OK && !st.is_dir)
        rc = GS_ENOENT;
    if (rc == GS_ENOENT)
        rc = GS_ENOSHARE; /* the folder was renamed, moved or deleted */
    app->next_probe_ms = gs_now_ms() + PROBE_EVERY_MS;
    if (rc)
        go_offline(app, rc, NULL);
    return rc;
}

/* A complete game on the console with a damaged copy on the NAS gets
 * "Both" as a pending change, so the next sync uploads the missing or wrong
 * files again. Offered once per damage: after "Cancel all" or another choice
 * it is not set again until the NAS copy was fine in between. */
static void offer_repairs_locked(gs_app *app)
{
    size_t i;

    if (app->sync.phase != GS_SYNC_IDLE)
        return; /* plans only change while idle; the next rescan offers it */
    for (i = 0; i < app->list.count; i++) {
        gs_game *g = &app->list.items[i];
        bool broken = g->side[GS_SIDE_LOCAL].state == GS_STATE_COMPLETE &&
                      g->side[GS_SIDE_REMOTE].state == GS_STATE_DAMAGED;

        if (!broken) {
            g->repair_offered = false;
            continue;
        }
        if (g->repair_offered || g->plan != GS_PLAN_NONE)
            continue;
        g->repair_offered = true;
        g->plan = GS_PLAN_BOTH;
        g->plan_seq = ++app->plan_seq;
        GS_LOGI("scan: %s is damaged on the NAS (%s), marked to upload again", g->name,
                g->side[GS_SIDE_REMOTE].problem[0] ? g->side[GS_SIDE_REMOTE].problem : "files missing");
    }
}

static int scan_side(gs_app *app, int side)
{
    gs_vfs *fs = side == GS_SIDE_LOCAL ? app->local : app->remote;
    const char *mdir = side == GS_SIDE_LOCAL ? GS_LOCAL_MANIFESTS : GS_REMOTE_MANIFESTS;
    gs_game_list fresh = {0};
    int rc;

    if (!fs)
        return GS_ENET;
    rc = gs_scan_side_into(&fresh, side, fs, mdir);
    if (rc)
        return rc;
    pthread_mutex_lock(&app->lock);
    /* The remote may have been dropped meanwhile by nothing else: only this
     * thread changes sides, so merging is always valid here. */
    rc = gs_game_list_merge_side(&app->list, side, &fresh);
    if (rc == GS_OK && side == GS_SIDE_REMOTE)
        offer_repairs_locked(app);
    app->list_gen++;
    pthread_mutex_unlock(&app->lock);
    return rc;
}

static int scan_remote(gs_app *app)
{
    int rc;

    if (!app->remote)
        return GS_ENET;
    /* A vanished folder lists as empty; check the root first. */
    rc = probe_remote(app);
    if (rc)
        return rc;
    rc = scan_side(app, GS_SIDE_REMOTE);
    app->next_rescan_ms = gs_now_ms() + RESCAN_EVERY_MS;
    if (rc) {
        GS_LOGW("remote: scan failed: %s", gs_strerror(rc));
        if (remote_fatal(rc))
            go_offline(app, rc, NULL);
        return rc;
    }
    update_df(app, GS_SIDE_REMOTE);
    return GS_OK;
}

static void scan_local(gs_app *app)
{
    int rc = scan_side(app, GS_SIDE_LOCAL);

    if (rc)
        GS_LOGE("local: scan failed: %s", gs_strerror(rc));
    update_df(app, GS_SIDE_LOCAL);
}

/* ---- icons --------------------------------------------------------------- */

static void icon_cache_paths(const char *name, char *meta, char *jpg, size_t size)
{
    char lower[GS_NAME_MAX];

    gs_strlcpy(lower, name, sizeof(lower));
    gs_str_lower(lower);
    snprintf(meta, size, "%s/%s.json", ICON_CACHE_DIR, lower);
    snprintf(jpg, size, "%s/%s.jpg", ICON_CACHE_DIR, lower);
}

static bool icon_cache_load(gs_app *app, const char *name, uint64_t nro_size, int64_t mtime,
                            gs_nro_info *info)
{
    char meta[GS_PATH_MAX], jpg[GS_PATH_MAX];
    uint8_t *data = NULL;
    size_t size = 0;
    cJSON *root;
    bool ok = false;

    icon_cache_paths(name, meta, jpg, sizeof(meta));
    if (gs_vfs_read_all(app->local, meta, ICON_META_MAX, &data, &size))
        return false;
    root = cJSON_ParseWithLength((const char *)data, size);
    free(data);
    if (!root)
        return false;
    {
        cJSON *s = cJSON_GetObjectItemCaseSensitive(root, "nro_size");
        cJSON *m = cJSON_GetObjectItemCaseSensitive(root, "nro_mtime");
        cJSON *t = cJSON_GetObjectItemCaseSensitive(root, "title");
        cJSON *v = cJSON_GetObjectItemCaseSensitive(root, "version");
        cJSON *hi = cJSON_GetObjectItemCaseSensitive(root, "has_icon");

        if (cJSON_IsNumber(s) && cJSON_IsNumber(m) && (uint64_t)s->valuedouble == nro_size &&
            (int64_t)m->valuedouble == mtime) {
            memset(info, 0, sizeof(*info));
            if (cJSON_IsString(t))
                gs_strlcpy(info->title, t->valuestring, sizeof(info->title));
            if (cJSON_IsString(v))
                gs_strlcpy(info->version, v->valuestring, sizeof(info->version));
            ok = true;
            if (cJSON_IsTrue(hi) &&
                gs_vfs_read_all(app->local, jpg, ICON_MAX, &info->icon, &info->icon_size))
                ok = false; /* icon file lost: rebuild */
        }
    }
    cJSON_Delete(root);
    return ok;
}

static void icon_cache_store(gs_app *app, const char *name, uint64_t nro_size, int64_t mtime,
                             const gs_nro_info *info)
{
    char meta[GS_PATH_MAX], jpg[GS_PATH_MAX];
    cJSON *root = cJSON_CreateObject();
    char *text;

    if (!root)
        return;
    icon_cache_paths(name, meta, jpg, sizeof(meta));
    gs_vfs_mkdirs(app->local, ICON_CACHE_DIR);
    if (info->icon && gs_vfs_write_all(app->local, jpg, info->icon, info->icon_size))
        GS_LOGW("icons: cannot write %s", jpg);
    cJSON_AddNumberToObject(root, "nro_size", (double)nro_size);
    cJSON_AddNumberToObject(root, "nro_mtime", (double)mtime);
    cJSON_AddStringToObject(root, "title", info->title);
    cJSON_AddStringToObject(root, "version", info->version);
    cJSON_AddBoolToObject(root, "has_icon", info->icon != NULL);
    text = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (text) {
        gs_vfs_write_all(app->local, meta, text, strlen(text));
        cJSON_free(text);
    }
}

/* The first 64 KB of a game's nx2-relink log; the memory lines come early. */
static bool need_from_logs(gs_vfs *fs, const char *dir, gs_need *n)
{
    static const char *const logs[] = {"log.txt", "log.prev.txt"};
    char path[GS_PATH_MAX];
    char *buf;
    size_t i;
    bool found = false;

    if (!fs || !dir[0] || !(buf = malloc(64 * 1024)))
        return false;
    for (i = 0; i < 2 && !found; i++) {
        gs_file *f;
        size_t len = 0;

        snprintf(path, sizeof(path), "%s/%s/%s", GS_DIR_DATA, dir, logs[i]);
        if (gs_vfs_open_read(fs, path, 0, &f) != GS_OK)
            continue;
        while (len < 64 * 1024) {
            int64_t r = gs_file_read(f, buf + len, 64 * 1024 - len);

            if (r <= 0)
                break;
            len += (size_t)r;
        }
        gs_file_close(f);
        found = gs_need_from_log(buf, len, n);
    }
    free(buf);
    return found;
}

/* What a game needs of the host: its own log (local, then remote), else the
 * table by title or name. Errors only mean "not known". */
static void load_need(gs_app *app, const char *name, const char *title, const char *ldir, const char *rdir)
{
    gs_need n;
    gs_game *g;

    memset(&n, 0, sizeof(n));
    if (!need_from_logs(app->local, ldir, &n) && !(app->remote && need_from_logs(app->remote, rdir, &n)))
        gs_need_from_table(title, name, &n);
    if (n.known)
        GS_LOGI("needs: %s: GPU %d MB, system resource %d MB (%s)", name, n.gpu_mb, n.sysres_mb, n.source);
    pthread_mutex_lock(&app->lock);
    g = gs_game_list_find(&app->list, name);
    if (g) {
        g->need = n;
        app->list_gen++;
    }
    pthread_mutex_unlock(&app->lock);
}

/* ---- nx2-flow games: title from the scan, icon from the game itself ---- */

typedef struct flow_copy {
    char (*paths)[GS_PATH_MAX];
    uint64_t *sizes;
    size_t n;
} flow_copy;

/* The entries of one side with their sizes (0 for folders). */
static void flow_copy_side(const gs_side *s, flow_copy *c)
{
    size_t i, k;

    memset(c, 0, sizeof(*c));
    if (!s->nentries)
        return;
    c->paths = malloc(s->nentries * sizeof(*c->paths));
    c->sizes = calloc(s->nentries, sizeof(*c->sizes));
    if (!c->paths || !c->sizes) {
        free(c->paths);
        free(c->sizes);
        memset(c, 0, sizeof(*c));
        return;
    }
    for (i = 0; i < s->nentries; i++) {
        gs_strlcpy(c->paths[i], s->entries[i], GS_PATH_MAX);
        for (k = 0; k < s->nfiles; k++)
            if (!gs_strcasecmp(s->files[k].path, s->entries[i])) {
                c->sizes[i] = s->files[k].size;
                break;
            }
    }
    c->n = s->nentries;
}

static void flow_copy_free(flow_copy *c)
{
    free(c->paths);
    free(c->sizes);
    memset(c, 0, sizeof(*c));
}

/* icon.jpg of an unpacked game folder, else the icon in a NUP file. */
static int flow_icon_read(gs_vfs *fs, const flow_copy *c, gs_nro_info *info)
{
    gs_flow_part_file *parts;
    gs_flow_part first;
    size_t i, n = 0;
    int rc = GS_ENOENT;

    for (i = 0; i < c->n && !info->icon; i++) {
        char p[GS_PATH_MAX];
        uint8_t *data;
        size_t size;

        if (c->sizes[i] || gs_path_join(p, sizeof(p), c->paths[i], "icon.jpg"))
            continue;
        rc = gs_vfs_read_all(fs, p, 1024 * 1024, &data, &size);
        if (rc == GS_OK) {
            info->icon = data;
            info->icon_size = size;
            return GS_OK;
        }
        if (rc != GS_ENOENT && rc != GS_EINVAL && rc != GS_EIO)
            return rc;
    }
    /* A NUP file: whole, or its parts in order. */
    parts = calloc(c->n ? c->n : 1, sizeof(*parts));
    if (!parts)
        return GS_ENOMEM;
    memset(&first, 0, sizeof(first));
    for (i = 0; i < c->n; i++) {
        const char *base = gs_path_base(c->paths[i]);
        gs_flow_part pt;

        if (!c->sizes[i])
            continue;
        if (gs_flow_part_name(base, &pt)) {
            if (pt.type != GS_FLOW_FILE_NUP || (n && (pt.kind != first.kind || gs_strcasecmp(pt.stem, first.stem))))
                continue;
            if (!n)
                first = pt;
            gs_strlcpy(parts[n].path, c->paths[i], sizeof(parts[n].path));
            parts[n].size = (uint64_t)pt.index; /* sorted below, then the size */
            n++;
        } else if (gs_flow_file_type(base) == GS_FLOW_FILE_NUP && !n) {
            gs_strlcpy(parts[0].path, c->paths[i], sizeof(parts[0].path));
            parts[0].size = c->sizes[i];
            n = 1;
            first.kind = GS_FLOW_PART_NONE;
            break;
        }
    }
    if (n && first.kind != GS_FLOW_PART_NONE) {
        size_t a, b;

        for (a = 1; a < n; a++)
            for (b = a; b > 0 && parts[b - 1].size > parts[b].size; b--) {
                gs_flow_part_file t = parts[b];

                parts[b] = parts[b - 1];
                parts[b - 1] = t;
            }
        for (a = 0; a < n; a++)
            for (b = 0; b < c->n; b++)
                if (!strcmp(parts[a].path, c->paths[b]))
                    parts[a].size = c->sizes[b];
    }
    if (n) {
        uint64_t tid;
        char title[GS_NAME_MAX];

        rc = gs_flow_nup_read(fs, parts, n, &tid, title, sizeof(title), &info->icon, &info->icon_size);
        if (rc == GS_OK && !info->icon)
            rc = GS_ENOENT;
    }
    free(parts);
    return rc;
}

/* Loads title and icon of one game that has none yet. Returns false when
 * there is nothing left to do. */
static bool load_one_icon(gs_app *app)
{
    char name[GS_NAME_MAX] = "", path[GS_PATH_MAX];
    char ldir[GS_NAME_MAX], rdir[GS_NAME_MAX];
    char label[GS_NAME_MAX] = "";
    int side = -1;
    gs_nro_info info;
    flow_copy fc[GS_SIDES];
    bool more, flow = false;
    size_t i;
    int rc;

    memset(fc, 0, sizeof(fc));

    pthread_mutex_lock(&app->lock);
    for (i = 0; i < app->list.count; i++) {
        gs_game *g = &app->list.items[i];

        if (g->info_loaded)
            continue;
        g->info_loaded = true; /* tried; failures fall back to the name */
        if (gs_game_is_flow(g)) {
            flow = true;
            gs_strlcpy(name, g->name, sizeof(name));
            gs_strlcpy(label, g->side[GS_SIDE_LOCAL].label[0] ? g->side[GS_SIDE_LOCAL].label
                                                               : g->side[GS_SIDE_REMOTE].label,
                       sizeof(label));
            if (label[0]) {
                gs_strlcpy(g->title, label, sizeof(g->title));
                app->list_gen++;
            }
            flow_copy_side(&g->side[GS_SIDE_LOCAL], &fc[GS_SIDE_LOCAL]);
            if (app->remote)
                flow_copy_side(&g->side[GS_SIDE_REMOTE], &fc[GS_SIDE_REMOTE]);
            break;
        }
        if (g->side[GS_SIDE_LOCAL].nro[0])
            side = GS_SIDE_LOCAL;
        else if (g->side[GS_SIDE_REMOTE].nro[0] && app->remote)
            side = GS_SIDE_REMOTE;
        else
            continue;
        gs_strlcpy(name, g->name, sizeof(name));
        gs_strlcpy(ldir, g->side[GS_SIDE_LOCAL].dir, sizeof(ldir));
        gs_strlcpy(rdir, g->side[GS_SIDE_REMOTE].dir, sizeof(rdir));
        snprintf(path, sizeof(path), "%s/%s", GS_DIR_NRO, g->side[side].nro);
        break;
    }
    more = i < app->list.count;
    pthread_mutex_unlock(&app->lock);
    memset(&info, 0, sizeof(info));
    if (flow) {
        /* Local first; the remote one through the icon cache. */
        rc = fc[GS_SIDE_LOCAL].n ? flow_icon_read(app->local, &fc[GS_SIDE_LOCAL], &info) : GS_ENOENT;
        if (rc && fc[GS_SIDE_REMOTE].n) {
            uint64_t total = 0;

            for (i = 0; i < fc[GS_SIDE_REMOTE].n; i++)
                total += fc[GS_SIDE_REMOTE].sizes[i];
            if (icon_cache_load(app, name, total, 0, &info) && info.icon) {
                rc = GS_OK;
            } else {
                gs_nro_info_free(&info);
                memset(&info, 0, sizeof(info));
                rc = flow_icon_read(app->remote, &fc[GS_SIDE_REMOTE], &info);
                if (rc == GS_OK) {
                    gs_strlcpy(info.title, label, sizeof(info.title));
                    icon_cache_store(app, name, total, 0, &info);
                }
                if (rc && remote_fatal(rc)) {
                    flow_copy_free(&fc[GS_SIDE_LOCAL]);
                    flow_copy_free(&fc[GS_SIDE_REMOTE]);
                    go_offline(app, rc, NULL);
                    return true;
                }
            }
        }
        flow_copy_free(&fc[GS_SIDE_LOCAL]);
        flow_copy_free(&fc[GS_SIDE_REMOTE]);
        if (rc) {
            gs_nro_info_free(&info);
            return true;
        }
        gs_strlcpy(info.title, label, sizeof(info.title));
        ldir[0] = rdir[0] = '\0';
    } else if (side < 0) {
        return more;
    }

    if (flow) {
        /* the icon is in info */
    } else if (side == GS_SIDE_LOCAL) {
        rc = gs_nro_read(app->local, path, &info);
    } else {
        gs_dirent st;

        rc = gs_vfs_stat(app->remote, path, &st);
        if (rc == GS_OK && !icon_cache_load(app, name, st.size, st.mtime, &info)) {
            rc = gs_nro_read(app->remote, path, &info);
            if (rc == GS_OK)
                icon_cache_store(app, name, st.size, st.mtime, &info);
        }
        if (rc && remote_fatal(rc)) {
            go_offline(app, rc, NULL);
            return true;
        }
    }
    if (rc) {
        GS_LOGW("icons: %s: %s", path, gs_strerror(rc));
        load_need(app, name, "", ldir, rdir);
        return true;
    }

    pthread_mutex_lock(&app->lock);
    {
        gs_game *g = gs_game_list_find(&app->list, name);

        if (g && info.title[0]) {
            gs_strlcpy(g->title, info.title, sizeof(g->title));
            gs_strlcpy(g->version, info.version, sizeof(g->version));
            app->list_gen++;
        }
        if (g && info.icon) {
            if (app->nicons == app->icons_cap) {
                size_t cap = app->icons_cap ? app->icons_cap * 2 : 16;
                gs_icon_msg *n = realloc(app->icons, cap * sizeof(*n));

                if (n) {
                    app->icons = n;
                    app->icons_cap = cap;
                }
            }
            if (app->nicons < app->icons_cap) {
                gs_icon_msg *m = &app->icons[app->nicons++];

                gs_strlcpy(m->name, name, sizeof(m->name));
                m->jpg = info.icon;
                m->size = info.icon_size;
                info.icon = NULL;
            }
        }
    }
    pthread_mutex_unlock(&app->lock);
    if (!flow)
        load_need(app, name, info.title, ldir, rdir);
    gs_nro_info_free(&info);
    return true;
}

gs_icon_msg *gs_app_take_icons(gs_app *app, size_t *count)
{
    gs_icon_msg *m;

    pthread_mutex_lock(&app->lock);
    m = app->icons;
    *count = app->nicons;
    app->icons = NULL;
    app->nicons = app->icons_cap = 0;
    pthread_mutex_unlock(&app->lock);
    return m;
}

/* ---- journal recovery ---------------------------------------------------- */

static bool s_recover_pending;

static void recover(gs_app *app)
{
    gs_journal pending;
    int rc;

    if (!gs_vfs_exists(app->local, GS_LOCAL_HOME "/journal.json")) {
        s_recover_pending = false;
        return;
    }
    set_busy(app, "Last sync was interrupted, cleaning up...");
    rc = gs_sync_recover(app->local, app->remote, &pending);
    if (rc) {
        s_recover_pending = true;
        GS_LOGW("recover: postponed: %s", gs_strerror(rc));
        pthread_mutex_lock(&app->lock);
        notice_locked(app, "Interrupted sync needs the remote to clean up; waiting for it");
        pthread_mutex_unlock(&app->lock);
        return;
    }
    s_recover_pending = false;
    /* Restored after the next scans (see apply_pending). */
    pthread_mutex_lock(&app->lock);
    {
        size_t i, restored = 0;

        for (i = 0; i < pending.npending; i++) {
            gs_game *g = gs_game_list_find(&app->list, pending.pending[i].name);

            if (g && gs_app_set_plan_locked(app, g, pending.pending[i].plan))
                restored++;
        }
        notice_locked(app, "Last sync was interrupted and has been rolled back; %zu change(s) restored",
                      restored);
    }
    pthread_mutex_unlock(&app->lock);
    gs_journal_free(&pending);
}

/* ---- connection test (Setting) ------------------------------------------- */

static void do_test(gs_app *app, bool create_folder)
{
    gs_remote_config cfg;
    gs_test_result r;
    char detail[200] = "";
    gs_vfs *fs = NULL;
    int err = GS_OK;

    memset(&r, 0, sizeof(r));
    pthread_mutex_lock(&app->lock);
    cfg = app->test_cfg;
    pthread_mutex_unlock(&app->lock);

    if (gs_remote_parse_url(&cfg)) {
        r.rc = GS_EINVAL;
        goto out;
    }
    if (create_folder && cfg.path[0]) {
        gs_remote_config root = cfg;
        gs_vfs *rfs;

        root.path[0] = '\0';
        rfs = gs_vfs_remote_create(&root, &err, detail, sizeof(detail));
        if (!rfs) {
            r.rc = err;
            goto out;
        }
        err = gs_vfs_mkdirs(rfs, cfg.path);
        gs_vfs_destroy(rfs);
        if (err) {
            r.rc = err == GS_EACCES ? GS_EACCES : err;
            goto out;
        }
        GS_LOGI("test: created remote folder");
    }
    fs = gs_vfs_remote_create(&cfg, &err, detail, sizeof(detail));
    if (!fs) {
        r.rc = err;
        if (err == GS_ENOSHARE && cfg.path[0]) {
            /* Share reachable but the folder is missing? Then offer to create it. */
            gs_remote_config root = cfg;
            gs_vfs *rfs;
            int e2;

            root.path[0] = '\0';
            rfs = gs_vfs_remote_create(&root, &e2, NULL, 0);
            if (rfs) {
                r.folder_missing = true;
                gs_vfs_destroy(rfs);
            }
        }
        goto out;
    }
    /* Write permission: create and delete a temporary file. */
    {
        static const char probe[] = "gshelf-write-test" GS_TMP_EXT;
        gs_file *f;

        err = gs_vfs_open_write(fs, probe, 0, &f);
        if (err == GS_OK) {
            err = f->fs->ops->write(f, "ok", 2);
            f->fs->ops->close(f);
            if (gs_vfs_remove(fs, probe) && err == GS_OK)
                err = GS_EACCES;
        }
        if (err) {
            r.rc = err == GS_ENOSPC ? GS_ENOSPC : GS_EACCES;
            goto out;
        }
    }
    r.df_known = gs_vfs_df(fs, &r.free_bytes, &r.total_bytes) == GS_OK;
    {
        gs_game_list l = {0};
        size_t i;

        if (gs_scan_side_into(&l, GS_SIDE_REMOTE, fs, GS_REMOTE_MANIFESTS) == GS_OK)
            for (i = 0; i < l.count; i++)
                r.games += l.items[i].side[GS_SIDE_REMOTE].state == GS_STATE_COMPLETE;
        gs_game_list_free(&l);
    }
    gs_strlcpy(r.info, fs->info, sizeof(r.info));
    r.rc = GS_OK;

out:
    if (r.rc)
        gs_remote_error_message(r.rc, &cfg, detail, r.msg, sizeof(r.msg));
    else
        snprintf(r.msg, sizeof(r.msg), "Connection OK");
    GS_LOGI("test: %s", r.msg);
    if (fs)
        gs_vfs_destroy(fs);
    memset(cfg.password, 0, sizeof(cfg.password));
    r.done = true;
    pthread_mutex_lock(&app->lock);
    app->test = r;
    memset(app->test_cfg.password, 0, sizeof(app->test_cfg.password));
    pthread_mutex_unlock(&app->lock);
}

/* ---- sync ---------------------------------------------------------------- */

static void on_progress(void *user, const gs_progress *p)
{
    gs_app *app = user;

    pthread_mutex_lock(&app->lock);
    app->sync.prog = *p;
    pthread_mutex_unlock(&app->lock);
}

static void sync_done(gs_app *app, int rc)
{
    pthread_mutex_lock(&app->lock);
    app->sync.rc = rc;
    app->sync.phase = GS_SYNC_DONE;
    pthread_mutex_unlock(&app->lock);
}

static void do_sync(gs_app *app, bool allow_unknown)
{
    uint64_t freeb[GS_SIDES];
    gs_plan_set plan = {0};
    gs_game_result *results;
    gs_sync_ctx ctx;
    int rc;
    size_t i;

    if (s_recover_pending) {
        sync_done(app, GS_EBUSY);
        return;
    }
    if (!app->remote) {
        sync_done(app, GS_ENET);
        return;
    }
    update_df(app, GS_SIDE_LOCAL);
    update_df(app, GS_SIDE_REMOTE);

    pthread_mutex_lock(&app->lock);
    for (i = 0; i < GS_SIDES; i++)
        freeb[i] = app->df_known[i] ? app->df_free[i] : UINT64_MAX;
    rc = gs_plan_build(&app->list, &plan);
    if (rc == GS_OK) {
        gs_plan_check_space(&plan, freeb, GS_RESERVE_BYTES, &app->sync.space);
        app->sync.transfer_bytes = plan.transfer_bytes;
    }
    if (rc || plan.count == 0 || !app->sync.space.ok ||
        (app->sync.space.unknown[GS_SIDE_REMOTE] && !allow_unknown)) {
        app->sync.space_error = rc == GS_OK && plan.count && !app->sync.space.ok;
        app->sync.space_unknown = rc == GS_OK && plan.count && app->sync.space.ok;
        app->sync.rc = rc;
        app->sync.phase = GS_SYNC_DONE;
        pthread_mutex_unlock(&app->lock);
        gs_plan_free(&plan);
        return;
    }
    results = calloc(plan.count, sizeof(*results));
    app->sync.jobs = calloc(plan.count, sizeof(*app->sync.jobs));
    if (!results || !app->sync.jobs) {
        free(results);
        free(app->sync.jobs);
        app->sync.jobs = NULL;
        pthread_mutex_unlock(&app->lock);
        gs_plan_free(&plan);
        sync_done(app, GS_ENOMEM);
        return;
    }
    for (i = 0; i < plan.count; i++) {
        gs_sync_job_info *ji = &app->sync.jobs[i];

        gs_strlcpy(ji->name, plan.jobs[i].game->name, sizeof(ji->name));
        ji->plan = plan.jobs[i].plan;
        ji->copy_from = plan.jobs[i].copy_from;
        ji->delete_side = plan.jobs[i].delete_side;
    }
    app->sync.results = results;
    app->sync.nresults = plan.count;
    memset(&app->sync.prog, 0, sizeof(app->sync.prog));
    app->sync.prog.game_count = plan.count;
    app->sync.prog.total_bytes = plan.transfer_bytes;
    app->sync.phase = GS_SYNC_RUNNING;
    atomic_store(&app->cancel, 0);
    pthread_mutex_unlock(&app->lock);

    memset(&ctx, 0, sizeof(ctx));
    ctx.fs[GS_SIDE_LOCAL] = app->local;
    ctx.fs[GS_SIDE_REMOTE] = app->remote;
    ctx.strict_verify = app->cfg.strict_verify;
    ctx.device_id = app->cfg.device_id;
    ctx.cancel = &app->cancel;
    ctx.progress = on_progress;
    ctx.user = app;
    /* The list is not changed while the engine runs: the UI does not edit
     * plans during a sync and only this thread merges scans. */
    rc = gs_sync_run(&ctx, &plan, results);
    GS_LOGI("sync: finished: %s", gs_strerror(rc));

    pthread_mutex_lock(&app->lock);
    for (i = 0; i < plan.count; i++)
        if (results[i].kind == GS_RESULT_OK)
            plan.jobs[i].game->plan = GS_PLAN_NONE;
    if (rc == GS_EBUSY)
        gs_strlcpy(app->sync.lock_holder, "another console is syncing this folder",
                   sizeof(app->sync.lock_holder));
    app->list_gen++;
    pthread_mutex_unlock(&app->lock);
    gs_plan_free(&plan);

    set_busy(app, "Refreshing...");
    scan_local(app);
    scan_remote(app);
    set_busy(app, "");
    sync_done(app, rc);
}

static void do_discard(gs_app *app)
{
    char name[GS_NAME_MAX];
    gs_sync_ctx ctx;
    int side, rc = GS_OK;

    unsigned sides = 0;

    pthread_mutex_lock(&app->lock);
    gs_strlcpy(name, app->discard_name, sizeof(name));
    {
        gs_game *lg = gs_game_list_find(&app->list, name);

        /* Only copies that are really broken: saves left on the console
         * while the game is on the remote ("remote only") are kept. */
        for (side = 0; lg && side < GS_SIDES; side++) {
            gs_state st = lg->side[side].state, other = lg->side[!side].state;

            if (st == GS_STATE_DAMAGED || (st == GS_STATE_RESIDUAL && other != GS_STATE_COMPLETE))
                sides |= 1u << side;
        }
    }
    pthread_mutex_unlock(&app->lock);
    memset(&ctx, 0, sizeof(ctx));
    ctx.fs[GS_SIDE_LOCAL] = app->local;
    ctx.fs[GS_SIDE_REMOTE] = app->remote;

    for (side = 0; side < GS_SIDES && rc == GS_OK; side++) {
        gs_game_list one = {0};
        gs_game *g;

        if (!ctx.fs[side] || !(sides & (1u << side)))
            continue;
        /* Fresh scan of this side: the engine needs its own copy. */
        rc = gs_scan_side(&one, side, ctx.fs[side],
                          side == GS_SIDE_LOCAL ? GS_LOCAL_MANIFESTS : GS_REMOTE_MANIFESTS);
        g = rc == GS_OK ? gs_game_list_find(&one, name) : NULL;
        if (g && gs_game_blocked_reason(g))
            rc = GS_EBUSY; /* nx2-flow's LayeredFS: the scan is not the real state */
        else if (g && (g->side[side].state == GS_STATE_DAMAGED || g->side[side].state == GS_STATE_RESIDUAL))
            rc = gs_sync_discard_broken(&ctx, g, side);
        gs_game_list_free(&one);
    }
    pthread_mutex_lock(&app->lock);
    if (rc)
        notice_locked(app, "Removing the broken copy of %s failed: %s", name, gs_strerror(rc));
    else
        notice_locked(app, "Broken copy of %s removed", name);
    pthread_mutex_unlock(&app->lock);
    scan_local(app);
    if (app->remote)
        scan_remote(app);
}

/* ---- config -------------------------------------------------------------- */

static void apply_config(gs_app *app)
{
    pthread_mutex_lock(&app->lock);
    memset(app->cfg.remote.password, 0, sizeof(app->cfg.remote.password));
    app->cfg = app->new_cfg;
    memset(app->new_cfg.remote.password, 0, sizeof(app->new_cfg.remote.password));
    pthread_mutex_unlock(&app->lock);

    if (app->remote) {
        gs_vfs_destroy(app->remote);
        app->remote = NULL;
    }
    app->backoff = 0;
    pthread_mutex_lock(&app->lock);
    /* The old remote's list is meaningless for the new address. */
    gs_game_list_drop_side(&app->list, GS_SIDE_REMOTE);
    app->list_gen++;
    app->remote_state = app->cfg.configured ? GS_REMOTE_CONNECTING : GS_REMOTE_UNCONFIGURED;
    app->remote_reason[0] = '\0';
    app->df_known[GS_SIDE_REMOTE] = false;
    make_label(&app->cfg, app->remote_label, sizeof(app->remote_label));
    pthread_mutex_unlock(&app->lock);
    GS_LOGI("config: remote changed to %s", app->remote_label);
    if (app->cfg.configured) {
        set_busy(app, "Connecting to remote...");
        remote_connect(app);
        set_busy(app, "");
    }
}

/* ---- thread -------------------------------------------------------------- */

static void wait_for_work(gs_app *app, uint64_t deadline_ms)
{
    uint64_t now = gs_now_ms();
    struct timespec ts;
    uint64_t delta;

    if (app->cmd || deadline_ms <= now)
        return;
    delta = deadline_ms - now;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += (time_t)(delta / 1000);
    ts.tv_nsec += (long)(delta % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec++;
        ts.tv_nsec -= 1000000000L;
    }
    pthread_cond_timedwait(&app->cond, &app->lock, &ts);
}

static void *worker_main(void *arg)
{
    gs_app *app = arg;
    bool icons_left = true;

    set_busy(app, "Scanning SD card...");
    gs_vfs_mkdirs(app->local, GS_DIR_NRO);
    gs_vfs_mkdirs(app->local, GS_DIR_DATA);
    gs_vfs_mkdirs(app->local, GS_FLOW_GAMES);
    gs_vfs_mkdirs(app->local, GS_LOCAL_MANIFESTS);
    if (app->cfg.configured) {
        set_busy(app, "Connecting to remote...");
        remote_connect(app);
    }
    scan_local(app);
    /* Recovery needs both lists scanned so restored plans have games. */
    recover(app);
    if (!s_recover_pending) {
        scan_local(app);
        if (app->remote)
            scan_remote(app);
    }
    pthread_mutex_lock(&app->lock);
    app->ready = true;
    app->busy[0] = '\0';
    pthread_mutex_unlock(&app->lock);

    for (;;) {
        unsigned cmd;
        uint64_t now, deadline;

        pthread_mutex_lock(&app->lock);
        if (!app->cmd) {
            deadline = gs_now_ms() + 60000;
            if (icons_left)
                deadline = 0;
            else if (app->remote_state == GS_REMOTE_ONLINE)
                deadline = GS_MIN(app->next_probe_ms, app->next_rescan_ms);
            else if (app->remote_state == GS_REMOTE_OFFLINE && app->cfg.configured)
                deadline = app->retry_at_ms;
            wait_for_work(app, deadline);
        }
        cmd = app->cmd;
        app->cmd = 0;
        pthread_mutex_unlock(&app->lock);

        if (cmd & GS_CMD_QUIT)
            break;
        if (cmd & GS_CMD_SET_CONFIG)
            apply_config(app);
        if (cmd & (GS_CMD_TEST | GS_CMD_CREATE_FOLDER))
            do_test(app, (cmd & GS_CMD_CREATE_FOLDER) != 0);
        if (cmd & GS_CMD_SYNC) {
            bool allow;

            pthread_mutex_lock(&app->lock);
            allow = app->sync_allow_unknown;
            pthread_mutex_unlock(&app->lock);
            do_sync(app, allow);
        }
        if (cmd & GS_CMD_DISCARD)
            do_discard(app);
        if (cmd & GS_CMD_RESCAN) {
            scan_local(app);
            if (app->remote)
                scan_remote(app);
        } else if (cmd & GS_CMD_RESCAN_LOCAL) {
            scan_local(app);
        }

        now = gs_now_ms();
        if (app->remote) {
            if (now >= app->next_rescan_ms)
                scan_remote(app);
            else if (now >= app->next_probe_ms)
                probe_remote(app);
        } else if (app->cfg.configured && app->remote_state == GS_REMOTE_OFFLINE &&
                   now >= app->retry_at_ms) {
            if (remote_connect(app) == GS_OK) {
                GS_LOGI("remote: back online");
                if (s_recover_pending) {
                    recover(app);
                    scan_local(app);
                    scan_remote(app);
                }
            }
        }
        icons_left = load_one_icon(app);
    }

    if (app->remote)
        gs_vfs_destroy(app->remote);
    app->remote = NULL;
    return NULL;
}

int gs_app_start(gs_app *app, const gs_config *cfg, const char *local_root)
{
    pthread_attr_t attr;
    int rc;

    memset(app, 0, sizeof(*app));
    pthread_mutex_init(&app->lock, NULL);
    pthread_cond_init(&app->cond, NULL);
    app->cfg = *cfg;
    gs_strlcpy(app->local_root, local_root, sizeof(app->local_root));
    app->local = gs_vfs_posix_create(app->local_root);
    if (!app->local)
        return GS_ENOMEM;
    app->remote_state = cfg->configured ? GS_REMOTE_CONNECTING : GS_REMOTE_UNCONFIGURED;
    make_label(cfg, app->remote_label, sizeof(app->remote_label));
    atomic_init(&app->cancel, 0);
    gs_host_query(&app->host);
    if (app->host.known)
        GS_LOGI("host: %016llx %s, GPU remote %d MB, system resource %d MB",
                (unsigned long long)app->host.program_id, app->host.name, app->host.gpu_mb, app->host.sysres_mb);
    else
        GS_LOGI("host: unknown");

    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 512 * 1024);
    rc = pthread_create(&app->thread, &attr, worker_main, app);
    pthread_attr_destroy(&attr);
    if (rc) {
        gs_vfs_destroy(app->local);
        app->local = NULL;
        return GS_ENOMEM;
    }
    app->started = true;
    return GS_OK;
}

void gs_app_stop(gs_app *app)
{
    size_t i;

    /* First: its hooks use the lock and post commands. */
    gs_app_ftp_stop(app);
    if (app->started) {
        atomic_store(&app->cancel, 1);
        gs_app_post(app, GS_CMD_QUIT);
        /* libnx has no pthread_detach: always join. */
        pthread_join(app->thread, NULL);
        app->started = false;
    }
    if (app->local)
        gs_vfs_destroy(app->local);
    app->local = NULL;
    gs_game_list_free(&app->list);
    for (i = 0; i < app->nicons; i++)
        free(app->icons[i].jpg);
    free(app->icons);
    app->icons = NULL;
    app->nicons = 0;
    free(app->sync.results);
    free(app->sync.jobs);
    app->sync.results = NULL;
    app->sync.jobs = NULL;
    memset(app->cfg.remote.password, 0, sizeof(app->cfg.remote.password));
    memset(app->new_cfg.remote.password, 0, sizeof(app->new_cfg.remote.password));
    memset(app->test_cfg.password, 0, sizeof(app->test_cfg.password));
    pthread_cond_destroy(&app->cond);
    pthread_mutex_destroy(&app->lock);
}

void gs_app_post(gs_app *app, unsigned cmd)
{
    pthread_mutex_lock(&app->lock);
    app->cmd |= cmd;
    pthread_cond_signal(&app->cond);
    pthread_mutex_unlock(&app->lock);
}

void gs_app_set_config(gs_app *app, const gs_config *cfg)
{
    pthread_mutex_lock(&app->lock);
    app->new_cfg = *cfg;
    make_label(cfg, app->remote_label, sizeof(app->remote_label));
    app->remote_state = cfg->configured ? GS_REMOTE_CONNECTING : GS_REMOTE_UNCONFIGURED;
    app->cmd |= GS_CMD_SET_CONFIG;
    pthread_cond_signal(&app->cond);
    pthread_mutex_unlock(&app->lock);
}

void gs_app_test(gs_app *app, const gs_remote_config *cfg, bool create_folder)
{
    pthread_mutex_lock(&app->lock);
    app->test_cfg = *cfg;
    memset(&app->test, 0, sizeof(app->test));
    app->cmd |= create_folder ? GS_CMD_CREATE_FOLDER : GS_CMD_TEST;
    pthread_cond_signal(&app->cond);
    pthread_mutex_unlock(&app->lock);
}

void gs_app_sync(gs_app *app, bool allow_unknown_space)
{
    pthread_mutex_lock(&app->lock);
    if (app->sync.phase == GS_SYNC_IDLE) {
        memset(&app->sync, 0, sizeof(app->sync));
        app->sync.phase = GS_SYNC_PREPARING;
        app->sync_allow_unknown = allow_unknown_space;
        app->cmd |= GS_CMD_SYNC;
        pthread_cond_signal(&app->cond);
    }
    pthread_mutex_unlock(&app->lock);
}

void gs_app_sync_ack(gs_app *app)
{
    pthread_mutex_lock(&app->lock);
    if (app->sync.phase == GS_SYNC_DONE) {
        free(app->sync.results);
        free(app->sync.jobs);
        memset(&app->sync, 0, sizeof(app->sync));
        app->sync.phase = GS_SYNC_IDLE;
    }
    pthread_mutex_unlock(&app->lock);
}

void gs_app_discard(gs_app *app, const char *name)
{
    pthread_mutex_lock(&app->lock);
    gs_strlcpy(app->discard_name, name, sizeof(app->discard_name));
    app->cmd |= GS_CMD_DISCARD;
    pthread_cond_signal(&app->cond);
    pthread_mutex_unlock(&app->lock);
}

/* ---- FTP server ---------------------------------------------------------- */

/* "/switch/nx2-relink/x.nro" and the like: a game or app folder. */
static bool ftp_game_path(const char *path)
{
    static const char *const dirs[] = {"/" GS_DIR_NRO, "/" GS_DIR_DATA, "/" GS_FLOW_ROOT, "/" GS_LOCAL_HOME};
    size_t i;

    for (i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
        size_t n = strlen(dirs[i]);

        if (!strncasecmp(path, dirs[i], n) && (path[n] == '\0' || path[n] == '/'))
            return true;
        /* "/switch" itself: renaming it moves the games too. */
        if (!strncasecmp(dirs[i], path, strlen(path)) && dirs[i][strlen(path)] == '/')
            return true;
    }
    return false;
}

static bool ftp_may_write(void *user, const char *path)
{
    gs_app *app = user;
    bool ok;

    if (!ftp_game_path(path))
        return true;
    pthread_mutex_lock(&app->lock);
    ok = app->sync.phase == GS_SYNC_IDLE || app->sync.phase == GS_SYNC_DONE;
    pthread_mutex_unlock(&app->lock);
    if (!ok)
        GS_LOGW("ftpd: refused a change of %s during a sync", path);
    return ok;
}

static void ftp_changed(void *user, const char *path)
{
    if (ftp_game_path(path))
        gs_app_post(user, GS_CMD_RESCAN_LOCAL);
}

int gs_app_ftp_start(gs_app *app)
{
    gs_ftpd_hooks h = {app, ftp_may_write, ftp_changed};
    gs_ftpd *s;
    int rc;

    if (app->ftpd)
        return GS_OK;
    rc = gs_ftpd_start(&s, app->local_root, GS_FTPD_DEFAULT_PORT, &h);
    if (rc == GS_OK)
        app->ftpd = s;
    return rc;
}

void gs_app_ftp_stop(gs_app *app)
{
    gs_ftpd_stop(app->ftpd);
    app->ftpd = NULL;
}

void gs_app_ftp_status(gs_app *app, gs_ftpd_status *st)
{
    gs_ftpd_get_status(app->ftpd, st);
}

/* ---- plans --------------------------------------------------------------- */

gs_plan gs_app_shown_plan(const gs_game *g)
{
    return g->plan != GS_PLAN_NONE ? g->plan : gs_game_current_plan(g);
}

bool gs_app_set_plan_locked(gs_app *app, gs_game *g, gs_plan plan)
{
    if (app->sync.phase != GS_SYNC_IDLE)
        return false;
    if (!gs_game_plan_allowed(g, plan, app->remote_state == GS_REMOTE_ONLINE))
        return false;
    /* Choosing what is already there means "no change", except on a
     * conflicting game, where it re-syncs (local wins). */
    if (plan == gs_game_current_plan(g) && !g->conflict)
        plan = GS_PLAN_NONE;
    if (g->plan != plan) {
        g->plan = plan;
        g->plan_seq = ++app->plan_seq;
        app->list_gen++;
    }
    return true;
}

size_t gs_app_cancel_all_locked(gs_app *app)
{
    size_t i, n = 0;

    if (app->sync.phase != GS_SYNC_IDLE)
        return 0;
    for (i = 0; i < app->list.count; i++)
        if (app->list.items[i].plan != GS_PLAN_NONE) {
            app->list.items[i].plan = GS_PLAN_NONE;
            n++;
        }
    if (n)
        app->list_gen++;
    return n;
}

size_t gs_app_pending_locked(const gs_app *app)
{
    size_t i, n = 0;

    for (i = 0; i < app->list.count; i++)
        n += app->list.items[i].plan != GS_PLAN_NONE;
    return n;
}
