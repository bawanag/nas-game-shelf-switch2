/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 */
#include "ftpd.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifdef __SWITCH__
#include <switch.h>
#endif

#include "../core/log.h"
#include "../core/strutil.h"

#define SLICE_MS        200              /* stop flag checked this often */
#define IDLE_MS         (15 * 60 * 1000) /* control connection idle limit */
#define DATA_MS         (30 * 1000)      /* data connection / stalled transfer limit */
#define FTP_LINE_MAX        1024
#define XFER_BUF        (256 * 1024)

struct gs_ftpd {
    pthread_t thread;
    bool joinable;
    atomic_int stop;
    int lfd;
    char root[GS_PATH_MAX];
    gs_ftpd_hooks hooks;
    uint8_t *buf;

    pthread_mutex_t lock;
    gs_ftpd_status st;
};

typedef struct session {
    gs_ftpd *srv;
    int cfd;
    int pasv_fd;                  /* listening for the data connection, -1 */
    struct sockaddr_in port_addr; /* PORT target */
    bool have_port;
    struct sockaddr_in local, peer;
    char cwd[GS_PATH_MAX];
    char rnfr[GS_PATH_MAX];
    uint64_t rest;
    bool logged_in;
    char in[FTP_LINE_MAX * 2];
    size_t inlen;
    char line[FTP_LINE_MAX];
    char real[GS_PATH_MAX + 8], real2[GS_PATH_MAX + 8];
    char vpath[GS_PATH_MAX], vpath2[GS_PATH_MAX];
    char out[GS_PATH_MAX + 512];
} session;

/* ---- helpers ------------------------------------------------------------- */

static bool stopping(const gs_ftpd *s)
{
    return atomic_load(&s->stop) != 0;
}

static void close_fd(int *fd)
{
    if (*fd >= 0) {
        close(*fd);
        *fd = -1;
    }
}

/* 1 ready, 0 timeout, -1 error or stop. */
static int wait_fd(gs_ftpd *srv, int fd, short events, int timeout_ms)
{
    int waited = 0;

    for (;;) {
        struct pollfd p = {fd, events, 0};
        int rc;

        if (stopping(srv))
            return -1;
        rc = poll(&p, 1, SLICE_MS);
        if (rc > 0)
            return (p.revents & (events | POLLHUP | POLLERR)) ? 1 : -1;
        if (rc < 0 && errno != EINTR)
            return -1;
        waited += SLICE_MS;
        if (timeout_ms >= 0 && waited >= timeout_ms)
            return 0;
    }
}

static int send_all(gs_ftpd *srv, int fd, const void *data, size_t size)
{
    const uint8_t *p = data;

    while (size) {
        ssize_t n;

        if (wait_fd(srv, fd, POLLOUT, DATA_MS) != 1)
            return -1;
        n = send(fd, p, size, 0);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return -1;
        p += n;
        size -= (size_t)n;
    }
    return 0;
}

