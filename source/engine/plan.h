/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 *
 * Turns the plans the user picked into ordered jobs (requirements 7.1) and
 * checks the free space they need (7.2).
 */
#ifndef GS_PLAN_H
#define GS_PLAN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "../model/game.h"

#define GS_RESERVE_BYTES (2 * GS_GIB)

typedef struct gs_job {
    gs_game *game;
    gs_plan plan;
    int copy_from;              /* source side of a copy, -1 if no copy */
    int delete_side;            /* side whose copy is removed afterwards, -1 if none */
    /* Execution stage: 0 local deletes, 1 upload then local delete,
     * 2 downloads, 3 uploads and remote-only changes. Every local delete
     * runs before any download so the freed space can be reused. */
    int order_class;
    uint64_t seq;
    uint64_t transfer_bytes;    /* bytes to copy */
    uint64_t write_bytes[GS_SIDES];
    uint64_t free_bytes[GS_SIDES]; /* space released after the job */
} gs_job;

typedef struct gs_plan_set {
    gs_job *jobs;
    size_t count;
    uint64_t transfer_bytes;
} gs_plan_set;

/* Builds jobs for every game with a pending plan, in execution order. */
int gs_plan_build(gs_game_list *l, gs_plan_set *out);
void gs_plan_free(gs_plan_set *p);

/* Whether file f of the source copy must be transferred to dst. */
bool gs_plan_needs_copy(const gs_side *src, const gs_side *dst, const gs_ufile *f,
                        const char *dst_path);
/* Maps a source path to the destination side's spelling of the game. */
void gs_plan_dst_path(char *out, size_t size, const gs_side *src, const gs_side *dst,
                      const char *name, const char *src_path);

typedef struct gs_space_report {
    bool ok;
    bool unknown[GS_SIDES];     /* free space could not be read */
    uint64_t free[GS_SIDES];
    uint64_t peak[GS_SIDES];    /* largest amount in use above the start */
    uint64_t need[GS_SIDES];    /* total written (downloads / uploads) */
    uint64_t freed[GS_SIDES];   /* total released by deletes */
    uint64_t short_by[GS_SIDES];
} gs_space_report;

/* free_bytes[s] is the current free space or UINT64_MAX if unknown. */
void gs_plan_check_space(const gs_plan_set *p, const uint64_t free_bytes[GS_SIDES],
                         uint64_t reserve, gs_space_report *r);

#endif /* GS_PLAN_H */
