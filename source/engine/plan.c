/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 */
#include "plan.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "../core/strutil.h"

void gs_plan_dst_path(char *out, size_t size, const gs_side *src, const gs_side *dst,
                      const char *name, const char *src_path)
{
    /* Paths look like "switch/nx2-relink/<nro>" or "nx2-relink/<dir>/...".
     * Keep the destination's existing spelling, else the source's. */
    size_t nlen = strlen(GS_DIR_NRO) + 1, dlen = strlen(GS_DIR_DATA) + 1;

    (void)name;
    if (!strncasecmp(src_path, GS_DIR_NRO "/", nlen) && dst->nro[0]) {
        snprintf(out, size, "%s/%s", GS_DIR_NRO, dst->nro);
        return;
    }
    if (!strncasecmp(src_path, GS_DIR_DATA "/", dlen) && dst->dir[0] && src->dir[0]) {
        const char *rest = src_path + dlen + strlen(src->dir);

        snprintf(out, size, "%s/%s%s", GS_DIR_DATA, dst->dir, rest);
        return;
    }
    gs_strlcpy(out, src_path, size);
}

static const gs_ufile *find_file(const gs_side *s, const char *path)
{
    size_t i;

    for (i = 0; i < s->nfiles; i++)
        if (!gs_strcasecmp(s->files[i].path, path))
            return &s->files[i];
    return NULL;
}

bool gs_plan_needs_copy(const gs_side *src, const gs_side *dst, const gs_ufile *f,
                        const char *dst_path)
{
    const gs_ufile *d = find_file(dst, dst_path);
    const gs_mfile *ms, *md;

    /* Saves and logs change on every run, so their recorded MD5 is stale:
     * always copy them (they are small). */
    if (!gs_manifest_is_content(f->path))
        return true;
    if (!d || d->size != f->size || !src->manifest || !dst->manifest)
        return true;
    ms = gs_manifest_find(src->manifest, f->path);
    md = gs_manifest_find(dst->manifest, dst_path);
    return !ms || !md || !ms->md5[0] || gs_strcasecmp(ms->md5, md->md5) != 0;
}

/* Bytes of the side's save files (kept locally by "remote only"). */
static uint64_t saves_bytes(const gs_side *s)
{
    uint64_t n = 0;
    size_t i;

    for (i = 0; i < s->nfiles; i++) {
        char lower[GS_PATH_MAX];

        gs_strlcpy(lower, s->files[i].path, sizeof(lower));
        gs_str_lower(lower);
        if (strstr(lower, "/save/"))
            n += s->files[i].size;
    }
    return n;
}

static void fill_job(gs_job *j)
{
    gs_game *g = j->game;
    bool lc = g->side[0].state == GS_STATE_COMPLETE, rc = g->side[1].state == GS_STATE_COMPLETE;
    bool rp = g->side[1].state != GS_STATE_ABSENT, lp = g->side[0].state != GS_STATE_ABSENT;

    j->copy_from = -1;
    j->delete_side = -1;
    switch (j->plan) {
    case GS_PLAN_BOTH:
        /* Local wins a conflict; unchanged files are skipped anyway. */
        if (lc)
            j->copy_from = GS_SIDE_LOCAL;
        else if (rc)
            j->copy_from = GS_SIDE_REMOTE;
        break;
    case GS_PLAN_LOCAL:
        if (!lc && rc)
            j->copy_from = GS_SIDE_REMOTE;
        if (rp)
            j->delete_side = GS_SIDE_REMOTE;
        break;
    case GS_PLAN_REMOTE:
        /* A complete remote copy stays as it is: only the saves go up
         * (sync.c upload_saves), then the local game files are removed. */
        if (lc && !rc)
            j->copy_from = GS_SIDE_LOCAL;
        if (lp)
            j->delete_side = GS_SIDE_LOCAL;
        break;
    default:
        break;
    }
    if (j->copy_from >= 0) {
        const gs_side *s = &g->side[j->copy_from], *d = &g->side[!j->copy_from];
        size_t i;

        for (i = 0; i < s->nfiles; i++) {
            char dp[GS_PATH_MAX];

            gs_plan_dst_path(dp, sizeof(dp), s, d, g->name, s->files[i].path);
            if (gs_plan_needs_copy(s, d, &s->files[i], dp))
                j->transfer_bytes += s->files[i].size;
        }
        /* Replaced files are only removed after the new one is in place,
         * so the full amount is needed at the peak. */
        j->write_bytes[!j->copy_from] = j->transfer_bytes;
    }
    /* Remote only without a copy (the remote is complete already, or the
     * local game files are damaged): the local saves are uploaded first
     * (sync.c upload_saves). */
    if (j->plan == GS_PLAN_REMOTE && j->copy_from < 0 && j->delete_side == GS_SIDE_LOCAL) {
        j->transfer_bytes = saves_bytes(&g->side[GS_SIDE_LOCAL]);
        j->write_bytes[GS_SIDE_REMOTE] = j->transfer_bytes;
    }
    /* Delete on both sides: local saves go up first (sync.c delete_game),
     * every other local file is freed. */
    if (j->plan == GS_PLAN_DELETE) {
        const gs_side *s = &g->side[GS_SIDE_LOCAL];
        uint64_t saves = saves_bytes(s);

        if (rp && lp)
            j->transfer_bytes = saves;
        j->write_bytes[GS_SIDE_REMOTE] = j->transfer_bytes;
        j->free_bytes[GS_SIDE_LOCAL] = s->bytes > saves ? s->bytes - saves : 0;
        j->order_class = 0;
        return;
    }
    /* Only local deletes release space; remote copies go to the trash.
     * "Remote only" keeps the local saves, so they are not freed. */
    if (j->delete_side == GS_SIDE_LOCAL) {
        const gs_side *s = &g->side[GS_SIDE_LOCAL];
        uint64_t saves = saves_bytes(s);

        j->free_bytes[GS_SIDE_LOCAL] = s->bytes > saves ? s->bytes - saves : 0;
    }

    /* Local deletes first, then downloads, then uploads. */
    if (j->delete_side == GS_SIDE_LOCAL)
        j->order_class = j->copy_from == GS_SIDE_LOCAL ? 1 : 0;
    else if (j->copy_from == GS_SIDE_REMOTE)
        j->order_class = 2;
    else
        j->order_class = 3;
}

