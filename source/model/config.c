/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 */
#include "config.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "../../third_party/cjson/cJSON.h"
#include "../core/strutil.h"
#include "../vfs/vfs.h"

#define CONFIG_MAX_SIZE (64 * 1024)
#define OBF_PREFIX      "obf1:"

/* Keeps the password from being readable at a glance on the SD card. This is
 * not encryption: anyone with the card and this source can recover it. */
static const uint8_t k_obf_key[] = "nas-game-shelf/obf/v1";

int gs_obfuscate(const char *plain, char *out, size_t out_size)
{
    static const char hex[] = "0123456789abcdef";
    size_t n = strlen(plain), i, klen = sizeof(k_obf_key) - 1;
    size_t need = strlen(OBF_PREFIX) + n * 2 + 1;

    if (need > out_size)
        return GS_EINVAL;
    strcpy(out, OBF_PREFIX);
    out += strlen(OBF_PREFIX);
    for (i = 0; i < n; i++) {
        uint8_t b = (uint8_t)plain[i] ^ k_obf_key[i % klen] ^ (uint8_t)(i * 31);

        *out++ = hex[b >> 4];
        *out++ = hex[b & 15];
    }
    *out = '\0';
    return GS_OK;
}

static int hexval(int c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    c = tolower(c);
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    return -1;
}

int gs_deobfuscate(const char *text, char *out, size_t out_size)
{
    size_t plen = strlen(OBF_PREFIX), klen = sizeof(k_obf_key) - 1, n, i;

    if (strncmp(text, OBF_PREFIX, plen))
        return GS_EINVAL;
    text += plen;
    n = strlen(text);
    if (n % 2 || n / 2 + 1 > out_size)
        return GS_EINVAL;
    for (i = 0; i < n / 2; i++) {
        int hi = hexval(text[i * 2]), lo = hexval(text[i * 2 + 1]);

        if (hi < 0 || lo < 0)
            return GS_EINVAL;
        out[i] = (char)((uint8_t)(hi << 4 | lo) ^ k_obf_key[i % klen] ^ (uint8_t)(i * 31));
    }
    out[n / 2] = '\0';
    return GS_OK;
}

static void trim_slashes(char *s)
{
    size_t n;
    char *p = s;

    while (*p == '/')
        p++;
    memmove(s, p, strlen(p) + 1);
    n = strlen(s);
    while (n && s[n - 1] == '/')
        s[--n] = '\0';
}

int gs_remote_parse_url(gs_remote_config *cfg)
{
    char buf[GS_PATH_MAX];
    char *p, *slash, *colon;
    size_t i;

    cfg->host[0] = cfg->share[0] = cfg->path[0] = '\0';
    cfg->port = 0;
    if (gs_strlcpy(buf, cfg->url, sizeof(buf)))
        return GS_EINVAL;
    for (i = 0; buf[i]; i++)
        if (buf[i] == '\\')
            buf[i] = '/';
    p = buf;
    while (isspace((unsigned char)*p))
        p++;
    if (cfg->type == GS_REMOTE_SMB && !strncasecmp(p, "smb://", 6))
        p += 6;
    else if (cfg->type == GS_REMOTE_FTP && !strncasecmp(p, "ftp://", 6))
        p += 6;
    else if (strstr(p, "://"))
        return GS_EINVAL;
    while (*p == '/')
        p++;
    i = strlen(p);
    while (i && isspace((unsigned char)p[i - 1]))
        p[--i] = '\0';

    /* Credentials belong in their own fields, not in the URL. */
    if (strchr(p, '@') && strchr(p, '@') < (strchr(p, '/') ? strchr(p, '/') : p + strlen(p)))
        return GS_EINVAL;

    slash = strchr(p, '/');
    if (slash)
        *slash++ = '\0';
    colon = strrchr(p, ':');
    if (colon && !strchr(p, ']')) {
        char *end;
        unsigned long port = strtoul(colon + 1, &end, 10);

        if (*end || port == 0 || port > 65535)
            return GS_EINVAL;
        cfg->port = (unsigned)port;
        *colon = '\0';
    }
    if (!p[0] || gs_strlcpy(cfg->host, p, sizeof(cfg->host)))
        return GS_EINVAL;

    p = slash ? slash : "";
    if (cfg->type == GS_REMOTE_SMB) {
        while (*p == '/')
            p++;
        slash = strchr(p, '/');
        if (slash)
            *slash++ = '\0';
        if (!p[0] || gs_strlcpy(cfg->share, p, sizeof(cfg->share)))
            return GS_EINVAL;
        p = slash ? slash : "";
    }
    if (gs_strlcpy(cfg->path, p, sizeof(cfg->path)))
        return GS_EINVAL;
    trim_slashes(cfg->path);
    /* Collapse "//" and reject "." / ".." components. */
    {
        char out[GS_PATH_MAX] = "";
        char *tok, *save = NULL;

        for (tok = strtok_r(cfg->path, "/", &save); tok; tok = strtok_r(NULL, "/", &save)) {
            if (!strcmp(tok, ".") || !strcmp(tok, ".."))
                return GS_EINVAL;
            if (gs_path_join(out, sizeof(out), out, tok))
                return GS_EINVAL;
        }
        strcpy(cfg->path, out);
    }
    return GS_OK;
}

