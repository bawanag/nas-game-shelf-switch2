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

/* The loader's buffer for the next program's path (cycle.h). */
#define GS_LAUNCH_PATH_MAX 512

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

/* Names the program the loader starts once the shelf has exited.
 * PC: only logged. */
int gs_launch_set(const char *path);

#endif /* GS_LAUNCH_H */
