/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 */
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../source/core/md5.h"
#include "../source/core/strutil.h"
#include "../source/model/config.h"
#include "../source/vfs/vfs.h"
#include "../source/model/game.h"
#include "../source/model/launch.h"
#include "../source/model/manifest.h"
#include "../source/model/nro.h"
#include "fakegame.h"
#include "test.h"

int g_failures;

static void md5_str(const char *s, char out[33])
{
    gs_md5 m;
    uint8_t d[16];

    gs_md5_init(&m);
    gs_md5_update(&m, s, strlen(s));
    gs_md5_final(&m, d);
    gs_md5_hex(d, out);
}

static void test_md5(void)
{
    char hex[33];
    gs_md5 m;
    uint8_t d[16];
    char buf[1000];
    size_t i;

    md5_str("", hex);
    CHECK_STR(hex, "d41d8cd98f00b204e9800998ecf8427e");
    md5_str("abc", hex);
    CHECK_STR(hex, "900150983cd24fb0d6963f7d28e17f72");
    md5_str("12345678901234567890123456789012345678901234567890123456789012345678901234567890", hex);
    CHECK_STR(hex, "57edf4a22be3c955ac49da2e2107b67a");
    /* Feeding in odd pieces gives the same digest as one call. */
    memset(buf, 'a', sizeof(buf));
    gs_md5_init(&m);
    for (i = 0; i < sizeof(buf); i += 7)
        gs_md5_update(&m, buf + i, GS_MIN((size_t)7, sizeof(buf) - i));
    gs_md5_final(&m, d);
    gs_md5_hex(d, hex);
    {
        char one[33];
        gs_md5 m2;

        gs_md5_init(&m2);
        gs_md5_update(&m2, buf, sizeof(buf));
        gs_md5_final(&m2, d);
        gs_md5_hex(d, one);
        CHECK_STR(hex, one);
    }
}

static void test_strutil(void)
{
    char b[64];

    gs_path_join(b, sizeof(b), "a/", "/b");
    CHECK_STR(b, "a/b");
    gs_path_join(b, sizeof(b), "", "b");
    CHECK_STR(b, "b");
    gs_path_dir(b, sizeof(b), "x/y/z.nro");
    CHECK_STR(b, "x/y");
    CHECK_STR(gs_path_base("x/y/z.nro"), "z.nro");
    CHECK(gs_has_suffix_ci("Game.NRO", ".nro"));
    CHECK(gs_strcasecmp("Zelda", "zELDA") == 0);
    gs_format_size(b, sizeof(b), 12300000000ULL);
    CHECK_STR(b, "12.3 GB");
    CHECK(gs_strlcpy(b, "0123456789", 4) != 0);
}

static void test_url(void)
{
    gs_remote_config c;

    memset(&c, 0, sizeof(c));
    c.type = GS_REMOTE_SMB;
    strcpy(c.url, "\\\\192.168.1.2\\games\\NS2\\");
    CHECK_INT(gs_remote_parse_url(&c), GS_OK);
    CHECK_STR(c.host, "192.168.1.2");
    CHECK_STR(c.share, "games");
    CHECK_STR(c.path, "NS2");

    strcpy(c.url, "smb://nas/share");
    CHECK_INT(gs_remote_parse_url(&c), GS_OK);
    CHECK_STR(c.share, "share");
    CHECK_STR(c.path, "");

    strcpy(c.url, "smb://nas/share//a///b/");
    CHECK_INT(gs_remote_parse_url(&c), GS_OK);
    CHECK_STR(c.path, "a/b");

    strcpy(c.url, "smb://nas");
    CHECK_INT(gs_remote_parse_url(&c), GS_EINVAL);
    strcpy(c.url, "smb://nas/s/../x");
    CHECK_INT(gs_remote_parse_url(&c), GS_EINVAL);
    strcpy(c.url, "smb://user@nas/s");
    CHECK_INT(gs_remote_parse_url(&c), GS_EINVAL);
    strcpy(c.url, "ftp://nas/s");
    CHECK_INT(gs_remote_parse_url(&c), GS_EINVAL);

    c.type = GS_REMOTE_FTP;
    strcpy(c.url, "ftp://10.0.0.1:2121/pub/ns2");
    CHECK_INT(gs_remote_parse_url(&c), GS_OK);
    CHECK_STR(c.host, "10.0.0.1");
    CHECK_INT(c.port, 2121);
    CHECK_STR(c.path, "pub/ns2");
}

