/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 *
 * The rules follow nx2-flow's own (menu/source/library.cpp, nup.cpp and
 * loader/runtime/nupparts.h, nup_title.h), so that both know a game by the
 * same title id and the same files.
 */
#include "flow.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "../core/log.h"
#include "../core/strutil.h"

#define FLOW_HEAD_MAX   0x10000      /* an NSP's names, a main.npdm, an info.txt */
#define FLOW_META_MAX   (4u << 20)   /* a NUP package's facts */
#define FLOW_PARTS_MAX  64
#define FLOW_DEPTH_MAX  1            /* folders of games in the games folder */

/* ---- names and paths ------------------------------------------------------ */

bool gs_flow_is_name(const char *game_name)
{
    return !strncmp(game_name, GS_FLOW_PREFIX, strlen(GS_FLOW_PREFIX));
}

bool gs_flow_is_path(const char *path)
{
    size_t n = strlen(GS_FLOW_ROOT);

    return !strncasecmp(path, GS_FLOW_ROOT, n) && path[n] == '/';
}

bool gs_flow_is_tid_dir(const char *name)
{
    size_t i;

    for (i = 0; i < 16; i++)
        if (!isxdigit((unsigned char)name[i]))
            return false;
    return name[16] == '\0';
}

bool gs_flow_is_save_dir(const char *name)
{
    return !gs_strcasecmp(name, "save") || !gs_strcasecmp(name, "saves") || !gs_strcasecmp(name, "lfs-save") ||
           !gs_strcasecmp(name, "lfs-saves");
}

/* The component of path after "nx2-flow/<tid>/" (with its length), NULL if
 * path is not in a game's folder. */
static const char *in_data_dir(const char *path, size_t *len)
{
    const char *p, *end;
    char tid[17];

    if (!gs_flow_is_path(path))
        return NULL;
    p = path + strlen(GS_FLOW_ROOT) + 1;
    end = strchr(p, '/');
    if (!end || end - p != 16)
        return NULL;
    memcpy(tid, p, 16);
    tid[16] = '\0';
    if (!gs_flow_is_tid_dir(tid))
        return NULL;
    p = end + 1;
    end = strchr(p, '/');
    *len = end ? (size_t)(end - p) : strlen(p);
    return p;
}

static bool first_is(const char *path, const char *name)
{
    size_t len, n = strlen(name);
    const char *c = in_data_dir(path, &len);

    return c && len == n && !strncasecmp(c, name, n) && c[n] == '/';
}

bool gs_flow_path_is_save(const char *path)
{
    return first_is(path, "save") || first_is(path, "saves") || first_is(path, "lfs-save") ||
           first_is(path, "lfs-saves");
}

bool gs_flow_path_is_content(const char *path)
{
    size_t n = strlen(GS_FLOW_GAMES);

    return !strncasecmp(path, GS_FLOW_GAMES, n) && path[n] == '/';
}

void gs_flow_data_dir_of(char *out, size_t size, const char *path)
{
    size_t len;
    const char *c = in_data_dir(path, &len);

    out[0] = '\0';
    if (c && (size_t)(c - 1 - path) < size) {
        memcpy(out, path, (size_t)(c - 1 - path));
        out[c - 1 - path] = '\0';
    }
}

bool gs_path_is_save(const char *path)
{
    char lower[GS_PATH_MAX];

    if (gs_flow_is_path(path))
        return gs_flow_path_is_save(path);
    gs_strlcpy(lower, path, sizeof(lower));
    gs_str_lower(lower);
    return strstr(lower, "/save/") != NULL;
}

void gs_flow_tid_hex(uint64_t tid, char out[17])
{
    snprintf(out, 17, "%016llx", (unsigned long long)tid);
}

uint64_t gs_flow_parse_hex(const char *s)
{
    uint64_t v = 0;
    int n = 0;

    while (*s == ' ' || *s == '\t')
        s++;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
        s += 2;
    for (; isxdigit((unsigned char)*s) && n < 16; s++, n++)
        v = v << 4 | (uint64_t)(isdigit((unsigned char)*s) ? *s - '0' : (tolower((unsigned char)*s) - 'a' + 10));
    return isxdigit((unsigned char)*s) ? 0 : v;
}