static int reply(session *c, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

static int reply(session *c, const char *fmt, ...)
{
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(c->out, sizeof(c->out) - 2, fmt, ap);
    va_end(ap);
    if (n < 0)
        return -1;
    if ((size_t)n > sizeof(c->out) - 3)
        n = (int)sizeof(c->out) - 3;
    c->out[n++] = '\r';
    c->out[n++] = '\n';
    return send_all(c->srv, c->cfd, c->out, (size_t)n);
}

static void set_writing(gs_ftpd *srv, bool on)
{
    pthread_mutex_lock(&srv->lock);
    srv->st.writing = on;
    pthread_mutex_unlock(&srv->lock);
}

static void count_bytes(gs_ftpd *srv, uint64_t sent, uint64_t received)
{
    pthread_mutex_lock(&srv->lock);
    srv->st.sent += sent;
    srv->st.received += received;
    pthread_mutex_unlock(&srv->lock);
}

int gs_ftpd_resolve(char *out, size_t size, const char *cwd, const char *arg)
{
    char tmp[GS_PATH_MAX * 2];
    const char *p;
    size_t n = 0;

    if (size < 2)
        return GS_EINVAL;
    if (snprintf(tmp, sizeof(tmp), "%s/%s", arg && arg[0] == '/' ? "" : cwd, arg ? arg : "") >=
        (int)sizeof(tmp))
        return GS_EINVAL;
    out[n++] = '/';
    out[n] = '\0';
    for (p = tmp; *p;) {
        const char *e;
        size_t len;

        while (*p == '/' || *p == '\\')
            p++;
        e = p;
        while (*e && *e != '/' && *e != '\\')
            e++;
        len = (size_t)(e - p);
        if (len == 0)
            break;
        if (len == 1 && p[0] == '.') {
            /* nothing */
        } else if (len == 2 && p[0] == '.' && p[1] == '.') {
            while (n > 1 && out[n - 1] != '/')
                n--;
            if (n > 1)
                n--;
            out[n] = '\0';
        } else {
            if (n + (n > 1) + len + 1 > size)
                return GS_EINVAL;
            if (n > 1)
                out[n++] = '/';
            memcpy(out + n, p, len);
            n += len;
            out[n] = '\0';
        }
        p = e;
    }
    return GS_OK;
}

/* FTP path of arg and its real path on the SD card. */
static int map_path(session *c, const char *arg, char *vpath, char *real)
{
    if (gs_ftpd_resolve(vpath, GS_PATH_MAX, c->cwd, arg))
        return GS_EINVAL;
    if (snprintf(real, GS_PATH_MAX + 8, "%s%s", c->srv->root, vpath) >= GS_PATH_MAX + 8)
        return GS_EINVAL;
    return GS_OK;
}

static bool may_write(session *c, const char *vpath)
{
    const gs_ftpd_hooks *h = &c->srv->hooks;

    return !h->may_write || h->may_write(h->user, vpath);
}

static void changed(session *c, const char *vpath)
{
    const gs_ftpd_hooks *h = &c->srv->hooks;

    if (h->changed)
        h->changed(h->user, vpath);
}

/* ---- data connection ----------------------------------------------------- */

static int open_data(session *c)
{
    int fd = -1;

    if (c->pasv_fd >= 0) {
        if (wait_fd(c->srv, c->pasv_fd, POLLIN, DATA_MS) == 1)
            fd = accept(c->pasv_fd, NULL, NULL);
        close_fd(&c->pasv_fd);
    } else if (c->have_port) {
        fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd >= 0 && connect(fd, (struct sockaddr *)&c->port_addr, sizeof(c->port_addr)) < 0)
            close_fd(&fd);
        c->have_port = false;
    }
    return fd;
}

static void cmd_pasv(session *c, bool extended)
{
    struct sockaddr_in a = c->local;
    socklen_t len = sizeof(a);
    uint32_t ip;
    unsigned port;

    close_fd(&c->pasv_fd);
    c->have_port = false;
    a.sin_port = 0;
    c->pasv_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (c->pasv_fd < 0 || bind(c->pasv_fd, (struct sockaddr *)&a, sizeof(a)) < 0 || listen(c->pasv_fd, 1) < 0 ||
        getsockname(c->pasv_fd, (struct sockaddr *)&a, &len) < 0) {
        close_fd(&c->pasv_fd);
        reply(c, "425 Cannot open passive connection");
        return;
    }
    ip = ntohl(c->local.sin_addr.s_addr);
    port = ntohs(a.sin_port);
    if (extended)
        reply(c, "229 Entering Extended Passive Mode (|||%u|)", port);
    else
        reply(c, "227 Entering Passive Mode (%u,%u,%u,%u,%u,%u)", (unsigned)(ip >> 24), (unsigned)(ip >> 16 & 255),
              (unsigned)(ip >> 8 & 255), (unsigned)(ip & 255), port >> 8, port & 255);
}

