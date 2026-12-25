/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 */
#include "game.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "../core/log.h"
#include "../core/strutil.h"
#include "flow.h"

void gs_side_clear(gs_side *s)
{
    free(s->files);
    free(s->entries);
    gs_manifest_free(s->manifest);
    memset(s, 0, sizeof(*s));
}

void gs_game_list_free(gs_game_list *l)
{
    size_t i;

    for (i = 0; i < l->count; i++) {
        gs_side_clear(&l->items[i].side[0]);
        gs_side_clear(&l->items[i].side[1]);
    }
    free(l->items);
    memset(l, 0, sizeof(*l));
}

gs_game *gs_game_list_find(gs_game_list *l, const char *name)
{
    size_t i;

    for (i = 0; i < l->count; i++)
        if (!gs_strcasecmp(l->items[i].name, name))
            return &l->items[i];
    return NULL;
}

static gs_game *get_or_add(gs_game_list *l, const char *name)
{
    gs_game *g = gs_game_list_find(l, name);

    if (g)
        return g;
    if (l->count == l->cap) {
        size_t cap = l->cap ? l->cap * 2 : 32;
        gs_game *n = realloc(l->items, cap * sizeof(*n));

        if (!n)
            return NULL;
        l->items = n;
        l->cap = cap;
    }
    g = &l->items[l->count++];
    memset(g, 0, sizeof(*g));
    gs_strlcpy(g->name, name, sizeof(g->name));
    return g;
}

bool gs_game_is_flow(const gs_game *g)
{
    return gs_flow_is_name(g->name);
}

void gs_side_data_dir(const gs_game *g, const gs_side *s, char *out, size_t size)
{
    out[0] = '\0';
    if (s->dir[0])
        snprintf(out, size, "%s/%s", gs_game_is_flow(g) ? GS_FLOW_ROOT : GS_DIR_DATA, s->dir);
}

const char *gs_game_blocked_reason(const gs_game *g)
{
    if (g->side[GS_SIDE_LOCAL].blocked || g->side[GS_SIDE_REMOTE].blocked)
        return "a game of nx2-flow is out of its place (LayeredFS): open nx2-flow once to put it back";
    return NULL;
}

const char *gs_state_name(gs_state s)
{
    switch (s) {
    case GS_STATE_ABSENT: return "absent";
    case GS_STATE_COMPLETE: return "complete";
    case GS_STATE_DAMAGED: return "damaged";
    case GS_STATE_RESIDUAL: return "residual";
    }
    return "?";
}

/* ---- scanning ---------------------------------------------------------- */

struct dir_names {
    gs_dirent *items;
    size_t count, cap;
};

static int names_cb(void *user, const gs_dirent *e)
{
    struct dir_names *d = user;

    if (d->count == d->cap) {
        size_t cap = d->cap ? d->cap * 2 : 32;
        gs_dirent *n = realloc(d->items, cap * sizeof(*n));

        if (!n)
            return GS_ENOMEM;
        d->items = n;
        d->cap = cap;
    }
    d->items[d->count++] = *e;
    return 0;
}

static int list_dir(gs_vfs *fs, const char *path, struct dir_names *out)
{
    int rc;

    memset(out, 0, sizeof(*out));
    rc = gs_vfs_list(fs, path, names_cb, out);
    if (rc) {
        free(out->items);
        memset(out, 0, sizeof(*out));
    }
    return rc;
}

static int add_file(gs_side *s, const char *path, uint64_t size)
{
    if ((s->nfiles & 15) == 0) {
        gs_ufile *n = realloc(s->files, (s->nfiles + 16) * sizeof(*n));

        if (!n)
            return GS_ENOMEM;
        s->files = n;
    }
    if (gs_strlcpy(s->files[s->nfiles].path, path, sizeof(s->files[0].path)))
        return GS_EINVAL;
    s->files[s->nfiles++].size = size;
    s->bytes += size;
    return GS_OK;
}

/* Collects every file below dir (relative to the root), except the folder
 * named skip directly in it (NULL: none). */
static int walk_skip(gs_vfs *fs, const char *dir, gs_side *s, int depth, const char *skip);

