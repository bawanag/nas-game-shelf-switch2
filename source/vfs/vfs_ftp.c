/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 *
 * FTP backend: a passive-mode client over BSD sockets (USER/PASS, TYPE I,
 * EPSV with PASV fallback, MLST/MLSD with SIZE/CWD/LIST fallbacks, REST +
 * RETR, STOR/APPE, RNFR/RNTO, MKD, DELE, RMD, AVBL). Plain FTP only: the
 * password crosses the network in clear text, as with any FTP client.
 *
 * One control connection carries one transfer at a time. When a command is
 * needed while a file is open, the transfer is ended and the file goes on
 * later with REST + RETR (reading) or APPE (writing).
 *
 * The password is never logged: commands are logged without arguments for
 * PASS.
 */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include "../core/log.h"
#include "../core/strutil.h"
#include "../model/config.h"
#include "vfs.h"

#define FTP_CONNECT_TIMEOUT_S 8
#define FTP_TIMEOUT_S         30
#define FTP_IO_SIZE           (256 * 1024)
#define FTP_LINE_MAX          (GS_PATH_MAX + 512)
#define FTP_LIST_MAX          (64u * 1024 * 1024)

typedef struct ftp_file ftp_file;

typedef struct ftp_fs {
    gs_vfs base;
    gs_remote_config cfg;
    int ctl;
    struct sockaddr_storage peer; /* the server, also used for data connections */
    socklen_t peer_len;
    int timeout_s;
    char in[4096];
    size_t inlen;
    char last[256];               /* text of the last reply, for messages */
    bool mlst, epsv_failed, no_mlsd, utf8;
    ftp_file *active;             /* the file whose transfer is running */
} ftp_fs;

struct ftp_file {
    gs_file base;
    char path[GS_PATH_MAX];       /* full server path */
    bool writing;
    int data;                     /* -1 while detached */
    uint64_t pos;
    bool eof;
};

/* ---- sockets ------------------------------------------------------------- */

static void close_fd(int *fd)
{
    if (*fd >= 0) {
        close(*fd);
        *fd = -1;
    }
}

/* 1 ready, 0 timeout, -1 error. */
static int wait_fd(int fd, short events, int timeout_s)
{
    for (;;) {
        struct pollfd p = {fd, events, 0};
        int rc = poll(&p, 1, timeout_s * 1000);

        if (rc > 0)
            return (p.revents & (events | POLLHUP)) ? 1 : -1;
        if (rc == 0)
            return 0;
        if (errno != EINTR)
            return -1;
    }
}

static int connect_addr(const struct sockaddr *a, socklen_t len, int timeout_s, int *out)
{
    int fd = socket(a->sa_family, SOCK_STREAM, 0), flags, rc, err = 0, one = 1;
    socklen_t el = sizeof(err);

    if (fd < 0)
        return GS_EIO;
    flags = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    rc = connect(fd, a, len);
    if (rc < 0 && errno != EINPROGRESS && errno != EWOULDBLOCK) {
        err = errno;
        close(fd);
        return err == ECONNREFUSED || err == EHOSTUNREACH || err == ENETUNREACH ? GS_EHOST : GS_EIO;
    }
    if (rc < 0) {
        rc = wait_fd(fd, POLLOUT, timeout_s);
        if (rc != 1 || getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &el) || err) {
            close(fd);
            return GS_EHOST;
        }
    }
    fcntl(fd, F_SETFL, flags & ~O_NONBLOCK);
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    *out = fd;
    return GS_OK;
}

static int send_all(int fd, const void *data, size_t size, int timeout_s)
{
    const uint8_t *p = data;

    while (size) {
        ssize_t n;

        if (wait_fd(fd, POLLOUT, timeout_s) != 1)
            return GS_ENET;
        n = send(fd, p, size, 0);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return GS_ENET;
        p += n;
        size -= (size_t)n;
    }
    return GS_OK;
}

/* ---- control connection ---------------------------------------------------- */

static void ftp_drop(ftp_fs *fs);

/* One line of the control connection, without CRLF. */
static int read_line(ftp_fs *fs, char *line, size_t size)
{
    for (;;) {
        char *nl = memchr(fs->in, '\n', fs->inlen);
        ssize_t n;

        if (nl) {
            size_t len = (size_t)(nl - fs->in);

            if (len && fs->in[len - 1] == '\r')
                len--;
            if (len >= size)
                len = size - 1;
            memcpy(line, fs->in, len);
            line[len] = '\0';
            fs->inlen -= (size_t)(nl - fs->in) + 1;
            memmove(fs->in, nl + 1, fs->inlen);
            return GS_OK;
        }
        if (fs->inlen == sizeof(fs->in))
            fs->inlen = 0; /* overlong line: keep its end only */
        if (wait_fd(fs->ctl, POLLIN, fs->timeout_s) != 1)
            return GS_ENET;
        n = recv(fs->ctl, fs->in + fs->inlen, sizeof(fs->in) - fs->inlen, 0);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return GS_ENET;
        fs->inlen += (size_t)n;
    }
}