static void cmd_port(session *c, const char *arg)
{
    unsigned h[4], p[2];
    uint32_t ip;

    if (sscanf(arg, "%u,%u,%u,%u,%u,%u", &h[0], &h[1], &h[2], &h[3], &p[0], &p[1]) != 6 || h[0] > 255 ||
        h[1] > 255 || h[2] > 255 || h[3] > 255 || p[0] > 255 || p[1] > 255) {
        reply(c, "501 Bad PORT argument");
        return;
    }
    ip = h[0] << 24 | h[1] << 16 | h[2] << 8 | h[3];
    /* Only back to the client itself. */
    if (htonl(ip) != c->peer.sin_addr.s_addr) {
        reply(c, "504 PORT only to the client address");
        return;
    }
    close_fd(&c->pasv_fd);
    memset(&c->port_addr, 0, sizeof(c->port_addr));
    c->port_addr.sin_family = AF_INET;
    c->port_addr.sin_addr.s_addr = htonl(ip);
    c->port_addr.sin_port = htons((uint16_t)(p[0] << 8 | p[1]));
    c->have_port = true;
    reply(c, "200 PORT command successful");
}

/* ---- listings ------------------------------------------------------------ */

static void fmt_list_line(char *out, size_t size, const char *name, const struct stat *st, bool mlsd)
{
    struct tm tm;
    time_t t = st->st_mtime, now = time(NULL);
    bool dir = S_ISDIR(st->st_mode);
    char when[32];

    gmtime_r(&t, &tm);
    if (mlsd) {
        strftime(when, sizeof(when), "%Y%m%d%H%M%S", &tm);
        snprintf(out, size, "type=%s;size=%llu;modify=%s; %s\r\n", dir ? "dir" : "file",
                 (unsigned long long)st->st_size, when, name);
        return;
    }
    if (now - t > 180L * 24 * 3600 || t > now + 3600)
        strftime(when, sizeof(when), "%b %e  %Y", &tm);
    else
        strftime(when, sizeof(when), "%b %e %H:%M", &tm);
    snprintf(out, size, "%s 1 ns2 ns2 %13llu %s %s\r\n", dir ? "drwxrwxrwx" : "-rw-rw-rw-",
             (unsigned long long)st->st_size, when, name);
}

static void cmd_list(session *c, const char *arg, int mode /* 0 LIST, 1 NLST, 2 MLSD */)
{
    gs_ftpd *srv = c->srv;
    struct stat st;
    DIR *d;
    struct dirent *e;
    int fd, rc = 0;

    /* "LIST -la" and similar: options are ignored. */
    while (arg && *arg == '-') {
        while (*arg && *arg != ' ')
            arg++;
        while (*arg == ' ')
            arg++;
    }
    if (map_path(c, arg && *arg ? arg : ".", c->vpath, c->real) || stat(c->real, &st)) {
        close_fd(&c->pasv_fd);
        reply(c, "550 No such file or directory");
        return;
    }
    if (!S_ISDIR(st.st_mode) && mode == 2) {
        close_fd(&c->pasv_fd);
        reply(c, "501 Not a directory");
        return;
    }
    reply(c, "150 Opening data connection");
    fd = open_data(c);
    if (fd < 0) {
        reply(c, "425 Cannot open data connection");
        return;
    }
    if (!S_ISDIR(st.st_mode)) {
        const char *base = gs_path_base(c->vpath);

        if (mode == 1)
            snprintf(c->out, sizeof(c->out), "%s\r\n", base);
        else
            fmt_list_line(c->out, sizeof(c->out), base, &st, false);
        rc = send_all(srv, fd, c->out, strlen(c->out));
    } else if ((d = opendir(c->real)) != NULL) {
        size_t rlen = strlen(c->real);

        while (rc == 0 && (e = readdir(d)) != NULL) {
            struct stat es;

            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
                continue;
            if (snprintf(c->real2, sizeof(c->real2), "%s%s%s", c->real, rlen && c->real[rlen - 1] == '/' ? "" : "/",
                         e->d_name) >= (int)sizeof(c->real2))
                continue;
            if (stat(c->real2, &es))
                continue;
            if (mode == 1)
                snprintf(c->out, sizeof(c->out), "%s\r\n", e->d_name);
            else
                fmt_list_line(c->out, sizeof(c->out), e->d_name, &es, mode == 2);
            rc = send_all(srv, fd, c->out, strlen(c->out));
        }
        closedir(d);
    } else {
        rc = -1;
    }
    close(fd);
    reply(c, rc ? "426 Listing aborted" : "226 Transfer complete");
}

