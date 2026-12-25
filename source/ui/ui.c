/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 */
#include "ui.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../core/log.h"
#include "../core/strutil.h"
#include "../model/flow.h"
#include "../model/launch.h"
#include "gfx.h"
#include "input.h"
#include "osk.h"

/* ---- layout --------------------------------------------------------------- */

#define GRID_COLS 6
#define CELL_W 200
#define CELL_H 236
#define ICON 168
#define GRID_X ((GFX_W - GRID_COLS * CELL_W) / 2)
#define GRID_Y 112
#define GRID_H 476 /* two rows */
#define NOTICE_MS 5000
#define GRAPH_MAX 512 /* points; halved (time per point doubled) when full */

/* The chosen plan in the Game sync dialog. */
static const gfx_color COL_SELECT = {0xe6, 0x00, 0x12, 0xff};

/* ---- state ---------------------------------------------------------------- */

typedef struct view_item {
    char name[GS_NAME_MAX];
    char title[GS_NAME_MAX];
    char version[0x11];
    gs_state st[GS_SIDES];
    uint64_t bytes[GS_SIDES];
    char problem[GS_SIDES][160];
    char updated[GS_SIDES][32];
    bool has_manifest[GS_SIDES];
    gs_plan plan, current, shown;
    bool conflict;
    char nro[GS_NAME_MAX]; /* local file in switch/nx2-relink */
    bool flow;             /* an nx2-flow game (nx2-flow/games) */
    char flow_target[GS_PATH_MAX]; /* what nx2-flow's game loader is given, "" if none */
    char flow_dir[GS_NAME_MAX];    /* local nx2-flow/<tid> folder name, "" if none */
    char blocked[200];     /* why it cannot be synced now, "" if it can */
    int group; /* sort order: 0 both sides, 1 console, 2 NAS, 3 leftovers */
    gs_need need;
    gs_compat compat;   /* against the host game */
    char compat_why[160];
} view_item;

/* A game deleted on both sides whose saves are kept (read only list). */
typedef struct deleted_item {
    char name[GS_NAME_MAX];
    char title[GS_NAME_MAX];
    bool saves[GS_SIDES];
    uint64_t bytes[GS_SIDES];
    char deleted_at[32];
} deleted_item;

typedef struct icon_slot {
    char name[GS_NAME_MAX];
    SDL_Texture *sharp, *blurred;
} icon_slot;

typedef enum screen { SCR_MAIN, SCR_GAME, SCR_SETTINGS, SCR_SYNC, SCR_DELETED } screen;

typedef enum mb_kind {
    MB_NONE = 0,
    MB_INFO,
    MB_EXIT,
    MB_CANCEL_SYNC,
    MB_DISCARD,
    MB_CREATE_FOLDER,
    MB_SAVE_ANYWAY,
    MB_SPACE_UNKNOWN,
    MB_SETTINGS_LEAVE,
    MB_DELETE_BOTH,
    MB_FTP_STOP,
    MB_LAUNCH,
} mb_kind;

typedef struct msgbox {
    mb_kind kind;
    char title[128];
    char body[1200];
    gfx_color title_color;
    const char *btn[3];
    int nbtn, sel;
} msgbox;

typedef enum set_op { OP_NONE, OP_TEST, OP_SAVE, OP_APPLY, OP_CREATE } set_op;
enum { FLD_TYPE, FLD_URL, FLD_USER, FLD_PASS, FLD_STRICT, FLD_TEST, FLD_SAVE, FLD_APPLY, FLD_CANCEL, FLD_COUNT };

static struct {
    gs_app *app;
    gs_host host; /* the game hbmenu runs over (fixed for the run) */
    char config_path[GS_PATH_MAX];
    gs_config cfg; /* as saved */

    screen scr;
    msgbox mb;

    view_item *items;
    size_t nitems;
    uint64_t gen;
    int focus, scroll_row;

    icon_slot *icons;
    size_t nicons;

    deleted_item *deleted;
    size_t ndeleted;
    int dscroll;

    /* FTP server. */
    gs_ftpd_status ftp;
    char ftp_ip[48];
    uint64_t ftp_ip_ms;

    /* Copied each frame. */
    gs_remote_state rstate;
    char rreason[160], rlabel[160], busy[160];
    uint64_t retry_at;
    bool df_known[GS_SIDES];
    uint64_t df_free[GS_SIDES];
    size_t pending;
    bool ready;
    char notice[256];
    uint64_t notice_seq, notice_until;

    /* Game dialog. */
    int gsel;
    gs_launch_cmd launch; /* path set: start it after exiting */
    bool flow_loader;     /* nx2-flow's game loader is on the card */

    /* Settings. */
    gs_config edit;
    int field;
    bool osk_active;
    int osk_field;
    set_op op;
    bool edited;

    /* Sync view. */
    gs_sync_phase sphase;
    uint64_t sync_start_ms, sample_ms;
    uint64_t samples[13][2]; /* (ms, done bytes) every 250 ms */
    int nsamples;
    float graph[GRAPH_MAX]; /* speed of the whole sync, one point per graph_step_ms */
    int ngraph;
    uint64_t graph_ms, graph_step_ms, speed;
    bool cancel_sent;
} u;

/* ---- helpers -------------------------------------------------------------- */

static const char *display_name(const view_item *v)
{
    return v->title[0] ? v->title : v->name;
}

static void fmt_size(char *out, size_t size, uint64_t bytes)
{
    gs_format_size(out, size, bytes);
}

static void fmt_time(char *out, size_t size, const char *iso)
{
    /* "2026-12-11T04:00:00Z" -> "2026-12-11 04:00 UTC" */
    if (!iso || strlen(iso) < 16) {
        gs_strlcpy(out, "-", size);
        return;
    }
    snprintf(out, size, "%.10s %.5s UTC", iso, iso + 11);
}

static icon_slot *icon_find(const char *name)
{
    size_t i;

    for (i = 0; i < u.nicons; i++)
        if (!strcmp(u.icons[i].name, name))
            return &u.icons[i];
    return NULL;
}

static void take_icons(void)
{
    size_t n, i;
    gs_icon_msg *m = gs_app_take_icons(u.app, &n);

    for (i = 0; i < n; i++) {
        icon_slot *s = icon_find(m[i].name);

        if (!s) {
            icon_slot *grown = realloc(u.icons, (u.nicons + 1) * sizeof(*grown));

            if (grown) {
                u.icons = grown;
                s = &u.icons[u.nicons++];
                memset(s, 0, sizeof(*s));
                gs_strlcpy(s->name, m[i].name, sizeof(s->name));
            }
        }
        if (s) {
            if (s->sharp)
                SDL_DestroyTexture(s->sharp);
            if (s->blurred)
                SDL_DestroyTexture(s->blurred);
            gfx_icon_create(m[i].jpg, m[i].size, &s->sharp, &s->blurred);
        }
        free(m[i].jpg);
    }
    free(m);
}

/* Games on both sides first, then the ones on the console, then the ones
 * only on the NAS; by name inside each group. */
static int item_group(const view_item *v)
{
    bool l = v->st[GS_SIDE_LOCAL] == GS_STATE_COMPLETE || v->st[GS_SIDE_LOCAL] == GS_STATE_DAMAGED;
    bool r = v->st[GS_SIDE_REMOTE] == GS_STATE_COMPLETE || v->st[GS_SIDE_REMOTE] == GS_STATE_DAMAGED;

    return l && r ? 0 : l ? 1 : r ? 2 : 3;
}

static int cmp_items(const void *pa, const void *pb)
{
    const view_item *a = pa, *b = pb;
    int c;

    if (a->group != b->group)
        return a->group - b->group;
    c = gs_strcasecmp(display_name(a), display_name(b));
    return c ? c : strcmp(a->name, b->name);
}

static const char *deleted_name(const deleted_item *d)
{
    return d->title[0] ? d->title : d->name;
}

static int cmp_deleted(const void *pa, const void *pb)
{
    int c = gs_strcasecmp(deleted_name(pa), deleted_name(pb));

    return c ? c : strcmp(((const deleted_item *)pa)->name, ((const deleted_item *)pb)->name);
}

