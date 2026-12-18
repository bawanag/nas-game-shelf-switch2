/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 */
#include "journal.h"

#include <stdlib.h>
#include <string.h>

#include "../../third_party/cjson/cJSON.h"
#include "../core/strutil.h"

void gs_journal_free(gs_journal *j)
{
    free(j->created);
    free(j->pending);
    memset(j, 0, sizeof(*j));
}

int gs_journal_add_created(gs_journal *j, const char *path)
{
    size_t i;

    for (i = 0; i < j->ncreated; i++)
        if (!strcmp(j->created[i], path))
            return GS_OK;
    if ((j->ncreated & 31) == 0) {
        void *n = realloc(j->created, (j->ncreated + 32) * sizeof(*j->created));

        if (!n)
            return GS_ENOMEM;
        j->created = n;
    }
    return gs_strlcpy(j->created[j->ncreated++], path, GS_PATH_MAX);
}

void gs_journal_remove_pending(gs_journal *j, const char *name)
{
    size_t i;

    for (i = 0; i < j->npending; i++) {
        if (!gs_strcasecmp(j->pending[i].name, name)) {
            memmove(&j->pending[i], &j->pending[i + 1], (j->npending - i - 1) * sizeof(*j->pending));
            j->npending--;
            return;
        }
    }
}

int gs_journal_save(gs_vfs *local, const gs_journal *j)
{
    cJSON *root = cJSON_CreateObject(), *arr;
    char *text;
    size_t i;
    int rc;

    if (!root)
        return GS_ENOMEM;
    cJSON_AddNumberToObject(root, "version", 1);
    cJSON_AddStringToObject(root, "stamp", j->stamp);
    cJSON_AddStringToObject(root, "game", j->game);
    cJSON_AddNumberToObject(root, "dst_side", j->dst_side);
    cJSON_AddNumberToObject(root, "del_side", j->del_side);
    cJSON_AddStringToObject(root, "phase", j->phase == GS_JPHASE_DELETE        ? "delete"
                                           : j->phase == GS_JPHASE_DELETE_GAME ? "delete_game"
                                                                               : "copy");
    arr = cJSON_AddArrayToObject(root, "created");
    for (i = 0; arr && i < j->ncreated; i++)
        cJSON_AddItemToArray(arr, cJSON_CreateString(j->created[i]));
    arr = cJSON_AddArrayToObject(root, "pending");
    for (i = 0; arr && i < j->npending; i++) {
        cJSON *p = cJSON_CreateObject();

        cJSON_AddStringToObject(p, "name", j->pending[i].name);
        cJSON_AddNumberToObject(p, "plan", j->pending[i].plan);
        cJSON_AddItemToArray(arr, p);
    }
    text = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!text)
        return GS_ENOMEM;
    rc = gs_vfs_write_all(local, GS_JOURNAL_PATH, text, strlen(text));
    cJSON_free(text);
    return rc;
}

static const char *jstr(const cJSON *o, const char *k)
{
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(o, k);

    return cJSON_IsString(it) && it->valuestring ? it->valuestring : "";
}

static int jint(const cJSON *o, const char *k, int def)
{
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(o, k);

    return cJSON_IsNumber(it) ? it->valueint : def;
}

int gs_journal_load(gs_vfs *local, gs_journal *j)
{
    uint8_t *data;
    size_t size;
    cJSON *root, *arr, *it;
    int rc;

    memset(j, 0, sizeof(*j));
    rc = gs_vfs_read_all(local, GS_JOURNAL_PATH, 4 * 1024 * 1024, &data, &size);
    if (rc)
        return rc;
    root = cJSON_ParseWithLength((const char *)data, size);
    free(data);
    if (!root)
        return GS_EINVAL;
    j->active = true;
    gs_strlcpy(j->stamp, jstr(root, "stamp"), sizeof(j->stamp));
    gs_strlcpy(j->game, jstr(root, "game"), sizeof(j->game));
    j->dst_side = jint(root, "dst_side", 0) ? 1 : 0;
    j->del_side = jint(root, "del_side", -1);
    j->phase = !strcmp(jstr(root, "phase"), "delete")        ? GS_JPHASE_DELETE
               : !strcmp(jstr(root, "phase"), "delete_game") ? GS_JPHASE_DELETE_GAME
                                                             : GS_JPHASE_COPY;
    arr = cJSON_GetObjectItemCaseSensitive(root, "created");
    cJSON_ArrayForEach(it, arr)
        if (cJSON_IsString(it))
            gs_journal_add_created(j, it->valuestring);
    arr = cJSON_GetObjectItemCaseSensitive(root, "pending");
    cJSON_ArrayForEach(it, arr) {
        gs_jpending *n = realloc(j->pending, (j->npending + 1) * sizeof(*n));

        if (!n)
            break;
        j->pending = n;
        gs_strlcpy(n[j->npending].name, jstr(it, "name"), GS_NAME_MAX);
        n[j->npending].plan = (gs_plan)jint(it, "plan", 0);
        j->npending++;
    }
    cJSON_Delete(root);
    return GS_OK;
}

int gs_journal_delete(gs_vfs *local)
{
    int rc = gs_vfs_remove(local, GS_JOURNAL_PATH);

    return rc == GS_ENOENT ? GS_OK : rc;
}
