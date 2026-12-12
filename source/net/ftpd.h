/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 *
 * A small FTP server for the SD card, so files on the console can be
 * changed from a PC while the app runs. One client at a time, passive and
 * active mode, no login (any user and password are accepted: LAN only).
 * Runs on its own thread, which is always joined (gs_ftpd_stop).
 */
#ifndef GS_FTPD_H
#define GS_FTPD_H

#include <stdbool.h>
#include <stdint.h>

#include "../core/gs_common.h"

#define GS_FTPD_DEFAULT_PORT 6700 /* same as SW2Transfer; only one of them runs at a time */

typedef struct gs_ftpd_hooks {
    void *user;
    /* Asked before every change; path is the FTP path ("/switch/x.nro").
     * Return false to refuse it (a sync is running). NULL allows all. */
    bool (*may_write)(void *user, const char *path);
    /* Called after a file or folder was changed. */
    void (*changed)(void *user, const char *path);
} gs_ftpd_hooks;

typedef struct gs_ftpd_status {
    bool running;
    int err;                  /* why it stopped or failed to start, GS_OK */
    unsigned port;
    bool client;              /* a client is connected */
    char peer[48];
    bool writing;             /* an upload, delete or rename is in progress */
    uint64_t sent, received;  /* bytes, whole session */
} gs_ftpd_status;

typedef struct gs_ftpd gs_ftpd;

/* root: "sdmc:" on the console, a folder on a PC. */
int gs_ftpd_start(gs_ftpd **out, const char *root, unsigned port, const gs_ftpd_hooks *hooks);
/* Stops the thread, closes every socket and frees s. NULL is fine. */
void gs_ftpd_stop(gs_ftpd *s);
void gs_ftpd_get_status(gs_ftpd *s, gs_ftpd_status *st);

/* The console's IPv4 address as text, "" if unknown. */
void gs_ftpd_local_ip(char *out, size_t size);

/* Exposed for tests: maps an FTP argument against cwd to a clean absolute
 * FTP path ("/a/b"); ".." never goes above "/". */
int gs_ftpd_resolve(char *out, size_t size, const char *cwd, const char *arg);

#endif /* GS_FTPD_H */