/* A whole reply; its code, or a negative gs_err. The lines between the
 * first and the last one of a multi-line reply go to lines (optional). */
static int read_reply_lines(ftp_fs *fs, char *lines, size_t lines_size)
{
    char line[FTP_LINE_MAX];
    int code, rc;
    size_t used = 0;

    if (lines && lines_size)
        lines[0] = '\0';
    if (fs->ctl < 0)
        return GS_ENET;
    rc = read_line(fs, line, sizeof(line));
    if (rc) {
        ftp_drop(fs);
        return rc;
    }
    if (strlen(line) < 3 || line[0] < '1' || line[0] > '5') {
        ftp_drop(fs);
        return GS_EIO;
    }
    code = (line[0] - '0') * 100 + (line[1] - '0') * 10 + (line[2] - '0');
    gs_strlcpy(fs->last, line, sizeof(fs->last));
    if (line[3] == '-') {
        char end[5];

        snprintf(end, sizeof(end), "%.3s ", line);
        for (;;) {
            rc = read_line(fs, line, sizeof(line));
            if (rc) {
                ftp_drop(fs);
                return rc;
            }
            if (!strncmp(line, end, 4) || (strlen(line) == 3 && !strncmp(line, end, 3)))
                break;
            if (lines && used + strlen(line) + 2 < lines_size) {
                used += (size_t)snprintf(lines + used, lines_size - used, "%s\n", line);
            }
        }
    }
    return code;
}

static int read_reply(ftp_fs *fs)
{
    return read_reply_lines(fs, NULL, 0);
}

static void detach(ftp_fs *fs);

/* Sends "CMD arg" and reads the reply. */
static int command_lines(ftp_fs *fs, char *lines, size_t lines_size, const char *cmd, const char *arg)
{
    char line[FTP_LINE_MAX];
    int n, rc;

    if (fs->active)
        detach(fs);
    if (fs->ctl < 0)
        return GS_ENET;
    if (arg && strpbrk(arg, "\r\n"))
        return GS_EINVAL;
    n = snprintf(line, sizeof(line), "%s%s%s\r\n", cmd, arg ? " " : "", arg ? arg : "");
    if (n < 0 || (size_t)n >= sizeof(line))
        return GS_EINVAL;
    rc = send_all(fs->ctl, line, (size_t)n, fs->timeout_s);
    if (rc) {
        ftp_drop(fs);
        return rc;
    }
    return read_reply_lines(fs, lines, lines_size);
}

static int command(ftp_fs *fs, const char *cmd, const char *arg)
{
    return command_lines(fs, NULL, 0, cmd, arg);
}

/* Maps a reply code to an error for a command on a path. */
static int map_code(int code)
{
    if (code < 0)
        return code;
    if (code < 400)
        return GS_OK;
    switch (code) {
    case 421: return GS_ENET;
    case 425:
    case 426: return GS_ENET;
    case 452:
    case 552: return GS_ENOSPC;
    case 530:
    case 532: return GS_EAUTH;
    case 550: return GS_ENOENT;
    case 553: return GS_EACCES;
    case 500:
    case 501:
    case 502:
    case 504: return GS_ENOTSUP;
    default: return GS_EIO;
    }
}

/* "/<root>/<path>" */
static int full_path(ftp_fs *fs, const char *path, char *out, size_t size)
{
    char rel[GS_PATH_MAX];

    if (gs_path_join(rel, sizeof(rel), fs->cfg.path, path))
        return GS_EINVAL;
    while (rel[0] && rel[strlen(rel) - 1] == '/')
        rel[strlen(rel) - 1] = '\0';
    if ((size_t)snprintf(out, size, "/%s", rel) >= size)
        return GS_EINVAL;
    return GS_OK;
}

/* ---- data connections --------------------------------------------------------- */

