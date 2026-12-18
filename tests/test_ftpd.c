/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 *
 * FTP server tests: path mapping and a real session over 127.0.0.1.
 */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../source/core/gs_common.h"
#include "../source/net/ftpd.h"
#include "test.h"

extern char g_tmp[256];

#define TEST_PORT 21219

static atomic_int s_changed;
static bool s_allow = true;

static bool hook_may_write(void *user, const char *path)
{
    (void)user;
    return s_allow || strncmp(path, "/nx2-relink", 11);
}

static void hook_changed(void *user, const char *path)
{
    (void)user;
    (void)path;
    atomic_fetch_add(&s_changed, 1);
}

static int connect_to(uint16_t port)
{
    struct sockaddr_in a;
    int fd = socket(AF_INET, SOCK_STREAM, 0);

    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons(port);
    if (fd >= 0 && connect(fd, (struct sockaddr *)&a, sizeof(a)) < 0) {
        close(fd);
        fd = -1;
    }
    return fd;
}

/* Reads one reply (multi-line ones too); returns its code. */
static int get_reply(FILE *f, char *line, size_t size)
{
    int code = 0;

    while (fgets(line, (int)size, f)) {
        if (strlen(line) >= 4 && line[0] >= '1' && line[0] <= '5') {
            code = atoi(line);
            if (line[3] == ' ')
                return code;
        }
    }
    return -1;
}

static int cmd(int fd, FILE *f, char *line, size_t size, const char *text)
{
    char buf[600];

    snprintf(buf, sizeof(buf), "%s\r\n", text);
    if (send(fd, buf, strlen(buf), 0) < 0)
        return -1;
    return get_reply(f, line, size);
}

static int pasv(int fd, FILE *f)
{
    char line[300];
    unsigned h[4], p[2];
    char *s;

    if (cmd(fd, f, line, sizeof(line), "PASV") != 227 || !(s = strchr(line, '(')) ||
        sscanf(s, "(%u,%u,%u,%u,%u,%u)", &h[0], &h[1], &h[2], &h[3], &p[0], &p[1]) != 6)
        return -1;
    return connect_to((uint16_t)(p[0] << 8 | p[1]));
}

static size_t read_all(int fd, char *out, size_t size)
{
    size_t n = 0;
    ssize_t r;

    while (n + 1 < size && (r = recv(fd, out + n, size - 1 - n, 0)) > 0)
        n += (size_t)r;
    out[n] = '\0';
    return n;
}

static void test_resolve(void)
{
    char out[GS_PATH_MAX];

    CHECK_INT(gs_ftpd_resolve(out, sizeof(out), "/", ""), GS_OK);
    CHECK_STR(out, "/");
    CHECK_INT(gs_ftpd_resolve(out, sizeof(out), "/switch", "nx2-relink/a.nro"), GS_OK);
    CHECK_STR(out, "/switch/nx2-relink/a.nro");
    CHECK_INT(gs_ftpd_resolve(out, sizeof(out), "/switch", "/config//x/"), GS_OK);
    CHECK_STR(out, "/config/x");
    CHECK_INT(gs_ftpd_resolve(out, sizeof(out), "/a/b", "../c/./d"), GS_OK);
    CHECK_STR(out, "/a/c/d");
    CHECK_INT(gs_ftpd_resolve(out, sizeof(out), "/a", "../../../etc"), GS_OK);
    CHECK_STR(out, "/etc");
    CHECK_INT(gs_ftpd_resolve(out, sizeof(out), "/", ".."), GS_OK);
    CHECK_STR(out, "/");
    CHECK_INT(gs_ftpd_resolve(out, sizeof(out), "/", "a\\..\\..\\b"), GS_OK);
    CHECK_STR(out, "/b");
    CHECK_INT(gs_ftpd_resolve(out, 4, "/", "abcdef"), GS_EINVAL);
}