/* Copies what the screens need from the shared state. */
static void snapshot(void)
{
    gs_app *a = u.app;
    size_t i;

    pthread_mutex_lock(&a->lock);
    u.rstate = a->remote_state;
    gs_strlcpy(u.rreason, a->remote_reason, sizeof(u.rreason));
    gs_strlcpy(u.rlabel, a->remote_label, sizeof(u.rlabel));
    gs_strlcpy(u.busy, a->busy, sizeof(u.busy));
    u.retry_at = a->retry_at_ms;
    for (i = 0; i < GS_SIDES; i++) {
        u.df_known[i] = a->df_known[i];
        u.df_free[i] = a->df_free[i];
    }
    u.ready = a->ready;
    u.pending = gs_app_pending_locked(a);
    u.sphase = a->sync.phase;
    if (a->notice_seq != u.notice_seq) {
        u.notice_seq = a->notice_seq;
        gs_strlcpy(u.notice, a->notice, sizeof(u.notice));
        u.notice_until = gs_now_ms() + NOTICE_MS;
    }
    if (a->list_gen != u.gen || !u.items) {
        char lp[GS_PATH_MAX];
        view_item *n = a->list.count ? calloc(a->list.count, sizeof(*n)) : NULL;
        deleted_item *d = a->list.count ? calloc(a->list.count, sizeof(*d)) : NULL;
        size_t nn = 0, nd = 0;

        /* Looked for again on every rescan only. */
        snprintf(lp, sizeof(lp), "%s/%s", a->local_root, GS_LAUNCH_FLOW_LOADER);
        u.flow_loader = !access(lp, F_OK);
        if ((n && d) || !a->list.count) {
            for (i = 0; i < a->list.count; i++) {
                const gs_game *g = &a->list.items[i];
                view_item *v;
                int s;

                if (gs_game_is_deleted(g)) {
                    deleted_item *e = &d[nd++];

                    gs_strlcpy(e->name, g->name, sizeof(e->name));
                    for (s = 0; s < GS_SIDES; s++) {
                        const gs_side *sd = &g->side[s];

                        e->saves[s] = sd->state == GS_STATE_RESIDUAL;
                        e->bytes[s] = sd->bytes;
                        if (sd->manifest && sd->manifest->deleted) {
                            if (!e->title[0])
                                gs_strlcpy(e->title, sd->manifest->title, sizeof(e->title));
                            if (strcmp(sd->manifest->deleted_at, e->deleted_at) > 0)
                                gs_strlcpy(e->deleted_at, sd->manifest->deleted_at, sizeof(e->deleted_at));
                        }
                    }
                    if (!e->title[0])
                        gs_strlcpy(e->title, g->title, sizeof(e->title));
                    for (s = 0; s < GS_SIDES && !e->title[0]; s++)
                        gs_strlcpy(e->title, g->side[s].label, sizeof(e->title));
                    continue;
                }
                v = &n[nn++];

                gs_strlcpy(v->name, g->name, sizeof(v->name));
                gs_strlcpy(v->title, g->title, sizeof(v->title));
                for (s = 0; s < GS_SIDES && !v->title[0]; s++)
                    gs_strlcpy(v->title, g->side[s].label, sizeof(v->title));
                v->flow = gs_game_is_flow(g);
                if (v->flow) {
                    gs_flow_launch_target(&g->side[GS_SIDE_LOCAL], v->flow_target, sizeof(v->flow_target));
                    gs_strlcpy(v->flow_dir, g->side[GS_SIDE_LOCAL].dir, sizeof(v->flow_dir));
                }
                gs_strlcpy(v->blocked, gs_game_blocked_reason(g) ? gs_game_blocked_reason(g) : "",
                           sizeof(v->blocked));
                gs_strlcpy(v->version, g->version, sizeof(v->version));
                for (s = 0; s < GS_SIDES; s++) {
                    v->st[s] = g->side[s].state;
                    v->bytes[s] = g->side[s].bytes;
                    gs_strlcpy(v->problem[s], g->side[s].problem, sizeof(v->problem[s]));
                    v->has_manifest[s] = g->side[s].manifest != NULL;
                    if (g->side[s].manifest)
                        gs_strlcpy(v->updated[s], g->side[s].manifest->updated, sizeof(v->updated[s]));
                }
                v->plan = g->plan;
                v->current = gs_game_current_plan(g);
                v->shown = gs_app_shown_plan(g);
                v->conflict = g->conflict;
                gs_strlcpy(v->nro, g->side[GS_SIDE_LOCAL].nro, sizeof(v->nro));
                v->group = item_group(v);
                v->need = g->need;
                v->compat = gs_compat_check(&u.host, &v->need, v->compat_why, sizeof(v->compat_why));
            }
            if (nn > 1)
                qsort(n, nn, sizeof(*n), cmp_items);
            if (nd > 1)
                qsort(d, nd, sizeof(*d), cmp_deleted);
            /* Keep the focus on the same game across list changes. */
            if (u.items && u.focus >= 0 && (size_t)u.focus < u.nitems) {
                const char *keep = u.items[u.focus].name;

                for (i = 0; i < nn; i++)
                    if (!strcmp(n[i].name, keep)) {
                        u.focus = (int)i;
                        break;
                    }
            }
            free(u.items);
            u.items = n;
            u.nitems = nn;
            free(u.deleted);
            u.deleted = d;
            u.ndeleted = nd;
            u.gen = a->list_gen;
            if (u.focus >= (int)u.nitems)
                u.focus = u.nitems ? (int)u.nitems - 1 : 0;
        } else {
            free(n);
            free(d);
        }
    }
    pthread_mutex_unlock(&a->lock);

    /* The FTP server belongs to this thread. */
    gs_app_ftp_status(a, &u.ftp);
    if (u.ftp.running && gs_now_ms() >= u.ftp_ip_ms) {
        gs_ftpd_local_ip(u.ftp_ip, sizeof(u.ftp_ip));
        u.ftp_ip_ms = gs_now_ms() + 3000;
    }
}

static void mb_open(mb_kind kind, const char *title, gfx_color tc, const char *b0, const char *b1, const char *fmt,
                    ...) __attribute__((format(printf, 6, 7)));

static void mb_open(mb_kind kind, const char *title, gfx_color tc, const char *b0, const char *b1, const char *fmt,
                    ...)
{
    va_list ap;

    memset(&u.mb, 0, sizeof(u.mb));
    u.mb.kind = kind;
    gs_strlcpy(u.mb.title, title, sizeof(u.mb.title));
    u.mb.title_color = tc;
    va_start(ap, fmt);
    vsnprintf(u.mb.body, sizeof(u.mb.body), fmt, ap);
    va_end(ap);
    u.mb.btn[0] = b0 ? b0 : "OK";
    u.mb.nbtn = 1;
    if (b1) {
        u.mb.btn[1] = b1;
        u.mb.nbtn = 2;
    }
}

static void button(int x, int y, int w, const char *label, bool focus, bool enabled)
{
    gfx_color bg = !enabled ? COL_PANEL : focus ? COL_ACCENT : COL_PANEL2;
    gfx_color fg = !enabled ? COL_DISABLED : focus ? COL_BG : COL_TEXT;

    gfx_round(x, y, w, 48, 10, bg);
    gfx_text(label, FS_BODY, x + w / 2, y + 12, fg, ALIGN_CENTER, w - 12);
}

static void bar(int x, int y, int w, int h, uint64_t done, uint64_t total, gfx_color c)
{
    int fill = total ? (int)((double)w * (double)(done > total ? total : done) / (double)total) : 0;

    gfx_round(x, y, w, h, h / 2, COL_BG);
    if (fill > 0)
        gfx_round(x, y, fill < h ? h : fill, h, h / 2, c);
}

/* ---- status dots ---------------------------------------------------------- */

static void side_mark(int cx, int cy, gs_state st, gs_state other, gfx_color c)
{
    if (st == GS_STATE_COMPLETE)
        gfx_dot(cx, cy, 11, c);
    else if (st == GS_STATE_DAMAGED || (st == GS_STATE_RESIDUAL && other != GS_STATE_COMPLETE))
        gfx_broken(cx, cy, 11, c);
    else if (st == GS_STATE_RESIDUAL)
        gfx_frame(cx - 9, cy - 9, 18, 18, 9, 3, c); /* save files kept here */
}

/* The marks a plan leaves on the icon: local dot on the left, remote dot
 * (cx, cy) on the right, a ring where only the saves stay. */
static void plan_marks(gs_plan plan, int cx, int cy, uint8_t alpha)
{
    gfx_color local = COL_LOCAL, remote = COL_REMOTE;

    local.a = remote.a = alpha;
    if (plan == GS_PLAN_BOTH || plan == GS_PLAN_REMOTE)
        gfx_dot(cx, cy, 11, remote);
    if (plan == GS_PLAN_BOTH || plan == GS_PLAN_LOCAL)
        gfx_dot(cx - 30, cy, 11, local);
    /* "Remote only" keeps the saves here; "delete" keeps them on both. */
    if (plan == GS_PLAN_REMOTE || plan == GS_PLAN_DELETE)
        gfx_frame(cx - 39, cy - 9, 18, 18, 9, 3, local);
    if (plan == GS_PLAN_DELETE)
        gfx_frame(cx - 9, cy - 9, 18, 18, 9, 3, remote);
}

/* Top right of an icon: the target plan when changed, else the state. */
static void draw_dots(const view_item *v, int right, int top)
{
    int cx = right - 18, cy = top + 18;
    bool remote_on = u.rstate == GS_REMOTE_ONLINE;

    gfx_round(cx - 52, cy - 16, 68, 32, 16, (gfx_color){0, 0, 0, 0x90});
    if (v->plan != GS_PLAN_NONE) {
        plan_marks(v->plan, cx, cy, 0xff);
        return;
    }
    if (remote_on)
        side_mark(cx, cy, v->st[GS_SIDE_REMOTE], v->st[GS_SIDE_LOCAL], COL_REMOTE);
    side_mark(remote_on ? cx - 30 : cx, cy, v->st[GS_SIDE_LOCAL], v->st[GS_SIDE_REMOTE], COL_LOCAL);
}

/* Top left of an icon: the space the game takes (the bigger side). */
static void draw_size(const view_item *v, int left, int top)
{
    uint64_t b = v->bytes[GS_SIDE_LOCAL] > v->bytes[GS_SIDE_REMOTE] ? v->bytes[GS_SIDE_LOCAL]
                                                                    : v->bytes[GS_SIDE_REMOTE];
    char sz[32];
    int w;

    if (!b)
        return;
    fmt_size(sz, sizeof(sz), b);
    w = gfx_text_width(sz, FS_SMALL);
    if (w > 84)
        w = 84;
    gfx_round(left + 2, top + 2, w + 20, 32, 16, (gfx_color){0, 0, 0, 0x90});
    gfx_text(sz, FS_SMALL, left + 12, top + 7, COL_TEXT, ALIGN_LEFT, 84);
}

/* Bottom left of an icon: "!" when the host game may be too small for it
 * (red: likely fails at start, yellow: may crash later). */
static void draw_warn(const view_item *v, int left, int bottom)
{
    gfx_color c;
    int cx = left + 20, cy = bottom - 20;

    if (v->compat != GS_COMPAT_BAD && v->compat != GS_COMPAT_WARN)
        return;
    c = v->compat == GS_COMPAT_BAD ? COL_ERROR : COL_WARN;
    gfx_dot(cx, cy, 17, (gfx_color){0, 0, 0, 0xb0});
    gfx_dot(cx, cy, 14, c);
    gfx_text("!", FS_LABEL, cx, cy - 14, (gfx_color){0, 0, 0, 0xff}, ALIGN_CENTER, 0);
}

/* The host line: which game hbmenu runs over and what it allows. */
static void host_line(char *out, size_t size)
{
    if (!u.host.known) {
        snprintf(out, size, "Host game: unknown");
        return;
    }
    snprintf(out, size, "Host: %s  \xc2\xb7  GPU %d MB  \xc2\xb7  SysRes %d MB  \xc2\xb7  ! = may not run on it",
             u.host.name, u.host.gpu_mb, u.host.sysres_mb);
}

static void draw_icon(const view_item *v, int x, int y, int size, bool pending)
{
    icon_slot *ic = icon_find(v->name);
    uint8_t alpha = pending ? 0x80 : 0xff;

    if (ic && ic->sharp)
        gfx_image(pending && ic->blurred ? ic->blurred : ic->sharp, x, y, size, size, alpha);
    else
        gfx_default_icon(x, y, size, display_name(v), alpha);
}

/* ---- main screen ---------------------------------------------------------- */

static void remote_line(char *out, size_t size)
{
    char a[32], b[32];

    if (u.df_known[GS_SIDE_LOCAL])
        fmt_size(a, sizeof(a), u.df_free[GS_SIDE_LOCAL]);
    else
        gs_strlcpy(a, "?", sizeof(a));
    if (u.rstate == GS_REMOTE_ONLINE && u.df_known[GS_SIDE_REMOTE])
        fmt_size(b, sizeof(b), u.df_free[GS_SIDE_REMOTE]);
    else
        gs_strlcpy(b, u.rstate == GS_REMOTE_ONLINE ? "unknown" : "-", sizeof(b));
    snprintf(out, size, "Local %s free  \xc2\xb7  NAS %s free  \xc2\xb7  %s", a, b,
             u.rstate == GS_REMOTE_UNCONFIGURED ? "NAS not configured" : u.rlabel);
}