static int open_data(ftp_fs *fs, int *out)
{
    struct sockaddr_storage a = fs->peer;
    unsigned port = 0;
    int code;

    if (!fs->epsv_failed) {
        code = command(fs, "EPSV", NULL);
        if (code == 229) {
            const char *p = strchr(fs->last, '(');

            if (p && p[1] && p[2] == p[1] && p[3] == p[1])
                port = (unsigned)strtoul(p + 4, NULL, 10);
        } else if (code < 0) {
            return code;
        } else {
            fs->epsv_failed = true;
        }
    }
    if (!port) {
        unsigned h[6];
        const char *p;

        code = command(fs, "PASV", NULL);
        if (code != 227)
            return code < 0 ? code : GS_EIO;
        /* The address in the reply is ignored: servers behind NAT get it
         * wrong. The data comes from the same host as the control. */
        for (p = fs->last + 4; *p && (*p < '0' || *p > '9'); p++)
            ;
        if (sscanf(p, "%u,%u,%u,%u,%u,%u", &h[0], &h[1], &h[2], &h[3], &h[4], &h[5]) != 6)
            return GS_EIO;
        port = (h[4] & 255) << 8 | (h[5] & 255);
    }
    if (!port || port > 65535)
        return GS_EIO;
    if (a.ss_family == AF_INET)
        ((struct sockaddr_in *)&a)->sin_port = htons((uint16_t)port);
    else if (a.ss_family == AF_INET6)
        ((struct sockaddr_in6 *)&a)->sin6_port = htons((uint16_t)port);
    else
        return GS_EIO;
    return connect_addr((struct sockaddr *)&a, fs->peer_len, fs->timeout_s, out) ? GS_ENET : GS_OK;
}

/* Opens a data connection and starts cmd on it (150/125 expected). */
static int start_transfer(ftp_fs *fs, const char *cmd, const char *arg, uint64_t rest, int *out)
{
    int data = -1, code, rc;

    rc = open_data(fs, &data);
    if (rc)
        return rc;
    if (rest) {
        char n[24];

        snprintf(n, sizeof(n), "%llu", (unsigned long long)rest);
        code = command(fs, "REST", n);
        if (code != 350) {
            close_fd(&data);
            return code < 0 ? code : GS_ENOTSUP;
        }
    }
    code = command(fs, cmd, arg);
    if (code != 150 && code != 125) {
        close_fd(&data);
        return code < 0 ? code : map_code(code) ? map_code(code) : GS_EIO;
    }
    *out = data;
    return GS_OK;
}

/* Closes the data connection and reads the final reply of the transfer. */
static int end_transfer(ftp_fs *fs, int *data, bool aborted)
{
    int code;

    if (*data < 0)
        return GS_OK;
    if (aborted)
        shutdown(*data, SHUT_RDWR);
    close_fd(data);
    code = read_reply(fs);
    if (code < 0)
        return code;
    if (aborted)
        return GS_OK; /* 226 or 426, both fine */
    return code / 100 == 2 ? GS_OK : map_code(code) ? map_code(code) : GS_EIO;
}

/* Ends the running transfer so the control connection is free. The file
 * goes on from its position the next time it is used. */
static void detach(ftp_fs *fs)
{
    ftp_file *f = fs->active;

    fs->active = NULL;
    if (!f || f->data < 0)
        return;
    end_transfer(fs, &f->data, !f->writing && !f->eof);
}

/* ---- session --------------------------------------------------------------- */

static void ftp_drop(ftp_fs *fs)
{
    if (fs->active) {
        close_fd(&fs->active->data);
        fs->active = NULL;
    }
    close_fd(&fs->ctl);
    fs->inlen = 0;
}

