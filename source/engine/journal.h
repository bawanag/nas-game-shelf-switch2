/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 *
 * Crash-safe record of the game being synced, so an interrupted run can be
 * rolled back on the next start (requirements 7.6). Stored on the SD card at
 * config/nasgameshelf/journal.json and rewritten atomically at every step.
 */
#ifndef GS_JOURNAL_H
#define GS_JOURNAL_H

#include <stdbool.h>
#include <stddef.h>

#include "../model/game.h"
#include "../vfs/vfs.h"

#define GS_JOURNAL_PATH GS_LOCAL_HOME "/journal.json"

typedef enum gs_jphase {
    GS_JPHASE_COPY = 0,     /* writing the destination copy */
    GS_JPHASE_DELETE,       /* removing the source copy after a verified copy */
    GS_JPHASE_DELETE_GAME,  /* removing the game files on both sides, saves kept */
} gs_jphase;

typedef struct gs_jpending {
    char name[GS_NAME_MAX];
    gs_plan plan;
} gs_jpending;

typedef struct gs_journal {
    bool active;
    char stamp[20];             /* trash folder of this run */
    char game[GS_NAME_MAX];     /* game in progress, "" between games */
    int dst_side;               /* side being written */
    int del_side;               /* side being deleted in GS_JPHASE_DELETE, -1 if none */
    gs_jphase phase;
    char (*created)[GS_PATH_MAX]; /* files this run created on dst_side */
    size_t ncreated;
    gs_jpending *pending;       /* games not finished yet, with their plans */
    size_t npending;
} gs_journal;

int gs_journal_load(gs_vfs *local, gs_journal *j);  /* GS_ENOENT if none */
int gs_journal_save(gs_vfs *local, const gs_journal *j);
int gs_journal_delete(gs_vfs *local);
int gs_journal_add_created(gs_journal *j, const char *path);
void gs_journal_remove_pending(gs_journal *j, const char *name);
void gs_journal_free(gs_journal *j);

#endif /* GS_JOURNAL_H */
