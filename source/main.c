/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 *
 * Entry point: logging, configuration, services, the worker and the UI
 * loop. On a PC (for development) the SD card is a folder given as the first
 * argument, default "./sdcard".
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef __SWITCH__
#include <switch.h>
#endif

#include "app/worker.h"
#include "core/gs_common.h"
#include "core/log.h"
#include "core/strutil.h"
#include "model/config.h"
#include "model/launch.h"
#include "ui/gfx.h"
#include "ui/input.h"
#include "ui/ui.h"

#ifdef __SWITCH__
#define SD_ROOT "sdmc:"

/* Keep socket buffers small: the worker uses one SMB connection, the FTP
 * server a control, a listening and a data socket. */
static int init_services(void)
{
    SocketInitConfig c = *socketGetDefaultInitConfig();
    Result rc;

    c.num_bsd_sessions = 5;
    rc = socketInitialize(&c);
    GS_LOGI("socketInitialize rc=%#x", (unsigned)rc);
    rc = romfsInit();
    GS_LOGI("romfsInit rc=%#x", (unsigned)rc);
    rc = plInitialize(PlServiceType_User);
    GS_LOGI("plInitialize rc=%#x", (unsigned)rc);
    rc = nifmInitialize(NifmServiceType_User); /* the IP shown for the FTP server */
    GS_LOGI("nifmInitialize rc=%#x", (unsigned)rc);
    return 0;
}

static void exit_services(void)
{
    nifmExit();
    plExit();
    romfsExit();
    socketExit();
}

static void keep_awake(bool on)
{
    static bool state;

    if (on != state) {
        appletSetAutoSleepDisabled(on);
        appletSetMediaPlaybackState(on);
        state = on;
        GS_LOGI("auto sleep %s", on ? "disabled (sync running)" : "enabled");
    }
}
#else
static int init_services(void)
{
    return 0;
}

static void exit_services(void)
{
}

static void keep_awake(bool on)
{
    (void)on;
}
#endif

static void mkdirs(const char *root, const char *rel)
{
    char p[GS_PATH_MAX];
    char *s;

    snprintf(p, sizeof(p), "%s/%s", root, rel);
    for (s = p + strlen(root) + 1; *s; s++)
        if (*s == '/') {
            *s = '\0';
            mkdir(p, 0777);
            *s = '/';
        }
    mkdir(p, 0777);
}

int main(int argc, char **argv)
{
    static gs_app app; /* large: keep it off the stack */
    static gs_config cfg;
    char root[GS_PATH_MAX], log_path[GS_PATH_MAX], prev_path[GS_PATH_MAX], cfg_path[GS_PATH_MAX];
    static gs_launch_cmd launch;
    int rc;

#ifdef __SWITCH__
    /* argv[0] is where the loader found us: what a game started through
     * nx2-flow's game loader comes back to. */
    if (argc > 0 && argv && argv[0])
        gs_launch_set_self(argv[0]);
    gs_strlcpy(root, SD_ROOT, sizeof(root));
#else
    gs_strlcpy(root, argc > 1 ? argv[1] : "./sdcard", sizeof(root));
#endif
    mkdirs(root, GS_LOCAL_HOME);
    snprintf(log_path, sizeof(log_path), "%s/%s/log.txt", root, GS_LOCAL_HOME);
    snprintf(prev_path, sizeof(prev_path), "%s/%s/log.prev.txt", root, GS_LOCAL_HOME);
    snprintf(cfg_path, sizeof(cfg_path), "%s/%s/config.json", root, GS_LOCAL_HOME);
    gs_log_open(log_path, prev_path);
    GS_LOGI("%s %s start", GS_APP_NAME, GS_APP_VERSION);
    GS_LOGI("launch: games of nx2-flow come back to %s", gs_launch_self());

    rc = gs_config_load(&cfg, cfg_path);
    if (rc == GS_ENOENT) {
        /* First start: store the new device id. */
        GS_LOGI("config: none yet, writing defaults");
        gs_config_save(&cfg, cfg_path);
    } else if (rc) {
        GS_LOGW("config: %s unreadable (%s), using defaults", cfg_path, gs_strerror(rc));
    }
    /* Never log the password. */
    GS_LOGI("config: configured=%d type=%d url=%s user=%s strict=%d", cfg.configured, (int)cfg.remote.type,
            cfg.remote.url, cfg.remote.username[0] ? "(set)" : "(none)", cfg.strict_verify);

    init_services();
    if (gfx_init()) {
        GS_LOGE("gfx init failed: %s", SDL_GetError());
        exit_services();
        gs_log_close();
        return 1;
    }
    input_init();
    rc = gs_app_start(&app, &cfg, root);
    if (rc) {
        GS_LOGE("worker start failed: %s", gs_strerror(rc));
        gfx_quit();
        exit_services();
        gs_log_close();
        return 1;
    }
    ui_init(&app, &cfg, cfg_path);
    memset(cfg.remote.password, 0, sizeof(cfg.remote.password));

    for (;;) {
        unsigned b = input_poll();

        if (!ui_frame(b))
            break;
        keep_awake(ui_syncing());
    }

    ui_launch_cmd(&launch);
    GS_LOGI("exit: stopping the worker");
    keep_awake(false);
    gs_app_stop(&app); /* joins the thread; a running sync is cancelled and rolled back */
    ui_quit();
    gfx_quit();
    exit_services();
    /* Everything is released: the loader starts the game after we return. */
    if (launch.path[0] && gs_launch_set(&launch))
        GS_LOGE("launch: could not name %s for the loader", launch.path);
    GS_LOGI("exit");
    gs_log_close();
    return 0;
}