static void ftp_line(char *out, size_t size)
{
    if (!u.ftp.running) {
        snprintf(out, size, "FTP server off - press L to turn it on");
        return;
    }
    snprintf(out, size, "FTP  ftp://%s:%u  (any user/password)  \xc2\xb7  %s%s%s",
             u.ftp_ip[0] ? u.ftp_ip : "<console IP>", u.ftp.port,
             u.ftp.writing ? "writing, " : "", u.ftp.client ? "client " : "no client", u.ftp.client ? u.ftp.peer : "");
}

static void draw_banner(void)
{
    char msg[300];
    gfx_color c = COL_WARN;

    switch (u.rstate) {
    case GS_REMOTE_UNCONFIGURED:
        snprintf(msg, sizeof(msg), "NAS not configured - press  -  to set it up. Only local games are shown.");
        c = COL_ACCENT;
        break;
    case GS_REMOTE_CONNECTING:
        snprintf(msg, sizeof(msg), "Connecting to the NAS...");
        break;
    case GS_REMOTE_OFFLINE: {
        uint64_t now = gs_now_ms();
        unsigned left = u.retry_at > now ? (unsigned)((u.retry_at - now + 999) / 1000) : 0;

        snprintf(msg, sizeof(msg), "NAS unavailable: %s. Remote games are hidden. Retrying%s%u s",
                 u.rreason[0] ? u.rreason : "no connection", left ? " in " : "", left);
        if (!left)
            snprintf(msg, sizeof(msg), "NAS unavailable: %s. Remote games are hidden. Retrying...",
                     u.rreason[0] ? u.rreason : "no connection");
        c = COL_ERROR;
        break;
    }
    default:
        return;
    }
    gfx_round(GRID_X, 64, GRID_COLS * CELL_W, 38, 10, (gfx_color){c.r / 4, c.g / 4, c.b / 4, 0xff});
    gfx_dot(GRID_X + 22, 83, 7, c);
    gfx_text(msg, FS_BODY, GRID_X + 40, 71, c, ALIGN_LEFT, GRID_COLS * CELL_W - 60);
}

static void draw_main(void)
{
    char line[400];
    int rows = (int)((u.nitems + GRID_COLS - 1) / GRID_COLS), r, c;

    gfx_text("NAS Game Shelf for Switch 2", FS_TITLE, GRID_X, 18, COL_TEXT, ALIGN_LEFT, 0);
    gfx_text("+ Exit     - Setting", FS_BODY, GFX_W - GRID_X, 24, COL_DIM, ALIGN_RIGHT, 0);
    if (u.busy[0])
        gfx_text(u.busy, FS_SMALL, GFX_W / 2, 28, COL_DIM, ALIGN_CENTER, 0);
    host_line(line, sizeof(line));
    gfx_text(line, FS_SMALL, GFX_W - GRID_X, 46, COL_DIM, ALIGN_RIGHT, 640);
    draw_banner();

    if (!u.ready) {
        gfx_text("Scanning the SD card...", FS_LABEL, GFX_W / 2, 320, COL_DIM, ALIGN_CENTER, 0);
    } else if (!u.nitems) {
        gfx_text("No games found in sdmc:/switch/nx2-relink", FS_LABEL, GFX_W / 2, 300, COL_DIM, ALIGN_CENTER, 0);
        gfx_text("Install games with nx2-relink, or configure the NAS to see remote ones.", FS_BODY, GFX_W / 2,
                 340, COL_DIM, ALIGN_CENTER, 0);
    }

    /* Keep the focused row on screen. */
    r = u.focus / GRID_COLS;
    if (r < u.scroll_row)
        u.scroll_row = r;
    if (r > u.scroll_row + 1)
        u.scroll_row = r - 1;
    for (r = u.scroll_row; r < rows && r < u.scroll_row + 2; r++)
        for (c = 0; c < GRID_COLS; c++) {
            size_t i = (size_t)r * GRID_COLS + c;
            const view_item *v;
            int x, y;

            if (i >= u.nitems)
                break;
            v = &u.items[i];
            x = GRID_X + c * CELL_W + (CELL_W - ICON) / 2;
            y = GRID_Y + (r - u.scroll_row) * CELL_H + 8;
            if ((int)i == u.focus) {
                gfx_round(x - 10, y - 10, ICON + 20, CELL_H - 8, 14, COL_PANEL2);
                gfx_frame(x - 10, y - 10, ICON + 20, CELL_H - 8, 14, 3, COL_ACCENT);
            }
            draw_icon(v, x, y, ICON, v->plan != GS_PLAN_NONE);
            draw_dots(v, x + ICON, y);
            draw_size(v, x, y);
            draw_warn(v, x, y + ICON);
            gfx_text(display_name(v), FS_BODY, x + ICON / 2, y + ICON + 10,
                     v->plan != GS_PLAN_NONE ? COL_WARN : COL_TEXT, ALIGN_CENTER, CELL_W - 12);
        }
    if (rows > 2) {
        int track = GRID_H - 16, th = track * 2 / rows, ty = GRID_Y + 8 + (track - th) * u.scroll_row / (rows - 2);

        gfx_round(GFX_W - 22, GRID_Y + 8, 8, track, 4, COL_PANEL);
        gfx_round(GFX_W - 22, ty, 8, th, 4, COL_DIM);
    }

    /* Footer: legend, buttons, free space. */
    gfx_fill(0, 596, GFX_W, 1, COL_PANEL2);
    {
        int x = GRID_X + 4, y = 620;

        gfx_dot(x + 10, y + 12, 10, COL_LOCAL);
        x += 28 + gfx_text("Local saved", FS_SMALL, x + 28, y + 2, COL_DIM, ALIGN_LEFT, 0) + 24;
        gfx_dot(x + 10, y + 12, 10, COL_REMOTE);
        x += 28 + gfx_text("Remote saved", FS_SMALL, x + 28, y + 2, COL_DIM, ALIGN_LEFT, 0) + 24;
        gfx_frame(x + 2, y + 4, 16, 16, 8, 3, COL_LOCAL);
        x += 28 + gfx_text("Save kept", FS_SMALL, x + 28, y + 2, COL_DIM, ALIGN_LEFT, 0) + 24;
        gfx_broken(x + 10, y + 12, 10, COL_DIM);
        x += 28 + gfx_text("Damaged", FS_SMALL, x + 28, y + 2, COL_DIM, ALIGN_LEFT, 0) + 24;
        gfx_round(x, y + 2, 20, 20, 4, (gfx_color){0x80, 0x80, 0x80, 0x80});
        gfx_text("Changed, not synced", FS_SMALL, x + 28, y + 2, COL_DIM, ALIGN_LEFT, 0);
    }
    {
        bool can_sync = u.pending && u.rstate == GS_REMOTE_ONLINE;
        char lbl[64];

        snprintf(lbl, sizeof(lbl), u.pending ? "Apply Sync (X)  [%zu]" : "Apply Sync (X)", u.pending);
        button(GFX_W - GRID_X - 520, 606, 300, lbl, can_sync, can_sync);
        button(GFX_W - GRID_X - 200, 606, 200, "Cancel all (Y)", false, u.pending > 0);
        /* Secondary: gray, the FTP one lit while the server runs. */
        button(GFX_W - GRID_X - 520, 662, 300, u.ftp.running ? "FTP server: On (L)" : "FTP server: Off (L)",
               u.ftp.running, true);
        button(GFX_W - GRID_X - 200, 662, 200, "Deleted saves (R)", false, u.ndeleted > 0);
    }
    remote_line(line, sizeof(line));
    gfx_text(line, FS_SMALL, GRID_X + 4, 666, COL_DIM, ALIGN_LEFT, GFX_W - 2 * GRID_X - 540);
    ftp_line(line, sizeof(line));
    gfx_text(line, FS_SMALL, GRID_X + 4, 690, u.ftp.running ? COL_OK : COL_DIM, ALIGN_LEFT,
             GFX_W - 2 * GRID_X - 540);
    if (u.notice[0] && gs_now_ms() < u.notice_until) {
        int w = gfx_text_width(u.notice, FS_BODY) + 48;

        if (w > GFX_W - 80)
            w = GFX_W - 80;
        gfx_round((GFX_W - w) / 2, 540, w, 44, 22, (gfx_color){0x10, 0x12, 0x16, 0xf0});
        gfx_text(u.notice, FS_BODY, GFX_W / 2, 550, COL_TEXT, ALIGN_CENTER, w - 32);
    }
}

static void start_sync(bool allow_unknown)
{
    u.cancel_sent = false;
    u.nsamples = u.ngraph = 0;
    u.speed = 0;
    u.sync_start_ms = u.sample_ms = u.graph_ms = gs_now_ms();
    u.graph_step_ms = 1000;
    gs_app_sync(u.app, allow_unknown);
    u.scr = SCR_SYNC;
}

static void input_main(unsigned b)
{
    int n = (int)u.nitems;

    if (n) {
        if (b & BTN_RIGHT && u.focus + 1 < n)
            u.focus++;
        if (b & BTN_LEFT && u.focus > 0)
            u.focus--;
        if (b & BTN_DOWN)
            u.focus = u.focus + GRID_COLS < n ? u.focus + GRID_COLS : n - 1;
        if (b & BTN_UP && u.focus >= GRID_COLS)
            u.focus -= GRID_COLS;
        if (b & BTN_A) {
            u.scr = SCR_GAME;
            u.gsel = -1;
        }
    }
    if (b & BTN_Y && u.pending) {
        size_t k;

        pthread_mutex_lock(&u.app->lock);
        k = gs_app_cancel_all_locked(u.app);
        pthread_mutex_unlock(&u.app->lock);
        GS_LOGI("ui: cancel all (%zu change(s))", k);
    }
    if (b & BTN_X && u.pending) {
        if (u.rstate != GS_REMOTE_ONLINE)
            mb_open(MB_INFO, "NAS not available", COL_ERROR, NULL, NULL,
                    "The changes need the NAS, which is not connected right now (%s).",
                    u.rreason[0] ? u.rreason : "not configured");
        else if (u.ftp.writing)
            mb_open(MB_INFO, "FTP transfer running", COL_WARN, NULL, NULL,
                    "A file is being written over FTP right now. Sync when it is done.");
        else
            start_sync(false);
    }
    if (b & BTN_L) {
        if (!u.ftp.running) {
            int rc = gs_app_ftp_start(u.app);

            if (rc)
                mb_open(MB_INFO, "FTP server not started", COL_ERROR, NULL, NULL,
                        "Could not listen on port %u: %s", GS_FTPD_DEFAULT_PORT, gs_strerror(rc));
            u.ftp_ip_ms = 0;
            GS_LOGI("ui: FTP server on (rc=%d)", rc);
        } else if (u.ftp.client) {
            mb_open(MB_FTP_STOP, "Stop the FTP server?", COL_WARN, "Keep on", "Stop",
                    "A client (%s) is connected. A transfer in progress is cut off.", u.ftp.peer);
            u.mb.sel = 0;
        } else {
            gs_app_ftp_stop(u.app);
            GS_LOGI("ui: FTP server off");
        }
    }
    if (b & BTN_R && u.ndeleted) {
        u.dscroll = 0;
        u.scr = SCR_DELETED;
    }
    if (b & BTN_MINUS) {
        u.edit = u.cfg;
        u.field = FLD_URL;
        u.edited = false;
        u.op = OP_NONE;
        u.scr = SCR_SETTINGS;
    }
    if (b & BTN_PLUS) {
        if (u.pending)
            mb_open(MB_EXIT, "Exit without syncing?", COL_WARN, "Stay", "Exit",
                    "%zu game(s) have changes that were not synced. They will be lost if you exit now.",
                    u.pending);
        else
            u.gsel = -2; /* quit, see ui_frame */
    }
}