static int walk(gs_vfs *fs, const char *dir, gs_side *s, int depth)
{
    return walk_skip(fs, dir, s, depth, NULL);
}

static int walk_skip(gs_vfs *fs, const char *dir, gs_side *s, int depth, const char *skip)
{
    struct dir_names d;
    size_t i;
    int rc;

    if (depth > 16)
        return GS_EINVAL;
    rc = list_dir(fs, dir, &d);
    if (rc)
        return rc;
    for (i = 0; rc == GS_OK && i < d.count; i++) {
        char child[GS_PATH_MAX];

        if (gs_path_join(child, sizeof(child), dir, d.items[i].name)) {
            rc = GS_EINVAL;
            break;
        }
        if (d.items[i].is_dir && skip && !gs_strcasecmp(d.items[i].name, skip))
            continue;
        if (d.items[i].is_dir)
            rc = walk(fs, child, s, depth + 1);
        else if (gs_has_suffix_ci(d.items[i].name, GS_TMP_EXT))
            s->ntmp++;
        else
            rc = add_file(s, child, d.items[i].size);
    }
    free(d.items);
    return rc;
}

/* The files in the save folders directly in an nx2-flow game folder. */
static int walk_saves(gs_vfs *fs, const char *dir, gs_side *s)
{
    struct dir_names d;
    size_t i;
    int rc;

    rc = list_dir(fs, dir, &d);
    if (rc)
        return rc;
    for (i = 0; rc == GS_OK && i < d.count; i++) {
        char child[GS_PATH_MAX];

        if (!d.items[i].is_dir || !gs_flow_is_save_dir(d.items[i].name))
            continue;
        rc = gs_path_join(child, sizeof(child), dir, d.items[i].name) ? GS_EINVAL : walk(fs, child, s, 1);
    }
    free(d.items);
    return rc;
}

/* romfs.bin, or romfs.bin.00 .. romfs.bin.NN without gaps, directly in the
 * data folder. Returns 1 if fine, 0 if missing, -1 if split parts have a gap. */
static int check_romfs(const gs_side *s, char *problem, size_t problem_size)
{
    char prefix[GS_PATH_MAX];
    bool single = false, seen[1000] = {false};
    int max = -1, i;
    size_t k, plen;

    snprintf(prefix, sizeof(prefix), "%s/%s/", GS_DIR_DATA, s->dir);
    plen = strlen(prefix);
    for (k = 0; k < s->nfiles; k++) {
        const char *p = s->files[k].path, *rest;

        if (strncasecmp(p, prefix, plen))
            continue;
        rest = p + plen;
        if (!gs_strcasecmp(rest, "romfs.bin")) {
            single = true;
        } else if (!strncasecmp(rest, "romfs.bin.", 10)) {
            const char *num = rest + 10;
            char *end;
            long n = strtol(num, &end, 10);

            if (*num && isdigit((unsigned char)*num) && !*end && n >= 0 && n < 1000) {
                seen[n] = true;
                if (n > max)
                    max = (int)n;
            }
        }
    }
    if (max >= 0) {
        for (i = 0; i <= max; i++) {
            if (!seen[i]) {
                snprintf(problem, problem_size, "romfs part %02d missing", i);
                return -1;
            }
        }
        return 1;
    }
    return single ? 1 : 0;
}

static void check_manifest(gs_side *s, bool missing_is_damage);

static void classify(gs_side *s)
{
    int romfs;

    s->problem[0] = '\0';
    if (!s->nro[0] && !s->dir[0]) {
        s->state = GS_STATE_ABSENT;
        return;
    }
    if (s->nro[0] && !s->dir[0]) {
        s->state = GS_STATE_DAMAGED;
        gs_strlcpy(s->problem, "data folder missing", sizeof(s->problem));
        return;
    }
    romfs = check_romfs(s, s->problem, sizeof(s->problem));
    if (!s->nro[0]) {
        if (romfs == 0) {
            s->state = GS_STATE_RESIDUAL;
            gs_strlcpy(s->problem, "game removed, save files kept", sizeof(s->problem));
        } else {
            s->state = GS_STATE_DAMAGED;
            gs_strlcpy(s->problem, "NRO missing", sizeof(s->problem));
        }
        return;
    }
    if (romfs <= 0) {
        s->state = GS_STATE_DAMAGED;
        if (romfs == 0)
            gs_strlcpy(s->problem, "romfs missing", sizeof(s->problem));
        return;
    }
    s->state = GS_STATE_COMPLETE;
    check_manifest(s, true);
}

