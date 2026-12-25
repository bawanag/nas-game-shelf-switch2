/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 *
 * nx2-flow games (docs/layout.md of nx2-flow 0.8): the game files in
 * nx2-flow/games/ (NUP, NSP and XCI files, whole or in parts, and unpacked
 * game folders) and one folder per game named by its title id,
 * nx2-flow/<title id>/, with the saves, mods and settings. Only nx2-flow/games
 * and the save folders are synced.
 *
 * A flow game is known by its title id: its name in the game list is
 * "flow/<16 hex digits>" ("flow/~<file name>" while the id is not known),
 * which never collides with an nx2-relink game (no "/" in a file name).
 */
#ifndef GS_FLOW_H
#define GS_FLOW_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "../vfs/vfs.h"

#define GS_FLOW_ROOT    "nx2-flow"
#define GS_FLOW_GAMES   "nx2-flow/games"
#define GS_FLOW_LAYERED "nx2-flow/.layered"
#define GS_FLOW_LIBRARY "nx2-flow/cache/library.txt"
#define GS_FLOW_CACHE   "nx2-flow/cache"
#define GS_FLOW_PREFIX  "flow/"

/* Game names and paths. */
bool gs_flow_is_name(const char *game_name);
bool gs_flow_is_path(const char *path);
/* 16 hex digits: a game's folder in nx2-flow/. */
bool gs_flow_is_tid_dir(const char *name);
/* save, saves, lfs-save, lfs-saves: the folders of a game's saved data. */
bool gs_flow_is_save_dir(const char *name);
/* "nx2-flow/<tid>/<save folder>/..." */
bool gs_flow_path_is_save(const char *path);
/* Game files: nx2-flow/games/... */
bool gs_flow_path_is_content(const char *path);
/* The game folder ("nx2-flow/<tid>") a path in it belongs to, "" if none. */
void gs_flow_data_dir_of(char *out, size_t size, const char *path);

/* Save files of either kind of game: nx2-relink's "<dir>/save/...", or the
 * save folders of an nx2-flow game. */
bool gs_path_is_save(const char *path);

void gs_flow_tid_hex(uint64_t tid, char out[17]);
uint64_t gs_flow_parse_hex(const char *s);

/* ---- what the files say --------------------------------------------------- */

/* "Game [0100ABCD12340000][v0].nsp" -> 0x0100ABCD12340000, 0 if none. */
uint64_t gs_flow_id_in_name(const char *name);
/* A file name without its ending and the tags in brackets. */
void gs_flow_plain_name(char *out, size_t size, const char *name);
/* ACI0 program id of a main.npdm, 0 if it is not one. */
uint64_t gs_flow_npdm_id(const uint8_t *npdm, size_t size);
/* info.txt: title_id and title (key=value lines). */
void gs_flow_parse_info(const char *text, size_t size, uint64_t *tid, char *title, size_t title_size);
/* An NSP's title id from its ticket's name ("<rights id>.tik"), 0 if none.
 * head: the file's first bytes. */
uint64_t gs_flow_nsp_id(const uint8_t *head, size_t size);
/* Update and added content files go with their game. */
uint64_t gs_flow_base_id(uint64_t tid);

/* What a NUP container says: its title id (nx2-flow's rules), title and the
 * icon (JPEG, malloc'd) when icon is not NULL. parts are the files of the
 * container in order. */
typedef struct gs_flow_part_file {
    char path[GS_PATH_MAX];
    uint64_t size;
} gs_flow_part_file;
int gs_flow_nup_read(gs_vfs *fs, const gs_flow_part_file *parts, size_t nparts, uint64_t *tid, char *title,
                     size_t title_size, uint8_t **icon, size_t *icon_size);

/* ---- names of parts ------------------------------------------------------- */

enum {
    GS_FLOW_PART_NONE = 0,
    GS_FLOW_PART_NUMBER,   /* Game.nup.001 */
    GS_FLOW_PART_WORD,     /* Game.nup.part1 */
    GS_FLOW_PART_LETTERS,  /* Game.nup.aa */
    GS_FLOW_PART_NUX,      /* Game.nu0 */
    GS_FLOW_PART_MID,      /* Game.001.nup */
    GS_FLOW_PART_MIDWORD,  /* Game.part1.nup */
    GS_FLOW_PART_BARE,     /* 00, 01 in a folder of their own */
};

enum { GS_FLOW_FILE_NONE = 0, GS_FLOW_FILE_NUP, GS_FLOW_FILE_NSP, GS_FLOW_FILE_XCI };

typedef struct gs_flow_part {
    int kind;
    unsigned index;
    int type;               /* GS_FLOW_FILE_*, of the whole file */
    char stem[GS_NAME_MAX]; /* what the parts of one file have in common */
} gs_flow_part;

/* The kind of file a name ends in (".nup", ".nsp", ".xci"). */
int gs_flow_file_type(const char *name);
/* Reads a name as a part's: 1 and what it is a part of, 0 if it has no
 * such look (nx2-flow's nupparts.h, also for NSP and XCI files). */
int gs_flow_part_name(const char *name, gs_flow_part *out);

/* ---- the games on one side ------------------------------------------------ */

/* One file or folder of nx2-flow/games that belongs to a game. */
typedef struct gs_flow_item {
    char path[GS_PATH_MAX];  /* relative to the root */
    bool is_dir;             /* an unpacked game folder or a folder of parts */
    uint64_t size;           /* files: the size */
    uint64_t tid;            /* 0 if not known */
    char label[GS_NAME_MAX]; /* title, else the file's plain name */
    char stem[GS_NAME_MAX];  /* the file's plain name, lower case: the key without a title id */
    char problem[96];        /* why the game is damaged, "" if fine */
} gs_flow_item;

typedef struct gs_flow_items {
    gs_flow_item *items;
    size_t count, cap;
} gs_flow_items;

/* Lists the game files of nx2-flow/games/ and reads their title ids. A
 * missing folder is no error. */
int gs_flow_find_items(gs_vfs *fs, gs_flow_items *out);
void gs_flow_items_free(gs_flow_items *l);

/* The game list name of an item: "flow/<tid>" or "flow/~<stem>". */
void gs_flow_item_name(const gs_flow_item *it, char *out, size_t size);

#endif /* GS_FLOW_H */