/* ---- Game sync dialog ----------------------------------------------------- */

#define GAME_OPTIONS_MAX 6

typedef struct option {
    const char *label;
    gs_plan plan;      /* GS_PLAN_NONE = delete broken files (or play) */
    bool launch;       /* "Play this game" */
    bool enabled;
    char why[160];
} option;

static int game_options(const view_item *v, option *o)
{
    bool lc = v->st[0] == GS_STATE_COMPLETE, rc = v->st[1] == GS_STATE_COMPLETE;
    bool online = u.rstate == GS_REMOTE_ONLINE;
    bool rpresent = v->st[1] != GS_STATE_ABSENT;
    static const struct {
        const char *label;
        gs_plan plan;
    } k[3] = {{"Save at both side", GS_PLAN_BOTH},
              {"Save only at local", GS_PLAN_LOCAL},
              {"Save only at remote (saves stay here too)", GS_PLAN_REMOTE}};
    int i, n = 0;

    /* nx2-flow games start through nx2-flow's game loader. */
    if (lc && v->flow) {
        option *p = &o[n++];
        gs_launch_flow_input in;

        memset(p, 0, sizeof(*p));
        memset(&in, 0, sizeof(in));
        p->label = "Play this game (nx2-flow game loader)";
        p->plan = GS_PLAN_NONE;
        p->launch = true;
        in.local = v->st[GS_SIDE_LOCAL];
        in.target = v->flow_target;
        in.blocked = v->blocked;
        in.loader = u.flow_loader;
        in.syncing = u.sphase != GS_SYNC_IDLE;
        in.ftp_writing = u.ftp.writing;
        p->enabled = gs_launch_flow_allowed(&in, p->why, sizeof(p->why));
    } else if (lc) {
        option *p = &o[n++];
        gs_launch_input in;

        memset(p, 0, sizeof(*p));
        memset(&in, 0, sizeof(in));
        p->label = "Play this game";
        p->plan = GS_PLAN_NONE;
        p->launch = true;
        in.local = v->st[GS_SIDE_LOCAL];
        in.nro = v->nro;
        in.syncing = u.sphase != GS_SYNC_IDLE;
        in.ftp_writing = u.ftp.writing;
        p->enabled = gs_launch_allowed(&in, p->why, sizeof(p->why));
    }
    for (i = 0; i < 3; i++) {
        option *p = &o[n++];

        memset(p, 0, sizeof(*p));
        p->label = k[i].label;
        p->plan = k[i].plan;
        p->enabled = true;
        if (!lc && !rc) {
            p->enabled = false;
            gs_strlcpy(p->why, "no complete copy on either side", sizeof(p->why));
        } else if (!online && !(p->plan == GS_PLAN_LOCAL && lc && !rpresent)) {
            p->enabled = false;
            gs_strlcpy(p->why,
                       u.rstate == GS_REMOTE_UNCONFIGURED ? "NAS not configured" : "NAS not connected",
                       sizeof(p->why));
        }
    }
    {
        option *p = &o[n++];

        memset(p, 0, sizeof(*p));
        p->label = "Delete game on both side (save files are kept)";
        p->plan = GS_PLAN_DELETE;
        p->enabled = online;
        if (!online)
            gs_strlcpy(p->why, u.rstate == GS_REMOTE_UNCONFIGURED ? "NAS not configured" : "NAS not connected",
                       sizeof(p->why));
        else if (v->st[0] != GS_STATE_COMPLETE && v->st[0] != GS_STATE_DAMAGED && v->st[1] != GS_STATE_COMPLETE &&
                 v->st[1] != GS_STATE_DAMAGED) {
            p->enabled = false;
            gs_strlcpy(p->why, "no game files left, only saves", sizeof(p->why));
        }
    }
    if (!lc && !rc) {
        bool broken = false;

        for (i = 0; i < GS_SIDES; i++)
            broken |= v->st[i] == GS_STATE_DAMAGED || v->st[i] == GS_STATE_RESIDUAL;
        if (broken) {
            option *p = &o[n++];

            memset(p, 0, sizeof(*p));
            p->label = "Delete broken files (saves are backed up)";
            p->plan = GS_PLAN_NONE;
            p->enabled = true;
            if (v->st[1] != GS_STATE_ABSENT && v->st[0] != GS_STATE_DAMAGED && v->st[0] != GS_STATE_RESIDUAL &&
                !online) {
                p->enabled = false;
                gs_strlcpy(p->why, "NAS not connected", sizeof(p->why));
            }
        }
    }
    if (v->blocked[0])
        for (i = 0; i < n; i++)
            if (o[i].enabled) {
                o[i].enabled = false;
                gs_strlcpy(o[i].why, "nx2-flow is in LayeredFS mode: open nx2-flow once", sizeof(o[i].why));
            }
    return n;
}

static void side_text(const view_item *v, int s, char *out, size_t size)
{
    char sz[32], tm[40];

    if (s == GS_SIDE_REMOTE && u.rstate != GS_REMOTE_ONLINE) {
        snprintf(out, size, u.rstate == GS_REMOTE_UNCONFIGURED ? "not configured" : "unknown (NAS not connected)");
        return;
    }
    fmt_size(sz, sizeof(sz), v->bytes[s]);
    fmt_time(tm, sizeof(tm), v->updated[s]);
    switch (v->st[s]) {
    case GS_STATE_ABSENT:
        snprintf(out, size, "not present");
        break;
    case GS_STATE_COMPLETE:
        snprintf(out, size, "complete, %s%s%s%s", sz, v->has_manifest[s] ? ", synced " : "",
                 v->has_manifest[s] ? tm : "", v->has_manifest[s] ? "" : ", never verified (first check on sync)");
        break;
    case GS_STATE_RESIDUAL:
        snprintf(out, size, "%s (%s)", v->st[!s] == GS_STATE_COMPLETE ? "game removed, save files kept" : "damaged",
                 v->problem[s]);
        break;
    default:
        snprintf(out, size, "damaged: %s", v->problem[s][0] ? v->problem[s] : "files missing");
        break;
    }
}

static void draw_game(void)
{
    const view_item *v = (size_t)u.focus < u.nitems ? &u.items[u.focus] : NULL;
    option o[GAME_OPTIONS_MAX];
    char line[300];
    int n, i, x = 190, y = 90, w = GFX_W - 380, step;

    if (!v)
        return;
    n = game_options(v, o);
    if (u.gsel < 0) {
        /* Start on the current plan. */
        u.gsel = 0;
        for (i = 0; i < n; i++)
            if (o[i].plan == v->shown && o[i].plan != GS_PLAN_NONE)
                u.gsel = i;
        /* Play first when it is offered: the game is usually opened to play. */
        if (n && o[0].launch && o[0].enabled)
            u.gsel = 0;
    }
    if (u.gsel >= n)
        u.gsel = n - 1;
    gfx_shade();
    gfx_round(x, y, w, 540, 18, COL_PANEL);
    draw_icon(v, x + 30, y + 30, 128, v->plan != GS_PLAN_NONE);
    draw_dots(v, x + 158, y + 30);
    draw_warn(v, x + 30, y + 158);
    gfx_text(display_name(v), FS_TITLE, x + 180, y + 34, COL_TEXT, ALIGN_LEFT, w - 210);
    snprintf(line, sizeof(line), "%s%s%s", v->name, v->version[0] ? "   v" : "", v->version);
    gfx_text(line, FS_SMALL, x + 180, y + 76, COL_DIM, ALIGN_LEFT, w - 210);
    side_text(v, GS_SIDE_LOCAL, line, sizeof(line));
    gfx_dot(x + 190, y + 118, 7, COL_LOCAL);
    gfx_text("Local:", FS_BODY, x + 205, y + 106, COL_DIM, ALIGN_LEFT, 0);
    gfx_text(line, FS_BODY, x + 290, y + 106, COL_TEXT, ALIGN_LEFT, w - 320);
    side_text(v, GS_SIDE_REMOTE, line, sizeof(line));
    gfx_dot(x + 190, y + 148, 7, COL_REMOTE);
    gfx_text("Remote:", FS_BODY, x + 205, y + 136, COL_DIM, ALIGN_LEFT, 0);
    gfx_text(line, FS_BODY, x + 290, y + 136, COL_TEXT, ALIGN_LEFT, w - 320);
    if (v->blocked[0])
        gfx_text(v->blocked, FS_SMALL, x + 30, y + 178, COL_WARN, ALIGN_LEFT, w - 60);
    else if (v->conflict)
        gfx_text("The two copies differ. \"Both\" makes the remote match the local copy (local wins).", FS_SMALL,
                 x + 30, y + 178, COL_WARN, ALIGN_LEFT, w - 60);
    if (u.host.known) {
        gfx_color c = COL_DIM;

        if (v->compat == GS_COMPAT_BAD || v->compat == GS_COMPAT_WARN) {
            snprintf(line, sizeof(line), "! Host %s: %s (needs from %s)", u.host.name, v->compat_why, v->need.source);
            c = v->compat == GS_COMPAT_BAD ? COL_ERROR : COL_WARN;
        } else if (v->compat == GS_COMPAT_OK) {
            snprintf(line, sizeof(line), "Host %s is enough: GPU %d/%d MB, SysRes %d/%d MB (needs from %s)", u.host.name,
                     u.host.gpu_mb, v->need.gpu_mb, u.host.sysres_mb, v->need.sysres_mb, v->need.source);
        } else {
            snprintf(line, sizeof(line), "Needs unknown: not in the host table and no nx2-relink log yet");
        }
        gfx_text(line, FS_SMALL, x + 30, y + (v->conflict || v->blocked[0] ? 160 : 178), c, ALIGN_LEFT, w - 60);
    }

    step = n > 4 ? 56 : 70;
    for (i = 0; i < n; i++) {
        int oy = y + 200 + i * step, bh = step - 8;
        bool focus = i == u.gsel;
        bool checked = o[i].plan != GS_PLAN_NONE && o[i].plan == v->shown;
        gfx_color fg = o[i].enabled ? COL_TEXT : COL_DISABLED;

        oy -= (62 - bh) / 2; /* the marks below are laid out for a 62 px row */
        gfx_round(x + 30, oy + (62 - bh) / 2, w - 60, bh, 10, focus ? COL_PANEL2 : COL_BG);
        if (focus)
            gfx_frame(x + 30, oy + (62 - bh) / 2, w - 60, bh, 10, 3, o[i].enabled ? COL_ACCENT : COL_DISABLED);
        /* Radio mark, drawn (the system fonts have no check mark glyph):
         * a ring for every plan, a red dot inside for the chosen one. */
        if (o[i].plan != GS_PLAN_NONE) {
            gfx_frame(x + 50, oy + 17, 28, 28, 14, 3, o[i].enabled || checked ? COL_TEXT : COL_DISABLED);
            if (checked)
                gfx_dot(x + 64, oy + 31, 8, COL_SELECT);
        }
        /* What the icon will show after this choice, same marks as the grid. */
        gfx_round(x + 92, oy + 15, 68, 32, 16, (gfx_color){0, 0, 0, 0x90});
        if (o[i].launch)
            gfx_play(x + 126, oy + 31, 13, o[i].enabled ? COL_LOCAL : COL_DISABLED, (gfx_color){0xff, 0xff, 0xff, 0xff});
        else if (o[i].plan != GS_PLAN_NONE)
            plan_marks(o[i].plan, x + 144, oy + 31, o[i].enabled ? 0xff : 0x60);
        else
            gfx_broken(x + 126, oy + 31, 11, o[i].enabled ? COL_ERROR : COL_DISABLED);
        gfx_text(o[i].label, FS_LABEL, x + 178, oy + (o[i].enabled ? 15 : 8),
                 !o[i].launch && (o[i].plan == GS_PLAN_NONE || o[i].plan == GS_PLAN_DELETE) && o[i].enabled ? COL_ERROR
                                                                                               : fg,
                 ALIGN_LEFT, w - 238);
        if (!o[i].enabled)
            gfx_text(o[i].why, FS_SMALL, x + 178, oy + 36, COL_DISABLED, ALIGN_LEFT, w - 238);
    }
    gfx_text("A select     B back", FS_BODY, x + w - 30, y + 504, COL_DIM, ALIGN_RIGHT, 0);
}

