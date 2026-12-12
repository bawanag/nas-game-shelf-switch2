/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 *
 * Host compatibility: table lookups, log parsing and the check.
 */
#include <stdlib.h>
#include <string.h>

#include "../source/model/compat.h"
#include "test.h"

static void test_lookup(void)
{
    const gs_title_need *t;

    CHECK(gs_stack_of(0x0400c3f00006e000ull) == GS_STACK_NATIVE);
    CHECK(gs_stack_of(0x0100f43008c44000ull) == GS_STACK_LEGACY);
    CHECK(gs_stack_of(0x0005000000000000ull) == GS_STACK_UNKNOWN);
    t = gs_title_by_id(0x0400c3f00006e000ull);
    CHECK(t && t->gpu_mb == 192 && t->sysres_mb == 64);
    CHECK(gs_title_by_id(0) == NULL);
    CHECK_INT(gs_title_table_count, 25);

    t = gs_title_by_name("The Legend of Zelda: Ocarina of Time");
    CHECK(t && t->program_id == 0x0400486024dec000ull);
    t = gs_title_by_name("ゼルダの伝説 時のオカリナ");
    CHECK(t && t->program_id == 0x0400486024dec000ull);
    t = gs_title_by_name("Pokémon Legends: Z-A Nintendo Switch 2 Edition");
    CHECK(t && t->program_id == 0x0100f43008c44000ull);
    t = gs_title_by_name("Nintendo Switch 2 Welcome Tour");
    CHECK(t && t->gpu_mb == 64 && t->sysres_mb == 16);
    t = gs_title_by_name("MARIO KART WORLD");
    CHECK(t && t->gpu_mb == 192);
    CHECK(gs_title_by_name("Some Homebrew") == NULL);
    CHECK(gs_title_by_name("") == NULL);
    CHECK(gs_title_by_name(NULL) == NULL);
}

static void test_log(void)
{
    static const char log[] =
        "[nx2] the memory handed to this program: 3000 MB\n"
        "[nx2] memory for graphics in this program's name (\"remote memory\"): the title this was started over has 96 MB "
        "(10 in use); the game was made for 192 MB. THAT IS LESS: the game may end for lack of it.\n"
        "[nx2] memory the system keeps for a program's own mappings (\"system resource\"): the title this was started "
        "over has 48 MB; the game was made for 64 MB\n"
        "[nx2] memory for graphics in this program's name (\"remote memory\"): the title this was started over has 192 MB "
        "(3 in use); the game was made for 128 MB\n";
    gs_need n;

    CHECK(gs_need_from_log(log, sizeof(log) - 1, &n));
    CHECK(n.known);
    CHECK_INT(n.gpu_mb, 128); /* the last line wins */
    CHECK_INT(n.sysres_mb, 64);
    CHECK(n.stack == GS_STACK_UNKNOWN);
    /* Not cut at the end: a line without its newline still counts. */
    CHECK(gs_need_from_log(log, sizeof(log) - 2, &n) && n.gpu_mb == 128);
    CHECK(!gs_need_from_log("[nx2] nothing here\n", 19, &n));
    CHECK(!gs_need_from_log(NULL, 0, &n));

    CHECK(gs_need_from_table("Donkey Kong Bananza", "dkb", &n));
    CHECK(n.gpu_mb == 48 && n.sysres_mb == 0 && n.stack == GS_STACK_NATIVE);
    CHECK(gs_need_from_table("", "witcher3", &n) && n.gpu_mb == 64);
    CHECK(!gs_need_from_table("Unknown", "unknown", &n));
}

static void test_check(void)
{
    gs_host mkw, dkb, sonic, wonder, none;
    gs_need need;
    char why[160];

    gs_host_set(&mkw, 0x0400c3f00006e000ull, 192, 64);
    CHECK_STR(mkw.name, "Mario Kart World");
    gs_host_set(&dkb, 0x040074a01bf12000ull, 48, 0);
    gs_host_set(&sonic, 0x0400921025b32000ull, 1024, 0);
    gs_host_set(&wonder, 0x010015100b514000ull, 0, 16);
    gs_host_set(&none, 0x0400000000001000ull, 64, 16);
    CHECK_STR(none.name, "0400000000001000");

    /* Unknown on either side: no warning. */
    memset(&need, 0, sizeof(need));
    CHECK(gs_compat_check(&mkw, &need, why, sizeof(why)) == GS_COMPAT_UNKNOWN);

    /* Ocarina of Time (96/48). */
    CHECK(gs_need_from_table("Ocarina of Time", "", &need));
    CHECK(gs_compat_check(&mkw, &need, why, sizeof(why)) == GS_COMPAT_OK);
    CHECK(gs_compat_check(&dkb, &need, why, sizeof(why)) == GS_COMPAT_BAD);
    CHECK(strstr(why, "no system resource") != NULL);
    CHECK(gs_compat_check(&sonic, &need, why, sizeof(why)) == GS_COMPAT_BAD);
    CHECK(gs_compat_check(&wonder, &need, why, sizeof(why)) == GS_COMPAT_BAD);
    CHECK(strstr(why, "0400") != NULL);
    CHECK(gs_compat_check(&none, &need, why, sizeof(why)) == GS_COMPAT_WARN);
    CHECK(strstr(why, "GPU 64 < 96 MB") != NULL);

    /* Mario Kart World (192/64) over Ocarina of Time's 96/48: may crash. */
    gs_host_set(&none, 0x0400486024dec000ull, 96, 48);
    CHECK(gs_need_from_table("Mario Kart World", "", &need));
    CHECK(gs_compat_check(&none, &need, why, sizeof(why)) == GS_COMPAT_WARN);
    gs_host_set(&none, 0x0400486024dec000ull, 256, 48);
    CHECK(gs_compat_check(&none, &need, why, sizeof(why)) == GS_COMPAT_WARN);
    CHECK(strstr(why, "System resource 48 < 64 MB") != NULL);

    /* A Switch 2 Edition: right on a 0100 host, wrong on a native one. */
    CHECK(gs_need_from_table("Super Mario Bros. Wonder", "", &need));
    CHECK(gs_compat_check(&wonder, &need, why, sizeof(why)) == GS_COMPAT_OK);
    CHECK(gs_compat_check(&mkw, &need, why, sizeof(why)) == GS_COMPAT_BAD);

    /* From a log the stack is unknown: only the numbers count. */
    {
        static const char log[] = "(\"system resource\"): the title this was started over has 0 MB; the game was made for 16 MB\n";

        CHECK(gs_need_from_log(log, sizeof(log) - 1, &need));
        CHECK(gs_compat_check(&wonder, &need, why, sizeof(why)) == GS_COMPAT_OK);
        CHECK(gs_compat_check(&dkb, &need, why, sizeof(why)) == GS_COMPAT_BAD);
        CHECK(gs_compat_check(&mkw, &need, NULL, 0) == GS_COMPAT_OK);
    }
}

void test_compat(void)
{
    test_lookup();
    test_log();
    test_check();
}