/* Content files must match the manifest by size. An nx2-flow game may
 * change its files by itself (a NUP file is unpacked into a game folder
 * and deleted): there only files that are there are compared. */
static void check_manifest(gs_side *s, bool missing_is_damage)
{
    size_t k;

    if (!s->manifest)
        return;
    for (k = 0; k < s->manifest->count; k++) {
        const gs_mfile *mf = &s->manifest->files[k];
        size_t j;
        bool found = false;

        if (!gs_manifest_is_content(mf->path))
            continue;
        for (j = 0; j < s->nfiles; j++) {
            if (!gs_strcasecmp(s->files[j].path, mf->path)) {
                found = true;
                if (s->files[j].size != mf->size) {
                    s->state = GS_STATE_DAMAGED;
                    snprintf(s->problem, sizeof(s->problem), "%.100s: size differs from record",
                             gs_path_base(mf->path));
                    return;
                }
            }
        }
        if (!found && missing_is_damage) {
            s->state = GS_STATE_DAMAGED;
            snprintf(s->problem, sizeof(s->problem), "%.100s missing", gs_path_base(mf->path));
            return;
        }
    }
}

static void strip_nro_ext(char *dst, size_t size, const char *file)
{
    size_t n = strlen(file) - strlen(GS_NRO_EXT);

    if (n >= size)
        n = size - 1;
    memcpy(dst, file, n);
    dst[n] = '\0';
}

/* nx2-flow games: the game files of both sides, by path and size. */
static bool flow_content_differs(const gs_game *g)
{
    int a;

    for (a = 0; a < GS_SIDES; a++) {
        const gs_side *s = &g->side[a], *o = &g->side[!a];
        size_t i, j;

        for (i = 0; i < s->nfiles; i++) {
            bool same = false;

            if (!gs_manifest_is_content(s->files[i].path))
                continue;
            for (j = 0; j < o->nfiles && !same; j++)
                same = !gs_strcasecmp(o->files[j].path, s->files[i].path) && o->files[j].size == s->files[i].size;
            if (!same)
                return true;
        }
    }
    return false;
}

static void reset_bad_plans(gs_game_list *l)
{
    size_t i;

    for (i = 0; i < l->count; i++) {
        gs_game *g = &l->items[i];

        if (g->plan != GS_PLAN_NONE && !gs_game_plan_allowed(g, g->plan, true))
            g->plan = GS_PLAN_NONE;
        g->conflict = g->side[0].state == GS_STATE_COMPLETE && g->side[1].state == GS_STATE_COMPLETE &&
                      g->side[0].manifest && g->side[1].manifest &&
                      !gs_manifest_same_content(g->side[0].manifest, g->side[1].manifest);
        if (!g->conflict && gs_game_is_flow(g) && g->side[0].state == GS_STATE_COMPLETE &&
            g->side[1].state == GS_STATE_COMPLETE)
            g->conflict = flow_content_differs(g);
    }
}

static void remove_empty(gs_game_list *l)
{
    size_t i = 0;

    while (i < l->count) {
        gs_game *g = &l->items[i];

        if (g->side[0].state == GS_STATE_ABSENT && g->side[1].state == GS_STATE_ABSENT &&
            !g->side[0].ntmp && !g->side[1].ntmp) {
            gs_side_clear(&g->side[0]);
            gs_side_clear(&g->side[1]);
            l->items[i] = l->items[--l->count];
            continue;
        }
        i++;
    }
}