/* ---- what the files say --------------------------------------------------- */

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint64_t rd64(const uint8_t *p)
{
    return (uint64_t)rd32(p) | (uint64_t)rd32(p + 4) << 32;
}

uint64_t gs_flow_id_in_name(const char *name)
{
    const char *at;

    for (at = strchr(name, '['); at; at = strchr(at + 1, '[')) {
        char hex[17];
        int i;

        for (i = 0; i < 16 && isxdigit((unsigned char)at[1 + i]); i++)
            hex[i] = at[1 + i];
        if (i == 16 && at[17] == ']') {
            hex[16] = '\0';
            return gs_flow_parse_hex(hex);
        }
    }
    return 0;
}

int gs_flow_file_type(const char *name)
{
    if (gs_has_suffix_ci(name, ".nup"))
        return GS_FLOW_FILE_NUP;
    if (gs_has_suffix_ci(name, ".nsp"))
        return GS_FLOW_FILE_NSP;
    if (gs_has_suffix_ci(name, ".xci"))
        return GS_FLOW_FILE_XCI;
    return GS_FLOW_FILE_NONE;
}

static const char *type_ext(int type)
{
    return type == GS_FLOW_FILE_NUP ? ".nup" : type == GS_FLOW_FILE_NSP ? ".nsp" : type == GS_FLOW_FILE_XCI ? ".xci" : "";
}

void gs_flow_plain_name(char *out, size_t size, const char *name)
{
    char buf[GS_NAME_MAX];
    char *a, *b;
    size_t n;

    gs_strlcpy(buf, name, sizeof(buf));
    if (gs_flow_file_type(buf))
        buf[strlen(buf) - 4] = '\0';
    while ((a = strpbrk(buf, "[(")) && (b = strpbrk(a, "])")))
        memmove(a, b + 1, strlen(b + 1) + 1);
    a = buf;
    while (*a == ' ' || *a == '_')
        a++;
    n = strlen(a);
    while (n && (a[n - 1] == ' ' || a[n - 1] == '_'))
        a[--n] = '\0';
    gs_strlcpy(out, *a ? a : name, size);
}

uint64_t gs_flow_npdm_id(const uint8_t *npdm, size_t size)
{
    uint64_t off, len;

    if (!npdm || size < 0x80 || memcmp(npdm, "META", 4))
        return 0;
    off = rd32(npdm + 0x70);
    len = rd32(npdm + 0x74);
    if (len < 0x18 || off > size || len > size - off || memcmp(npdm + off, "ACI0", 4))
        return 0;
    return rd64(npdm + off + 0x10);
}

void gs_flow_parse_info(const char *text, size_t size, uint64_t *tid, char *title, size_t title_size)
{
    size_t at = 0;

    *tid = 0;
    if (title_size)
        title[0] = '\0';
    while (at < size) {
        char line[512];
        size_t n = 0;
        char *eq, *key, *val, *end;

        while (at < size && text[at] != '\n') {
            if (n + 1 < sizeof(line))
                line[n++] = text[at];
            at++;
        }
        at++;
        line[n] = '\0';
        eq = strchr(line, '=');
        if (!eq)
            continue;
        *eq = '\0';
        key = line;
        val = eq + 1;
        while (*key == ' ' || *key == '\t')
            key++;
        end = eq;
        while (end > key && (end[-1] == ' ' || end[-1] == '\t'))
            *--end = '\0';
        while (*val == ' ' || *val == '\t')
            val++;
        end = val + strlen(val);
        while (end > val && (end[-1] == '\r' || end[-1] == ' ' || end[-1] == '\t'))
            *--end = '\0';
        if (!gs_strcasecmp(key, "title_id"))
            *tid = gs_flow_parse_hex(val);
        else if (!gs_strcasecmp(key, "title") && title_size)
            gs_strlcpy(title, val, title_size);
    }
}

