/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 *
 * The background worker. It owns both file systems (libsmb2 contexts are not
 * thread-safe) and does every slow operation: scans, the remote liveness
 * probe and reconnects (requirements 6.1a), icons, sync runs and connection
 * tests. The UI thread only reads and edits the shared state under lock.
 */
#ifndef GS_WORKER_H
#define GS_WORKER_H

#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

#include "../engine/plan.h"
#include "../engine/sync.h"
#include "../model/config.h"
#include "../model/game.h"
#include "../net/ftpd.h"

typedef enum gs_remote_state {
    GS_REMOTE_UNCONFIGURED = 0,
    GS_REMOTE_CONNECTING,     /* first connection attempt */
    GS_REMOTE_ONLINE,
    GS_REMOTE_OFFLINE,        /* lost or never reached; retrying */
} gs_remote_state;

typedef struct gs_test_result {
    bool done;
    int rc;                   /* GS_OK or the failing check's error */
    bool folder_missing;      /* share fine, configured folder absent */
    bool df_known;
    uint64_t free_bytes, total_bytes;
    size_t games;
    char msg[256];            /* user-facing message for rc */
    char info[128];           /* server details on success */
} gs_test_result;

typedef enum gs_sync_phase {
    GS_SYNC_IDLE = 0,
    GS_SYNC_PREPARING,        /* plan and space check */
    GS_SYNC_RUNNING,
    GS_SYNC_DONE,             /* results ready until the UI acknowledges */
} gs_sync_phase;

typedef struct gs_sync_job_info {
    char name[GS_NAME_MAX];
    gs_plan plan;
    int copy_from, delete_side;
} gs_sync_job_info;

typedef struct gs_sync_status {
    gs_sync_phase phase;
    int rc;
    bool space_error;         /* not started: not enough space */
    bool space_unknown;       /* not started: remote free space unknown, ask */
    gs_space_report space;
    uint64_t transfer_bytes;
    gs_progress prog;
    gs_sync_job_info *jobs;   /* RUNNING and DONE: one per job */
    gs_game_result *results;  /* valid in DONE only */
    size_t nresults;
    char lock_holder[96];
} gs_sync_status;

/* A decoded NRO icon handed from the worker to the UI (JPEG bytes). */
typedef struct gs_icon_msg {
    char name[GS_NAME_MAX];
    uint8_t *jpg;
    size_t size;
} gs_icon_msg;

enum {
    GS_CMD_QUIT = 1u << 0,
    GS_CMD_RESCAN = 1u << 1,
    GS_CMD_SET_CONFIG = 1u << 2,
    GS_CMD_TEST = 1u << 3,
    GS_CMD_CREATE_FOLDER = 1u << 4,
    GS_CMD_SYNC = 1u << 5,
    GS_CMD_DISCARD = 1u << 6,
    GS_CMD_RESCAN_LOCAL = 1u << 7, /* the FTP server changed game files */
};

typedef struct gs_app {
    pthread_mutex_t lock;
    pthread_cond_t cond;
    pthread_t thread;
    bool started;

    /* ---- shared, protected by lock ------------------------------------ */
    gs_game_list list;
    uint64_t list_gen;           /* bumped on every change of list */
    uint64_t plan_seq;
    bool ready;                  /* first local scan done */
    char busy[160];              /* "Scanning…", "Recovering…", "" when idle */

    gs_remote_state remote_state;
    int remote_err;
    char remote_reason[160];
    char remote_label[160];      /* "SMB 192.168.1.10\share\games" */
    uint64_t retry_at_ms;

    bool df_known[GS_SIDES];
    uint64_t df_free[GS_SIDES], df_total[GS_SIDES];

    char notice[256];            /* transient message for the UI */
    uint64_t notice_seq;

    unsigned cmd;
    gs_config new_cfg;           /* GS_CMD_SET_CONFIG */
    gs_remote_config test_cfg;   /* GS_CMD_TEST / GS_CMD_CREATE_FOLDER */
    gs_test_result test;
    char discard_name[GS_NAME_MAX];
    bool sync_allow_unknown;     /* GS_CMD_SYNC: go on without remote df */
    gs_sync_status sync;
    atomic_int cancel;

    gs_host host;                /* the game hbmenu runs over; set at start, read only */

    gs_ftpd *ftpd;               /* FTP server, NULL when off; UI thread only */

    gs_icon_msg *icons;          /* queue to the UI */
    size_t nicons, icons_cap;

    /* ---- worker only -------------------------------------------------- */
    gs_config cfg;
    char local_root[GS_PATH_MAX];
    gs_vfs *local, *remote;
    unsigned backoff;
    uint64_t next_probe_ms, next_rescan_ms;
} gs_app;

/* local_root: "sdmc:" on the console, a folder on a PC. */
int gs_app_start(gs_app *app, const gs_config *cfg, const char *local_root);
void gs_app_stop(gs_app *app);

/* Posts commands (any thread except the worker). */
void gs_app_post(gs_app *app, unsigned cmd);
void gs_app_set_config(gs_app *app, const gs_config *cfg);
void gs_app_test(gs_app *app, const gs_remote_config *cfg, bool create_folder);
void gs_app_sync(gs_app *app, bool allow_unknown_space);
void gs_app_sync_ack(gs_app *app);
void gs_app_discard(gs_app *app, const char *name);

/* FTP server on the SD card (UI thread). Off when the app starts. While a
 * sync runs it refuses changes below the game and app folders. */
int gs_app_ftp_start(gs_app *app);
void gs_app_ftp_stop(gs_app *app);
/* Status of the FTP server; running false when off. */
void gs_app_ftp_status(gs_app *app, gs_ftpd_status *st);

/* Plan editing from the UI; refused while a sync is in progress. Choosing
 * the current state again clears the plan. Call with app->lock held. */
bool gs_app_set_plan_locked(gs_app *app, gs_game *g, gs_plan plan);
size_t gs_app_cancel_all_locked(gs_app *app);
size_t gs_app_pending_locked(const gs_app *app);
/* The plan a game is shown with: the pending one or its current state. */
gs_plan gs_app_shown_plan(const gs_game *g);

/* Takes the queued icons (caller frees each jpg and the array). */
gs_icon_msg *gs_app_take_icons(gs_app *app, size_t *count);

/* Short reason for a remote error ("network lost", "folder not found"...). */
const char *gs_remote_reason(int err);
/* User-facing message for a failed connection check (requirements 4.4). */
void gs_remote_error_message(int err, const gs_remote_config *cfg, const char *detail, char *out,
                             size_t size);

#endif /* GS_WORKER_H */
