/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 *
 * Builds small nx2-relink style games for tests.
 */
#ifndef GS_FAKEGAME_H
#define GS_FAKEGAME_H

#include <stddef.h>
#include <stdint.h>

#include "../source/vfs/vfs.h"

/* An NRO with an ASET section holding a fake JPEG icon and a NACP title. */
uint8_t *fake_nro(const char *title, const char *version, size_t *size);

/* Writes switch/nx2-relink/<name>.nro and nx2-relink/<name>/ with parts
 * romfs parts (0 = single romfs.bin) of part_size bytes, a save file and a
 * log. Returns GS_OK. */
int fake_game(gs_vfs *fs, const char *name, int parts, size_t part_size);

#endif /* GS_FAKEGAME_H */