static int cmp_jobs(const void *a, const void *b)
{
    const gs_job *x = a, *y = b;

    if (x->order_class != y->order_class)
        return x->order_class - y->order_class;
    return x->seq < y->seq ? -1 : x->seq > y->seq;
}

int gs_plan_build(gs_game_list *l, gs_plan_set *out)
{
    size_t i;

    memset(out, 0, sizeof(*out));
    for (i = 0; i < l->count; i++) {
        gs_game *g = &l->items[i];
        gs_job *j;

        if (g->plan == GS_PLAN_NONE || (g->plan == gs_game_current_plan(g) && !g->conflict))
            continue;
        j = realloc(out->jobs, (out->count + 1) * sizeof(*j));
        if (!j) {
            gs_plan_free(out);
            return GS_ENOMEM;
        }
        out->jobs = j;
        j = &out->jobs[out->count++];
        memset(j, 0, sizeof(*j));
        j->game = g;
        j->plan = g->plan;
        j->seq = g->plan_seq;
        fill_job(j);
        out->transfer_bytes += j->transfer_bytes;
    }
    if (out->count > 1)
        qsort(out->jobs, out->count, sizeof(*out->jobs), cmp_jobs);
    return GS_OK;
}

void gs_plan_free(gs_plan_set *p)
{
    free(p->jobs);
    memset(p, 0, sizeof(*p));
}

void gs_plan_check_space(const gs_plan_set *p, const uint64_t free_bytes[GS_SIDES],
                         uint64_t reserve, gs_space_report *r)
{
    int64_t used[GS_SIDES] = {0, 0};
    size_t i;
    int s;

    memset(r, 0, sizeof(*r));
    r->ok = true;
    for (i = 0; i < p->count; i++) {
        for (s = 0; s < GS_SIDES; s++) {
            /* Writes land before the job's deletes. */
            r->need[s] += p->jobs[i].write_bytes[s];
            r->freed[s] += p->jobs[i].free_bytes[s];
            used[s] += (int64_t)p->jobs[i].write_bytes[s];
            if (used[s] > 0 && (uint64_t)used[s] > r->peak[s])
                r->peak[s] = (uint64_t)used[s];
            used[s] -= (int64_t)p->jobs[i].free_bytes[s];
        }
    }
    for (s = 0; s < GS_SIDES; s++) {
        r->free[s] = free_bytes[s];
        if (free_bytes[s] == UINT64_MAX) {
            r->unknown[s] = true;
            continue;
        }
        if (r->peak[s] + reserve > free_bytes[s]) {
            r->short_by[s] = r->peak[s] + reserve - free_bytes[s];
            if (r->peak[s] > 0)
                r->ok = false;
            else
                r->short_by[s] = 0;
        }
    }
}