static int ftp_connect(ftp_fs *fs, char *detail, size_t detail_size)
{
    struct addrinfo hints, *res = NULL, *ai;
    char port[12], feat[2048];
    int code, rc = GS_EHOST;

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    snprintf(port, sizeof(port), "%u", fs->cfg.port ? fs->cfg.port : 21);
    if (getaddrinfo(fs->cfg.host, port, &hints, &res) || !res) {
        if (detail && detail_size)
            snprintf(detail, detail_size, "cannot resolve %s", fs->cfg.host);
        return GS_EHOST;
    }
    for (ai = res; ai; ai = ai->ai_next) {
        rc = connect_addr(ai->ai_addr, (socklen_t)ai->ai_addrlen, FTP_CONNECT_TIMEOUT_S, &fs->ctl);
        if (rc == GS_OK) {
            memcpy(&fs->peer, ai->ai_addr, ai->ai_addrlen);
            fs->peer_len = (socklen_t)ai->ai_addrlen;
            break;
        }
    }
    freeaddrinfo(res);
    if (rc) {
        GS_LOGW("ftp: connect %s:%s failed", fs->cfg.host, port);
        return rc;
    }
    fs->inlen = 0;
    fs->timeout_s = FTP_CONNECT_TIMEOUT_S;
    code = read_reply(fs);
    if (code != 220) {
        rc = code < 0 ? GS_EHOST : GS_EIO;
        goto fail;
    }
    code = command(fs, "USER", fs->cfg.username[0] ? fs->cfg.username : "anonymous");
    if (code == 331 || code == 332) {
        /* The password goes out but never into the log. */
        code = command(fs, "PASS", fs->cfg.username[0] ? fs->cfg.password : "anonymous@");
    }
    if (code != 230 && code != 202) {
        rc = code < 0 ? GS_ENET : (code == 530 || code == 331 || code == 332 || code / 100 == 5) ? GS_EAUTH : GS_EIO;
        goto fail;
    }
    fs->timeout_s = FTP_TIMEOUT_S;
    code = command_lines(fs, feat, sizeof(feat), "FEAT", NULL);
    if (code == 211) {
        char *p;

        for (p = feat; *p; p++)
            *p = (char)(*p >= 'a' && *p <= 'z' ? *p - 'a' + 'A' : *p);
        fs->mlst = strstr(feat, "MLST") != NULL;
        fs->utf8 = strstr(feat, "UTF8") != NULL;
    } else if (code < 0) {
        rc = code;
        goto fail;
    }
    if (fs->utf8)
        command(fs, "OPTS", "UTF8 ON");
    code = command(fs, "TYPE", "I");
    if (code != 200) {
        rc = code < 0 ? code : GS_EIO;
        goto fail;
    }
    fs->base.io_size = FTP_IO_SIZE;
    snprintf(fs->base.info, sizeof(fs->base.info), "FTP %.64s:%s%s", fs->cfg.host, port,
             fs->mlst ? ", MLSD" : ", LIST");
    return GS_OK;

fail:
    if (detail && detail_size)
        snprintf(detail, detail_size, "%s", fs->last);
    GS_LOGW("ftp: login to %s:%s failed: %s", fs->cfg.host, port, fs->last);
    ftp_drop(fs);
    return rc;
}

/* ---- listings ------------------------------------------------------------- */

static int64_t days_from_civil(int y, unsigned m, unsigned d)
{
    int era;
    unsigned yoe, doy, doe;

    y -= m <= 2;
    era = (y >= 0 ? y : y - 399) / 400;
    yoe = (unsigned)(y - era * 400);
    doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return (int64_t)era * 146097 + (int64_t)doe - 719468;
}

/* "YYYYMMDDHHMMSS[.sss]" (UTC) */
static int64_t parse_time(const char *s)
{
    int y, mo, d, h, mi, se;

    if (sscanf(s, "%4d%2d%2d%2d%2d%2d", &y, &mo, &d, &h, &mi, &se) != 6 || mo < 1 || mo > 12 || d < 1 || d > 31)
        return 0;
    return days_from_civil(y, (unsigned)mo, (unsigned)d) * 86400 + h * 3600 + mi * 60 + se;
}

/* "type=file;size=12;modify=20260101000000; name". Returns false for the
 * entries of the folder itself and its parent. */
static bool parse_facts(const char *line, gs_dirent *e, bool want_name)
{
    const char *sp = strchr(line, ' ');
    const char *p = line;
    bool typed = false;

    memset(e, 0, sizeof(*e));
    if (!sp)
        return false;
    while (p < sp) {
        const char *semi = memchr(p, ';', (size_t)(sp - p));
        const char *eq = memchr(p, '=', semi ? (size_t)(semi - p) : (size_t)(sp - p));
        size_t klen;

        if (!semi)
            semi = sp;
        if (eq) {
            klen = (size_t)(eq - p);
            if (klen == 4 && !strncasecmp(p, "type", 4)) {
                size_t vlen = (size_t)(semi - eq - 1);

                if (vlen == 4 && !strncasecmp(eq + 1, "file", 4)) {
                    typed = true;
                } else if ((vlen == 3 && !strncasecmp(eq + 1, "dir", 3))) {
                    e->is_dir = true;
                    typed = true;
                } else if (vlen == 4 && (!strncasecmp(eq + 1, "cdir", 4) || !strncasecmp(eq + 1, "pdir", 4))) {
                    return false;
                } else if (vlen > 7 && !strncasecmp(eq + 1, "OS.unix", 7)) {
                    /* links and devices: treat as files */
                    typed = true;
                }
            } else if (klen == 4 && !strncasecmp(p, "size", 4)) {
                e->size = strtoull(eq + 1, NULL, 10);
            } else if (klen == 6 && !strncasecmp(p, "modify", 6)) {
                e->mtime = parse_time(eq + 1);
            }
        }
        p = semi + 1;
    }
    if (!typed)
        return false;
    if (e->is_dir)
        e->size = 0;
    if (want_name) {
        const char *name = gs_path_base(sp + 1);

        if (!*name || !strcmp(name, ".") || !strcmp(name, ".."))
            return false;
        if (gs_strlcpy(e->name, name, sizeof(e->name)))
            return false;
    }
    return true;
}