static void test_session(void)
{
    char root[300], p[400], line[600], data[4096];
    gs_ftpd_hooks hooks = {NULL, hook_may_write, hook_changed};
    gs_ftpd_status st;
    gs_ftpd *srv;
    FILE *f;
    int fd, dfd;
    struct stat sb;

    snprintf(root, sizeof(root), "%s/ftproot", g_tmp);
    mkdir(root, 0777);
    snprintf(p, sizeof(p), "%s/nx2-relink", root);
    mkdir(p, 0777);
    snprintf(p, sizeof(p), "%s/hello.txt", root);
    f = fopen(p, "wb");
    fputs("hello world", f);
    fclose(f);

    CHECK_INT(gs_ftpd_start(&srv, root, TEST_PORT, &hooks), GS_OK);
    if (!srv)
        return;
    /* A second server on the same port fails cleanly. */
    {
        gs_ftpd *dup;

        CHECK(gs_ftpd_start(&dup, root, TEST_PORT, NULL) != GS_OK);
        CHECK(dup == NULL);
    }
    fd = connect_to(TEST_PORT);
    CHECK(fd >= 0);
    if (fd < 0) {
        gs_ftpd_stop(srv);
        return;
    }
    f = fdopen(dup(fd), "r");
    CHECK_INT(get_reply(f, line, sizeof(line)), 220);
    CHECK_INT(cmd(fd, f, line, sizeof(line), "PWD"), 530);
    CHECK_INT(cmd(fd, f, line, sizeof(line), "USER anyone"), 331);
    CHECK_INT(cmd(fd, f, line, sizeof(line), "PASS whatever"), 230);
    CHECK_INT(cmd(fd, f, line, sizeof(line), "TYPE I"), 200);
    CHECK_INT(cmd(fd, f, line, sizeof(line), "FEAT"), 211);
    CHECK_INT(cmd(fd, f, line, sizeof(line), "SIZE hello.txt"), 213);
    CHECK(strstr(line, "213 11") != NULL);
    gs_ftpd_get_status(srv, &st);
    CHECK(st.running && st.client);
    CHECK_STR(st.peer, "127.0.0.1");

    /* Download. */
    dfd = pasv(fd, f);
    CHECK(dfd >= 0);
    CHECK_INT(cmd(fd, f, line, sizeof(line), "RETR /hello.txt"), 150);
    read_all(dfd, data, sizeof(data));
    close(dfd);
    CHECK_STR(data, "hello world");
    CHECK_INT(get_reply(f, line, sizeof(line)), 226);

    /* Resumed download. */
    CHECK_INT(cmd(fd, f, line, sizeof(line), "REST 6"), 350);
    dfd = pasv(fd, f);
    CHECK_INT(cmd(fd, f, line, sizeof(line), "RETR hello.txt"), 150);
    read_all(dfd, data, sizeof(data));
    close(dfd);
    CHECK_STR(data, "world");
    CHECK_INT(get_reply(f, line, sizeof(line)), 226);

    /* Upload into a new folder, then list it. */
    CHECK_INT(cmd(fd, f, line, sizeof(line), "MKD up"), 257);
    CHECK_INT(cmd(fd, f, line, sizeof(line), "CWD up"), 250);
    CHECK_INT(cmd(fd, f, line, sizeof(line), "PWD"), 257);
    CHECK(strstr(line, "\"/up\"") != NULL);
    dfd = pasv(fd, f);
    CHECK_INT(cmd(fd, f, line, sizeof(line), "STOR new.bin"), 150);
    send(dfd, "0123456789", 10, 0);
    close(dfd);
    CHECK_INT(get_reply(f, line, sizeof(line)), 226);
    snprintf(p, sizeof(p), "%s/up/new.bin", root);
    CHECK(stat(p, &sb) == 0 && sb.st_size == 10);
    CHECK(atomic_load(&s_changed) >= 2);

    dfd = pasv(fd, f);
    CHECK_INT(cmd(fd, f, line, sizeof(line), "LIST"), 150);
    read_all(dfd, data, sizeof(data));
    close(dfd);
    CHECK(strstr(data, "new.bin") != NULL && data[0] == '-');
    CHECK_INT(get_reply(f, line, sizeof(line)), 226);

    dfd = pasv(fd, f);
    CHECK_INT(cmd(fd, f, line, sizeof(line), "MLSD /"), 150);
    read_all(dfd, data, sizeof(data));
    close(dfd);
    CHECK(strstr(data, "type=dir;") != NULL && strstr(data, " up\r\n") != NULL);
    CHECK(strstr(data, "type=file;size=11;") != NULL);
    CHECK_INT(get_reply(f, line, sizeof(line)), 226);

    /* Rename, delete, cannot escape the root. */
    CHECK_INT(cmd(fd, f, line, sizeof(line), "RNFR new.bin"), 350);
    CHECK_INT(cmd(fd, f, line, sizeof(line), "RNTO /up/renamed.bin"), 250);
    snprintf(p, sizeof(p), "%s/up/renamed.bin", root);
    CHECK(stat(p, &sb) == 0);
    CHECK_INT(cmd(fd, f, line, sizeof(line), "DELE renamed.bin"), 250);
    CHECK(stat(p, &sb) != 0);
    CHECK_INT(cmd(fd, f, line, sizeof(line), "CDUP"), 250);
    CHECK_INT(cmd(fd, f, line, sizeof(line), "RMD up"), 250);
    CHECK_INT(cmd(fd, f, line, sizeof(line), "CWD ../../.."), 250);
    CHECK_INT(cmd(fd, f, line, sizeof(line), "PWD"), 257);
    CHECK(strstr(line, "\"/\"") != NULL);
    CHECK_INT(cmd(fd, f, line, sizeof(line), "RETR missing.txt"), 550);

    /* The hook refuses game folder changes during a sync. */
    s_allow = false;
    CHECK_INT(cmd(fd, f, line, sizeof(line), "MKD /nx2-relink/x"), 450);
    dfd = pasv(fd, f);
    CHECK_INT(cmd(fd, f, line, sizeof(line), "STOR /nx2-relink/x.bin"), 450);
    if (dfd >= 0)
        close(dfd);
    CHECK_INT(cmd(fd, f, line, sizeof(line), "MKD /other"), 257);
    CHECK_INT(cmd(fd, f, line, sizeof(line), "RMD /other"), 250);
    s_allow = true;

    CHECK_INT(cmd(fd, f, line, sizeof(line), "BOGUS"), 502);
    CHECK_INT(cmd(fd, f, line, sizeof(line), "QUIT"), 221);
    fclose(f);
    close(fd);

    /* Stop with a client connected and idle: joins quickly. */
    fd = connect_to(TEST_PORT);
    CHECK(fd >= 0);
    gs_ftpd_stop(srv);
    if (fd >= 0)
        close(fd);
}

void test_ftpd(void)
{
    test_resolve();
    test_session();
}
