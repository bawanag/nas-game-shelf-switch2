/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 *
 * A small on-screen keyboard for URLs, user names and passwords.
 * A types the key, B deletes, Y toggles shift, X adds a space, L/R move
 * the cursor, + accepts and - cancels.
 */
#ifndef GS_OSK_H
#define GS_OSK_H

#include <stdbool.h>
#include <stddef.h>

typedef enum osk_status { OSK_RUNNING, OSK_DONE, OSK_CANCELED } osk_status;

void osk_open(const char *title, const char *text, size_t max_len, bool password);
osk_status osk_update(unsigned buttons);
void osk_draw(void);
/* The edited text (valid after OSK_DONE). */
const char *osk_text(void);
/* Wipes the buffer (used after a password was taken). */
void osk_clear(void);

#endif /* GS_OSK_H */