size_t gs_game_list_drop_side(gs_game_list *l, int side)
{
    size_t i, reset = 0;

    for (i = 0; i < l->count; i++) {
        gs_game *g = &l->items[i];

        gs_side_clear(&g->side[side]);
        /* Every plan other than "unchanged" touches the remote, except a
         * local-only plan for a game that is local only already. */
        if (side == GS_SIDE_REMOTE && g->plan != GS_PLAN_NONE) {
            g->plan = GS_PLAN_NONE;
            reset++;
        }
    }
    remove_empty(l);
    return reset;
}

/* ---- nx2-flow games --------------------------------------------------- */

struct mlist {
    gs_manifest **items;
    size_t count;
};

static void mlist_free(struct mlist *ml)
{
    size_t i;

    for (i = 0; i < ml->count; i++)
        gs_manifest_free(ml->items[i]);
    free(ml->items);
    memset(ml, 0, sizeof(*ml));
}

static bool fatal_remote(int rc)
{
    return rc == GS_ENET || rc == GS_EHOST || rc == GS_ENOSHARE || rc == GS_EAUTH;
}

/* Every manifest in <manifest_dir>/flow: they also tell the title id of a
 * file whose own bytes do not (a game card's dump). */
static int load_flow_manifests(gs_vfs *fs, const char *manifest_dir, struct mlist *out)
{
    struct dir_names d;
    char dir[GS_PATH_MAX];
    size_t i;
    int rc;

    memset(out, 0, sizeof(*out));
    if (gs_path_join(dir, sizeof(dir), manifest_dir, "flow"))
        return GS_EINVAL;
    rc = list_dir(fs, dir, &d);
    if (rc)
        return rc == GS_ENOENT || !fatal_remote(rc) ? GS_OK : rc;
    for (i = 0; rc == GS_OK && i < d.count; i++) {
        char p[GS_PATH_MAX];
        uint8_t *data;
        size_t size;
        gs_manifest *m, **grown;
        int r;

        if (d.items[i].is_dir || !gs_has_suffix_ci(d.items[i].name, ".json"))
            continue;
        gs_path_join(p, sizeof(p), dir, d.items[i].name);
        r = gs_vfs_read_all(fs, p, 4 * 1024 * 1024, &data, &size);
        if (r) {
            if (fatal_remote(r))
                rc = r;
            continue;
        }
        m = gs_manifest_from_json((const char *)data, size);
        free(data);
        if (!m || !gs_flow_is_name(m->name)) {
            GS_LOGW("scan: manifest %s unreadable", p);
            gs_manifest_free(m);
            continue;
        }
        grown = realloc(out->items, (out->count + 1) * sizeof(*grown));
        if (!grown) {
            gs_manifest_free(m);
            rc = GS_ENOMEM;
            break;
        }
        out->items = grown;
        out->items[out->count++] = m;
    }
    free(d.items);
    if (rc)
        mlist_free(out);
    return rc;
}

/* The game a file without a known title id was recorded with. */
static const char *name_from_manifests(const struct mlist *ml, const gs_flow_item *it)
{
    size_t i, k, n = strlen(it->path);

    for (i = 0; i < ml->count; i++) {
        const gs_manifest *m = ml->items[i];

        if (!m)
            continue;
        for (k = 0; k < m->count; k++) {
            const char *p = m->files[k].path;

            if (!gs_strcasecmp(p, it->path) || (it->is_dir && !strncasecmp(p, it->path, n) && p[n] == '/'))
                return m->name;
        }
    }
    return NULL;
}

static int add_entry(gs_side *s, const char *path)
{
    char (*n)[GS_PATH_MAX] = realloc(s->entries, (s->nentries + 1) * sizeof(*n));

    if (!n)
        return GS_ENOMEM;
    s->entries = n;
    gs_strlcpy(s->entries[s->nentries++], path, GS_PATH_MAX);
    return GS_OK;
}

