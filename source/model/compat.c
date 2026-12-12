/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 *
 * Host game compatibility: the measured table, log parsing and the check.
 */
#include "compat.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __SWITCH__
#include <switch.h>
#endif

#include "../core/strutil.h"

/* main.npdm of 25 titles, from r/switch2hacks "Host/donor game table for
 * kaiHEN / nx2-flow / nx2-relink" by u/ptichalouf1 (2026-11-26; the post
 * body was deleted later). GPU remote and system resource are ceilings the
 * kernel allows, not boot checks. Keys are matched against the normalised
 * NACP title (see norm()): ASCII lower case letters and digits, other ASCII
 * dropped, non-ASCII bytes kept. */
const gs_title_need gs_title_table[] = {
    {"Sonic Frontiers: Definitive Edition", 0x0400921025b32000ull, 1024, 0, 46,
     "sonicfrontiers|ソニックフロンティア|索尼克未知边境|索尼克未知邊境"},
    {"Mario Kart World", 0x0400c3f00006e000ull, 192, 64, 46,
     "mariokartworld|マリオカートワールド|马力欧赛车世界|瑪利歐賽車世界"},
    {"Cyberpunk 2077: Ultimate Edition", 0x0400ddb020648000ull, 128, 64, 43,
     "cyberpunk2077|サイバーパンク2077|赛博朋克2077|電馭叛客2077"},
    {"Kirby Air Riders", 0x040077201be50000ull, 128, 32, 46, "kirbyairriders|カービィのエアライダー|卡比飞天赛车|卡比飛天賽車"},
    {"PRAGMATA", 0x0400c76024710000ull, 128, 20, 46, "pragmata|プラグマタ"},
    {"Nintendo GameCube - Nintendo Classics", 0x040029a01d3e0000ull, 128, 16, 46,
     "gamecube|ゲームキューブ"},
    {"Fire Emblem: Fortune's Weave", 0x04007ef01f8ae000ull, 96, 64, 46, "fortunesweave"},
    {"The Legend of Zelda: Ocarina of Time", 0x0400486024dec000ull, 96, 48, 46,
     "ocarinaoftime|時のオカリナ|时之笛|時之笛"},
    {"Splatoon Raiders", 0x0400380020056000ull, 96, 32, 46, "splatoonraiders|スプラトゥーンレイダース"},
    {"The Elder Scrolls V: Skyrim Anniversary Edition", 0x04008c6024bb4000ull, 96, 8, 46,
     "skyrim|スカイリム|上古卷轴5|上古卷軸5"},
    {"The Witcher 3: Wild Hunt - Remastered", 0x040012f028bc2000ull, 64, 64, 46,
     "witcher3|ウィッチャー3|巫师3|巫師3"},
    {"Mario Tennis Fever", 0x0400d4201c6ea000ull, 64, 32, 46, "mariotennisfever|マリオテニスフィーバー"},
    {"Nintendo Switch Sports Resort", 0x04008e001f098000ull, 64, 32, 46, "switchsportsresort"},
    {"Orbitals", 0x040004f027560000ull, 64, 20, 46, "orbitals"},
    {"Yoshi and the Mysterious Book", 0x0400245021d2c000ull, 64, 20, 46, "yoshiandthemysteriousbook|mysteriousbook"},
    {"Fallout 4 Anniversary Edition", 0x0400b7a02454a000ull, 64, 16, 46,
     "fallout4|フォールアウト4|辐射4|異塵餘生4"},
    {"Nintendo Switch 2 Welcome Tour", 0x040057c02159a000ull, 64, 16, 46,
     "welcometour|ひみつ展|欢迎之旅|歡迎之旅"},
    {"Star Fox", 0x0400e88025b1a000ull, 64, 16, 46, "starfox|スターフォックス|星际火狐|星際火狐"},
    {"Minecraft (Switch 2 Edition)", 0x04008a90274ec000ull, 64, 16, 46, "minecraft|マインクラフト|我的世界"},
    {"Hyrule Warriors: Age of Imprisonment", 0x04003f40232de000ull, 64, 0, 46,
     "ageofimprisonment|封印戦記|封印战记"},
    {"Pokemon Pokopia", 0x0400a3a01ee4c000ull, 64, 0, 46, "pokopia|ぽこあポケモン"},
    {"Donkey Kong Bananza", 0x040074a01bf12000ull, 48, 0, 46,
     "donkeykongbananza|ドンキーコングバナンザ|咚奇刚蕉力全开|咚奇剛蕉力全開"},
    {"Pokemon Legends: Z-A (Switch 2 Ed.)", 0x0100f43008c44000ull, 0, 16, 49,
     "legendsza|レジェンズza|传说za|傳說za"},
    {"Super Mario Bros. Wonder (Switch 2 Ed.)", 0x010015100b514000ull, 0, 16, 49,
     "mariobroswonder|マリオブラザーズワンダー|马力欧兄弟惊奇|瑪利歐兄弟驚奇"},
    {"Metroid Prime 4: Beyond (Switch 2 Ed.)", 0x010019a01e2f2000ull, 0, 0, 49,
     "metroidprime4|メトロイドプライム4|银河战士prime4|密特罗德prime4"},
};
const size_t gs_title_table_count = sizeof(gs_title_table) / sizeof(gs_title_table[0]);

