/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 */
#include "launch.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __SWITCH__
#include <switch.h>
#endif

#include "../core/gs_common.h"
#include "../core/log.h"
#include "../core/strutil.h"

static bool fail(char *why, size_t size, const char *text)
{
    if (why && size)
        gs_strlcpy(why, text, size);
    return false;
}

bool gs_launch_platform_ok(char *why, size_t why_size)
{
#ifdef __SWITCH__
    AppletType t;

    if (!envHasNextLoad())
        return fail(why, why_size, "the homebrew loader cannot start another program from here");
    t = appletGetAppletType();
    if (t != AppletType_Application && t != AppletType_SystemApplication)
        return fail(why, why_size, "open the shelf from hbmenu started over a game (hold R)");
    return true;
#else
    const char *e = getenv("GS_LAUNCH");

    if (!e || strcmp(e, "1"))
        return fail(why, why_size, "only on the console");
    return true;
#endif
}

bool gs_launch_allowed(const gs_launch_input *in, char *why, size_t why_size)
{
    char path[GS_LAUNCH_PATH_MAX];

    if (in->local != GS_STATE_COMPLETE)
        return fail(why, why_size, "no complete copy on the console");
    if (!in->nro || gs_launch_path(path, sizeof(path), in->nro))
        return fail(why, why_size, "the game's .nro was not found");
    if (in->syncing)
        return fail(why, why_size, "a sync is running");
    if (in->ftp_writing)
        return fail(why, why_size, "a file is being written over FTP");
    return gs_launch_platform_ok(why, why_size);
}

int gs_launch_path(char *out, size_t size, const char *nro)
{
    int n;

    if (!nro || !nro[0] || strchr(nro, '/') || strchr(nro, '"'))
        return GS_EINVAL;
    n = snprintf(out, size, "sdmc:/%s/%s", GS_DIR_NRO, nro);
    if (n < 0 || (size_t)n >= size || n >= GS_LAUNCH_PATH_MAX)
        return GS_EINVAL;
    return GS_OK;
}

int gs_launch_nro_cmd(gs_launch_cmd *cmd, const char *nro)
{
    int rc = gs_launch_path(cmd->path, sizeof(cmd->path), nro);

    if (rc) {
        memset(cmd, 0, sizeof(*cmd));
        return rc;
    }
    /* argv[0] is the program's path, quoted as hbmenu does. */
    snprintf(cmd->argv, sizeof(cmd->argv), "\"%s\"", cmd->path);
    return GS_OK;
}

bool gs_launch_flow_allowed(const gs_launch_flow_input *in, char *why, size_t why_size)
{
    if (in->blocked && in->blocked[0])
        return fail(why, why_size, in->blocked);
    if (in->local != GS_STATE_COMPLETE)
        return fail(why, why_size, "no complete copy on the console");
    if (!in->target || !in->target[0])
        return fail(why, why_size, "the game's file was not found");
    if (!in->loader)
        return fail(why, why_size, "nx2-flow's game loader (" GS_LAUNCH_FLOW_LOADER ") is not on the card");
    if (in->syncing)
        return fail(why, why_size, "a sync is running");
    if (in->ftp_writing)
        return fail(why, why_size, "a file is being written over FTP");
    return gs_launch_platform_ok(why, why_size);
}

/* Appends " \"<text>\"" to the argv line; a quote cannot be in an argument. */
static int add_arg(char *argv, size_t size, const char *pre, const char *text)
{
    size_t len = strlen(argv);
    int n;

    if (strchr(text, '"'))
        return GS_EINVAL;
    n = snprintf(argv + len, size - len, "%s\"%s%s\"", len ? " " : "", pre, text);
    return n < 0 || (size_t)n >= size - len ? GS_EINVAL : GS_OK;
}

int gs_launch_flow_cmd(gs_launch_cmd *cmd, const char *target, const char *self, const char *room)
{
    char game[GS_LAUNCH_PATH_MAX];
    int n, rc;

    memset(cmd, 0, sizeof(*cmd));
    if (!target || !target[0] || target[0] == '/' || !self || !self[0])
        return GS_EINVAL;
    n = snprintf(game, sizeof(game), "sdmc:/%s", target);
    if (n < 0 || (size_t)n >= sizeof(game))
        return GS_EINVAL;
    snprintf(cmd->path, sizeof(cmd->path), "sdmc:/%s", GS_LAUNCH_FLOW_LOADER);
    rc = add_arg(cmd->argv, sizeof(cmd->argv), "", cmd->path);
    if (!rc)
        rc = add_arg(cmd->argv, sizeof(cmd->argv), "", game);
    if (!rc)
        rc = add_arg(cmd->argv, sizeof(cmd->argv), "menu=", self);
    if (!rc && room && room[0])
        rc = add_arg(cmd->argv, sizeof(cmd->argv), "room=", room);
    if (rc)
        memset(cmd, 0, sizeof(*cmd));
    return rc;
}

void gs_launch_cfg_room(const char *cfg, char *out, size_t size)
{
    const char *p = cfg;

    out[0] = '\0';
    while (p && *p) {
        const char *end = strchr(p, '\n');
        size_t len = end ? (size_t)(end - p) : strlen(p);
        char line[64], val[8];
        int n = 0;

        if (len < sizeof(line)) {
            memcpy(line, p, len);
            line[len] = '\0';
            /* "room=<digits>", blanks allowed around; the last one counts. */
            if (sscanf(line, " room = %7[0-9]%n", val, &n) == 1 && !line[n + strspn(line + n, " \t\r")])
                gs_strlcpy(out, val, size);
        }
        p = end ? end + 1 : NULL;
    }
}

static char s_self[GS_LAUNCH_PATH_MAX] = GS_LAUNCH_SELF_DEFAULT;

void gs_launch_set_self(const char *path)
{
    size_t n = path ? strlen(path) : 0;

    if (n > 10 && n < sizeof(s_self) && !strncmp(path, "sdmc:/", 6) && gs_has_suffix_ci(path, ".nro") &&
        !strchr(path, '"'))
        gs_strlcpy(s_self, path, sizeof(s_self));
}

const char *gs_launch_self(void)
{
    return s_self;
}

int gs_launch_set(const gs_launch_cmd *cmd)
{
    if (!cmd || !cmd->path[0] || !cmd->argv[0])
        return GS_EINVAL;
#ifdef __SWITCH__
    {
        Result rc;

        if (!envHasNextLoad())
            return GS_EIO;
        rc = envSetNextLoad(cmd->path, cmd->argv);
        GS_LOGI("launch: next load %s argv %s rc=%#x", cmd->path, cmd->argv, (unsigned)rc);
        return R_SUCCEEDED(rc) ? GS_OK : GS_EIO;
    }
#else
    GS_LOGI("launch: next load %s (argv %s, PC: not started)", cmd->path, cmd->argv);
    return GS_OK;
#endif
}