static const char *const k_months[] = {"jan", "feb", "mar", "apr", "may", "jun",
                                       "jul", "aug", "sep", "oct", "nov", "dec"};

/* A LIST line: Unix ("drwxr-xr-x 1 u g 4096 Jan 1 2026 name") or DOS
 * ("01-01-26 10:00AM <DIR> name"). */
static bool parse_list_line(const char *line, gs_dirent *e)
{
    const char *p = line;
    int field;

    memset(e, 0, sizeof(*e));
    if (line[0] >= '0' && line[0] <= '9') {
        char a[16], b[16], c[32];
        int n = 0;

        if (sscanf(line, "%15s %15s %31s %n", a, b, c, &n) != 3 || !n)
            return false;
        e->is_dir = !strcasecmp(c, "<DIR>");
        e->size = e->is_dir ? 0 : strtoull(c, NULL, 10);
        p = line + n;
    } else {
        if (!strchr("-dlbcps", line[0]) || strlen(line) < 10)
            return false;
        e->is_dir = line[0] == 'd';
        /* perms links user group size month day time/year name */
        for (field = 0; field < 8; field++) {
            while (*p && *p != ' ')
                p++;
            while (*p == ' ')
                p++;
            if (!*p)
                return false;
            if (field == 3) {
                e->size = strtoull(p, NULL, 10);
                /* some servers leave out the group */
                {
                    const char *q = p;
                    size_t i;

                    while (*q && *q != ' ')
                        q++;
                    while (*q == ' ')
                        q++;
                    for (i = 0; i < 12; i++)
                        if (!strncasecmp(p, k_months[i], 3))
                            break;
                    if (i < 12) {
                        /* p is the month: the size was the field before */
                        e->size = 0;
                        field++;
                    }
                }
            }
        }
        if (line[0] == 'l') {
            char *arrow = strstr(p, " -> ");

            if (arrow) {
                size_t len = (size_t)(arrow - p);

                if (len >= sizeof(e->name))
                    return false;
                memcpy(e->name, p, len);
                e->name[len] = '\0';
                return strcmp(e->name, ".") && strcmp(e->name, "..");
            }
        }
        if (e->is_dir)
            e->size = 0;
    }
    if (!*p || !strcmp(p, ".") || !strcmp(p, "..") || gs_strlcpy(e->name, p, sizeof(e->name)))
        return false;
    return true;
}

/* The whole listing of dir, read before any callback runs. */
static int fetch_listing(ftp_fs *fs, const char *full, bool mlsd, char **text, size_t *len)
{
    char *buf = NULL;
    size_t used = 0, cap = 0;
    int data = -1, rc;

    rc = start_transfer(fs, mlsd ? "MLSD" : "LIST", full, 0, &data);
    if (rc)
        return rc;
    for (;;) {
        ssize_t n;

        if (cap - used < 8192) {
            char *g;

            cap = cap ? cap * 2 : 65536;
            if (cap > FTP_LIST_MAX || !(g = realloc(buf, cap + 1))) {
                free(buf);
                end_transfer(fs, &data, true);
                return GS_ENOMEM;
            }
            buf = g;
        }
        if (wait_fd(data, POLLIN, fs->timeout_s) != 1) {
            free(buf);
            close_fd(&data);
            ftp_drop(fs);
            return GS_ENET;
        }
        n = recv(data, buf + used, cap - used, 0);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0) {
            free(buf);
            close_fd(&data);
            ftp_drop(fs);
            return GS_ENET;
        }
        if (n == 0)
            break;
        used += (size_t)n;
    }
    rc = end_transfer(fs, &data, false);
    if (rc) {
        free(buf);
        return rc;
    }
    buf[used] = '\0';
    *text = buf;
    *len = used;
    return GS_OK;
}