static void classify_flow(gs_side *s, const char *problem)
{
    bool saves = false;
    size_t k;

    for (k = 0; k < s->nfiles; k++)
        saves |= gs_flow_path_is_save(s->files[k].path);
    s->problem[0] = '\0';
    if (!s->nentries) {
        /* A folder of settings and logs alone is not shown: nx2-flow makes
         * one for every game it saw, also for those of a USB drive. */
        if (!s->dir[0] || (!saves && !(s->manifest && s->manifest->deleted))) {
            s->state = GS_STATE_ABSENT;
            return;
        }
        s->state = GS_STATE_RESIDUAL;
        gs_strlcpy(s->problem, "game removed, save files kept", sizeof(s->problem));
        return;
    }
    if (problem[0]) {
        s->state = GS_STATE_DAMAGED;
        gs_strlcpy(s->problem, problem, sizeof(s->problem));
        return;
    }
    s->state = GS_STATE_COMPLETE;
    check_manifest(s, false);
}

static int scan_flow(gs_game_list *fresh, int side, gs_vfs *fs, const char *manifest_dir)
{
    gs_flow_items items;
    struct mlist ml;
    struct dir_names roots;
    char (*problems)[96] = NULL;
    bool blocked = false;
    size_t i, first = fresh->count;
    int rc;

    rc = gs_flow_find_items(fs, &items);
    if (rc)
        return rc;
    rc = load_flow_manifests(fs, manifest_dir, &ml);
    if (rc) {
        gs_flow_items_free(&items);
        return rc;
    }
    rc = list_dir(fs, GS_FLOW_ROOT, &roots);
    if (rc == GS_ENOENT)
        rc = GS_OK;
    if (side == GS_SIDE_LOCAL && rc == GS_OK && gs_vfs_exists(fs, GS_FLOW_LAYERED)) {
        blocked = true;
        GS_LOGW("scan: %s exists: nx2-flow games are not synced until nx2-flow puts it back", GS_FLOW_LAYERED);
    }
    if (side == GS_SIDE_LOCAL)
        fresh->flow_blocked = blocked;

    for (i = 0; rc == GS_OK && i < items.count; i++) {
        const gs_flow_item *it = &items.items[i];
        char name[GS_NAME_MAX];
        const char *known = it->tid ? NULL : name_from_manifests(&ml, it);
        gs_game *g;
        gs_side *s;

        if (known)
            gs_strlcpy(name, known, sizeof(name));
        else
            gs_flow_item_name(it, name, sizeof(name));
        g = get_or_add(fresh, name);
        if (!g) {
            rc = GS_ENOMEM;
            break;
        }
        s = &g->side[side];
        rc = add_entry(s, it->path);
        if (rc == GS_OK)
            rc = it->is_dir ? walk(fs, it->path, s, 0) : add_file(s, it->path, it->size);
        if (!s->label[0] || (it->label[0] && !gs_strcasecmp(s->label, it->stem)))
            gs_strlcpy(s->label, it->label, sizeof(s->label));
        /* A problem is kept in s->problem until the side is classified. */
        if (it->problem[0] && !s->problem[0])
            snprintf(s->problem, sizeof(s->problem), "%.60s: %.90s", gs_path_base(it->path), it->problem);
    }
    for (i = 0; rc == GS_OK && i < roots.count; i++) {
        char name[GS_NAME_MAX];
        gs_game *g;

        if (!roots.items[i].is_dir || !gs_flow_is_tid_dir(roots.items[i].name))
            continue;
        snprintf(name, sizeof(name), "%s%.32s", GS_FLOW_PREFIX, roots.items[i].name);
        gs_str_lower(name);
        g = get_or_add(fresh, name);
        if (!g) {
            rc = GS_ENOMEM;
            break;
        }
        gs_strlcpy(g->side[side].dir, roots.items[i].name, sizeof(g->side[side].dir));
    }
    free(roots.items);
    gs_flow_items_free(&items);

    if (rc == GS_OK && fresh->count > first) {
        problems = calloc(fresh->count - first, sizeof(*problems));
        if (!problems)
            rc = GS_ENOMEM;
    }
    for (i = first; rc == GS_OK && i < fresh->count; i++) {
        gs_game *g = &fresh->items[i];
        gs_side *s = &g->side[side];
        size_t k;

        gs_strlcpy(problems[i - first], s->problem, sizeof(problems[0]));
        if (s->dir[0]) {
            char p[GS_PATH_MAX];

            gs_side_data_dir(g, s, p, sizeof(p));
            /* Only the save folders: the rest of nx2-flow/<tid>/ (game.cfg,
             * logs, cache/, mods) stays where nx2-flow keeps it. */
            rc = walk_saves(fs, p, s);
        }
        for (k = 0; rc == GS_OK && k < ml.count; k++) {
            if (ml.items[k] && !gs_strcasecmp(ml.items[k]->name, g->name)) {
                s->manifest = ml.items[k];
                ml.items[k] = NULL;
            }
        }
    }
    for (i = first; rc == GS_OK && i < fresh->count; i++) {
        gs_game *g = &fresh->items[i];
        gs_side *s = &g->side[side];

        classify_flow(s, problems[i - first]);
        s->blocked = blocked;
        if (s->manifest && s->manifest->deleted && s->state != GS_STATE_RESIDUAL) {
            gs_manifest_free(s->manifest);
            s->manifest = NULL;
        }
    }
    free(problems);
    mlist_free(&ml);
    return rc;
}

