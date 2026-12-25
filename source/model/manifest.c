/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 */
#include "manifest.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "../../third_party/cjson/cJSON.h"
#include "../core/strutil.h"
#include "flow.h"

#define MANIFEST_MAX_SIZE (4 * 1024 * 1024)

gs_manifest *gs_manifest_new(const char *name)
{
    gs_manifest *m = calloc(1, sizeof(*m));

    if (!m)
        return NULL;
    gs_strlcpy(m->name, name, sizeof(m->name));
    gs_format_iso_time(m->updated, sizeof(m->updated), time(NULL));
    gs_strlcpy(m->source, "scan", sizeof(m->source));
    return m;
}

void gs_manifest_free(gs_manifest *m)
{
    if (!m)
        return;
    free(m->files);
    free(m);
}

static gs_mfile *find_mut(const gs_manifest *m, const char *path)
{
    size_t i;

    for (i = 0; i < m->count; i++)
        if (!gs_strcasecmp(m->files[i].path, path))
            return &m->files[i];
    return NULL;
}

const gs_mfile *gs_manifest_find(const gs_manifest *m, const char *path)
{
    return find_mut(m, path);
}

int gs_manifest_set(gs_manifest *m, const char *path, uint64_t size, const char *md5)
{
    gs_mfile *f = find_mut(m, path);

    if (!f) {
        if (m->count == m->cap) {
            size_t cap = m->cap ? m->cap * 2 : 16;
            gs_mfile *n = realloc(m->files, cap * sizeof(*n));

            if (!n)
                return GS_ENOMEM;
            m->files = n;
            m->cap = cap;
        }
        f = &m->files[m->count++];
        memset(f, 0, sizeof(*f));
        if (gs_strlcpy(f->path, path, sizeof(f->path))) {
            m->count--;
            return GS_EINVAL;
        }
    }
    f->size = size;
    gs_strlcpy(f->md5, md5 ? md5 : "", sizeof(f->md5));
    return GS_OK;
}

void gs_manifest_remove(gs_manifest *m, const char *path)
{
    gs_mfile *f = find_mut(m, path);

    if (!f)
        return;
    *f = m->files[--m->count];
}

bool gs_manifest_is_content(const char *path)
{
    const char *base = gs_path_base(path);
    char lower[GS_PATH_MAX];

    if (gs_strlcpy(lower, path, sizeof(lower)))
        return true;
    if (gs_flow_is_path(path))
        return gs_flow_path_is_content(path);
    gs_str_lower(lower);
    if (gs_has_suffix_ci(base, GS_NRO_EXT) && !strncmp(lower, GS_DIR_NRO "/", strlen(GS_DIR_NRO) + 1))
        return true;
    if (!strncasecmp(base, "romfs.bin", 9) || !gs_strcasecmp(base, "modules.bin"))
        return true;
    return strstr(lower, "/mods/") != NULL;
}

char *gs_manifest_to_json(const gs_manifest *m)
{
    cJSON *root = cJSON_CreateObject(), *files;
    char *text;
    size_t i;

    if (!root)
        return NULL;
    cJSON_AddNumberToObject(root, "version", 1);
    cJSON_AddStringToObject(root, "name", m->name);
    cJSON_AddStringToObject(root, "updated", m->updated);
    cJSON_AddStringToObject(root, "source", m->source);
    if (m->deleted) {
        cJSON_AddBoolToObject(root, "deleted", 1);
        cJSON_AddStringToObject(root, "deleted_at", m->deleted_at);
        if (m->title[0])
            cJSON_AddStringToObject(root, "title", m->title);
    }
    files = cJSON_AddArrayToObject(root, "files");
    for (i = 0; files && i < m->count; i++) {
        cJSON *f = cJSON_CreateObject();

        cJSON_AddStringToObject(f, "path", m->files[i].path);
        /* Sizes beyond 2^53 do not occur for files on a console. */
        cJSON_AddNumberToObject(f, "size", (double)m->files[i].size);
        cJSON_AddStringToObject(f, "md5", m->files[i].md5);
        cJSON_AddItemToArray(files, f);
    }
    text = cJSON_Print(root);
    cJSON_Delete(root);
    return text;
}