gs_stack gs_stack_of(uint64_t id)
{
    switch (id >> 48) {
    case 0x0400:
        return GS_STACK_NATIVE;
    case 0x0100:
        return GS_STACK_LEGACY;
    default:
        return GS_STACK_UNKNOWN;
    }
}

const gs_title_need *gs_title_by_id(uint64_t id)
{
    size_t i;

    if (!id)
        return NULL;
    for (i = 0; i < gs_title_table_count; i++)
        if (gs_title_table[i].program_id == id)
            return &gs_title_table[i];
    return NULL;
}

/* ASCII letters lowered, digits kept, other ASCII dropped; UTF-8 kept
 * except the ideographic space, the middle dot and full-width colon. */
static void norm(const char *s, char *out, size_t size)
{
    const unsigned char *p = (const unsigned char *)s;
    size_t n = 0;

    while (*p && n + 1 < size) {
        if (p[0] == 0xE3 && p[1] == 0x80 && p[2] == 0x80) { /* U+3000 */
            p += 3;
        } else if (p[0] == 0xE3 && p[1] == 0x83 && p[2] == 0xBB) { /* U+30FB */
            p += 3;
        } else if (p[0] == 0xEF && p[1] == 0xBC && p[2] == 0x9A) { /* U+FF1A */
            p += 3;
        } else if (*p >= 0x80) {
            out[n++] = (char)*p++;
        } else if (*p >= 'A' && *p <= 'Z') {
            out[n++] = (char)(*p++ - 'A' + 'a');
        } else if ((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9')) {
            out[n++] = (char)*p++;
        } else {
            p++;
        }
    }
    out[n] = '\0';
}

const gs_title_need *gs_title_by_name(const char *title)
{
    char t[600];
    const gs_title_need *best = NULL;
    size_t best_len = 0, i;

    if (!title || !*title)
        return NULL;
    norm(title, t, sizeof(t));
    for (i = 0; i < gs_title_table_count; i++) {
        const char *k = gs_title_table[i].keys;

        while (*k) {
            const char *e = strchr(k, '|');
            size_t len = e ? (size_t)(e - k) : strlen(k);
            char key[96];

            if (len && len < sizeof(key)) {
                memcpy(key, k, len);
                key[len] = '\0';
                if (len > best_len && strstr(t, key)) {
                    best = &gs_title_table[i];
                    best_len = len;
                }
            }
            k += len;
            if (*k == '|')
                k++;
        }
    }
    return best;
}

void gs_host_set(gs_host *h, uint64_t id, int gpu_mb, int sysres_mb)
{
    const gs_title_need *t = gs_title_by_id(id);

    memset(h, 0, sizeof(*h));
    h->known = true;
    h->program_id = id;
    h->gpu_mb = gpu_mb;
    h->sysres_mb = sysres_mb;
    if (t)
        gs_strlcpy(h->name, t->name, sizeof(h->name));
    else
        snprintf(h->name, sizeof(h->name), "%016llx", (unsigned long long)id);
}

void gs_host_query(gs_host *h)
{
    memset(h, 0, sizeof(*h));
#ifdef __SWITCH__
    {
        u64 id = 0, gpu = 0, sysres = 0;

        /* hbmenu runs in the host's process: these are the host's own. */
        if (R_FAILED(svcGetInfo(&id, InfoType_ProgramId, CUR_PROCESS_HANDLE, 0)))
            return;
        if (R_FAILED(svcGetInfo(&gpu, 31, CUR_PROCESS_HANDLE, 0))) /* remote (GPU) memory total */
            gpu = 0;
        if (R_FAILED(svcGetInfo(&sysres, 16, CUR_PROCESS_HANDLE, 0))) /* system resource size */
            sysres = 0;
        gs_host_set(h, id, (int)(gpu >> 20), (int)(sysres >> 20));
    }
#else
    {
        /* For development on a PC: GS_HOST="0400c3f00006e000" or "id:gpu:sysres". */
        const char *e = getenv("GS_HOST");
        unsigned long long id;
        int gpu = -1, sysres = -1;
        const gs_title_need *t;

        if (!e || sscanf(e, "%llx:%d:%d", &id, &gpu, &sysres) < 1)
            return;
        t = gs_title_by_id(id);
        if (gpu < 0)
            gpu = t ? t->gpu_mb : 0;
        if (sysres < 0)
            sysres = t ? t->sysres_mb : 0;
        gs_host_set(h, id, gpu, sysres);
    }
#endif
}

/* The number after the last "the game was made for " on lines with tag. */
static bool last_made_for(const char *text, size_t len, const char *tag, int *out)
{
    static const char made[] = "the game was made for ";
    const char *end = text + len, *p = text;
    bool found = false;

    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        const char *le = nl ? nl : end;
        size_t ll = (size_t)(le - p);
        char line[512];

        if (ll < sizeof(line)) {
            const char *m;

            memcpy(line, p, ll);
            line[ll] = '\0';
            if (strstr(line, tag) && (m = strstr(line, made))) {
                char *q;
                long v = strtol(m + sizeof(made) - 1, &q, 10);

                if (q != m + sizeof(made) - 1 && v >= 0 && v <= 65536) {
                    *out = (int)v;
                    found = true;
                }
            }
        }
        p = nl ? nl + 1 : end;
    }
    return found;
}