/* ---- transfers ----------------------------------------------------------- */

static void cmd_retr(session *c, const char *arg)
{
    gs_ftpd *srv = c->srv;
    uint64_t total = 0;
    struct stat st;
    FILE *f;
    int fd, rc = 0;

    if (map_path(c, arg, c->vpath, c->real) || stat(c->real, &st) || S_ISDIR(st.st_mode) ||
        !(f = fopen(c->real, "rb"))) {
        close_fd(&c->pasv_fd);
        c->rest = 0;
        reply(c, "550 Cannot open file");
        return;
    }
    if (c->rest && fseeko(f, (off_t)c->rest, SEEK_SET)) {
        fclose(f);
        c->rest = 0;
        close_fd(&c->pasv_fd);
        reply(c, "554 Cannot seek");
        return;
    }
    c->rest = 0;
    setvbuf(f, NULL, _IONBF, 0);
    reply(c, "150 Opening BINARY data connection for %s (%llu bytes)", gs_path_base(c->vpath),
          (unsigned long long)st.st_size);
    fd = open_data(c);
    if (fd < 0) {
        fclose(f);
        reply(c, "425 Cannot open data connection");
        return;
    }
    for (;;) {
        size_t n = fread(srv->buf, 1, XFER_BUF, f);

        if (n == 0) {
            rc = ferror(f) ? -1 : 0;
            break;
        }
        rc = send_all(srv, fd, srv->buf, n);
        if (rc)
            break;
        total += n;
    }
    fclose(f);
    close(fd);
    count_bytes(srv, total, 0);
    reply(c, rc ? "426 Transfer aborted" : "226 Transfer complete");
}

static void cmd_stor(session *c, const char *arg, bool append)
{
    gs_ftpd *srv = c->srv;
    uint64_t total = 0;
    FILE *f;
    int fd, rc = 0;

    if (map_path(c, arg, c->vpath, c->real)) {
        close_fd(&c->pasv_fd);
        reply(c, "553 Bad file name");
        return;
    }
    if (!may_write(c, c->vpath)) {
        close_fd(&c->pasv_fd);
        c->rest = 0;
        reply(c, "450 A game sync is running, try again when it is done");
        return;
    }
    set_writing(srv, true);
    if (append)
        f = fopen(c->real, "ab");
    else if (c->rest)
        f = fopen(c->real, "r+b");
    else
        f = fopen(c->real, "wb");
    if (f && c->rest && !append && fseeko(f, (off_t)c->rest, SEEK_SET)) {
        fclose(f);
        f = NULL;
    }
    c->rest = 0;
    if (!f) {
        set_writing(srv, false);
        close_fd(&c->pasv_fd);
        reply(c, "553 Cannot create file");
        return;
    }
    setvbuf(f, NULL, _IONBF, 0);
    reply(c, "150 Opening BINARY data connection for %s", gs_path_base(c->vpath));
    fd = open_data(c);
    if (fd < 0) {
        fclose(f);
        set_writing(srv, false);
        reply(c, "425 Cannot open data connection");
        return;
    }
    for (;;) {
        ssize_t n;
        int w = wait_fd(srv, fd, POLLIN, DATA_MS);

        if (w != 1) {
            rc = -1;
            break;
        }
        n = recv(fd, srv->buf, XFER_BUF, 0);
        if (n < 0 && errno == EINTR)
            continue;
        if (n == 0)
            break;
        if (n < 0 || fwrite(srv->buf, 1, (size_t)n, f) != (size_t)n) {
            rc = n < 0 ? -1 : -2;
            break;
        }
        total += (uint64_t)n;
    }
    if (fclose(f) && !rc)
        rc = -2;
    close(fd);
    count_bytes(srv, 0, total);
    set_writing(srv, false);
    changed(c, c->vpath);
    GS_LOGI("ftpd: stored %s (%llu bytes)%s", c->vpath, (unsigned long long)total, rc ? " - incomplete" : "");
    reply(c, rc == -2 ? "452 Write error (SD card full?)" : rc ? "426 Transfer aborted" : "226 Transfer complete");
}