int gs_scan_side_into(gs_game_list *out, int side, gs_vfs *fs, const char *manifest_dir)
{
    struct dir_names nros = {0}, dirs = {0};
    gs_game_list fresh = {0};
    size_t i;
    int rc;

    rc = list_dir(fs, GS_DIR_NRO, &nros);
    if (rc && rc != GS_ENOENT)
        return rc;
    rc = list_dir(fs, GS_DIR_DATA, &dirs);
    if (rc && rc != GS_ENOENT) {
        free(nros.items);
        return rc;
    }
    rc = GS_OK;

    for (i = 0; rc == GS_OK && i < nros.count; i++) {
        char name[GS_NAME_MAX];
        gs_game *g;

        if (nros.items[i].is_dir || !gs_has_suffix_ci(nros.items[i].name, GS_NRO_EXT))
            continue;
        strip_nro_ext(name, sizeof(name), nros.items[i].name);
        if (!name[0])
            continue;
        g = get_or_add(&fresh, name);
        if (!g) {
            rc = GS_ENOMEM;
            break;
        }
        gs_strlcpy(g->side[side].nro, nros.items[i].name, sizeof(g->side[side].nro));
    }
    for (i = 0; rc == GS_OK && i < dirs.count; i++) {
        gs_game *g;

        if (!dirs.items[i].is_dir || dirs.items[i].name[0] == '.')
            continue;
        g = get_or_add(&fresh, dirs.items[i].name);
        if (!g) {
            rc = GS_ENOMEM;
            break;
        }
        gs_strlcpy(g->side[side].dir, dirs.items[i].name, sizeof(g->side[side].dir));
    }
    free(nros.items);
    free(dirs.items);

    for (i = 0; rc == GS_OK && i < fresh.count; i++) {
        gs_side *s = &fresh.items[i].side[side];

        if (s->nro[0]) {
            char p[GS_PATH_MAX];
            gs_dirent st;

            gs_path_join(p, sizeof(p), GS_DIR_NRO, s->nro);
            rc = gs_vfs_stat(fs, p, &st);
            if (rc)
                break;
            rc = add_file(s, p, st.size);
        }
        if (rc == GS_OK && s->dir[0]) {
            char p[GS_PATH_MAX];

            gs_path_join(p, sizeof(p), GS_DIR_DATA, s->dir);
            rc = walk(fs, p, s, 0);
        }
        if (rc == GS_OK) {
            int mrc = gs_manifest_load(fs, manifest_dir, fresh.items[i].name, &s->manifest);

            if (fatal_remote(mrc))
                rc = mrc;
            else if (mrc && mrc != GS_ENOENT)
                GS_LOGW("scan: manifest of %s unreadable (%s)", fresh.items[i].name, gs_strerror(mrc));
        }
        classify(s);
        /* The game came back: the record of the deleted one is stale. */
        if (s->manifest && s->manifest->deleted && s->state != GS_STATE_RESIDUAL) {
            gs_manifest_free(s->manifest);
            s->manifest = NULL;
        }
    }
    /* nx2-flow's games, after nx2-relink's (their names never collide). */
    if (rc == GS_OK)
        rc = scan_flow(&fresh, side, fs, manifest_dir);
    if (rc) {
        gs_game_list_free(&fresh);
        return rc;
    }
    *out = fresh;
    return GS_OK;
}

