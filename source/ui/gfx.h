/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 *
 * Drawing helpers over SDL2: fonts with CJK fallback, a text texture cache,
 * rounded boxes, status dots, the broken-copy badge and icon textures.
 */
#ifndef GS_GFX_H
#define GS_GFX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <SDL.h>

#define GFX_W 1280
#define GFX_H 720

typedef struct gfx_color {
    uint8_t r, g, b, a;
} gfx_color;

/* Palette. */
extern const gfx_color COL_BG, COL_PANEL, COL_PANEL2, COL_TEXT, COL_DIM, COL_ACCENT, COL_LOCAL,
    COL_REMOTE, COL_ERROR, COL_WARN, COL_OK, COL_DISABLED, COL_SHADE;

/* Font sizes in use. */
enum { FS_SMALL = 16, FS_BODY = 20, FS_LABEL = 24, FS_TITLE = 28, FS_BIG = 40 };

typedef enum gfx_align { ALIGN_LEFT, ALIGN_CENTER, ALIGN_RIGHT } gfx_align;

int gfx_init(void);
void gfx_quit(void);
SDL_Renderer *gfx_renderer(void);
void gfx_begin_frame(void);
void gfx_end_frame(void);

void gfx_fill(int x, int y, int w, int h, gfx_color c);
void gfx_round(int x, int y, int w, int h, int r, gfx_color c);
void gfx_frame(int x, int y, int w, int h, int r, int thick, gfx_color c);
void gfx_dot(int cx, int cy, int radius, gfx_color c);
void gfx_broken(int cx, int cy, int radius, gfx_color c);
/* A "play" button: a filled circle with a right-pointing triangle. */
void gfx_play(int cx, int cy, int radius, gfx_color c, gfx_color fg);
void gfx_shade(void); /* dims the whole screen for a modal */

/* Draws UTF-8 text; returns its width. maxw > 0 truncates with "...". */
int gfx_text(const char *s, int size, int x, int y, gfx_color c, gfx_align align, int maxw);
int gfx_text_width(const char *s, int size);
/* Word-wraps text into lines of at most maxw; returns the height used. */
int gfx_text_wrap(const char *s, int size, int x, int y, int maxw, gfx_color c);

/* Icons: JPEG bytes -> sharp and blurred textures (NULL on failure). */
bool gfx_icon_create(const uint8_t *jpg, size_t size, SDL_Texture **sharp, SDL_Texture **blurred);
void gfx_image(SDL_Texture *t, int x, int y, int w, int h, uint8_t alpha);
/* The placeholder icon for games without one. */
void gfx_default_icon(int x, int y, int size, const char *name, uint8_t alpha);

#endif /* GS_GFX_H */