/* Confirms "Play this game"; the path is kept until the dialog closes. */
static void open_launch(const view_item *v)
{
    char warn[300] = "", pend[200] = "";

    if (v->flow) {
        char room[8] = "";

        if (v->flow_dir[0]) {
            /* The loader must be told game.cfg's "room" before it reads files. */
            char p[GS_PATH_MAX], text[4096];
            FILE *f;
            size_t len;

            len = (size_t)snprintf(p, sizeof(p), "%s/%s/%s/game.cfg", u.app->local_root, GS_FLOW_ROOT, v->flow_dir);
            f = len < sizeof(p) ? fopen(p, "rb") : NULL;
            if (f) {
                len = fread(text, 1, sizeof(text) - 1, f);
                text[len] = '\0';
                fclose(f);
                gs_launch_cfg_room(text, room, sizeof(room));
            }
        }
        if (gs_launch_flow_cmd(&u.launch, v->flow_target, gs_launch_self(), room)) {
            GS_LOGW("ui: cannot start %s through the game loader", v->flow_target);
            return;
        }
    } else if (gs_launch_nro_cmd(&u.launch, v->nro)) {
        return;
    }
    if (u.pending)
        snprintf(pend, sizeof(pend), "\n%zu game(s) have changes that were not synced. They will be lost.",
                 u.pending);
    if (u.host.known && (v->compat == GS_COMPAT_BAD || v->compat == GS_COMPAT_WARN))
        snprintf(warn, sizeof(warn), "\n! Host %s: %s", u.host.name, v->compat_why);
    mb_open(MB_LAUNCH, "Play this game?", COL_TEXT, "Cancel", "Play",
            "  %s\n\nThe shelf closes and the game starts. When the game is closed, %s "
            "comes back.%s%s",
            display_name(v), v->flow ? "the shelf" : "the homebrew menu", pend, warn);
    u.mb.sel = u.pending ? 0 : 1; /* Cancel when something would be lost */
}

static void input_game(unsigned b)
{
    const view_item *v = (size_t)u.focus < u.nitems ? &u.items[u.focus] : NULL;
    option o[GAME_OPTIONS_MAX];
    int n;

    if (!v || b & BTN_B) {
        u.scr = SCR_MAIN;
        return;
    }
    n = game_options(v, o);
    if (b & BTN_UP && u.gsel > 0)
        u.gsel--;
    if (b & BTN_DOWN && u.gsel + 1 < n)
        u.gsel++;
    if (b & BTN_A && u.gsel >= 0 && u.gsel < n && o[u.gsel].enabled) {
        if (o[u.gsel].launch) {
            open_launch(v);
            return;
        }
        if (o[u.gsel].plan == GS_PLAN_NONE) {
            mb_open(MB_DISCARD, "Delete broken files?", COL_ERROR, "Back", "Delete",
                    "The damaged copy of \"%s\" will be removed (remote files go to .trash). Save files on the "
                    "console are moved to config/nasgameshelf/save_backup first.",
                    display_name(v));
            u.mb.sel = 0;
            return;
        }
        if (o[u.gsel].plan == GS_PLAN_DELETE && v->plan != GS_PLAN_DELETE) {
            mb_open(MB_DELETE_BOTH, "Delete this game on both sides?", COL_ERROR, "Cancel", "Delete",
                    "  %s\n\nThe game files will be removed from the SD card and from the NAS (NAS files go to "
                    ".trash). Save files are kept on both sides.\nAfter the sync the game is no longer shown in "
                    "this list.",
                    display_name(v));
            u.mb.sel = 0; /* Cancel: a stray A does nothing */
            return;
        }
        pthread_mutex_lock(&u.app->lock);
        {
            gs_game *g = gs_game_list_find(&u.app->list, v->name);

            if (g && !gs_app_set_plan_locked(u.app, g, o[u.gsel].plan))
                GS_LOGW("ui: plan for %s refused", v->name);
        }
        pthread_mutex_unlock(&u.app->lock);
        u.scr = SCR_MAIN;
    }
}

/* ---- Setting -------------------------------------------------------------- */

static void draw_settings(void)
{
    static const char *const labels[] = {"Remote link type", "Remote url", "Username", "Password", "Strict verify"};
    int x = 140, y = 70, w = GFX_W - 280, i;
    char val[GS_PATH_MAX + 32];

    gfx_round(x, y, w, 590, 18, COL_PANEL);
    gfx_text("Setting", FS_TITLE, x + 30, y + 24, COL_TEXT, ALIGN_LEFT, 0);
    gfx_text("B back", FS_BODY, x + w - 30, y + 30, COL_DIM, ALIGN_RIGHT, 0);
    for (i = FLD_TYPE; i <= FLD_STRICT; i++) {
        int fy = y + 80 + i * 66;
        bool focus = u.field == i;

        switch (i) {
        case FLD_TYPE:
            snprintf(val, sizeof(val), "<  %s  >", u.edit.remote.type == GS_REMOTE_SMB ? "SMB (SMB2/3)"
                                                                                       : "FTP (not supported yet)");
            break;
        case FLD_URL:
            gs_strlcpy(val, u.edit.remote.url[0] ? u.edit.remote.url : "\\\\192.168.1.10\\share\\game_shelf",
                       sizeof(val));
            break;
        case FLD_USER:
            gs_strlcpy(val, u.edit.remote.username, sizeof(val));
            break;
        case FLD_PASS: {
            size_t k, n = strlen(u.edit.remote.password);

            val[0] = '\0';
            for (k = 0; k < n && k < 32; k++)
                strcat(val, "\xe2\x80\xa2");
            break;
        }
        default:
            snprintf(val, sizeof(val), "<  %s  >", u.edit.strict_verify ? "On (read back every file, slower)"
                                                                        : "Off (saves are always verified)");
            break;
        }
        gfx_text(labels[i], FS_BODY, x + 30, fy + 14, COL_DIM, ALIGN_LEFT, 0);
        gfx_round(x + 250, fy, w - 280, 52, 10, focus ? COL_PANEL2 : COL_BG);
        if (focus)
            gfx_frame(x + 250, fy, w - 280, 52, 10, 3, COL_ACCENT);
        gfx_text(val, FS_BODY, x + 266, fy + 13, i == FLD_URL && !u.edit.remote.url[0] ? COL_DISABLED : COL_TEXT,
                 ALIGN_LEFT, w - 312);
    }
    gfx_text_wrap("The password is stored on the SD card, only obfuscated. Please use a NAS account that can "
                  "access nothing but the game_shelf folder.",
                  FS_SMALL, x + 30, y + 418, w - 60, COL_WARN);
    {
        static const char *const btn[] = {"Test connection", "Save", "Apply", "Cancel"};
        int bw = (w - 60 - 3 * 16) / 4;

        for (i = 0; i < 4; i++)
            button(x + 30 + i * (bw + 16), y + 490, bw, btn[i], u.field == FLD_TEST + i, true);
    }
    gfx_text("Save writes the settings for the next start; Apply also reconnects now.", FS_SMALL, x + 30,
             y + 552, COL_DIM, ALIGN_LEFT, 0);
    if (u.op != OP_NONE) {
        gfx_shade();
        gfx_round(GFX_W / 2 - 260, 300, 520, 110, 18, COL_PANEL);
        gfx_text(u.op == OP_CREATE ? "Creating the folder..." : "Testing the connection...", FS_LABEL, GFX_W / 2,
                 340, COL_TEXT, ALIGN_CENTER, 0);
    }
}

static void settings_store(bool apply)
{
    int rc;

    u.edit.configured = u.edit.remote.url[0] != '\0';
    rc = gs_config_save(&u.edit, u.config_path);
    if (rc) {
        mb_open(MB_INFO, "Save failed", COL_ERROR, NULL, NULL, "Could not write %s: %s", u.config_path,
                gs_strerror(rc));
        return;
    }
    u.cfg = u.edit;
    GS_LOGI("ui: settings saved%s", apply ? " and applied" : "");
    if (apply)
        gs_app_set_config(u.app, &u.cfg);
    u.scr = SCR_MAIN;
    mb_open(MB_INFO, apply ? "Settings applied" : "Settings saved", COL_OK, NULL, NULL,
            apply ? "Connecting to the NAS with the new settings." : "The new settings are used from the next start.");
}