uint64_t gs_flow_nsp_id(const uint8_t *head, size_t size)
{
    uint32_t n, strsize;
    size_t names, at;

    if (size < 16 || memcmp(head, "PFS0", 4))
        return 0;
    n = rd32(head + 4);
    strsize = rd32(head + 8);
    names = 16 + 24 * (size_t)n;
    if (n >= 1024 || names + strsize > size)
        return 0;
    for (at = names; at < names + strsize;) {
        const char *name = (const char *)head + at;
        size_t len = strnlen(name, names + strsize - at);

        if (len == 36 && gs_has_suffix_ci(name, ".tik")) {
            char hex[17];

            memcpy(hex, name, 16);
            hex[16] = '\0';
            return gs_flow_parse_hex(hex);
        }
        at += len + 1;
    }
    return 0;
}

uint64_t gs_flow_base_id(uint64_t tid)
{
    if ((tid & 0xFFF) == 0x800)
        return tid & ~0xFFFull;           /* an update */
    if ((tid & 0x1000) && (tid & 0xFFF))
        return tid & ~0x1FFFull;          /* added content */
    return tid;
}

/* Reads from the files of a container as from one file. */
static int read_parts(gs_vfs *fs, const gs_flow_part_file *parts, size_t nparts, uint64_t at, void *to,
                      size_t size)
{
    uint8_t *p = to;
    size_t k = 0;

    while (size) {
        uint64_t take;
        int rc;

        while (k < nparts && at >= parts[k].size) {
            at -= parts[k].size;
            k++;
        }
        if (k >= nparts)
            return GS_EIO;
        take = GS_MIN((uint64_t)size, parts[k].size - at);
        rc = gs_vfs_read_at(fs, parts[k].path, at, p, (size_t)take);
        if (rc)
            return rc;
        p += take;
        size -= (size_t)take;
        at += take;
    }
    return GS_OK;
}

typedef struct nup_pkg {
    uint64_t title;
    uint32_t version;
    int kind;
    uint64_t meta_at;
    uint32_t meta_size;
    uint8_t *meta;           /* read for the packages whose facts are used */
} nup_pkg;

/* The data of fact `which` in a package's block, NULL if it has none. */
static const uint8_t *nup_fact(const nup_pkg *pk, int which, uint32_t *size)
{
    size_t at;

    if (!pk->meta)
        return NULL;
    for (at = 0; at + 8 <= pk->meta_size;) {
        int kind = pk->meta[at] | pk->meta[at + 1] << 8;
        uint32_t n = rd32(pk->meta + at + 4);

        if (at + 8 + n > pk->meta_size)
            break;
        if (kind == which && n) {
            *size = n;
            return pk->meta + at + 8;
        }
        at += 8 + n;
    }
    return NULL;
}

static int nup_first_fact(const nup_pkg *pk)
{
    size_t at;

    if (!pk->meta)
        return -1;
    for (at = 0; at + 8 <= pk->meta_size;) {
        uint32_t n = rd32(pk->meta + at + 4);

        if (at + 8 + n > pk->meta_size)
            break;
        if (n >= 4 && !memcmp(pk->meta + at + 8, "META", 4))
            return pk->meta[at] | pk->meta[at + 1] << 8;
        at += 8 + n;
    }
    return -1;
}

static void text_fact(const uint8_t *p, uint32_t n, char *out, size_t size)
{
    size_t len = strnlen((const char *)p, n);

    if (len >= size)
        len = size - 1;
    memcpy(out, p, len);
    out[len] = '\0';
}