static const char *str_item(const cJSON *o, const char *key)
{
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(o, key);

    return cJSON_IsString(it) && it->valuestring ? it->valuestring : "";
}

gs_manifest *gs_manifest_from_json(const char *text, size_t size)
{
    cJSON *root = cJSON_ParseWithLength(text, size), *files, *f;
    gs_manifest *m;

    if (!root)
        return NULL;
    m = gs_manifest_new(str_item(root, "name"));
    if (!m) {
        cJSON_Delete(root);
        return NULL;
    }
    gs_strlcpy(m->updated, str_item(root, "updated"), sizeof(m->updated));
    gs_strlcpy(m->source, str_item(root, "source"), sizeof(m->source));
    m->deleted = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "deleted"));
    gs_strlcpy(m->deleted_at, str_item(root, "deleted_at"), sizeof(m->deleted_at));
    gs_strlcpy(m->title, str_item(root, "title"), sizeof(m->title));
    files = cJSON_GetObjectItemCaseSensitive(root, "files");
    cJSON_ArrayForEach(f, files) {
        const cJSON *size_item = cJSON_GetObjectItemCaseSensitive(f, "size");
        const char *path = str_item(f, "path");

        if (!path[0] || !cJSON_IsNumber(size_item) || size_item->valuedouble < 0)
            continue;
        if (gs_manifest_set(m, path, (uint64_t)size_item->valuedouble, str_item(f, "md5"))) {
            gs_manifest_free(m);
            m = NULL;
            break;
        }
    }
    cJSON_Delete(root);
    return m;
}

int gs_manifest_path(char *dst, size_t size, const char *dir, const char *name)
{
    char file[GS_NAME_MAX + 8];

    if (snprintf(file, sizeof(file), "%s.json", name) >= (int)sizeof(file))
        return GS_EINVAL;
    gs_str_lower(file);
    return gs_path_join(dst, size, dir, file);
}

int gs_manifest_load(gs_vfs *fs, const char *dir, const char *name, gs_manifest **out)
{
    char path[GS_PATH_MAX];
    uint8_t *data;
    size_t size;
    int rc;

    *out = NULL;
    if (gs_manifest_path(path, sizeof(path), dir, name))
        return GS_EINVAL;
    rc = gs_vfs_read_all(fs, path, MANIFEST_MAX_SIZE, &data, &size);
    if (rc)
        return rc;
    *out = gs_manifest_from_json((const char *)data, size);
    free(data);
    return *out ? GS_OK : GS_EINVAL;
}

int gs_manifest_save(gs_vfs *fs, const char *dir, const gs_manifest *m)
{
    char path[GS_PATH_MAX];
    char *text;
    int rc;

    if (gs_manifest_path(path, sizeof(path), dir, m->name))
        return GS_EINVAL;
    text = gs_manifest_to_json(m);
    if (!text)
        return GS_ENOMEM;
    rc = gs_vfs_write_all(fs, path, text, strlen(text));
    cJSON_free(text);
    return rc;
}

int gs_manifest_delete(gs_vfs *fs, const char *dir, const char *name)
{
    char path[GS_PATH_MAX];
    int rc;

    if (gs_manifest_path(path, sizeof(path), dir, name))
        return GS_EINVAL;
    rc = gs_vfs_remove(fs, path);
    return rc == GS_ENOENT ? GS_OK : rc;
}

static bool content_subset(const gs_manifest *a, const gs_manifest *b)
{
    size_t i;

    for (i = 0; i < a->count; i++) {
        const gs_mfile *fa = &a->files[i], *fb;

        if (!gs_manifest_is_content(fa->path))
            continue;
        fb = gs_manifest_find(b, fa->path);
        if (!fb || fb->size != fa->size || !fa->md5[0] || gs_strcasecmp(fa->md5, fb->md5))
            return false;
    }
    return true;
}

bool gs_manifest_same_content(const gs_manifest *a, const gs_manifest *b)
{
    return content_subset(a, b) && content_subset(b, a);
}