static void test_obfuscate(void)
{
    char o[256], p[128];

    CHECK_INT(gs_obfuscate("s3cr€t pass", o, sizeof(o)), GS_OK);
    CHECK(strstr(o, "s3cr") == NULL);
    CHECK_INT(gs_deobfuscate(o, p, sizeof(p)), GS_OK);
    CHECK_STR(p, "s3cr€t pass");
    CHECK_INT(gs_deobfuscate("plain", p, sizeof(p)), GS_EINVAL);
}

char g_tmp[256];
void test_sync(void);
void test_delete(void);
void test_reupload(void);
void test_space_plan(void);
void test_space_runtime(void);
void test_compat(void);
void test_ftpd(void);
void test_flow(void);

static void test_launch(void)
{
    gs_launch_input in = {GS_STATE_COMPLETE, "Alpha.nro", false, false};
    char path[GS_LAUNCH_PATH_MAX], why[160], longname[600];

    CHECK(gs_launch_path(path, sizeof(path), "Alpha.nro") == GS_OK);
    CHECK(!strcmp(path, "sdmc:/switch/nx2-relink/Alpha.nro"));
    CHECK(gs_launch_path(path, sizeof(path), "") == GS_EINVAL);
    CHECK(gs_launch_path(path, sizeof(path), "../x.nro") == GS_EINVAL);
    memset(longname, 'a', sizeof(longname) - 1);
    longname[sizeof(longname) - 1] = '\0';
    CHECK(gs_launch_path(path, sizeof(path), longname) == GS_EINVAL);

    setenv("GS_LAUNCH", "1", 1);
    CHECK(gs_launch_allowed(&in, why, sizeof(why)));
    in.syncing = true;
    CHECK(!gs_launch_allowed(&in, why, sizeof(why)) && strstr(why, "sync"));
    in.syncing = false;
    in.ftp_writing = true;
    CHECK(!gs_launch_allowed(&in, why, sizeof(why)) && strstr(why, "FTP"));
    in.ftp_writing = false;
    in.local = GS_STATE_DAMAGED;
    CHECK(!gs_launch_allowed(&in, why, sizeof(why)) && strstr(why, "complete"));
    in.local = GS_STATE_COMPLETE;
    in.nro = "";
    CHECK(!gs_launch_allowed(&in, why, sizeof(why)) && strstr(why, ".nro"));
    in.nro = "Alpha.nro";
    unsetenv("GS_LAUNCH");
    CHECK(!gs_launch_allowed(&in, why, sizeof(why)) && strstr(why, "console"));
    {
        gs_launch_cmd cmd, empty;

        memset(&empty, 0, sizeof(empty));
        CHECK(gs_launch_nro_cmd(&cmd, "Alpha.nro") == GS_OK);
        CHECK(!strcmp(cmd.path, "sdmc:/switch/nx2-relink/Alpha.nro"));
        CHECK(!strcmp(cmd.argv, "\"sdmc:/switch/nx2-relink/Alpha.nro\""));
        CHECK(gs_launch_set(&cmd) == GS_OK);
        CHECK(gs_launch_nro_cmd(&cmd, "") == GS_EINVAL);
        CHECK(gs_launch_set(&empty) == GS_EINVAL);
    }
}