int gs_flow_nup_read(gs_vfs *fs, const gs_flow_part_file *parts, size_t nparts, uint64_t *tid, char *title,
                     size_t title_size, uint8_t **icon, size_t *icon_size)
{
    uint8_t head[0x80], *toc = NULL;
    nup_pkg pk[64];
    const nup_pkg *game = NULL, *update = NULL, *use[2];
    uint64_t toc_at, toc_size, base_title = 0, update_title = 0;
    uint32_t count, update_ver = 0, k;
    int first = -1, rc, u;

    *tid = 0;
    if (title_size)
        title[0] = '\0';
    if (icon) {
        *icon = NULL;
        *icon_size = 0;
    }
    rc = read_parts(fs, parts, nparts, 0, head, sizeof(head));
    if (rc)
        return rc;
    if (memcmp(head, "NUP\x01", 4))
        return GS_EINVAL;
    toc_at = rd64(head + 8);
    toc_size = rd64(head + 16);
    count = rd32(head + 0x48);
    if (count == 0 || count > 64 || toc_size < 0x30 + count * 0x40ull)
        return GS_EINVAL;
    toc = malloc(0x30 + count * 0x40);
    if (!toc)
        return GS_ENOMEM;
    rc = read_parts(fs, parts, nparts, toc_at, toc, 0x30 + count * 0x40);
    if (rc == GS_OK && memcmp(toc, "TOC\x01", 4))
        rc = GS_EINVAL;
    if (rc) {
        free(toc);
        return rc;
    }
    memset(pk, 0, sizeof(pk));
    for (k = 0; k < count; k++) {
        const uint8_t *p = toc + 0x30 + k * 0x40;

        pk[k].title = rd64(p);
        pk[k].version = rd32(p + 0x14);
        pk[k].kind = p[0x18];
        pk[k].meta_at = rd64(p + 0x20);
        pk[k].meta_size = rd32(p + 0x28);
        if (pk[k].kind == 0) {
            if (!game)
                game = &pk[k];
            if (!base_title && pk[k].title)
                base_title = pk[k].title;
        } else if (pk[k].kind == 1) {
            if (!update || pk[k].version > update->version)
                update = &pk[k];
            if (pk[k].title && (!update_title || pk[k].version >= update_ver)) {
                update_title = pk[k].title;
                update_ver = pk[k].version;
            }
        }
    }
    free(toc);
    if (!game && !update)
        return GS_EINVAL; /* added content only */
    use[0] = update ? update : game; /* the newest */
    use[1] = game ? game : update;   /* the base */
    for (u = 0; u < 2; u++) {
        nup_pkg *p = (nup_pkg *)use[u];

        if (p->meta || !p->meta_size || p->meta_size > FLOW_META_MAX)
            continue;
        p->meta = malloc(p->meta_size);
        if (p->meta && read_parts(fs, parts, nparts, p->meta_at, p->meta, p->meta_size)) {
            free(p->meta);
            p->meta = NULL;
        }
    }
    /* Facts are numbered from where the NPDM is (0 or 1). */
    for (k = 0; k < count && first < 0; k++)
        first = nup_first_fact(&pk[k]);
    if (first < 0)
        first = 0;
    if (base_title)
        *tid = base_title;
    else if (update_title)
        *tid = update_title & ~0xFFFull;
    for (u = 0; u < 2; u++) {
        const uint8_t *f;
        uint32_t n = 0;

        if (!*tid && (f = nup_fact(use[u], first + 0, &n)))
            *tid = gs_flow_npdm_id(f, n);
        if (title_size && !title[0] && (f = nup_fact(use[u], first + 4, &n)))
            text_fact(f, n, title, title_size);
        if (title_size && !title[0] && (f = nup_fact(use[u], first + 1, &n)) && n >= 0x3070 &&
            (n <= 0x3215 || f[0x3215] == 0)) {
            int lang;

            for (lang = 0; lang < 16 && !title[0]; lang++)
                text_fact(f + lang * 0x300, 0x200, title, title_size);
        }
        if (icon && !*icon && (f = nup_fact(use[u], first + 2, &n)) && n > 4 && f[0] == 0xFF && f[1] == 0xD8) {
            *icon = malloc(n);
            if (*icon) {
                memcpy(*icon, f, n);
                *icon_size = n;
            }
        }
    }
    for (u = 0; u < 2; u++) {
        free(use[u]->meta);
        ((nup_pkg *)use[u])->meta = NULL;
    }
    return GS_OK;
}

/* ---- names of parts ------------------------------------------------------- */

static long number_of(const char *s, size_t n)
{
    long v = 0;
    size_t k;

    if (n < 1 || n > 4)
        return -1;
    for (k = 0; k < n; k++) {
        if (s[k] < '0' || s[k] > '9')
            return -1;
        v = v * 10 + (s[k] - '0');
    }
    return v;
}

static long word_of(const char *s, size_t n)
{
    return n > 4 && !strncasecmp(s, "part", 4) ? number_of(s + 4, n - 4) : -1;
}

static int type_of_len(const char *s, size_t n)
{
    char buf[GS_NAME_MAX];

    if (n >= sizeof(buf))
        return GS_FLOW_FILE_NONE;
    memcpy(buf, s, n);
    buf[n] = '\0';
    return gs_flow_file_type(buf);
}