static void settings_start(set_op op)
{
    char msg[256];

    if (gs_remote_parse_url(&u.edit.remote)) {
        gs_remote_error_message(GS_EINVAL, &u.edit.remote, NULL, msg, sizeof(msg));
        mb_open(MB_INFO, "Connection check failed", COL_ERROR, NULL, NULL, "%s\n\nExamples: \\\\192.168.1.10\\share\\"
                "game_shelf,  smb://192.168.1.10/share/game_shelf  or  ftp://192.168.1.10:21/game_shelf", msg);
        return;
    }
    u.op = op;
    gs_app_test(u.app, &u.edit.remote, op == OP_CREATE);
}

/* Called each frame while a test runs. */
static void settings_poll(void)
{
    gs_test_result t;
    set_op op = u.op;

    pthread_mutex_lock(&u.app->lock);
    t = u.app->test;
    pthread_mutex_unlock(&u.app->lock);
    if (!t.done)
        return;
    u.op = OP_NONE;
    if (t.rc == GS_OK) {
        char fr[32] = "unknown";

        if (t.df_known)
            fmt_size(fr, sizeof(fr), t.free_bytes);
        if (op == OP_SAVE || op == OP_APPLY) {
            settings_store(op == OP_APPLY);
            return;
        }
        mb_open(MB_INFO, "Connection OK", COL_OK, NULL, NULL, "%s\n\nFree space: %s%s\nGames on the NAS: %zu",
                t.info, fr, t.df_known ? "" : " (Free space unknown)", t.games);
        return;
    }
    if (t.folder_missing && op != OP_CREATE) {
        mb_open(MB_CREATE_FOLDER, "Folder not found", COL_WARN, "Back", "Create",
                "%s\n\nThe share is reachable but the folder does not exist. Create it now?", t.msg);
        u.mb.sel = 1;
        return;
    }
    if (op == OP_SAVE || op == OP_APPLY) {
        mb_open(MB_SAVE_ANYWAY, "Connection check failed", COL_ERROR, "Back",
                op == OP_SAVE ? "Save anyway" : "Apply anyway", "%s", t.msg);
        u.mb.sel = 0;
        u.op = op; /* remembered for the answer */
        return;
    }
    mb_open(MB_INFO, "Connection check failed", COL_ERROR, NULL, NULL, "%s", t.msg);
}

static void input_settings(unsigned b)
{
    if (u.op != OP_NONE)
        return;
    if (u.osk_active) {
        osk_status st = osk_update(b);

        if (st != OSK_RUNNING) {
            if (st == OSK_DONE) {
                char *dst = u.osk_field == FLD_URL    ? u.edit.remote.url
                            : u.osk_field == FLD_USER ? u.edit.remote.username
                                                    : u.edit.remote.password;
                size_t size = u.osk_field == FLD_URL ? sizeof(u.edit.remote.url) : sizeof(u.edit.remote.username);

                gs_strlcpy(dst, osk_text(), size);
                u.edited = true;
            }
            osk_clear();
            u.osk_active = false;
        }
        return;
    }
    if (b & BTN_B) {
        if (u.edited) {
            mb_open(MB_SETTINGS_LEAVE, "Discard changes?", COL_WARN, "Keep editing", "Discard",
                    "The settings were changed but not saved.");
        } else {
            memset(u.edit.remote.password, 0, sizeof(u.edit.remote.password));
            u.scr = SCR_MAIN;
        }
        return;
    }
    if (b & BTN_UP)
        u.field = u.field >= FLD_TEST ? FLD_STRICT : (u.field + FLD_COUNT - 1) % FLD_COUNT;
    if (b & BTN_DOWN)
        u.field = u.field >= FLD_TEST ? u.field : u.field + 1;
    if (u.field >= FLD_TEST) {
        if (b & BTN_LEFT && u.field > FLD_TEST)
            u.field--;
        if (b & BTN_RIGHT && u.field < FLD_CANCEL)
            u.field++;
    } else if (b & (BTN_LEFT | BTN_RIGHT)) {
        if (u.field == FLD_TYPE) {
            u.edit.remote.type = u.edit.remote.type == GS_REMOTE_SMB ? GS_REMOTE_FTP : GS_REMOTE_SMB;
            u.edited = true;
        } else if (u.field == FLD_STRICT) {
            u.edit.strict_verify = !u.edit.strict_verify;
            u.edited = true;
        }
    }
    if (!(b & BTN_A))
        return;
    switch (u.field) {
    case FLD_TYPE:
        u.edit.remote.type = u.edit.remote.type == GS_REMOTE_SMB ? GS_REMOTE_FTP : GS_REMOTE_SMB;
        u.edited = true;
        break;
    case FLD_STRICT:
        u.edit.strict_verify = !u.edit.strict_verify;
        u.edited = true;
        break;
    case FLD_URL:
        osk_open("Remote url  (\\\\host\\share\\folder, smb://host/share/folder or ftp://host[:port]/folder)", u.edit.remote.url,
                 sizeof(u.edit.remote.url) - 1, false);
        u.osk_active = true;
        u.osk_field = FLD_URL;
        break;
    case FLD_USER:
        osk_open("Username", u.edit.remote.username, sizeof(u.edit.remote.username) - 1, false);
        u.osk_active = true;
        u.osk_field = FLD_USER;
        break;
    case FLD_PASS:
        osk_open("Password", u.edit.remote.password, sizeof(u.edit.remote.password) - 1, true);
        u.osk_active = true;
        u.osk_field = FLD_PASS;
        break;
    case FLD_TEST:
        settings_start(OP_TEST);
        break;
    case FLD_SAVE:
        settings_start(OP_SAVE);
        break;
    case FLD_APPLY:
        settings_start(OP_APPLY);
        break;
    default:
        memset(u.edit.remote.password, 0, sizeof(u.edit.remote.password));
        u.scr = SCR_MAIN;
        break;
    }
}

/* ---- Game syncing --------------------------------------------------------- */

static const char *job_verb(const gs_sync_job_info *j)
{
    if (j->plan == GS_PLAN_DELETE)
        return "Delete";
    if (j->copy_from == GS_SIDE_LOCAL)
        return j->delete_side == GS_SIDE_LOCAL ? "Move to NAS" : "Upload";
    if (j->copy_from == GS_SIDE_REMOTE)
        return j->delete_side == GS_SIDE_REMOTE ? "Move to console" : "Download";
    return j->delete_side == GS_SIDE_REMOTE ? "Remove from NAS" : "Remove from console";
}

static const char *title_of(const char *name)
{
    size_t i;

    for (i = 0; i < u.nitems; i++)
        if (!strcmp(u.items[i].name, name))
            return display_name(&u.items[i]);
    for (i = 0; i < u.ndeleted; i++)
        if (!strcmp(u.deleted[i].name, name))
            return deleted_name(&u.deleted[i]);
    return name;
}

static void sample_speed(const gs_progress *p)
{
    uint64_t now = gs_now_ms();

    if (now - u.sample_ms >= 250 || !u.nsamples) {
        if (u.nsamples == 13) {
            memmove(u.samples, u.samples + 1, sizeof(u.samples[0]) * 12);
            u.nsamples--;
        }
        u.samples[u.nsamples][0] = now;
        u.samples[u.nsamples][1] = p->done_bytes;
        u.nsamples++;
        u.sample_ms = now;
        if (u.nsamples > 1) {
            uint64_t dt = u.samples[u.nsamples - 1][0] - u.samples[0][0];
            uint64_t db = u.samples[u.nsamples - 1][1] - u.samples[0][1];

            u.speed = dt ? db * 1000 / dt : 0;
        }
    }
    if (now - u.graph_ms >= u.graph_step_ms) {
        if (u.ngraph == GRAPH_MAX) {
            int k;

            for (k = 0; k < GRAPH_MAX / 2; k++)
                u.graph[k] = (u.graph[2 * k] + u.graph[2 * k + 1]) / 2;
            u.ngraph = GRAPH_MAX / 2;
            u.graph_step_ms *= 2;
        }
        u.graph[u.ngraph++] = (float)u.speed;
        u.graph_ms = now;
    }
}

static void fmt_duration(char *out, size_t size, uint64_t s)
{
    if (s >= 3600)
        snprintf(out, size, "%uh %02um", (unsigned)(s / 3600), (unsigned)(s / 60 % 60));
    else
        snprintf(out, size, "%um %02us", (unsigned)(s / 60), (unsigned)(s % 60));
}

static void draw_summary(const gs_sync_status *st)
{
    size_t i, ok = 0, failed = 0, skipped = 0;
    int y = 230;

    for (i = 0; i < st->nresults; i++) {
        ok += st->results[i].kind == GS_RESULT_OK;
        failed += st->results[i].kind == GS_RESULT_FAILED;
        skipped += st->results[i].kind == GS_RESULT_CANCELED || st->results[i].kind == GS_RESULT_PENDING;
    }
    gfx_text(failed ? "Sync finished with errors" : st->rc == GS_ECANCELED ? "Sync cancelled" : "Sync complete",
             FS_TITLE, 130, 110, failed ? COL_ERROR : COL_OK, ALIGN_LEFT, 0);
    {
        char line[160];

        snprintf(line, sizeof(line), "%zu succeeded   %zu failed   %zu skipped", ok, failed, skipped);
        gfx_text(line, FS_LABEL, 130, 160, COL_TEXT, ALIGN_LEFT, 0);
    }
    if (st->rc == GS_EBUSY && st->lock_holder[0]) {
        gfx_text(st->lock_holder, FS_BODY, 130, 196, COL_WARN, ALIGN_LEFT, GFX_W - 260);
    }
    for (i = 0; i < st->nresults && y < 580; i++) {
        const gs_game_result *r = &st->results[i];
        gfx_color c = r->kind == GS_RESULT_OK ? COL_OK : r->kind == GS_RESULT_FAILED ? COL_ERROR : COL_DIM;
        const char *k = r->kind == GS_RESULT_OK ? "done" : r->kind == GS_RESULT_FAILED ? "failed" : "skipped";
        char line[400];

        gfx_dot(140, y + 12, 6, c);
        gfx_text(title_of(r->name), FS_BODY, 160, y, COL_TEXT, ALIGN_LEFT, 360);
        snprintf(line, sizeof(line), "%s%s%s", k, r->msg[0] ? ": " : "", r->msg);
        gfx_text(line, FS_BODY, 540, y, c, ALIGN_LEFT, GFX_W - 670);
        y += 34;
    }
    gfx_text("A  back to the game list", FS_BODY, GFX_W - 130, 620, COL_DIM, ALIGN_RIGHT, 0);
}