static void test_launch_flow(void)
{
    gs_launch_flow_input in = {GS_STATE_COMPLETE, "nx2-flow/games/A b.nup", "", true, false, false};
    gs_launch_cmd cmd;
    char why[160], room[8];

    CHECK(gs_launch_flow_cmd(&cmd, "nx2-flow/games/A b.nup", "sdmc:/switch/nasgameshelf.nro", "") == GS_OK);
    CHECK_STR(cmd.path, "sdmc:/switch/nx2-flow/nx2-game.nro");
    CHECK_STR(cmd.argv, "\"sdmc:/switch/nx2-flow/nx2-game.nro\" \"sdmc:/nx2-flow/games/A b.nup\" "
                        "\"menu=sdmc:/switch/nasgameshelf.nro\"");
    CHECK(gs_launch_flow_cmd(&cmd, "nx2-flow/games/A", "sdmc:/s.nro", "512") == GS_OK);
    CHECK(strstr(cmd.argv, "\"menu=sdmc:/s.nro\" \"room=512\"") != NULL);
    CHECK(gs_launch_flow_cmd(&cmd, "nx2-flow/games/A\".nup", "sdmc:/s.nro", "") == GS_EINVAL);
    CHECK(gs_launch_flow_cmd(&cmd, "", "sdmc:/s.nro", "") == GS_EINVAL);
    CHECK(!cmd.path[0]);

    gs_launch_cfg_room("modset=x\nroom=768\n", room, sizeof(room));
    CHECK_STR(room, "768");
    gs_launch_cfg_room(" room = 256 \r\nmemory=4096", room, sizeof(room));
    CHECK_STR(room, "256");
    gs_launch_cfg_room("room=\nrooms=5\nroom=12x\n", room, sizeof(room));
    CHECK_STR(room, "");
    gs_launch_cfg_room("", room, sizeof(room));
    CHECK_STR(room, "");

    CHECK_STR(gs_launch_self(), GS_LAUNCH_SELF_DEFAULT);
    gs_launch_set_self("not a path");
    CHECK_STR(gs_launch_self(), GS_LAUNCH_SELF_DEFAULT);
    gs_launch_set_self("sdmc:/switch/shelf/nasgameshelf.nro");
    CHECK_STR(gs_launch_self(), "sdmc:/switch/shelf/nasgameshelf.nro");
    gs_launch_set_self(GS_LAUNCH_SELF_DEFAULT);

    setenv("GS_LAUNCH", "1", 1);
    CHECK(gs_launch_flow_allowed(&in, why, sizeof(why)));
    in.loader = false;
    CHECK(!gs_launch_flow_allowed(&in, why, sizeof(why)) && strstr(why, "nx2-game.nro"));
    in.loader = true;
    in.blocked = "nx2-flow is in LayeredFS mode";
    CHECK(!gs_launch_flow_allowed(&in, why, sizeof(why)) && strstr(why, "LayeredFS"));
    in.blocked = NULL;
    in.target = "";
    CHECK(!gs_launch_flow_allowed(&in, why, sizeof(why)) && strstr(why, "file"));
    in.target = "x.nup";
    in.local = GS_STATE_RESIDUAL;
    CHECK(!gs_launch_flow_allowed(&in, why, sizeof(why)) && strstr(why, "complete"));
    in.local = GS_STATE_COMPLETE;
    in.syncing = true;
    CHECK(!gs_launch_flow_allowed(&in, why, sizeof(why)) && strstr(why, "sync"));
    unsetenv("GS_LAUNCH");
}

static void test_config(void)
{
    char path[300];
    gs_config a, b;

    snprintf(path, sizeof(path), "%s/cfg/config.json", g_tmp);
    CHECK_INT(gs_config_load(&a, path), GS_ENOENT);
    CHECK(!a.configured);
    CHECK(a.device_id[0]);
    a.configured = true;
    a.remote.type = GS_REMOTE_SMB;
    strcpy(a.remote.url, "\\\\nas\\games\\ns2");
    strcpy(a.remote.username, "u");
    strcpy(a.remote.password, "pw-123");
    CHECK_INT(gs_config_save(&a, path), GS_OK);
    CHECK_INT(gs_config_load(&b, path), GS_OK);
    CHECK(b.configured);
    CHECK_STR(b.remote.password, "pw-123");
    CHECK_STR(b.remote.share, "games");
    CHECK_STR(b.device_id, a.device_id);
    {
        gs_vfs *fs = gs_vfs_posix_create("");
        uint8_t *data;
        size_t n;

        CHECK_INT(gs_vfs_read_all(fs, path, 65536, &data, &n), GS_OK);
        CHECK(strstr((char *)data, "pw-123") == NULL);
        free(data);
        gs_vfs_destroy(fs);
    }
}