int gs_flow_part_name(const char *name, gs_flow_part *out)
{
    size_t n = strlen(name), s, e;
    const char *dot = strrchr(name, '.'), *end;
    long v;

    memset(out, 0, sizeof(*out));
    if (!n || n >= GS_NAME_MAX || name[0] == '.')
        return 0;
    if (!dot) {
        v = number_of(name, n);
        if (v < 0)
            return 0;
        out->kind = GS_FLOW_PART_BARE;
        out->index = (unsigned)v;
        out->type = GS_FLOW_FILE_NUP;
        return 1;
    }
    s = (size_t)(dot - name);
    e = n - s - 1;
    end = dot + 1;
    if ((v = number_of(end, e)) >= 0) {
        out->kind = GS_FLOW_PART_NUMBER;
        out->type = type_of_len(name, s);
    } else if ((v = word_of(end, e)) >= 0) {
        out->kind = GS_FLOW_PART_WORD;
        out->type = type_of_len(name, s);
    } else if (e >= 2 && e <= 3 && (out->type = type_of_len(name, s)) != GS_FLOW_FILE_NONE) {
        size_t k;

        v = 0;
        for (k = 0; k < e; k++) {
            if (end[k] < 'a' || end[k] > 'z')
                return 0;
            v = v * 26 + (end[k] - 'a');
        }
        out->kind = GS_FLOW_PART_LETTERS;
    } else if (e == 3 && end[2] >= '0' && end[2] <= '9' &&
               (!strncasecmp(end, "nu", 2) || !strncasecmp(end, "ns", 2) || !strncasecmp(end, "xc", 2))) {
        v = end[2] - '0';
        out->kind = GS_FLOW_PART_NUX;
        out->type = !strncasecmp(end, "nu", 2) ? GS_FLOW_FILE_NUP
                    : !strncasecmp(end, "ns", 2) ? GS_FLOW_FILE_NSP
                                                 : GS_FLOW_FILE_XCI;
    } else if (e == 3 && s && (out->type = gs_flow_file_type(name)) != GS_FLOW_FILE_NONE) {
        const char *mid = NULL, *c;
        size_t m;

        for (c = dot - 1; c >= name; c--) {
            if (*c == '.') {
                mid = c;
                break;
            }
        }
        if (!mid || mid == name)
            return 0;
        m = (size_t)(dot - mid - 1);
        if ((v = number_of(mid + 1, m)) >= 0)
            out->kind = GS_FLOW_PART_MID;
        else if ((v = word_of(mid + 1, m)) >= 0)
            out->kind = GS_FLOW_PART_MIDWORD;
        else
            return 0;
        memcpy(out->stem, name, (size_t)(mid - name));
        out->stem[mid - name] = '\0';
        out->index = (unsigned)v;
        return 1;
    } else {
        return 0;
    }
    memcpy(out->stem, name, s);
    out->stem[s] = '\0';
    out->index = (unsigned)v;
    return 1;
}

/* ---- the games on one side ------------------------------------------------ */

typedef struct ent_list {
    gs_dirent *items;
    size_t count, cap;
} ent_list;

static int ent_cb(void *user, const gs_dirent *e)
{
    ent_list *l = user;

    if (!strcmp(e->name, ".") || !strcmp(e->name, ".."))
        return 0;
    if (l->count == l->cap) {
        size_t cap = l->cap ? l->cap * 2 : 32;
        gs_dirent *n = realloc(l->items, cap * sizeof(*n));

        if (!n)
            return GS_ENOMEM;
        l->items = n;
        l->cap = cap;
    }
    l->items[l->count++] = *e;
    return 0;
}

static int list_ents(gs_vfs *fs, const char *dir, ent_list *out)
{
    int rc;

    memset(out, 0, sizeof(*out));
    rc = gs_vfs_list(fs, dir, ent_cb, out);
    if (rc) {
        free(out->items);
        memset(out, 0, sizeof(*out));
    }
    return rc;
}

static const gs_dirent *ent_find(const ent_list *l, const char *name)
{
    size_t i;

    for (i = 0; i < l->count; i++)
        if (!gs_strcasecmp(l->items[i].name, name))
            return &l->items[i];
    return NULL;
}