/* ---- file commands ------------------------------------------------------- */

static void cmd_change(session *c, const char *cmd, const char *arg)
{
    struct stat st;
    int rc;

    if (map_path(c, arg, c->vpath, c->real) || !strcmp(c->vpath, "/")) {
        reply(c, "553 Bad file name");
        return;
    }
    if (!may_write(c, c->vpath)) {
        reply(c, "450 A game sync is running, try again when it is done");
        return;
    }
    set_writing(c->srv, true);
    if (!strcmp(cmd, "DELE"))
        rc = remove(c->real);
    else if (!strcmp(cmd, "MKD"))
        rc = mkdir(c->real, 0777);
    else
        rc = rmdir(c->real);
    set_writing(c->srv, false);
    if (rc) {
        reply(c, "550 %s failed: %s", cmd, strerror(errno));
        return;
    }
    changed(c, c->vpath);
    GS_LOGI("ftpd: %s %s", cmd, c->vpath);
    if (!strcmp(cmd, "MKD"))
        reply(c, "257 \"%s\" created", c->vpath);
    else
        reply(c, "250 %s done", cmd);
    (void)st;
}

static void cmd_rnto(session *c, const char *arg)
{
    if (!c->rnfr[0]) {
        reply(c, "503 RNFR first");
        return;
    }
    if (map_path(c, arg, c->vpath2, c->real2) || map_path(c, c->rnfr, c->vpath, c->real)) {
        c->rnfr[0] = '\0';
        reply(c, "553 Bad file name");
        return;
    }
    c->rnfr[0] = '\0';
    if (!may_write(c, c->vpath) || !may_write(c, c->vpath2)) {
        reply(c, "450 A game sync is running, try again when it is done");
        return;
    }
    set_writing(c->srv, true);
    if (rename(c->real, c->real2)) {
        set_writing(c->srv, false);
        reply(c, "550 Rename failed: %s", strerror(errno));
        return;
    }
    set_writing(c->srv, false);
    changed(c, c->vpath);
    changed(c, c->vpath2);
    GS_LOGI("ftpd: rename %s -> %s", c->vpath, c->vpath2);
    reply(c, "250 Rename done");
}

/* ---- session ------------------------------------------------------------- */

/* 1 line read, 0 closed or timed out, -1 stop. */
static int read_line(session *c)
{
    for (;;) {
        char *nl = memchr(c->in, '\n', c->inlen);
        ssize_t n;
        int w;

        if (nl) {
            size_t len = (size_t)(nl - c->in);

            if (len && c->in[len - 1] == '\r')
                len--;
            if (len >= sizeof(c->line))
                len = sizeof(c->line) - 1;
            memcpy(c->line, c->in, len);
            c->line[len] = '\0';
            c->inlen -= (size_t)(nl - c->in) + 1;
            memmove(c->in, nl + 1, c->inlen);
            return 1;
        }
        if (c->inlen == sizeof(c->in))
            c->inlen = 0; /* overlong line: drop it */
        w = wait_fd(c->srv, c->cfd, POLLIN, IDLE_MS);
        if (w != 1)
            return w < 0 && stopping(c->srv) ? -1 : 0;
        n = recv(c->cfd, c->in + c->inlen, sizeof(c->in) - c->inlen, 0);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return 0;
        c->inlen += (size_t)n;
    }
}