int gs_game_list_merge_side(gs_game_list *l, int side, gs_game_list *fresh_list)
{
    gs_game_list fresh = *fresh_list;
    size_t i;
    int rc = GS_OK;

    memset(fresh_list, 0, sizeof(*fresh_list));
    /* Replace this side everywhere. */
    for (i = 0; i < l->count; i++)
        gs_side_clear(&l->items[i].side[side]);
    for (i = 0; i < fresh.count; i++) {
        gs_game *g = get_or_add(l, fresh.items[i].name);

        if (!g) {
            rc = GS_ENOMEM;
            gs_side_clear(&fresh.items[i].side[side]);
            continue;
        }
        g->side[side] = fresh.items[i].side[side];
        memset(&fresh.items[i].side[side], 0, sizeof(gs_side));
        if (side == GS_SIDE_LOCAL)
            gs_strlcpy(g->name, fresh.items[i].name, sizeof(g->name));
    }
    /* The games only the remote has are blocked as well. */
    if (side == GS_SIDE_LOCAL)
        l->flow_blocked = fresh.flow_blocked;
    for (i = 0; i < l->count; i++)
        if (gs_game_is_flow(&l->items[i]))
            l->items[i].side[GS_SIDE_LOCAL].blocked = l->flow_blocked;
    gs_game_list_free(&fresh);
    remove_empty(l);
    reset_bad_plans(l);
    return rc;
}

int gs_scan_side(gs_game_list *l, int side, gs_vfs *fs, const char *manifest_dir)
{
    gs_game_list fresh = {0};
    int rc = gs_scan_side_into(&fresh, side, fs, manifest_dir);

    /* A failed scan leaves l untouched. */
    if (rc)
        return rc;
    return gs_game_list_merge_side(l, side, &fresh);
}

static const char *sort_key(const gs_game *g)
{
    return g->title[0] ? g->title : g->name;
}

static int cmp_games(const void *a, const void *b)
{
    int c = gs_strcasecmp(sort_key(a), sort_key(b));

    return c ? c : gs_strcasecmp(((const gs_game *)a)->name, ((const gs_game *)b)->name);
}

void gs_game_list_sort(gs_game_list *l)
{
    if (l->count > 1)
        qsort(l->items, l->count, sizeof(l->items[0]), cmp_games);
}

/* ---- plans ------------------------------------------------------------- */

bool gs_game_is_deleted(const gs_game *g)
{
    bool flagged = false;
    int s;

    for (s = 0; s < GS_SIDES; s++) {
        const gs_side *d = &g->side[s];

        if (d->state != GS_STATE_ABSENT && d->state != GS_STATE_RESIDUAL)
            return false;
        flagged |= d->state == GS_STATE_RESIDUAL && d->manifest && d->manifest->deleted;
    }
    return flagged;
}

gs_plan gs_game_current_plan(const gs_game *g)
{
    bool lc = g->side[0].state == GS_STATE_COMPLETE, rc = g->side[1].state == GS_STATE_COMPLETE;

    /* A damaged leftover on the other side is not a clean state yet:
     * choosing "local only"/"remote only" then still has work to do (trash
     * the remote leftover, or upload the local saves and remove the local
     * game files). Saves kept locally after "remote only" are clean. */
    if (lc && rc)
        return GS_PLAN_BOTH;
    if (gs_game_is_deleted(g))
        return GS_PLAN_DELETE;
    if (lc)
        return g->side[1].state == GS_STATE_ABSENT ? GS_PLAN_LOCAL : GS_PLAN_NONE;
    if (rc)
        return g->side[0].state == GS_STATE_ABSENT || g->side[0].state == GS_STATE_RESIDUAL ? GS_PLAN_REMOTE
                                                                                           : GS_PLAN_NONE;
    return GS_PLAN_NONE;
}