static gs_flow_item *add_item(gs_flow_items *l)
{
    if (l->count == l->cap) {
        size_t cap = l->cap ? l->cap * 2 : 16;
        gs_flow_item *n = realloc(l->items, cap * sizeof(*n));

        if (!n)
            return NULL;
        l->items = n;
        l->cap = cap;
    }
    memset(&l->items[l->count], 0, sizeof(l->items[0]));
    return &l->items[l->count++];
}

void gs_flow_items_free(gs_flow_items *l)
{
    free(l->items);
    memset(l, 0, sizeof(*l));
}

void gs_flow_item_name(const gs_flow_item *it, char *out, size_t size)
{
    if (it->tid) {
        char hex[17];

        gs_flow_tid_hex(it->tid, hex);
        snprintf(out, size, "%s%s", GS_FLOW_PREFIX, hex);
    } else {
        snprintf(out, size, "%s~%s", GS_FLOW_PREFIX, it->stem);
    }
}

static void set_names(gs_flow_item *it, const char *whole_name, const char *title)
{
    gs_flow_plain_name(it->stem, sizeof(it->stem), whole_name);
    gs_str_lower(it->stem);
    if (title && title[0])
        gs_strlcpy(it->label, title, sizeof(it->label));
    else
        gs_flow_plain_name(it->label, sizeof(it->label), whole_name);
}

static uint8_t *read_small(gs_vfs *fs, const char *path, size_t *size)
{
    uint8_t *data = NULL;

    if (gs_vfs_read_all(fs, path, FLOW_HEAD_MAX, &data, size))
        return NULL;
    return data;
}

/* An unpacked game folder: exefs/ and romfs.bin (or romfs/), info.txt. */
static int add_game_folder(gs_vfs *fs, const char *path, const char *name, const ent_list *in, gs_flow_items *out)
{
    gs_flow_item *it = add_item(out);
    char p[GS_PATH_MAX], title[GS_NAME_MAX] = "";
    const gs_dirent *e;
    uint8_t *data;
    size_t size;

    if (!it)
        return GS_ENOMEM;
    gs_strlcpy(it->path, path, sizeof(it->path));
    it->is_dir = true;
    gs_path_join(p, sizeof(p), path, "info.txt");
    if ((data = read_small(fs, p, &size))) {
        gs_flow_parse_info((const char *)data, size, &it->tid, title, sizeof(title));
        free(data);
    }
    if (!it->tid) {
        gs_path_join(p, sizeof(p), path, "exefs/main.npdm");
        if ((data = read_small(fs, p, &size))) {
            it->tid = gs_flow_npdm_id(data, size);
            free(data);
        }
    }
    if (!it->tid)
        it->tid = gs_flow_id_in_name(name);
    set_names(it, name, title);
    e = ent_find(in, "exefs");
    if (!e || !e->is_dir)
        gs_strlcpy(it->problem, "game folder: exefs/ missing", sizeof(it->problem));
    else if (!ent_find(in, "romfs.bin") && !((e = ent_find(in, "romfs")) && e->is_dir))
        gs_strlcpy(it->problem, "game folder: romfs.bin missing", sizeof(it->problem));
    return GS_OK;
}

typedef struct part_ref {
    unsigned index;
    const gs_dirent *e;
} part_ref;

static int cmp_parts(const void *a, const void *b)
{
    const part_ref *x = a, *y = b;

    return x->index < y->index ? -1 : x->index > y->index;
}

/* Problem of a set of parts: from 0 or 1, one after the other. */
static void check_parts(part_ref *parts, size_t n, bool one_is_whole, char *problem, size_t size)
{
    size_t k;

    qsort(parts, n, sizeof(*parts), cmp_parts);
    if (n == 1 && one_is_whole)
        return;
    if (parts[0].index > 1) {
        snprintf(problem, size, "part %u missing", parts[0].index - 1);
        return;
    }
    for (k = 1; k < n; k++) {
        if (parts[k].index == parts[k - 1].index) {
            snprintf(problem, size, "two files for part %u", parts[k].index);
            return;
        }
        if (parts[k].index != parts[k - 1].index + 1) {
            snprintf(problem, size, "part %u missing", parts[k - 1].index + 1);
            return;
        }
    }
    if (n == 1)
        snprintf(problem, size, "other parts missing");
}