static void draw_sync(void)
{
    gs_sync_status st;
    gs_sync_job_info *jobs = NULL;
    gs_game_result *results = NULL;
    char a[48], b[48], line[400];
    size_t i;

    pthread_mutex_lock(&u.app->lock);
    st = u.app->sync;
    /* Copies so the arrays can be read after unlocking. */
    if (st.jobs && st.nresults) {
        jobs = malloc(st.nresults * sizeof(*jobs));
        if (jobs)
            memcpy(jobs, st.jobs, st.nresults * sizeof(*jobs));
    }
    if (st.results && st.nresults && st.phase == GS_SYNC_DONE) {
        results = malloc(st.nresults * sizeof(*results));
        if (results)
            memcpy(results, st.results, st.nresults * sizeof(*results));
    }
    pthread_mutex_unlock(&u.app->lock);
    st.jobs = jobs;
    st.results = results;
    if (!jobs || (st.phase == GS_SYNC_DONE && !results))
        st.nresults = 0;

    gfx_round(100, 70, GFX_W - 200, 600, 18, COL_PANEL);
    if (st.phase == GS_SYNC_PREPARING || st.phase == GS_SYNC_IDLE) {
        gfx_text("Preparing: checking plans and free space...", FS_LABEL, GFX_W / 2, 340, COL_TEXT, ALIGN_CENTER,
                 0);
        goto out;
    }
    if (st.phase == GS_SYNC_DONE) {
        draw_summary(&st);
        goto out;
    }

    sample_speed(&st.prog);
    gfx_text("Game syncing", FS_TITLE, 130, 92, COL_TEXT, ALIGN_LEFT, 0);
    gfx_text(u.rlabel, FS_SMALL, GFX_W - 130, 100, COL_DIM, ALIGN_RIGHT, 500);
    /* Network: speed, graph, totals, times. */
    {
        /* Speed over the whole sync: y up to the peak speed, x the time
         * since the start (at least one minute wide). */
        int gx = 130, gy = 140, gw = 560, gh = 160, k;
        int px = gx + 96, py = gy + 14, pw = gw - 96 - 16, ph = gh - 14 - 34;
        int span = u.ngraph > 60 ? u.ngraph : 60; /* points on the x axis */
        int cols = span < pw / 3 ? span : pw / 3;
        uint64_t span_s = (uint64_t)span * u.graph_step_ms / 1000;
        float peak = 0;

        gfx_round(gx, gy, gw, gh, 10, COL_BG);
        for (k = 0; k < u.ngraph; k++)
            if (u.graph[k] > peak)
                peak = u.graph[k];
        for (k = 0; k < cols; k++) {
            int s0 = k * span / cols, s1 = (k + 1) * span / cols, j, h, x0, x1;
            float sum = 0;

            if (s0 >= u.ngraph)
                break;
            if (s1 > u.ngraph)
                s1 = u.ngraph;
            for (j = s0; j < s1; j++)
                sum += u.graph[j];
            h = peak > 0 ? (int)(ph * (sum / (float)(s1 - s0)) / peak) : 0;
            x0 = px + k * pw / cols;
            x1 = px + (k + 1) * pw / cols;
            gfx_fill(x0, py + ph - h, x1 - x0 > 2 ? x1 - x0 - 1 : 1, h, COL_ACCENT);
        }
        /* Axes and labels. */
        gfx_fill(px, py, 1, ph, COL_DIM);
        gfx_fill(px, py + ph, pw, 1, COL_DIM);
        gfx_fill(px - 4, py, pw + 4, 1, COL_PANEL2); /* peak line */
        snprintf(line, sizeof(line), "%.1f MB/s", (double)peak / 1e6);
        gfx_text(line, FS_SMALL, px - 8, py - 8, COL_TEXT, ALIGN_RIGHT, 0);
        gfx_text("peak", FS_SMALL, px - 8, py + 12, COL_DIM, ALIGN_RIGHT, 0);
        gfx_text("0", FS_SMALL, px - 8, py + ph - 10, COL_DIM, ALIGN_RIGHT, 0);
        for (k = 0; k <= 4; k++) {
            int tx = px + k * pw / 4;
            uint64_t t = span_s * (uint64_t)k / 4;

            gfx_fill(tx, py + ph, 1, 5, COL_DIM);
            if (t >= 3600)
                snprintf(a, sizeof(a), "%u:%02u:%02u", (unsigned)(t / 3600), (unsigned)(t / 60 % 60),
                         (unsigned)(t % 60));
            else
                snprintf(a, sizeof(a), "%u:%02u", (unsigned)(t / 60), (unsigned)(t % 60));
            gfx_text(a, FS_SMALL, tx, py + ph + 8, COL_DIM,
                     k == 0 ? ALIGN_LEFT : k == 4 ? ALIGN_RIGHT : ALIGN_CENTER, 0);
        }
        snprintf(line, sizeof(line), "%.1f MB/s", (double)u.speed / 1e6);
        gfx_text(line, FS_BIG, 730, 140, COL_TEXT, ALIGN_LEFT, 0);
        fmt_size(a, sizeof(a), st.prog.done_bytes);
        fmt_size(b, sizeof(b), st.prog.total_bytes);
        snprintf(line, sizeof(line), "%s / %s", a, b);
        gfx_text(line, FS_BODY, 730, 200, COL_TEXT, ALIGN_LEFT, 0);
        fmt_duration(a, sizeof(a), (gs_now_ms() - u.sync_start_ms) / 1000);
        if (u.speed && st.prog.total_bytes > st.prog.done_bytes)
            fmt_duration(b, sizeof(b), (st.prog.total_bytes - st.prog.done_bytes) / u.speed);
        else
            gs_strlcpy(b, "-", sizeof(b));
        snprintf(line, sizeof(line), "Elapsed %s    Remaining %s", a, b);
        gfx_text(line, FS_BODY, 730, 232, COL_DIM, ALIGN_LEFT, 0);
    }
    /* Progress. */
    bar(130, 316, GFX_W - 260, 18, st.prog.done_bytes, st.prog.total_bytes, COL_ACCENT);
    if (jobs && st.prog.game_index < st.nresults) {
        const gs_sync_job_info *j = &jobs[st.prog.game_index];
        const char *phase = st.prog.phase ? st.prog.phase : "copy";

        snprintf(line, sizeof(line), "%s %s (%zu/%zu)  %s%s", job_verb(j), title_of(j->name),
                 st.prog.game_index + 1, st.nresults,
                 !strcmp(phase, "verify") ? "verifying " : !strcmp(phase, "delete") ? "removing " : "",
                 gs_path_base(st.prog.file));
        gfx_text(line, FS_BODY, 130, 346, COL_TEXT, ALIGN_LEFT, GFX_W - 260);
        bar(130, 380, GFX_W - 260, 12, st.prog.game_done, st.prog.game_total, COL_OK);
    }
    for (i = 0; jobs && i < st.nresults && i < 6; i++) {
        size_t first = st.prog.game_index > 2 ? st.prog.game_index - 2 : 0, k = first + i;
        const char *state;
        gfx_color c;
        int y = 412 + (int)i * 34;

        if (k >= st.nresults)
            break;
        if (k < st.prog.game_index)
            state = "done", c = COL_OK;
        else if (k == st.prog.game_index)
            state = st.prog.phase && !strcmp(st.prog.phase, "verify") ? "verifying" : "in progress", c = COL_ACCENT;
        else
            state = "waiting", c = COL_DIM;
        gfx_dot(140, y + 12, 6, c);
        snprintf(line, sizeof(line), "%s  %s%s", job_verb(&jobs[k]), title_of(jobs[k].name),
                 jobs[k].plan == GS_PLAN_DELETE ? "  (both sides)" : "");
        gfx_text(line, FS_BODY, 160, y, jobs[k].plan == GS_PLAN_DELETE ? COL_ERROR : COL_TEXT, ALIGN_LEFT, 760);
        gfx_text(state, FS_BODY, GFX_W - 130, y, c, ALIGN_RIGHT, 0);
    }
    if (u.cancel_sent) {
        snprintf(line, sizeof(line), "Cancelling... rolling back %s",
                 jobs && st.prog.game_index < st.nresults ? title_of(jobs[st.prog.game_index].name) : "");
        gfx_round(GFX_W / 2 - 300, 616, 600, 40, 20, COL_BG);
        gfx_text(line, FS_BODY, GFX_W / 2, 624, COL_WARN, ALIGN_CENTER, 580);
    } else {
        button(GFX_W - 330, 612, 200, "Cancel (B)", true, true);
    }
out:
    free(jobs);
    free(results);
}

static void input_sync(unsigned b)
{
    gs_sync_status st;

    pthread_mutex_lock(&u.app->lock);
    st = u.app->sync;
    pthread_mutex_unlock(&u.app->lock);
    if (st.phase == GS_SYNC_DONE && !st.jobs) {
        /* Never started: say why. */
        char line[480] = "";

        gs_app_sync_ack(u.app);
        u.scr = SCR_MAIN;
        if (st.space_error) {
            char n[32], f[32], d[32], s[32];
            int i;

            for (i = 0; i < GS_SIDES; i++) {
                char part[200];

                fmt_size(n, sizeof(n), st.space.need[i]);
                fmt_size(f, sizeof(f), st.space.free[i]);
                fmt_size(d, sizeof(d), st.space.freed[i]);
                fmt_size(s, sizeof(s), st.space.short_by[i]);
                if (!st.space.short_by[i])
                    snprintf(part, sizeof(part), "%s: OK\n", i ? "NAS    " : "Console");
                else if (i == GS_SIDE_LOCAL)
                    /* Local deletes run before every download. */
                    snprintf(part, sizeof(part),
                             "Console: download %s > free %s + deleted %s - 2 GB reserve -> short %s\n", n, f, d,
                             s);
                else
                    snprintf(part, sizeof(part), "NAS    : upload %s > free %s - 2 GB reserve -> short %s\n", n,
                             f, s);
                strncat(line, part, sizeof(line) - strlen(line) - 1);
            }
            mb_open(MB_INFO, "Not enough storage", COL_ERROR, NULL, NULL,
                    "%s\nThe sync was not started. Local games are deleted first, then downloads, then "
                    "uploads.\nPlease change the plan or free up space.", line);
        } else if (st.space_unknown) {
            mb_open(MB_SPACE_UNKNOWN, "Free space unknown", COL_WARN, "Back", "Sync anyway",
                    "The NAS does not report its free space, so it cannot be checked before the sync. If it runs "
                    "out, the game being copied is rolled back.");
        } else if (st.rc == GS_EBUSY) {
            mb_open(MB_INFO, "Sync not started", COL_WARN, NULL, NULL,
                    "An interrupted sync is still being recovered, or another console holds the NAS lock. Try "
                    "again in a moment.");
        } else if (st.rc) {
            mb_open(MB_INFO, "Sync not started", COL_ERROR, NULL, NULL, "%s", gs_strerror(st.rc));
        }
        return;
    }
    if (st.phase == GS_SYNC_DONE) {
        if (b & (BTN_A | BTN_B)) {
            gs_app_sync_ack(u.app);
            u.scr = SCR_MAIN;
        }
        return;
    }
    if (st.phase == GS_SYNC_RUNNING && !u.cancel_sent && b & (BTN_B | BTN_Y)) {
        mb_open(MB_CANCEL_SYNC, "Cancel sync?", COL_WARN, "Continue sync", "Confirm cancel",
                "Completed games will be kept. The game in progress will be rolled back and its partial files "
                "deleted. Remaining games will not be synced.");
        u.mb.sel = 0;
    }
}

