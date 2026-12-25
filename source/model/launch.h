/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 *
 * Starting a game from the shelf. kaiHEN's homebrew loader (ounce-hbloader)
 * loads, after an NRO returns, the one the NRO named with envSetNextLoad;
 * hbmenu starts its programs the same way. The shelf names the game's NRO
 * and exits normally, so everything is released before the game loads.
 */
#ifndef GS_LAUNCH_H
#define GS_LAUNCH_H

#include <stdbool.h>
#include <stddef.h>

#include "game.h"

/* The loader's buffers for the next program's path and arguments (cycle.h). */
#define GS_LAUNCH_PATH_MAX 512
#define GS_LAUNCH_ARGV_MAX 2048

/* nx2-flow's game loader, and the shelf itself when its path is unknown. */
#define GS_LAUNCH_FLOW_LOADER "switch/nx2-flow/nx2-game.nro"
#define GS_LAUNCH_SELF_DEFAULT "sdmc:/switch/nasgameshelf.nro"

/* What the loader starts next: the program and its argv line. */
typedef struct gs_launch_cmd {
    char path[GS_LAUNCH_PATH_MAX];
    char argv[GS_LAUNCH_ARGV_MAX];
} gs_launch_cmd;

/* What the screen knows when it offers "Play this game". */
typedef struct gs_launch_input {
    gs_state local;    /* state of the local copy */
    const char *nro;   /* file name in switch/nx2-relink, "" if none */
    bool syncing;      /* a sync is being prepared or running */
    bool ftp_writing;  /* the FTP server is writing a file */
} gs_launch_input;

/* True if the game can be started; else why (one line) is filled in.
 * Also checks the platform (gs_launch_platform_ok). */
bool gs_launch_allowed(const gs_launch_input *in, char *why, size_t why_size);

/* True if the loader can start another program after this one and the
 * shelf runs as an application (hbmenu started over a game, holding R):
 * a port needs the whole of the console's memory. PC: GS_LAUNCH=1. */
bool gs_launch_platform_ok(char *why, size_t why_size);

/* "sdmc:/switch/nx2-relink/<nro>"; GS_EINVAL if empty or too long. */
int gs_launch_path(char *out, size_t size, const char *nro);

/* A relink game: its NRO, argv[0] its path. */
int gs_launch_nro_cmd(gs_launch_cmd *cmd, const char *nro);

/* What the screen knows when it offers "Play this game" for an nx2-flow game. */
typedef struct gs_launch_flow_input {
    gs_state local;      /* state of the local copy */
    const char *target;  /* gs_flow_launch_target, "" if none */
    const char *blocked; /* gs_game_blocked_reason, NULL or "" if none */
    bool loader;         /* switch/nx2-flow/nx2-game.nro is on the card */
    bool syncing;
    bool ftp_writing;
} gs_launch_flow_input;

bool gs_launch_flow_allowed(const gs_launch_flow_input *in, char *why, size_t why_size);

/* An nx2-flow game through nx2-flow's game loader, as nx2-flow's menu
 * starts it (docs/layout.md):
 *   "sdmc:/switch/nx2-flow/nx2-game.nro" "sdmc:/<target>" "menu=<self>" ["room=<MB>"]
 * target is relative to the card's root (gs_flow_launch_target), self is
 * the program to start again when the game is closed, room "" if none. */
int gs_launch_flow_cmd(gs_launch_cmd *cmd, const char *target, const char *self, const char *room);

/* The "room" of a game.cfg's text (digits only), "" if none. */
void gs_launch_cfg_room(const char *cfg, char *out, size_t size);

/* The shelf's own path (argv[0]) for menu=; ignored unless "sdmc:/...nro". */
void gs_launch_set_self(const char *path);
const char *gs_launch_self(void);

/* Names the program the loader starts once the shelf has exited.
 * PC: only logged. */
int gs_launch_set(const gs_launch_cmd *cmd);

#endif /* GS_LAUNCH_H */