static void make_device_id(char *out, size_t size)
{
    static const char hex[] = "0123456789abcdef";
    uint64_t x = (uint64_t)time(NULL) ^ (gs_now_ms() << 20) ^ (uint64_t)(uintptr_t)out;
    size_t i;

    for (i = 0; i + 1 < size && i < 16; i++) {
        /* xorshift64 */
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        out[i] = hex[x & 15];
    }
    out[i] = '\0';
}

void gs_config_defaults(gs_config *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    cfg->remote.type = GS_REMOTE_SMB;
    make_device_id(cfg->device_id, sizeof(cfg->device_id));
}

static void get_str(cJSON *obj, const char *key, char *dst, size_t size)
{
    cJSON *it = cJSON_GetObjectItemCaseSensitive(obj, key);

    if (cJSON_IsString(it) && it->valuestring)
        gs_strlcpy(dst, it->valuestring, size);
}

int gs_config_load(gs_config *cfg, const char *path)
{
    gs_vfs *fs = gs_vfs_posix_create("");
    uint8_t *data = NULL;
    size_t size = 0;
    cJSON *root, *remote, *it;
    char obf[600] = "";
    int rc;

    gs_config_defaults(cfg);
    if (!fs)
        return GS_ENOMEM;
    rc = gs_vfs_read_all(fs, path, CONFIG_MAX_SIZE, &data, &size);
    gs_vfs_destroy(fs);
    if (rc)
        return rc;
    root = cJSON_ParseWithLength((const char *)data, size);
    free(data);
    if (!root)
        return GS_EINVAL;

    get_str(root, "device_id", cfg->device_id, sizeof(cfg->device_id));
    if (!cfg->device_id[0])
        make_device_id(cfg->device_id, sizeof(cfg->device_id));
    it = cJSON_GetObjectItemCaseSensitive(root, "strict_verify");
    cfg->strict_verify = cJSON_IsTrue(it);

    remote = cJSON_GetObjectItemCaseSensitive(root, "remote");
    if (cJSON_IsObject(remote)) {
        char type[8] = "smb";

        get_str(remote, "type", type, sizeof(type));
        cfg->remote.type = !strcmp(type, "ftp") ? GS_REMOTE_FTP : GS_REMOTE_SMB;
        get_str(remote, "url", cfg->remote.url, sizeof(cfg->remote.url));
        get_str(remote, "username", cfg->remote.username, sizeof(cfg->remote.username));
        get_str(remote, "password", obf, sizeof(obf));
        if (obf[0] && gs_deobfuscate(obf, cfg->remote.password, sizeof(cfg->remote.password)))
            cfg->remote.password[0] = '\0';
        cfg->configured = cfg->remote.url[0] && gs_remote_parse_url(&cfg->remote) == GS_OK;
    }
    cJSON_Delete(root);
    return GS_OK;
}

int gs_config_save(const gs_config *cfg, const char *path)
{
    cJSON *root = cJSON_CreateObject(), *remote;
    char obf[600];
    char *text;
    gs_vfs *fs;
    int rc;

    if (!root)
        return GS_ENOMEM;
    cJSON_AddNumberToObject(root, "version", 1);
    cJSON_AddStringToObject(root, "device_id", cfg->device_id);
    cJSON_AddBoolToObject(root, "strict_verify", cfg->strict_verify);
    if (cfg->configured) {
        remote = cJSON_AddObjectToObject(root, "remote");
        cJSON_AddStringToObject(remote, "type", cfg->remote.type == GS_REMOTE_FTP ? "ftp" : "smb");
        cJSON_AddStringToObject(remote, "url", cfg->remote.url);
        cJSON_AddStringToObject(remote, "username", cfg->remote.username);
        if (gs_obfuscate(cfg->remote.password, obf, sizeof(obf)) == GS_OK)
            cJSON_AddStringToObject(remote, "password", obf);
    }
    text = cJSON_Print(root);
    cJSON_Delete(root);
    if (!text)
        return GS_ENOMEM;
    fs = gs_vfs_posix_create("");
    rc = fs ? gs_vfs_write_all(fs, path, text, strlen(text)) : GS_ENOMEM;
    gs_vfs_destroy(fs);
    memset(obf, 0, sizeof(obf));
    cJSON_free(text);
    return rc;
}