/* ---- Deleted saves -------------------------------------------------------- */

#define DEL_ROWS 7

static void draw_deleted(void)
{
    int x = 140, y = 70, w = GFX_W - 280, i;
    bool online = u.rstate == GS_REMOTE_ONLINE;
    char line[400], a[32], b[32], tm[40];

    gfx_round(x, y, w, 590, 18, COL_PANEL);
    gfx_text("Saved games of deleted games", FS_TITLE, x + 30, y + 24, COL_TEXT, ALIGN_LEFT, 0);
    gfx_text("B back", FS_BODY, x + w - 30, y + 30, COL_DIM, ALIGN_RIGHT, 0);
    if (!u.ndeleted) {
        gfx_text("No saved games of deleted games", FS_LABEL, GFX_W / 2, y + 260, COL_DIM, ALIGN_CENTER, 0);
        return;
    }
    if (u.dscroll > (int)u.ndeleted - DEL_ROWS)
        u.dscroll = (int)u.ndeleted > DEL_ROWS ? (int)u.ndeleted - DEL_ROWS : 0;
    for (i = 0; i < DEL_ROWS && (size_t)(u.dscroll + i) < u.ndeleted; i++) {
        const deleted_item *d = &u.deleted[u.dscroll + i];
        int ry = y + 80 + i * 64;

        gfx_round(x + 30, ry, w - 60, 56, 10, COL_BG);
        gfx_text(deleted_name(d), FS_BODY, x + 50, ry + 6, COL_TEXT, ALIGN_LEFT, w - 420);
        fmt_time(tm, sizeof(tm), d->deleted_at);
        snprintf(line, sizeof(line), "deleted %s", tm);
        gfx_text(line, FS_SMALL, x + w - 50, ry + 8, COL_DIM, ALIGN_RIGHT, 0);
        fmt_size(a, sizeof(a), d->bytes[GS_SIDE_LOCAL]);
        fmt_size(b, sizeof(b), d->bytes[GS_SIDE_REMOTE]);
        if (!online)
            snprintf(line, sizeof(line), "Saves: console %s  \xc2\xb7  NAS unknown (not connected)",
                     d->saves[GS_SIDE_LOCAL] ? a : "none");
        else if (d->saves[GS_SIDE_LOCAL] && d->saves[GS_SIDE_REMOTE])
            snprintf(line, sizeof(line), "Saves on both sides: console %s  \xc2\xb7  NAS %s", a, b);
        else if (d->saves[GS_SIDE_LOCAL])
            snprintf(line, sizeof(line), "Saves on the console only: %s", a);
        else
            snprintf(line, sizeof(line), "Saves on the NAS only: %s", b);
        gfx_text(line, FS_SMALL, x + 50, ry + 32, COL_DIM, ALIGN_LEFT, w - 100);
    }
    snprintf(line, sizeof(line), "%zu game(s)%s   Read only. To restore one, put the game back on the console "
             "or the NAS.", u.ndeleted, u.ndeleted > DEL_ROWS ? ", up/down to scroll" : "");
    gfx_text(line, FS_SMALL, x + 30, y + 556, COL_DIM, ALIGN_LEFT, w - 60);
}

static void input_deleted(unsigned b)
{
    if (b & (BTN_B | BTN_R)) {
        u.scr = SCR_MAIN;
        return;
    }
    if (b & BTN_UP && u.dscroll > 0)
        u.dscroll--;
    if (b & BTN_DOWN && u.dscroll + DEL_ROWS < (int)u.ndeleted)
        u.dscroll++;
}

/* ---- message boxes -------------------------------------------------------- */

static void draw_mb(void)
{
    int w = 760, x = (GFX_W - w) / 2, h, y, i, bw;

    /* Height from the wrapped body. */
    gfx_shade();
    h = 150 + 30 * 8;
    y = (GFX_H - h) / 2;
    gfx_round(x, y, w, h, 18, COL_PANEL);
    gfx_text(u.mb.title, FS_TITLE, x + 32, y + 26, u.mb.title_color, ALIGN_LEFT, w - 64);
    gfx_text_wrap(u.mb.body, FS_BODY, x + 32, y + 80, w - 64, COL_TEXT);
    bw = u.mb.nbtn == 1 ? 180 : 240;
    for (i = 0; i < u.mb.nbtn; i++)
        button(x + w - 32 - (u.mb.nbtn - i) * (bw + 16) + 16, y + h - 72, bw, u.mb.btn[i], i == u.mb.sel, true);
}

static bool s_quit;

static void mb_done(int choice)
{
    mb_kind k = u.mb.kind;

    u.mb.kind = MB_NONE;
    switch (k) {
    case MB_EXIT:
        if (choice == 1)
            s_quit = true;
        break;
    case MB_CANCEL_SYNC:
        if (choice == 1) {
            atomic_store(&u.app->cancel, 1);
            u.cancel_sent = true;
            GS_LOGI("ui: sync cancel requested");
        }
        break;
    case MB_DISCARD:
        if (choice == 1 && (size_t)u.focus < u.nitems) {
            gs_app_discard(u.app, u.items[u.focus].name);
            u.scr = SCR_MAIN;
        }
        break;
    case MB_CREATE_FOLDER:
        if (choice == 1)
            settings_start(OP_CREATE);
        break;
    case MB_SAVE_ANYWAY: {
        set_op op = u.op;

        u.op = OP_NONE;
        if (choice == 1)
            settings_store(op == OP_APPLY);
        break;
    }
    case MB_SPACE_UNKNOWN:
        if (choice == 1)
            start_sync(true);
        break;
    case MB_DELETE_BOTH:
        if (choice == 1 && (size_t)u.focus < u.nitems) {
            pthread_mutex_lock(&u.app->lock);
            {
                gs_game *g = gs_game_list_find(&u.app->list, u.items[u.focus].name);

                if (g && !gs_app_set_plan_locked(u.app, g, GS_PLAN_DELETE))
                    GS_LOGW("ui: delete of %s refused", u.items[u.focus].name);
            }
            pthread_mutex_unlock(&u.app->lock);
            u.scr = SCR_MAIN;
        }
        break;
    case MB_LAUNCH:
        if (choice == 1 && u.launch.path[0]) {
            GS_LOGI("ui: play %s %s (%zu unsynced change(s) dropped)", u.launch.path, u.launch.argv, u.pending);
            s_quit = true;
        } else {
            memset(&u.launch, 0, sizeof(u.launch));
        }
        break;
    case MB_FTP_STOP:
        if (choice == 1) {
            gs_app_ftp_stop(u.app);
            GS_LOGI("ui: FTP server off");
        }
        break;
    case MB_SETTINGS_LEAVE:
        if (choice == 1) {
            memset(u.edit.remote.password, 0, sizeof(u.edit.remote.password));
            u.scr = SCR_MAIN;
        }
        break;
    default:
        break;
    }
}

static void input_mb(unsigned b)
{
    if (b & BTN_LEFT && u.mb.sel > 0)
        u.mb.sel--;
    if (b & BTN_RIGHT && u.mb.sel + 1 < u.mb.nbtn)
        u.mb.sel++;
    if (b & BTN_A)
        mb_done(u.mb.sel);
    else if (b & BTN_B)
        mb_done(0);
}

/* ---- frame ---------------------------------------------------------------- */

void ui_init(gs_app *app, const gs_config *cfg, const char *config_path)
{
    memset(&u, 0, sizeof(u));
    u.app = app;
    u.host = app->host;
    u.cfg = *cfg;
    gs_strlcpy(u.config_path, config_path, sizeof(u.config_path));
    u.gsel = -1;
}

bool ui_syncing(void)
{
    /* Also keeps the console awake while an FTP client is connected. */
    return u.sphase == GS_SYNC_RUNNING || u.sphase == GS_SYNC_PREPARING || u.ftp.client;
}

bool ui_frame(unsigned b)
{
    snapshot();
    take_icons();

    if (b & BTN_QUIT) {
        /* The system asks us to close: stop a running sync cleanly. */
        atomic_store(&u.app->cancel, 1);
        return false;
    }
    /* A sync started elsewhere (none today) or finishing while on another
     * screen still shows its result. */
    if (u.sphase != GS_SYNC_IDLE && u.scr != SCR_SYNC && u.mb.kind == MB_NONE)
        u.scr = SCR_SYNC;

    if (u.mb.kind != MB_NONE)
        input_mb(b);
    else if (u.scr == SCR_MAIN) {
        input_main(b);
        if (u.gsel == -2) {
            u.gsel = -1;
            s_quit = true;
        }
    } else if (u.scr == SCR_GAME)
        input_game(b);
    else if (u.scr == SCR_DELETED)
        input_deleted(b);
    else if (u.scr == SCR_SETTINGS)
        input_settings(b);
    else
        input_sync(b);
    if (u.scr == SCR_SETTINGS && u.op != OP_NONE && u.mb.kind == MB_NONE)
        settings_poll();

    gfx_begin_frame();
    if (u.scr == SCR_SYNC) {
        draw_sync();
    } else {
        draw_main();
        if (u.scr == SCR_GAME)
            draw_game();
        else if (u.scr == SCR_DELETED) {
            gfx_shade();
            draw_deleted();
        }
        else if (u.scr == SCR_SETTINGS) {
            gfx_shade();
            draw_settings();
            if (u.osk_active)
                osk_draw();
        }
    }
    if (u.mb.kind != MB_NONE)
        draw_mb();
    gfx_end_frame();
    return !s_quit;
}

bool ui_launch_cmd(gs_launch_cmd *out)
{
    if (!s_quit || !u.launch.path[0])
        return false;
    *out = u.launch;
    return true;
}

void ui_quit(void)
{
    size_t i;

    for (i = 0; i < u.nicons; i++) {
        if (u.icons[i].sharp)
            SDL_DestroyTexture(u.icons[i].sharp);
        if (u.icons[i].blurred)
            SDL_DestroyTexture(u.icons[i].blurred);
    }
    free(u.icons);
    free(u.items);
    free(u.deleted);
    memset(u.edit.remote.password, 0, sizeof(u.edit.remote.password));
    memset(u.cfg.remote.password, 0, sizeof(u.cfg.remote.password));
    memset(&u, 0, sizeof(u));
}
