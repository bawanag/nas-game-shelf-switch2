/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 *
 * Executes a plan set: per-file atomic copies with MD5, NRO written last,
 * verified deletes, remote lock, trash, journal and cancel (requirements 7).
 */
#ifndef GS_SYNC_H
#define GS_SYNC_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

#include "../model/game.h"
#include "../vfs/vfs.h"
#include "journal.h"
#include "plan.h"

typedef struct gs_progress {
    size_t game_index, game_count;      /* 0-based index of the current game */
    char game[GS_NAME_MAX];
    char file[GS_PATH_MAX];
    const char *phase;                  /* "copy", "verify", "delete", "cleanup" */
    uint64_t done_bytes, total_bytes;   /* whole run */
    uint64_t game_done, game_total;
    uint64_t bytes_per_s;
    uint64_t eta_s;
} gs_progress;

typedef enum gs_result_kind {
    GS_RESULT_PENDING = 0,
    GS_RESULT_OK,
    GS_RESULT_FAILED,
    GS_RESULT_CANCELED,   /* not started, or rolled back */
} gs_result_kind;

typedef struct gs_game_result {
    char name[GS_NAME_MAX];
    gs_result_kind kind;
    int err;
    char msg[200];
} gs_game_result;

typedef void (*gs_progress_cb)(void *user, const gs_progress *p);

typedef struct gs_sync_ctx {
    gs_vfs *fs[GS_SIDES];
    bool strict_verify;
    const char *device_id;
    atomic_int *cancel;           /* set non-zero to cancel after the current game */
    gs_progress_cb progress;
    void *user;
    /* internal */
    char stamp[20];
    gs_journal journal;
    gs_progress prog;
    uint64_t start_ms, last_report_ms;
    uint8_t *buf;
    size_t buf_size;
} gs_sync_ctx;

/* Runs all jobs. results must hold p->count entries (same order as jobs).
 * Returns GS_OK if every game succeeded, GS_ECANCELED, GS_EBUSY (remote
 * locked by another console) or the error that stopped the run. */
int gs_sync_run(gs_sync_ctx *ctx, gs_plan_set *p, gs_game_result *results);

/* Rolls back an interrupted run recorded in the journal. remote may be NULL
 * if it is offline; then GS_ENET is returned when it is needed and the
 * journal is kept. pending (optional) receives the unfinished plans. */
int gs_sync_recover(gs_vfs *local, gs_vfs *remote, gs_journal *pending);

/* Removes a damaged or residual copy of g on one side (requirements 12 #6):
 * remote files go to the trash, a local save folder is moved to the save
 * backup first. Only ctx->fs and ctx->progress are used. */
int gs_sync_discard_broken(gs_sync_ctx *ctx, gs_game *g, int side);

/* Remote lock (.gameshelf/lock). Locks older than 24 h are taken over. */
int gs_lock_acquire(gs_vfs *remote, const char *device_id, char *holder, size_t holder_size);
void gs_lock_release(gs_vfs *remote, const char *device_id);

#endif /* GS_SYNC_H */