static int f_list(gs_vfs *v, const char *dir, gs_list_cb cb, void *user)
{
    ftp_fs *fs = (ftp_fs *)v;
    char full[GS_PATH_MAX], *text = NULL, *line, *next;
    size_t len = 0;
    bool mlsd = fs->mlst && !fs->no_mlsd;
    int rc;

    if (full_path(fs, dir, full, sizeof(full)))
        return GS_EINVAL;
    rc = fetch_listing(fs, full, mlsd, &text, &len);
    if (rc == GS_ENOTSUP && mlsd) {
        fs->no_mlsd = true;
        mlsd = false;
        rc = fetch_listing(fs, full, false, &text, &len);
    }
    if (rc == GS_ENOENT || rc == GS_EIO) {
        gs_dirent st;
        int s;

        /* An empty folder can give 550 on some servers: tell them apart. */
        if (rc == GS_ENOENT && (s = v->ops->stat(v, dir, &st)) == GS_OK && st.is_dir)
            return GS_OK;
        return rc;
    }
    if (rc)
        return rc;
    for (line = text; rc == GS_OK && line && *line; line = next) {
        gs_dirent e;
        size_t l;

        next = strchr(line, '\n');
        if (next)
            *next++ = '\0';
        l = strlen(line);
        if (l && line[l - 1] == '\r')
            line[--l] = '\0';
        if (!l)
            continue;
        if (mlsd ? parse_facts(line, &e, true) : parse_list_line(line, &e))
            rc = cb(user, &e);
    }
    free(text);
    return rc;
}

/* ---- operations ---------------------------------------------------------- */

static int f_stat(gs_vfs *v, const char *path, gs_dirent *out)
{
    ftp_fs *fs = (ftp_fs *)v;
    char full[GS_PATH_MAX], lines[FTP_LINE_MAX];
    int code;

    if (full_path(fs, path, full, sizeof(full)))
        return GS_EINVAL;
    memset(out, 0, sizeof(*out));
    gs_strlcpy(out->name, gs_path_base(path), sizeof(out->name));
    if (fs->mlst) {
        code = command_lines(fs, lines, sizeof(lines), "MLST", full);
        if (code == 250) {
            char *p = lines;

            while (*p == ' ')
                p++;
            p[strcspn(p, "\r\n")] = '\0';
            if (parse_facts(p, out, false)) {
                gs_strlcpy(out->name, gs_path_base(path), sizeof(out->name));
                return GS_OK;
            }
        } else if (code < 0) {
            return code;
        } else if (code / 100 == 5 && code != 500 && code != 502) {
            return GS_ENOENT;
        }
    }
    /* SIZE answers for files; CWD tells folders. */
    code = command(fs, "SIZE", full);
    if (code < 0)
        return code;
    if (code == 213) {
        out->size = strtoull(fs->last + 4, NULL, 10);
        code = command(fs, "MDTM", full);
        if (code == 213)
            out->mtime = parse_time(fs->last + 4);
        return code < 0 ? code : GS_OK;
    }
    code = command(fs, "CWD", full);
    if (code < 0)
        return code;
    if (code / 100 == 2) {
        out->is_dir = true;
        command(fs, "CWD", "/");
        return GS_OK;
    }
    return GS_ENOENT;
}

static int f_open(gs_vfs *v, const char *path, bool writing, uint64_t offset, gs_file **out)
{
    ftp_fs *fs = (ftp_fs *)v;
    ftp_file *f = calloc(1, sizeof(*f));
    int rc;

    if (!f)
        return GS_ENOMEM;
    f->base.fs = v;
    f->writing = writing;
    f->data = -1;
    f->pos = offset;
    if (full_path(fs, path, f->path, sizeof(f->path))) {
        free(f);
        return GS_EINVAL;
    }
    if (writing && offset) {
        gs_dirent st;

        /* Resume: the file must be there with at least offset bytes. */
        rc = f_stat(v, path, &st);
        if (rc == GS_OK && (st.is_dir || st.size < offset))
            rc = GS_EINVAL;
        if (rc == GS_OK)
            rc = start_transfer(fs, st.size == offset ? "APPE" : "STOR", f->path, st.size == offset ? 0 : offset,
                                &f->data);
    } else if (writing) {
        rc = start_transfer(fs, "STOR", f->path, 0, &f->data);
    } else {
        rc = start_transfer(fs, "RETR", f->path, offset, &f->data);
    }
    if (rc) {
        free(f);
        return rc;
    }
    fs->active = f;
    *out = &f->base;
    return GS_OK;
}

static int f_open_read(gs_vfs *v, const char *path, uint64_t offset, gs_file **out)
{
    return f_open(v, path, false, offset, out);
}

