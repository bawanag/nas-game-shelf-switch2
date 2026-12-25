/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 *
 * The screens (requirements 4): game grid, Game sync dialog, Setting,
 * Game syncing and the message boxes. Runs on the main thread and talks to
 * the worker only through gs_app.
 */
#ifndef GS_UI_H
#define GS_UI_H

#include <stdbool.h>
#include <stddef.h>

#include "../app/worker.h"
#include "../model/launch.h"

/* config_path: where Save/Apply write the configuration. */
void ui_init(gs_app *app, const gs_config *cfg, const char *config_path);
/* Handles one frame of input and draws it; returns false to quit. */
bool ui_frame(unsigned buttons);
/* True while a sync runs (the caller keeps the console awake). */
bool ui_syncing(void);
/* After ui_frame returned false: true and what to start if the user chose
 * "Play this game" (main starts it once everything is released). */
bool ui_launch_cmd(gs_launch_cmd *out);
void ui_quit(void);

#endif /* GS_UI_H */
