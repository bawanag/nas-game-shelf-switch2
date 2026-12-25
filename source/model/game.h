/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 *
 * The merged game list: what each side (local SD card, remote) holds for
 * every game name, and the plan the user picked.
 */
#ifndef GS_GAME_H
#define GS_GAME_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "../vfs/vfs.h"
#include "compat.h"
#include "manifest.h"

enum { GS_SIDE_LOCAL = 0, GS_SIDE_REMOTE = 1, GS_SIDES = 2 };

typedef enum gs_state {
    GS_STATE_ABSENT = 0,
    GS_STATE_COMPLETE,
    GS_STATE_DAMAGED,
    GS_STATE_RESIDUAL,   /* no NRO and no romfs: only saves/logs, e.g. kept after "remote only" */
} gs_state;

/* The storage plan (requirements 3.3). NONE = keep as it is. */
typedef enum gs_plan {
    GS_PLAN_NONE = 0,
    GS_PLAN_BOTH,
    GS_PLAN_LOCAL,
    GS_PLAN_REMOTE,
    GS_PLAN_DELETE,          /* game files removed on both sides, saves kept */
} gs_plan;

typedef struct gs_ufile {
    char path[GS_PATH_MAX]; /* relative to the side's root */
    uint64_t size;
} gs_ufile;

typedef struct gs_side {
    gs_state state;
    char nro[GS_NAME_MAX];   /* actual file name in switch/nx2-relink, "" if none */
    char dir[GS_NAME_MAX];   /* actual folder name in nx2-relink (nx2-flow: the title id folder in
                              * nx2-flow), "" if none */
    /* nx2-flow games: the files and folders of nx2-flow/games that are the
     * game (relative to the root), its title or file name, and whether a
     * game of nx2-flow is out of its place (LayeredFS) on this side. */
    char (*entries)[GS_PATH_MAX];
    size_t nentries;
    char label[GS_NAME_MAX];
    bool blocked;
    gs_ufile *files;         /* every file of the game, NRO included */
    size_t nfiles;
    size_t ntmp;             /* leftover .gshelf.tmp files */
    uint64_t bytes;
    gs_manifest *manifest;   /* NULL if this copy has none */
    char problem[160];       /* why it is damaged / residual */
} gs_side;

typedef struct gs_game {
    char name[GS_NAME_MAX];  /* as on disk; local spelling wins */
    gs_side side[GS_SIDES];
    gs_plan plan;            /* pending change, GS_PLAN_NONE if unchanged */
    uint64_t plan_seq;       /* order in which plans were changed */
    bool conflict;           /* both complete but content differs */
    bool repair_offered;     /* "Both" was set once for a damaged remote copy */
    /* Filled from the NRO by the caller; empty until then. */
    char title[0x201];
    char version[0x11];
    bool info_loaded;
    /* What the game needs of the host game (filled with the title). */
    gs_need need;
} gs_game;

typedef struct gs_game_list {
    gs_game *items;
    size_t count, cap;
    bool flow_blocked; /* nx2-flow/.layered on the console: no nx2-flow game is synced */
} gs_game_list;

void gs_game_list_free(gs_game_list *l);
gs_game *gs_game_list_find(gs_game_list *l, const char *name);

/* Rescans one side and merges it into the list. The previous data for that
 * side is dropped first, games present on neither side are removed, and
 * plans that no longer make sense are reset. manifest_dir is where this
 * side keeps manifests (relative to its root). */
int gs_scan_side(gs_game_list *l, int side, gs_vfs *fs, const char *manifest_dir);

/* The two halves of gs_scan_side, so the slow I/O can run without holding
 * the lock that protects the shared list: scan one side into an empty list
 * (*out is only written on success), then merge it into l (fresh is
 * consumed and left empty). */
int gs_scan_side_into(gs_game_list *out, int side, gs_vfs *fs, const char *manifest_dir);
int gs_game_list_merge_side(gs_game_list *l, int side, gs_game_list *fresh);

/* Forgets everything about a side, e.g. when the remote became unavailable:
 * remote-only games disappear and plans involving the remote are reset.
 * Returns the number of plans that were reset. */
size_t gs_game_list_drop_side(gs_game_list *l, int side);

/* Sorts by display name (title if known, else name), case-insensitively. */
void gs_game_list_sort(gs_game_list *l);

/* The plan describing the current state (BOTH/LOCAL/REMOTE or NONE if the
 * game has no complete copy). */
gs_plan gs_game_current_plan(const gs_game *g);
/* Deleted on both sides: only saves are left and a manifest says so. Such
 * games are not shown in the grid, only in the deleted saves list. */
bool gs_game_is_deleted(const gs_game *g);
/* Whether plan p can be chosen for g with the remote online or not. */
bool gs_game_plan_allowed(const gs_game *g, gs_plan p, bool remote_online);

void gs_side_clear(gs_side *s);
/* An nx2-flow game (its name is "flow/..."). */
bool gs_game_is_flow(const gs_game *g);
/* The folder with the game's data on a side, relative to the root:
 * "nx2-relink/<dir>" or "nx2-flow/<tid>"; "" if it has none. */
void gs_side_data_dir(const gs_game *g, const gs_side *s, char *out, size_t size);
/* Why no plan can be chosen for g now, NULL if it can. */
const char *gs_game_blocked_reason(const gs_game *g);
/* What nx2-flow's game loader is given for this side's copy, relative to
 * the root: a NUP file (the first part when split), an unpacked game folder,
 * else an NSP or XCI file (first part). GS_ENOENT if there is none. */
int gs_flow_launch_target(const gs_side *s, char *out, size_t size);
const char *gs_state_name(gs_state s);

#endif /* GS_GAME_H */