static int f_open_write(gs_vfs *v, const char *path, uint64_t offset, gs_file **out)
{
    return f_open(v, path, true, offset, out);
}

/* Brings back the transfer of a detached file. */
static int resume(ftp_file *f)
{
    ftp_fs *fs = (ftp_fs *)f->base.fs;
    int rc;

    if (fs->active == f && f->data >= 0)
        return GS_OK;
    if (fs->active)
        detach(fs);
    rc = start_transfer(fs, f->writing ? "APPE" : "RETR", f->path, f->writing ? 0 : f->pos, &f->data);
    if (rc == GS_OK)
        fs->active = f;
    return rc;
}

static int64_t f_read(gs_file *gf, void *buf, size_t size)
{
    ftp_file *f = (ftp_file *)gf;
    ftp_fs *fs = (ftp_fs *)gf->fs;
    ssize_t n;
    int rc;

    if (f->writing)
        return GS_EINVAL;
    if (f->eof || !size)
        return 0;
    rc = resume(f);
    if (rc)
        return rc;
    for (;;) {
        if (wait_fd(f->data, POLLIN, fs->timeout_s) != 1) {
            ftp_drop(fs);
            return GS_ENET;
        }
        n = recv(f->data, buf, size, 0);
        if (n < 0 && errno == EINTR)
            continue;
        break;
    }
    if (n < 0) {
        ftp_drop(fs);
        return GS_ENET;
    }
    if (n == 0) {
        f->eof = true;
        fs->active = NULL;
        rc = end_transfer(fs, &f->data, false);
        return rc ? rc : 0;
    }
    f->pos += (uint64_t)n;
    return n;
}

static int f_write(gs_file *gf, const void *buf, size_t size)
{
    ftp_file *f = (ftp_file *)gf;
    ftp_fs *fs = (ftp_fs *)gf->fs;
    int rc;

    if (!f->writing)
        return GS_EINVAL;
    if (!size)
        return GS_OK;
    rc = resume(f);
    if (rc)
        return rc;
    rc = send_all(f->data, buf, size, fs->timeout_s);
    if (rc) {
        int code;

        /* A server that refuses more data (disk full) says why. */
        close_fd(&f->data);
        fs->active = NULL;
        code = fs->ctl >= 0 ? read_reply(fs) : GS_ENET;
        if (code == 452 || code == 552)
            return GS_ENOSPC;
        ftp_drop(fs);
        return rc;
    }
    f->pos += size;
    return GS_OK;
}

static int f_close(gs_file *gf)
{
    ftp_file *f = (ftp_file *)gf;
    ftp_fs *fs = (ftp_fs *)gf->fs;
    int rc = GS_OK;

    if (f->data >= 0) {
        if (fs->active == f)
            fs->active = NULL;
        rc = end_transfer(fs, &f->data, !f->writing && !f->eof);
    }
    if (fs->active == f)
        fs->active = NULL;
    free(f);
    return rc;
}

static int f_rename(gs_vfs *v, const char *from, const char *to)
{
    ftp_fs *fs = (ftp_fs *)v;
    char a[GS_PATH_MAX], b[GS_PATH_MAX];
    gs_dirent st;
    int code, rc;

    if (full_path(fs, from, a, sizeof(a)) || full_path(fs, to, b, sizeof(b)))
        return GS_EINVAL;
    /* RNTO replaces an existing file on most servers. */
    rc = f_stat(v, to, &st);
    if (rc == GS_OK)
        return GS_EEXIST;
    if (rc != GS_ENOENT)
        return rc;
    code = command(fs, "RNFR", a);
    if (code != 350) {
        /* 550 also means "in use" or "denied": only a missing source is
         * GS_ENOENT, which the callers take for "already gone". */
        if (code < 0)
            return code;
        rc = f_stat(v, from, &st);
        if (rc != GS_OK)
            return rc;
        rc = map_code(code);
        return rc == GS_OK || rc == GS_ENOENT ? GS_EIO : rc;
    }
    code = command(fs, "RNTO", b);
    return code / 100 == 2 ? GS_OK : code < 0 ? code : map_code(code) == GS_ENOENT ? GS_EIO : map_code(code);
}

/* A path command; on failure the path is looked at to tell why. */
static int path_cmd(ftp_fs *fs, const char *cmd, const char *path, bool exists_is_eexist)
{
    char full[GS_PATH_MAX];
    gs_dirent st;
    int code, rc;

    if (full_path(fs, path, full, sizeof(full)))
        return GS_EINVAL;
    code = command(fs, cmd, full);
    if (code < 0)
        return code;
    if (code / 100 == 2)
        return GS_OK;
    rc = f_stat(&fs->base, path, &st);
    if (rc == GS_ENOENT)
        return GS_ENOENT;
    if (rc)
        return rc;
    if (exists_is_eexist)
        return GS_EEXIST;
    return code == 550 ? GS_EACCES : map_code(code);
}