static void handle(session *c)
{
    char *cmd = c->line, *arg;
    struct stat st;

    arg = strchr(cmd, ' ');
    if (arg) {
        *arg++ = '\0';
        while (*arg == ' ')
            arg++;
    } else {
        arg = cmd + strlen(cmd);
    }
    for (char *p = cmd; *p; p++)
        if (*p >= 'a' && *p <= 'z')
            *p = (char)(*p - 'a' + 'A');

    if (!strcmp(cmd, "USER")) {
        reply(c, "331 Any password works");
        return;
    }
    if (!strcmp(cmd, "PASS")) {
        c->logged_in = true;
        reply(c, "230 Logged in");
        return;
    }
    if (!strcmp(cmd, "QUIT")) {
        reply(c, "221 Bye");
        return;
    }
    if (!strcmp(cmd, "FEAT")) {
        reply(c, "211-Features:\r\n SIZE\r\n MDTM\r\n REST STREAM\r\n PASV\r\n EPSV\r\n UTF8\r\n MLSD\r\n"
                 " MLST type*;size*;modify*;\r\n211 End");
        return;
    }
    if (!strcmp(cmd, "SYST")) {
        reply(c, "215 UNIX Type: L8");
        return;
    }
    if (!strcmp(cmd, "NOOP") || !strcmp(cmd, "OPTS") || !strcmp(cmd, "MODE") || !strcmp(cmd, "STRU")) {
        reply(c, "200 OK");
        return;
    }
    if (!c->logged_in) {
        reply(c, "530 Log in with USER and PASS");
        return;
    }
    if (!strcmp(cmd, "TYPE")) {
        reply(c, "200 Type set to %s", *arg ? arg : "I");
    } else if (!strcmp(cmd, "PWD") || !strcmp(cmd, "XPWD")) {
        reply(c, "257 \"%s\" is the current directory", c->cwd);
    } else if (!strcmp(cmd, "CWD") || !strcmp(cmd, "XCWD") || !strcmp(cmd, "CDUP") || !strcmp(cmd, "XCUP")) {
        const char *to = !strcmp(cmd, "CDUP") || !strcmp(cmd, "XCUP") ? ".." : arg;

        if (map_path(c, to, c->vpath, c->real) || stat(c->real, &st) || !S_ISDIR(st.st_mode)) {
            reply(c, "550 No such directory");
            return;
        }
        gs_strlcpy(c->cwd, c->vpath, sizeof(c->cwd));
        reply(c, "250 Directory changed to %s", c->cwd);
    } else if (!strcmp(cmd, "PASV")) {
        cmd_pasv(c, false);
    } else if (!strcmp(cmd, "EPSV")) {
        cmd_pasv(c, true);
    } else if (!strcmp(cmd, "PORT")) {
        cmd_port(c, arg);
    } else if (!strcmp(cmd, "LIST")) {
        cmd_list(c, arg, 0);
    } else if (!strcmp(cmd, "NLST")) {
        cmd_list(c, arg, 1);
    } else if (!strcmp(cmd, "MLSD")) {
        cmd_list(c, arg, 2);
    } else if (!strcmp(cmd, "MLST")) {
        if (map_path(c, *arg ? arg : ".", c->vpath, c->real) || stat(c->real, &st)) {
            reply(c, "550 No such file or directory");
            return;
        }
        fmt_list_line(c->out + 512, sizeof(c->out) - 512, c->vpath, &st, true);
        /* Strip the CRLF fmt_list_line adds. */
        c->out[512 + strcspn(c->out + 512, "\r\n")] = '\0';
        {
            char tmp[GS_PATH_MAX + 128];

            snprintf(tmp, sizeof(tmp), "%s", c->out + 512);
            reply(c, "250-Listing\r\n %s\r\n250 End", tmp);
        }
    } else if (!strcmp(cmd, "SIZE")) {
        if (map_path(c, arg, c->vpath, c->real) || stat(c->real, &st) || S_ISDIR(st.st_mode))
            reply(c, "550 No such file");
        else
            reply(c, "213 %llu", (unsigned long long)st.st_size);
    } else if (!strcmp(cmd, "MDTM")) {
        if (map_path(c, arg, c->vpath, c->real) || stat(c->real, &st)) {
            reply(c, "550 No such file");
        } else {
            struct tm tm;
            char when[32];
            time_t t = st.st_mtime;

            gmtime_r(&t, &tm);
            strftime(when, sizeof(when), "%Y%m%d%H%M%S", &tm);
            reply(c, "213 %s", when);
        }
    } else if (!strcmp(cmd, "REST")) {
        c->rest = strtoull(arg, NULL, 10);
        reply(c, "350 Restarting at %llu", (unsigned long long)c->rest);
    } else if (!strcmp(cmd, "RETR")) {
        cmd_retr(c, arg);
    } else if (!strcmp(cmd, "STOR")) {
        cmd_stor(c, arg, false);
    } else if (!strcmp(cmd, "APPE")) {
        cmd_stor(c, arg, true);
    } else if (!strcmp(cmd, "DELE") || !strcmp(cmd, "MKD") || !strcmp(cmd, "XMKD") || !strcmp(cmd, "RMD") ||
               !strcmp(cmd, "XRMD")) {
        cmd_change(c, cmd[0] == 'X' ? cmd + 1 : cmd, arg);
    } else if (!strcmp(cmd, "RNFR")) {
        if (map_path(c, arg, c->vpath, c->real) || stat(c->real, &st)) {
            reply(c, "550 No such file or directory");
            return;
        }
        gs_strlcpy(c->rnfr, c->vpath, sizeof(c->rnfr));
        reply(c, "350 Ready for RNTO");
    } else if (!strcmp(cmd, "RNTO")) {
        cmd_rnto(c, arg);
    } else if (!strcmp(cmd, "ABOR")) {
        close_fd(&c->pasv_fd);
        reply(c, "226 Nothing to abort");
    } else if (!strcmp(cmd, "ALLO")) {
        reply(c, "202 No storage allocation necessary");
    } else {
        reply(c, "502 %s not implemented", cmd);
    }
}