bool gs_need_from_log(const char *text, size_t len, gs_need *n)
{
    int gpu = 0, sysres = 0;
    bool g, s;

    if (!text)
        return false;
    g = last_made_for(text, len, "(\"remote memory\")", &gpu);
    s = last_made_for(text, len, "(\"system resource\")", &sysres);
    if (!g && !s)
        return false;
    memset(n, 0, sizeof(*n));
    n->known = true;
    n->gpu_mb = gpu;   /* no line: the port was built without it, 0 */
    n->sysres_mb = sysres;
    gs_strlcpy(n->source, "its nx2-relink log", sizeof(n->source));
    return true;
}

bool gs_need_from_table(const char *title, const char *name, gs_need *n)
{
    const gs_title_need *t = gs_title_by_name(title);

    if (!t)
        t = gs_title_by_name(name);
    if (!t)
        return false;
    memset(n, 0, sizeof(*n));
    n->known = true;
    n->gpu_mb = t->gpu_mb;
    n->sysres_mb = t->sysres_mb;
    n->stack = gs_stack_of(t->program_id);
    snprintf(n->source, sizeof(n->source), "table: %s", t->name);
    return true;
}

gs_compat gs_compat_check(const gs_host *h, const gs_need *n, char *why, size_t why_size)
{
    gs_stack hs;
    char dummy[4];

    if (!why || !why_size) {
        why = dummy;
        why_size = sizeof(dummy);
    }
    why[0] = '\0';
    if (!h || !n || !h->known || !n->known)
        return GS_COMPAT_UNKNOWN;
    hs = gs_stack_of(h->program_id);
    if (n->stack == GS_STACK_NATIVE && hs == GS_STACK_LEGACY) {
        snprintf(why, why_size, "Native Switch 2 game (0400...) on a Switch 2 Edition host (0100...): missing services");
        return GS_COMPAT_BAD;
    }
    if (n->stack == GS_STACK_LEGACY && hs == GS_STACK_NATIVE) {
        snprintf(why, why_size, "Switch 2 Edition (0100...) on a native host (0400...): missing services");
        return GS_COMPAT_BAD;
    }
    if (n->sysres_mb > 0 && h->sysres_mb == 0) {
        snprintf(why, why_size, "Host has no system resource, game needs %d MB: likely fails at start", n->sysres_mb);
        return GS_COMPAT_BAD;
    }
    if (n->gpu_mb > 0 && h->gpu_mb == 0) {
        snprintf(why, why_size, "Host has no GPU remote memory, game needs %d MB: likely fails", n->gpu_mb);
        return GS_COMPAT_BAD;
    }
    if (h->gpu_mb < n->gpu_mb && h->sysres_mb < n->sysres_mb) {
        snprintf(why, why_size, "GPU %d < %d MB, system resource %d < %d MB: may crash", h->gpu_mb, n->gpu_mb,
                 h->sysres_mb, n->sysres_mb);
        return GS_COMPAT_WARN;
    }
    if (h->gpu_mb < n->gpu_mb) {
        snprintf(why, why_size, "GPU memory %d < %d MB: may crash in heavy scenes", h->gpu_mb, n->gpu_mb);
        return GS_COMPAT_WARN;
    }
    if (h->sysres_mb < n->sysres_mb) {
        snprintf(why, why_size, "System resource %d < %d MB: may fail when it maps memory", h->sysres_mb, n->sysres_mb);
        return GS_COMPAT_WARN;
    }
    return GS_COMPAT_OK;
}