static int f_mkdir(gs_vfs *v, const char *path)
{
    ftp_fs *fs = (ftp_fs *)v;
    int rc = path_cmd(fs, "MKD", path, true);

    /* MKD of a missing parent fails with 550 and the path is not there. */
    return rc == GS_ENOENT ? GS_EIO : rc;
}

static int f_remove(gs_vfs *v, const char *path)
{
    return path_cmd((ftp_fs *)v, "DELE", path, false);
}

static int f_rmdir(gs_vfs *v, const char *path)
{
    /* A folder that is still there was not empty. */
    return path_cmd((ftp_fs *)v, "RMD", path, true);
}

static int f_df(gs_vfs *v, uint64_t *free_bytes, uint64_t *total_bytes)
{
    ftp_fs *fs = (ftp_fs *)v;
    char full[GS_PATH_MAX];
    int code;

    if (full_path(fs, "", full, sizeof(full)))
        return GS_EINVAL;
    /* draft-peterson-streamlined-ftp-command-extensions: "213 <bytes>" */
    code = command(fs, "AVBL", full);
    if (code < 0)
        return code;
    if (code != 213)
        return GS_ENOTSUP;
    *free_bytes = strtoull(fs->last + 4, NULL, 10);
    *total_bytes = 0;
    return GS_OK;
}

static int f_reconnect(gs_vfs *v)
{
    ftp_fs *fs = (ftp_fs *)v;

    if (fs->ctl >= 0)
        command(fs, "QUIT", NULL);
    ftp_drop(fs);
    return ftp_connect(fs, NULL, 0);
}

static void f_set_timeout(gs_vfs *v, int seconds)
{
    ((ftp_fs *)v)->timeout_s = seconds > 0 ? seconds : FTP_TIMEOUT_S;
}

static void f_destroy(gs_vfs *v)
{
    ftp_fs *fs = (ftp_fs *)v;

    if (fs->ctl >= 0 && !fs->active) {
        int t = fs->timeout_s;

        fs->timeout_s = 2;
        command(fs, "QUIT", NULL);
        fs->timeout_s = t;
    }
    ftp_drop(fs);
    memset(fs->cfg.password, 0, sizeof(fs->cfg.password));
    free(fs);
}

static const gs_vfs_ops k_ftp_ops = {
    .stat = f_stat,
    .list = f_list,
    .open_read = f_open_read,
    .open_write = f_open_write,
    .read = f_read,
    .write = f_write,
    .close = f_close,
    .rename = f_rename,
    .mkdir = f_mkdir,
    .remove = f_remove,
    .rmdir = f_rmdir,
    .df = f_df,
    .reconnect = f_reconnect,
    .set_timeout = f_set_timeout,
    .destroy = f_destroy,
};

gs_vfs *gs_vfs_ftp_create(const gs_remote_config *cfg, int *err, char *detail, size_t detail_size)
{
    ftp_fs *fs;
    int rc;

    if (detail && detail_size)
        detail[0] = '\0';
    if (!cfg->host[0]) {
        *err = GS_EINVAL;
        return NULL;
    }
    fs = calloc(1, sizeof(*fs));
    if (!fs) {
        *err = GS_ENOMEM;
        return NULL;
    }
    fs->cfg = *cfg;
    fs->ctl = -1;
    fs->timeout_s = FTP_TIMEOUT_S;
    fs->base.ops = &k_ftp_ops;
    fs->base.kind = "ftp";
    fs->base.is_remote = true;
    rc = ftp_connect(fs, detail, detail_size);
    if (rc == GS_OK) {
        gs_dirent st;

        /* The configured folder must exist; the root is not created. */
        rc = f_stat(&fs->base, "", &st);
        if (rc == GS_OK && !st.is_dir)
            rc = GS_ENOENT;
        if (rc == GS_ENOENT) {
            rc = GS_ENOSHARE;
            if (detail && detail_size)
                snprintf(detail, detail_size, "folder \"/%s\" not found on the server", fs->cfg.path);
        }
    }
    if (rc) {
        *err = rc;
        f_destroy(&fs->base);
        return NULL;
    }
    GS_LOGI("ftp: connected to %s (%s)", fs->cfg.host, fs->base.info);
    *err = GS_OK;
    return &fs->base;
}