static void run_session(gs_ftpd *srv, session *c)
{
    char peer[48];
    socklen_t len = sizeof(c->local);

    getsockname(c->cfd, (struct sockaddr *)&c->local, &len);
    inet_ntop(AF_INET, &c->peer.sin_addr, peer, sizeof(peer));
    pthread_mutex_lock(&srv->lock);
    srv->st.client = true;
    gs_strlcpy(srv->st.peer, peer, sizeof(srv->st.peer));
    pthread_mutex_unlock(&srv->lock);
    GS_LOGI("ftpd: client %s connected", peer);

    if (reply(c, "220 NAS Game Shelf FTP ready") == 0) {
        while (read_line(c) == 1) {
            bool quit = !strncasecmp(c->line, "QUIT", 4);

            handle(c);
            if (quit || stopping(srv))
                break;
        }
    }
    close_fd(&c->pasv_fd);
    close_fd(&c->cfd);
    pthread_mutex_lock(&srv->lock);
    srv->st.client = false;
    srv->st.peer[0] = '\0';
    pthread_mutex_unlock(&srv->lock);
    GS_LOGI("ftpd: client %s left", peer);
}

static void *server_main(void *arg)
{
    gs_ftpd *srv = arg;
    session *c = malloc(sizeof(*c));

    if (!c) {
        pthread_mutex_lock(&srv->lock);
        srv->st.running = false;
        srv->st.err = GS_ENOMEM;
        pthread_mutex_unlock(&srv->lock);
        return NULL;
    }
    while (!stopping(srv)) {
        socklen_t len = sizeof(c->peer);
        int w = wait_fd(srv, srv->lfd, POLLIN, -1);
        int fd;

        if (w < 0)
            break;
        memset(c, 0, sizeof(*c));
        fd = accept(srv->lfd, (struct sockaddr *)&c->peer, &len);
        if (fd < 0)
            continue;
        c->srv = srv;
        c->cfd = fd;
        c->pasv_fd = -1;
        gs_strlcpy(c->cwd, "/", sizeof(c->cwd));
        run_session(srv, c);
    }
    free(c);
    return NULL;
}

