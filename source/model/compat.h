/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 *
 * Host game compatibility. Under kaiHEN, hbmenu and every nx2-relink game
 * started from it run inside the game hbmenu was opened over (the "host"),
 * and inherit its graphics memory ("GPU remote"), system resource and
 * service list from the host's main.npdm. A game made for more than the
 * host has may fail at start or crash later.
 *
 * What each game needs comes from its own nx2-relink log (the runtime
 * prints "the game was made for N MB") or, failing that, from a table of
 * measured titles (r/switch2hacks "Host/donor game table for kaiHEN /
 * nx2-flow / nx2-relink", u/ptichalouf1, 2026-11-26).
 */
#ifndef GS_COMPAT_H
#define GS_COMPAT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum gs_stack {
    GS_STACK_UNKNOWN = 0,
    GS_STACK_NATIVE,  /* 0400... native Switch 2 title */
    GS_STACK_LEGACY,  /* 0100... Switch 2 Edition (older hardware stack) */
} gs_stack;

/* One measured title from the table. */
typedef struct gs_title_need {
    const char *name;
    uint64_t program_id;
    int gpu_mb;
    int sysres_mb;
    int services;
    const char *keys; /* match keys, '|' separated, already normalised */
} gs_title_need;

/* The game hbmenu runs over. */
typedef struct gs_host {
    bool known;          /* values read from the kernel */
    uint64_t program_id;
    int gpu_mb;
    int sysres_mb;
    char name[80];       /* table name, else the program id in hex */
} gs_host;

/* What one game needs. */
typedef struct gs_need {
    bool known;
    int gpu_mb;
    int sysres_mb;
    gs_stack stack;      /* from the table only */
    char source[80];     /* "its log" or the table title */
} gs_need;

typedef enum gs_compat {
    GS_COMPAT_UNKNOWN = 0, /* host or need not known: no badge */
    GS_COMPAT_OK,
    GS_COMPAT_WARN,        /* host has less: may crash in heavy scenes */
    GS_COMPAT_BAD,         /* likely fails at start */
} gs_compat;

extern const gs_title_need gs_title_table[];
extern const size_t gs_title_table_count;

gs_stack gs_stack_of(uint64_t program_id);
const gs_title_need *gs_title_by_id(uint64_t program_id);
/* Best (longest key) match of a NACP title or file name; NULL if none. */
const gs_title_need *gs_title_by_name(const char *title);

/* Fills h from a program id and the two values; the name from the table. */
void gs_host_set(gs_host *h, uint64_t program_id, int gpu_mb, int sysres_mb);
/* Reads the current host (Switch: svcGetInfo; PC: env GS_HOST="id[:gpu:sysres]"). */
void gs_host_query(gs_host *h);

/* Parses an nx2-relink log: the last "the game was made for N MB" of the
 * remote memory and system resource lines. Returns true if one was found. */
bool gs_need_from_log(const char *text, size_t len, gs_need *n);
/* From the table by title, then by name. */
bool gs_need_from_table(const char *title, const char *name, gs_need *n);

/* Compares; why gets a one-line reason (may be NULL). */
gs_compat gs_compat_check(const gs_host *h, const gs_need *n, char *why, size_t why_size);

#endif /* GS_COMPAT_H */
