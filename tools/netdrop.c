/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 *
 * The network going away under an open SMB file (a console switching
 * between cable and Wi-Fi), against a real server. The connection runs
 * through a relay in this process that is cut in the middle of a read, the
 * way sync.c's transfer() meets it: read fails, close, reconnect, go on.
 * Read-only: GS_FILE is an existing file below the URL's folder.
 *   GS_URL='\\host\share\dir' GS_USER=... GS_PASS=... GS_FILE=path netdrop [rst|hole]
 * Build with -fsanitize=address: a use after free shows up there.
 */
#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "../source/core/strutil.h"
#include "../source/model/config.h"
#include "../source/vfs/vfs.h"

enum { RELAY_PASS, RELAY_RST, RELAY_HOLE };

static atomic_int g_mode = RELAY_PASS;
static int g_lfd = -1;
static struct sockaddr_in g_server;

/* One client at a time: forward both ways until the mode says otherwise. */
static void *relay_main(void *arg)
{
    (void)arg;
    for (;;) {
        int c = accept(g_lfd, NULL, NULL), s;
        char buf[65536];

        if (c < 0)
            return NULL;
        s = socket(AF_INET, SOCK_STREAM, 0);
        if (connect(s, (struct sockaddr *)&g_server, sizeof(g_server)) < 0) {
            close(c);
            close(s);
            continue;
        }
        for (;;) {
            struct pollfd p[2] = {{c, POLLIN, 0}, {s, POLLIN, 0}};
            int mode = atomic_load(&g_mode), i;

            if (mode == RELAY_RST) {
                struct linger l = {1, 0};

                setsockopt(c, SOL_SOCKET, SO_LINGER, &l, sizeof(l));
                break;
            }
            if (poll(p, 2, 100) <= 0)
                continue;
            if (mode == RELAY_HOLE)
                continue; /* packets vanish: nothing is read or sent */
            for (i = 0; i < 2; i++) {
                ssize_t n;

                if (!(p[i].revents & (POLLIN | POLLHUP | POLLERR)))
                    continue;
                n = recv(p[i].fd, buf, sizeof(buf), 0);
                if (n <= 0 || send(p[!i].fd, buf, (size_t)n, MSG_NOSIGNAL) != n)
                    goto done;
            }
        }
done:
        close(c);
        close(s);
        if (atomic_load(&g_mode) != RELAY_PASS)
            atomic_store(&g_mode, RELAY_PASS);
    }
}

static int start_relay(const char *host, unsigned *port)
{
    struct sockaddr_in a;
    socklen_t len = sizeof(a);
    struct addrinfo *ai;
    pthread_t t;
    int one = 1;

    if (getaddrinfo(host, "445", NULL, &ai))
        return -1;
    memcpy(&g_server, ai->ai_addr, sizeof(g_server));
    freeaddrinfo(ai);
    g_lfd = socket(AF_INET, SOCK_STREAM, 0);
    setsockopt(g_lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(g_lfd, (struct sockaddr *)&a, sizeof(a)) || listen(g_lfd, 4) ||
        getsockname(g_lfd, (struct sockaddr *)&a, &len))
        return -1;
    *port = ntohs(a.sin_port);
    return pthread_create(&t, NULL, relay_main, NULL);
}

static int read_some(gs_vfs *fs, gs_file *f, int chunks)
{
    static uint8_t buf[256 * 1024];
    int i;

    for (i = 0; i < chunks; i++) {
        int64_t n = gs_file_read(f, buf, sizeof(buf));

        if (n <= 0)
            return n < 0 ? (int)n : GS_EIO;
    }
    (void)fs;
    return GS_OK;
}

int main(int argc, char **argv)
{
    const char *url = getenv("GS_URL"), *user = getenv("GS_USER"), *pass = getenv("GS_PASS");
    const char *file = getenv("GS_FILE");
    int cut = argc > 1 && !strcmp(argv[1], "hole") ? RELAY_HOLE : RELAY_RST;
    gs_remote_config cfg;
    char detail[200];
    unsigned port;
    gs_file *f;
    gs_vfs *fs;
    int err, rc, round;

    if (!url || !user || !pass || !file)
        return 2;
    memset(&cfg, 0, sizeof(cfg));
    cfg.type = GS_REMOTE_SMB;
    gs_strlcpy(cfg.url, url, sizeof(cfg.url));
    gs_strlcpy(cfg.username, user, sizeof(cfg.username));
    gs_strlcpy(cfg.password, pass, sizeof(cfg.password));
    if (gs_remote_parse_url(&cfg) || start_relay(cfg.host, &port))
        return 2;
    snprintf(cfg.host, sizeof(cfg.host), "127.0.0.1:%u", port);
    fs = gs_vfs_remote_create(&cfg, &err, detail, sizeof(detail));
    if (!fs) {
        fprintf(stderr, "connect: %s %s\n", gs_strerror(err), detail);
        return 1;
    }
    gs_vfs_set_timeout(fs, 5);
    for (round = 0; round < 3; round++) {
        rc = gs_vfs_open_read(fs, file, 0, &f);
        printf("round %d: open %s\n", round, gs_strerror(rc));
        if (rc)
            break;
        rc = read_some(fs, f, 4);
        printf("  read before the cut: %s\n", gs_strerror(rc));
        atomic_store(&g_mode, cut);
        rc = read_some(fs, f, 4);
        printf("  read after the cut (%s): %s\n", cut == RELAY_HOLE ? "hole" : "rst", gs_strerror(rc));
        rc = gs_file_close(f);
        printf("  close: %s\n", gs_strerror(rc));
        atomic_store(&g_mode, RELAY_PASS);
        rc = gs_vfs_reconnect(fs);
        printf("  reconnect: %s\n", gs_strerror(rc));
        gs_vfs_set_timeout(fs, 5);
        fflush(stdout);
    }
    gs_vfs_destroy(fs);
    printf("done\n");
    return 0;
}