/* The title id and title of a container in parts (sorted). */
static void read_container(gs_vfs *fs, const char *dir, int type, const part_ref *parts, size_t n,
                           uint64_t *tid, char *title, size_t title_size)
{
    gs_flow_part_file *files;
    size_t k;

    *tid = 0;
    title[0] = '\0';
    if (type == GS_FLOW_FILE_XCI || n > FLOW_PARTS_MAX)
        return; /* a game card's dump says nothing without the keys */
    files = calloc(n, sizeof(*files));
    if (!files)
        return;
    for (k = 0; k < n; k++) {
        gs_path_join(files[k].path, sizeof(files[k].path), dir, parts[k].e->name);
        files[k].size = parts[k].e->size;
    }
    if (type == GS_FLOW_FILE_NUP) {
        if (gs_flow_nup_read(fs, files, n, tid, title, title_size, NULL, NULL))
            GS_LOGW("flow: %s: not a NUP container this reads", files[0].path);
    } else if (type == GS_FLOW_FILE_NSP) {
        size_t want = (size_t)GS_MIN((uint64_t)FLOW_HEAD_MAX, files[0].size);
        uint8_t *head = malloc(want ? want : 1);

        if (head && want && gs_vfs_read_at(fs, files[0].path, 0, head, want) == GS_OK)
            *tid = gs_flow_base_id(gs_flow_nsp_id(head, want));
        free(head);
    }
    free(files);
}

/* A folder of nameless parts (00, 01, ...): the folder is one NUP. */
static int add_nameless(gs_vfs *fs, const char *path, const char *name, const ent_list *in, gs_flow_items *out)
{
    part_ref *parts = calloc(in->count ? in->count : 1, sizeof(*parts));
    char title[GS_NAME_MAX];
    gs_flow_item *it;
    size_t i, n = 0;

    if (!parts)
        return GS_ENOMEM;
    for (i = 0; i < in->count; i++) {
        gs_flow_part p;

        if (!in->items[i].is_dir && gs_flow_part_name(in->items[i].name, &p) && p.kind == GS_FLOW_PART_BARE) {
            parts[n].index = p.index;
            parts[n++].e = &in->items[i];
        }
    }
    it = add_item(out);
    if (!it) {
        free(parts);
        return GS_ENOMEM;
    }
    gs_strlcpy(it->path, path, sizeof(it->path));
    it->is_dir = true;
    check_parts(parts, n, true, it->problem, sizeof(it->problem));
    read_container(fs, path, GS_FLOW_FILE_NUP, parts, n, &it->tid, title, sizeof(title));
    if (!it->tid)
        it->tid = gs_flow_id_in_name(name);
    set_names(it, name, title);
    free(parts);
    return GS_OK;
}

typedef struct file_group {
    int kind, type;
    char stem[GS_NAME_MAX];
    part_ref *parts;
    size_t n;
} file_group;

static int scan_folder(gs_vfs *fs, const char *dir, int depth, gs_flow_items *out);

static int scan_subfolder(gs_vfs *fs, const char *path, const char *name, int depth, gs_flow_items *out)
{
    ent_list in;
    size_t i;
    int rc = list_ents(fs, path, &in);
    bool folder = false, bare = false;

    if (rc)
        return rc == GS_ENOENT ? GS_OK : rc;
    folder = ent_find(&in, "exefs") || ent_find(&in, "romfs.bin") || ent_find(&in, "romfs") ||
             ent_find(&in, "info.txt") || ent_find(&in, "direct.txt");
    for (i = 0; !folder && i < in.count; i++) {
        gs_flow_part p;

        if (!in.items[i].is_dir && gs_flow_part_name(in.items[i].name, &p) && p.kind == GS_FLOW_PART_BARE)
            bare = true;
    }
    if (folder)
        rc = add_game_folder(fs, path, name, &in, out);
    else if (bare)
        rc = add_nameless(fs, path, name, &in, out);
    else if (depth < FLOW_DEPTH_MAX)
        rc = scan_folder(fs, path, depth + 1, out);
    free(in.items);
    return rc;
}