bool gs_game_plan_allowed(const gs_game *g, gs_plan p, bool remote_online)
{
    bool lc = g->side[0].state == GS_STATE_COMPLETE, rc = g->side[1].state == GS_STATE_COMPLETE;
    bool rpresent = g->side[1].state != GS_STATE_ABSENT;

    if (p == GS_PLAN_NONE)
        return true;
    if (gs_game_blocked_reason(g))
        return false;
    if (p == GS_PLAN_DELETE)
        /* Anything with game files left on either side. */
        return remote_online && !gs_game_is_deleted(g) &&
               ((g->side[0].state != GS_STATE_ABSENT && g->side[0].state != GS_STATE_RESIDUAL) ||
                (g->side[1].state != GS_STATE_ABSENT && g->side[1].state != GS_STATE_RESIDUAL));
    if (!lc && !rc)
        return false; /* nothing complete to copy from */
    switch (p) {
    case GS_PLAN_BOTH:
    case GS_PLAN_REMOTE:
        return remote_online;
    case GS_PLAN_LOCAL:
        /* Needs the remote to download or to move its copy to the trash. */
        return (lc && !rpresent) || remote_online;
    default:
        return false;
    }
}

/* ---- what the game loader starts ----------------------------------------- */

static bool side_has_file(const gs_side *s, const char *path)
{
    size_t k;

    for (k = 0; k < s->nfiles; k++)
        if (!gs_strcasecmp(s->files[k].path, path))
            return true;
    return false;
}

static bool side_has_under(const gs_side *s, const char *dir, const char *sub)
{
    char pre[GS_PATH_MAX];
    size_t k, n;

    if (gs_path_join(pre, sizeof(pre), dir, sub))
        return false;
    n = strlen(pre);
    for (k = 0; k < s->nfiles; k++)
        if (!strncasecmp(s->files[k].path, pre, n) && (!s->files[k].path[n] || s->files[k].path[n] == '/'))
            return true;
    return false;
}

/* Ranks: 1 NUP, 2 game folder, 3 NSP, 4 XCI; 0 nothing to start. */
static int target_rank(int type)
{
    return type == GS_FLOW_FILE_NUP ? 1 : type == GS_FLOW_FILE_NSP ? 3 : type == GS_FLOW_FILE_XCI ? 4 : 0;
}

int gs_flow_launch_target(const gs_side *s, char *out, size_t size)
{
    int best = 0;
    unsigned best_index = 0;
    size_t i, k;

    out[0] = '\0';
    for (i = 0; i < s->nentries; i++) {
        const char *e = s->entries[i];
        char cand[GS_PATH_MAX] = "";
        unsigned index = 0;
        int rank = 0;

        if (side_has_file(s, e)) {
            gs_flow_part pt;

            if (gs_flow_part_name(gs_path_base(e), &pt) && pt.kind != GS_FLOW_PART_BARE) {
                rank = target_rank(pt.type);
                index = pt.index;
            } else {
                rank = target_rank(gs_flow_file_type(gs_path_base(e)));
            }
            gs_strlcpy(cand, e, sizeof(cand));
        } else if (side_has_under(s, e, "exefs")) {
            rank = 2;
            gs_strlcpy(cand, e, sizeof(cand));
        } else {
            /* A folder of nameless parts: one NUP, from its first part. */
            size_t n = strlen(e);

            for (k = 0; k < s->nfiles; k++) {
                const char *f = s->files[k].path;
                gs_flow_part pt;

                if (strncasecmp(f, e, n) || f[n] != '/' || strchr(f + n + 1, '/') ||
                    !gs_flow_part_name(f + n + 1, &pt) || pt.kind != GS_FLOW_PART_BARE)
                    continue;
                if (!cand[0] || pt.index < index) {
                    gs_strlcpy(cand, f, sizeof(cand));
                    index = pt.index;
                    rank = 1;
                }
            }
        }
        if (!rank || !cand[0])
            continue;
        if (!best || rank < best || (rank == best && index < best_index)) {
            if (gs_strlcpy(out, cand, size)) {
                out[0] = '\0';
                continue;
            }
            best = rank;
            best_index = index;
        }
    }
    return best ? GS_OK : GS_ENOENT;
}