static void test_posix_vfs(void)
{
    gs_vfs *fs = gs_vfs_posix_create(g_tmp);
    gs_dirent st;
    uint8_t *data;
    size_t n;
    char buf[8];

    CHECK(fs != NULL);
    CHECK_INT(gs_vfs_mkdirs(fs, "a/b/c"), GS_OK);
    CHECK_INT(gs_vfs_mkdirs(fs, "a/b/c"), GS_OK);
    CHECK_INT(gs_vfs_write_all(fs, "a/b/c/f.txt", "hello", 5), GS_OK);
    CHECK_INT(gs_vfs_write_all(fs, "a/b/c/f.txt", "hello!", 6), GS_OK);
    CHECK(!gs_vfs_exists(fs, "a/b/c/f.txt.gshelf.tmp"));
    CHECK_INT(gs_vfs_stat(fs, "a/b/c/f.txt", &st), GS_OK);
    CHECK_INT(st.size, 6);
    CHECK_INT(gs_vfs_read_at(fs, "a/b/c/f.txt", 2, buf, 3), GS_OK);
    CHECK(memcmp(buf, "llo", 3) == 0);
    CHECK_INT(gs_vfs_read_all(fs, "a/b/c/f.txt", 100, &data, &n), GS_OK);
    CHECK_INT(n, 6);
    free(data);
    CHECK_INT(gs_vfs_write_all(fs, "x.txt", "", 0), GS_OK);
    CHECK_INT(gs_vfs_rename(fs, "x.txt", "a/b/c/f.txt"), GS_EEXIST);
    CHECK_INT(gs_vfs_move(fs, "x.txt", "t/1/x.txt"), GS_OK);
    CHECK(gs_vfs_exists(fs, "t/1/x.txt"));
    CHECK_INT(gs_vfs_rmtree(fs, "a"), GS_OK);
    CHECK_INT(gs_vfs_rmtree(fs, "t"), GS_OK);
    CHECK(!gs_vfs_exists(fs, "a"));
    CHECK_INT(gs_vfs_stat(fs, "nope", &st), GS_ENOENT);
    gs_vfs_destroy(fs);
}

static void test_nro(void)
{
    gs_vfs *fs = gs_vfs_posix_create(g_tmp);
    gs_nro_info info;
    uint8_t *b;
    size_t n;

    b = fake_nro("Welcome Tour", "1.2.3", &n);
    CHECK_INT(gs_vfs_write_all(fs, "t.nro", b, n), GS_OK);
    free(b);
    CHECK_INT(gs_nro_read(fs, "t.nro", &info), GS_OK);
    CHECK_STR(info.title, "Welcome Tour");
    CHECK_STR(info.version, "1.2.3");
    CHECK_INT(info.icon_size, 64);
    CHECK(info.icon && info.icon[0] == 0xFF && info.icon[1] == 0xD8);
    gs_nro_info_free(&info);
    CHECK_INT(gs_vfs_write_all(fs, "bad.nro", "nope", 4), GS_OK);
    CHECK_INT(gs_nro_read(fs, "bad.nro", &info), GS_EINVAL);
    gs_vfs_remove(fs, "t.nro");
    gs_vfs_remove(fs, "bad.nro");
    gs_vfs_destroy(fs);
}