static int scan_folder(gs_vfs *fs, const char *dir, int depth, gs_flow_items *out)
{
    ent_list in;
    file_group *groups = NULL;
    size_t i, g, ngroups = 0;
    int rc = list_ents(fs, dir, &in);

    if (rc)
        return rc == GS_ENOENT ? GS_OK : rc;
    for (i = 0; rc == GS_OK && i < in.count; i++) {
        const gs_dirent *e = &in.items[i];
        gs_flow_part p;
        char path[GS_PATH_MAX];

        if (e->name[0] == '.' || gs_has_suffix_ci(e->name, GS_TMP_EXT))
            continue;
        if (gs_path_join(path, sizeof(path), dir, e->name))
            continue;
        if (e->is_dir) {
            rc = scan_subfolder(fs, path, e->name, depth, out);
            continue;
        }
        if (!gs_flow_part_name(e->name, &p) || p.kind == GS_FLOW_PART_BARE || p.type == GS_FLOW_FILE_NONE) {
            memset(&p, 0, sizeof(p));
            p.type = gs_flow_file_type(e->name);
            if (p.type == GS_FLOW_FILE_NONE)
                continue; /* not a game's file */
            gs_strlcpy(p.stem, e->name, sizeof(p.stem));
        }
        for (g = 0; g < ngroups; g++)
            if (groups[g].kind == p.kind && groups[g].type == p.type && !gs_strcasecmp(groups[g].stem, p.stem))
                break;
        if (g == ngroups) {
            file_group *n = realloc(groups, (ngroups + 1) * sizeof(*n));

            if (!n) {
                rc = GS_ENOMEM;
                break;
            }
            groups = n;
            memset(&groups[g], 0, sizeof(groups[g]));
            groups[g].kind = p.kind;
            groups[g].type = p.type;
            gs_strlcpy(groups[g].stem, p.stem, sizeof(groups[g].stem));
            ngroups++;
        }
        {
            part_ref *n = realloc(groups[g].parts, (groups[g].n + 1) * sizeof(*n));

            if (!n) {
                rc = GS_ENOMEM;
                break;
            }
            groups[g].parts = n;
            n[groups[g].n].index = p.index;
            n[groups[g].n++].e = e;
        }
    }
    for (g = 0; rc == GS_OK && g < ngroups; g++) {
        file_group *gr = &groups[g];
        char whole[GS_NAME_MAX], title[GS_NAME_MAX], problem[96] = "";
        uint64_t tid = 0;
        size_t k;

        /* The whole file's name: "Game.nup" of "Game.nup.001" or "Game.nu0". */
        if (gr->kind == GS_FLOW_PART_NONE || gr->kind == GS_FLOW_PART_NUMBER || gr->kind == GS_FLOW_PART_WORD ||
            gr->kind == GS_FLOW_PART_LETTERS)
            gs_strlcpy(whole, gr->stem, sizeof(whole));
        else
            snprintf(whole, sizeof(whole), "%.240s%s", gr->stem, type_ext(gr->type));
        if (gr->kind != GS_FLOW_PART_NONE)
            check_parts(gr->parts, gr->n, gr->kind == GS_FLOW_PART_MID || gr->kind == GS_FLOW_PART_MIDWORD,
                        problem, sizeof(problem));
        read_container(fs, dir, gr->type, gr->parts, gr->n, &tid, title, sizeof(title));
        if (!tid)
            tid = gs_flow_id_in_name(whole);
        for (k = 0; k < gr->n; k++) {
            gs_flow_item *it = add_item(out);

            if (!it) {
                rc = GS_ENOMEM;
                break;
            }
            gs_path_join(it->path, sizeof(it->path), dir, gr->parts[k].e->name);
            it->size = gr->parts[k].e->size;
            it->tid = tid;
            set_names(it, whole, title);
            gs_strlcpy(it->problem, problem, sizeof(it->problem));
        }
    }
    for (g = 0; g < ngroups; g++)
        free(groups[g].parts);
    free(groups);
    free(in.items);
    return rc;
}

int gs_flow_find_items(gs_vfs *fs, gs_flow_items *out)
{
    int rc;

    memset(out, 0, sizeof(*out));
    rc = scan_folder(fs, GS_FLOW_GAMES, 0, out);
    if (rc)
        gs_flow_items_free(out);
    return rc;
}
