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

int gs_launch_set(const char *path)
{
    /* argv[0] is the program's path, quoted as hbmenu does. */
    char argv[GS_LAUNCH_PATH_MAX + 3];

    if (!path || !path[0] || strlen(path) >= GS_LAUNCH_PATH_MAX)
        return GS_EINVAL;
    snprintf(argv, sizeof(argv), "\"%s\"", path);
#ifdef __SWITCH__
    {
        Result rc;

        if (!envHasNextLoad())
            return GS_EIO;
        rc = envSetNextLoad(path, argv);
        GS_LOGI("launch: next load %s rc=%#x", path, (unsigned)rc);
        return R_SUCCEEDED(rc) ? GS_OK : GS_EIO;
    }
#else
    GS_LOGI("launch: next load %s (argv %s, PC: not started)", path, argv);
    return GS_OK;
#endif
}