static void test_manifest(void)
{
    gs_manifest *a = gs_manifest_new("Zelda"), *b;
    gs_vfs *fs = gs_vfs_posix_create(g_tmp);
    char *json;

    gs_manifest_set(a, "switch/nx2-relink/Zelda.nro", 10, "aa");
    gs_manifest_set(a, "nx2-relink/Zelda/romfs.bin.00", 4294901760ULL, "bb");
    gs_manifest_set(a, "nx2-relink/Zelda/save/s.bin", 5, "cc");
    CHECK(gs_manifest_is_content("switch/nx2-relink/Zelda.nro"));
    CHECK(gs_manifest_is_content("nx2-relink/Zelda/romfs.bin.00"));
    CHECK(gs_manifest_is_content("nx2-relink/Zelda/mods/a/b.txt"));
    CHECK(!gs_manifest_is_content("nx2-relink/Zelda/save/s.bin"));
    CHECK(!gs_manifest_is_content("nx2-relink/Zelda/log.txt"));
    CHECK(gs_manifest_is_content("nx2-relink/Zelda/modules.bin"));
    CHECK(!gs_manifest_is_content("nx2-relink/Zelda/running"));
    json = gs_manifest_to_json(a);
    b = gs_manifest_from_json(json, strlen(json));
    free(json);
    CHECK(b && b->count == 3);
    CHECK_INT(gs_manifest_find(b, "NX2-RELINK/zelda/ROMFS.BIN.00")->size, 4294901760ULL);
    CHECK(gs_manifest_same_content(a, b));
    gs_manifest_set(b, "nx2-relink/Zelda/save/s.bin", 6, "dd");
    CHECK(gs_manifest_same_content(a, b)); /* saves do not count */
    gs_manifest_set(b, "nx2-relink/Zelda/romfs.bin.00", 4294901760ULL, "ee");
    CHECK(!gs_manifest_same_content(a, b));
    CHECK_INT(gs_manifest_save(fs, "m", a), GS_OK);
    CHECK(gs_vfs_exists(fs, "m/zelda.json"));
    gs_manifest_free(b);
    CHECK_INT(gs_manifest_load(fs, "m", "ZELDA", &b), GS_OK);
    CHECK(b && b->count == 3);
    gs_manifest_free(b);
    CHECK_INT(gs_manifest_load(fs, "m", "none", &b), GS_ENOENT);
    gs_vfs_rmtree(fs, "m");
    gs_manifest_free(a);
    gs_vfs_destroy(fs);
}

static gs_state state_of(gs_game_list *l, const char *name, int side)
{
    gs_game *g = gs_game_list_find(l, name);

    return g ? g->side[side].state : GS_STATE_ABSENT;
}