/* ---- API ----------------------------------------------------------------- */

int gs_ftpd_start(gs_ftpd **out, const char *root, unsigned port, const gs_ftpd_hooks *hooks)
{
    gs_ftpd *s;
    struct sockaddr_in a;
    pthread_attr_t attr;
    int one = 1, rc;

    *out = NULL;
    s = calloc(1, sizeof(*s));
    if (!s)
        return GS_ENOMEM;
    s->buf = malloc(XFER_BUF);
    if (!s->buf) {
        free(s);
        return GS_ENOMEM;
    }
    pthread_mutex_init(&s->lock, NULL);
    atomic_init(&s->stop, 0);
    gs_strlcpy(s->root, root, sizeof(s->root));
    /* "./sdcard/" -> "./sdcard": FTP paths start with "/". */
    while (strlen(s->root) > 1 && s->root[strlen(s->root) - 1] == '/')
        s->root[strlen(s->root) - 1] = '\0';
    if (hooks)
        s->hooks = *hooks;
    s->st.port = port;

    s->lfd = socket(AF_INET, SOCK_STREAM, 0);
    if (s->lfd < 0) {
        rc = GS_ENET;
        goto fail;
    }
    setsockopt(s->lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons((uint16_t)port);
    if (bind(s->lfd, (struct sockaddr *)&a, sizeof(a)) < 0 || listen(s->lfd, 2) < 0) {
        GS_LOGE("ftpd: cannot listen on port %u: %s", port, strerror(errno));
        rc = GS_EBUSY;
        goto fail;
    }
    s->st.running = true;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 128 * 1024);
    rc = pthread_create(&s->thread, &attr, server_main, s);
    pthread_attr_destroy(&attr);
    if (rc) {
        rc = GS_ENOMEM;
        goto fail;
    }
    s->joinable = true;
    GS_LOGI("ftpd: listening on port %u", port);
    *out = s;
    return GS_OK;
fail:
    if (s->lfd >= 0)
        close(s->lfd);
    pthread_mutex_destroy(&s->lock);
    free(s->buf);
    free(s);
    return rc;
}

void gs_ftpd_stop(gs_ftpd *s)
{
    if (!s)
        return;
    atomic_store(&s->stop, 1);
    /* libnx has no pthread_detach: always join. */
    if (s->joinable)
        pthread_join(s->thread, NULL);
    close_fd(&s->lfd);
    pthread_mutex_destroy(&s->lock);
    free(s->buf);
    free(s);
    GS_LOGI("ftpd: stopped");
}

void gs_ftpd_get_status(gs_ftpd *s, gs_ftpd_status *st)
{
    if (!s) {
        memset(st, 0, sizeof(*st));
        return;
    }
    pthread_mutex_lock(&s->lock);
    *st = s->st;
    pthread_mutex_unlock(&s->lock);
}

void gs_ftpd_local_ip(char *out, size_t size)
{
#ifdef __SWITCH__
    u32 ip = 0;

    out[0] = '\0';
    if (R_SUCCEEDED(nifmGetCurrentIpAddress(&ip)) && ip) {
        struct in_addr a;

        a.s_addr = ip;
        inet_ntop(AF_INET, &a, out, (socklen_t)size);
    }
#else
    gs_strlcpy(out, "127.0.0.1", size);
#endif
}