static void test_scan(void)
{
    char root[300], rroot[300];
    gs_vfs *lfs, *rfs;
    gs_game_list l = {0};
    gs_game *g;

    snprintf(root, sizeof(root), "%s/sd", g_tmp);
    snprintf(rroot, sizeof(rroot), "%s/nas", g_tmp);
    mkdir(root, 0777);
    mkdir(rroot, 0777);
    lfs = gs_vfs_posix_create(root);
    rfs = gs_vfs_posix_create(rroot);

    CHECK_INT(gs_scan_side(&l, GS_SIDE_LOCAL, lfs, GS_LOCAL_MANIFESTS), GS_OK);
    CHECK_INT(l.count, 0);

    CHECK_INT(fake_game(lfs, "Alpha", 0, 100), GS_OK);
    CHECK_INT(fake_game(lfs, "Beta", 3, 50), GS_OK);
    CHECK_INT(fake_game(lfs, "Gap", 3, 10), GS_OK);
    gs_vfs_remove(lfs, "nx2-relink/Gap/romfs.bin.01");
    CHECK_INT(fake_game(lfs, "OnlyNro", 0, 10), GS_OK);
    gs_vfs_rmtree(lfs, "nx2-relink/OnlyNro");
    CHECK_INT(fake_game(lfs, "Resid", 0, 10), GS_OK);
    gs_vfs_remove(lfs, "switch/nx2-relink/Resid.nro");
    gs_vfs_remove(lfs, "nx2-relink/Resid/romfs.bin");
    CHECK_INT(fake_game(rfs, "alpha", 0, 100), GS_OK);
    CHECK_INT(fake_game(rfs, "Remote1", 2, 30), GS_OK);

    CHECK_INT(gs_scan_side(&l, GS_SIDE_LOCAL, lfs, GS_LOCAL_MANIFESTS), GS_OK);
    CHECK_INT(gs_scan_side(&l, GS_SIDE_REMOTE, rfs, GS_REMOTE_MANIFESTS), GS_OK);
    CHECK_INT(l.count, 6);
    CHECK_INT(state_of(&l, "Alpha", 0), GS_STATE_COMPLETE);
    CHECK_INT(state_of(&l, "Alpha", 1), GS_STATE_COMPLETE);
    CHECK_INT(state_of(&l, "Beta", 0), GS_STATE_COMPLETE);
    CHECK_INT(state_of(&l, "Gap", 0), GS_STATE_DAMAGED);
    CHECK_INT(state_of(&l, "OnlyNro", 0), GS_STATE_DAMAGED);
    CHECK_INT(state_of(&l, "Resid", 0), GS_STATE_RESIDUAL);
    CHECK_INT(state_of(&l, "Remote1", 1), GS_STATE_COMPLETE);
    CHECK_INT(state_of(&l, "Remote1", 0), GS_STATE_ABSENT);
    g = gs_game_list_find(&l, "alpha");
    CHECK_STR(g->name, "Alpha"); /* local spelling */
    CHECK_INT(g->side[0].nfiles, 4); /* nro, romfs, save, log */
    CHECK_INT(gs_game_current_plan(g), GS_PLAN_BOTH);

    /* A manifest whose size disagrees marks the copy damaged. */
    {
        gs_manifest *m = gs_manifest_new("Beta");

        gs_manifest_set(m, "nx2-relink/Beta/romfs.bin.00", 49, "x");
        gs_manifest_save(lfs, GS_LOCAL_MANIFESTS, m);
        gs_manifest_free(m);
        CHECK_INT(gs_scan_side(&l, GS_SIDE_LOCAL, lfs, GS_LOCAL_MANIFESTS), GS_OK);
        CHECK_INT(state_of(&l, "Beta", 0), GS_STATE_DAMAGED);
    }

    /* The remote goes away: remote-only games vanish, plans reset. */
    g = gs_game_list_find(&l, "Remote1");
    g->plan = GS_PLAN_LOCAL;
    gs_game_list_find(&l, "Alpha")->plan = GS_PLAN_REMOTE;
    CHECK_INT(gs_game_list_drop_side(&l, GS_SIDE_REMOTE), 2);
    CHECK(gs_game_list_find(&l, "Remote1") == NULL);
    CHECK_INT(state_of(&l, "Alpha", 1), GS_STATE_ABSENT);
    CHECK_INT(gs_game_list_find(&l, "Alpha")->plan, GS_PLAN_NONE);
    CHECK(gs_game_plan_allowed(gs_game_list_find(&l, "Alpha"), GS_PLAN_LOCAL, false));
    CHECK(!gs_game_plan_allowed(gs_game_list_find(&l, "Alpha"), GS_PLAN_BOTH, false));

    /* A remote folder that moved away scans as empty. */
    gs_vfs_rmtree(rfs, "nx2-relink");
    gs_vfs_rmtree(rfs, "switch");
    CHECK_INT(gs_scan_side(&l, GS_SIDE_REMOTE, rfs, GS_REMOTE_MANIFESTS), GS_OK);
    CHECK(gs_game_list_find(&l, "Remote1") == NULL);

    gs_game_list_sort(&l);
    CHECK_STR(l.items[0].name, "Alpha");
    gs_game_list_free(&l);
    gs_vfs_destroy(lfs);
    gs_vfs_destroy(rfs);
}

int main(void)
{
    snprintf(g_tmp, sizeof(g_tmp), "/tmp/gs_test_%d", (int)getpid());
    {
        char cmd[300];

        snprintf(cmd, sizeof(cmd), "mkdir -p %s", g_tmp);
        if (system(cmd))
            return 2;
    }
    test_md5();
    test_strutil();
    test_url();
    test_obfuscate();
    test_launch();
    test_launch_flow();
    test_config();
    test_posix_vfs();
    test_nro();
    test_manifest();
    test_scan();
    test_sync();
    test_delete();
    test_reupload();
    test_space_plan();
    test_space_runtime();
    test_compat();
    test_ftpd();
    test_flow();
    {
        char cmd[300];

        snprintf(cmd, sizeof(cmd), "rm -rf %s", g_tmp);
        if (system(cmd))
            g_failures++;
    }
    if (g_failures) {
        fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    printf("all unit tests passed\n");
    return 0;
}
