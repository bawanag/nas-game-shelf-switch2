/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 */
#include "gfx.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL_image.h>
#include <SDL_ttf.h>

#ifdef __SWITCH__
#include <switch.h>
#endif

#include "../core/log.h"

const gfx_color COL_BG = {0x1b, 0x1d, 0x22, 0xff};
const gfx_color COL_PANEL = {0x26, 0x29, 0x31, 0xff};
const gfx_color COL_PANEL2 = {0x33, 0x37, 0x42, 0xff};
const gfx_color COL_TEXT = {0xf0, 0xf2, 0xf5, 0xff};
const gfx_color COL_DIM = {0x9a, 0xa0, 0xad, 0xff};
const gfx_color COL_ACCENT = {0x3d, 0xb8, 0xff, 0xff};
const gfx_color COL_LOCAL = {0x1e, 0x8a, 0x3c, 0xff};  /* dark green */
const gfx_color COL_REMOTE = {0xff, 0x8c, 0x1a, 0xff}; /* orange */
const gfx_color COL_ERROR = {0xf0, 0x4a, 0x4a, 0xff};
const gfx_color COL_WARN = {0xf5, 0xc5, 0x42, 0xff};
const gfx_color COL_OK = {0x4c, 0xd1, 0x6e, 0xff};
const gfx_color COL_DISABLED = {0x5c, 0x61, 0x6c, 0xff};
const gfx_color COL_SHADE = {0x00, 0x00, 0x00, 0xa8};

/* ---- state ---------------------------------------------------------------- */

#define MAX_FACES 8
#define MAX_SIZES 8
#define CACHE_SIZE 384
#define CIRCLE_R 64
#define MAX_RINGS 8

typedef struct font_face {
    const void *data;
    size_t size;
    TTF_Font *at[MAX_SIZES];
} font_face;

typedef struct text_entry {
    uint32_t hash;
    char *s;
    int size, maxw;
    gfx_color c;
    SDL_Texture *tex;
    int w, h;
    uint64_t used;
} text_entry;

typedef struct ring_entry {
    int r, thick;
    SDL_Texture *tex;
} ring_entry;

static SDL_Window *s_win;
static SDL_Renderer *s_ren;
static font_face s_faces[MAX_FACES];
static int s_nfaces;
static const int s_sizes[MAX_SIZES] = {FS_SMALL, FS_BODY, FS_LABEL, FS_TITLE, FS_BIG, 64, 96, 0};
static void *s_host_font; /* file data when not on the console */
static text_entry s_cache[CACHE_SIZE];
static uint64_t s_tick;
static SDL_Texture *s_circle;
static ring_entry s_rings[MAX_RINGS];

static void set_color(gfx_color c)
{
    SDL_SetRenderDrawColor(s_ren, c.r, c.g, c.b, c.a);
}

/* ---- fonts ---------------------------------------------------------------- */

static void add_face(const void *data, size_t size)
{
    if (s_nfaces < MAX_FACES && data && size) {
        s_faces[s_nfaces].data = data;
        s_faces[s_nfaces].size = size;
        s_nfaces++;
    }
}

static void *read_file(const char *path, size_t *size)
{
    FILE *f = fopen(path, "rb");
    void *buf = NULL;
    long n;

    if (!f)
        return NULL;
    if (fseek(f, 0, SEEK_END) == 0 && (n = ftell(f)) > 0 && fseek(f, 0, SEEK_SET) == 0) {
        buf = malloc((size_t)n);
        if (buf && fread(buf, 1, (size_t)n, f) != (size_t)n) {
            free(buf);
            buf = NULL;
        }
        *size = (size_t)n;
    }
    fclose(f);
    return buf;
}

static void load_fonts(void)
{
#ifdef __SWITCH__
    /* The console's shared fonts: Latin first, then CJK, Korean and the
     * Nintendo symbols, so any NACP title can be drawn. */
    static const PlSharedFontType order[] = {
        PlSharedFontType_Standard,           PlSharedFontType_ChineseSimplified,
        PlSharedFontType_ExtChineseSimplified, PlSharedFontType_ChineseTraditional,
        PlSharedFontType_KO,                 PlSharedFontType_NintendoExt,
    };
    size_t i;

    for (i = 0; i < sizeof(order) / sizeof(order[0]); i++) {
        PlFontData fd;

        if (R_SUCCEEDED(plGetSharedFontByType(&fd, order[i])))
            add_face(fd.address, fd.size);
        else
            GS_LOGW("gfx: shared font %d missing", (int)order[i]);
    }
#endif
    if (!s_nfaces) {
        const char *paths[] = {getenv("GS_FONT"), "romfs:/font.ttf", "romfs/font.ttf"};
        size_t i, size = 0;

        for (i = 0; i < sizeof(paths) / sizeof(paths[0]) && !s_host_font; i++)
            if (paths[i])
                s_host_font = read_file(paths[i], &size);
        if (s_host_font)
            add_face(s_host_font, size);
    }
}

static int size_slot(int size)
{
    int i;

    for (i = 0; i < MAX_SIZES && s_sizes[i]; i++)
        if (s_sizes[i] == size)
            return i;
    return 1;
}

static TTF_Font *face_at(int face, int size)
{
    font_face *f = &s_faces[face];
    int slot = size_slot(size);

    if (!f->at[slot]) {
        SDL_RWops *rw = SDL_RWFromConstMem(f->data, (int)f->size);

        f->at[slot] = rw ? TTF_OpenFontRW(rw, 1, s_sizes[slot]) : NULL;
        if (!f->at[slot])
            GS_LOGW("gfx: font %d size %d: %s", face, s_sizes[slot], TTF_GetError());
    }
    return f->at[slot];
}

static uint32_t utf8_next(const char **p)
{
    const unsigned char *s = (const unsigned char *)*p;
    uint32_t c = s[0];
    int n = 0;

    if (c < 0x80)
        n = 0;
    else if ((c & 0xe0) == 0xc0)
        n = 1, c &= 0x1f;
    else if ((c & 0xf0) == 0xe0)
        n = 2, c &= 0x0f;
    else if ((c & 0xf8) == 0xf0)
        n = 3, c &= 0x07;
    else {
        *p += 1;
        return 0xfffd;
    }
    for (int i = 1; i <= n; i++) {
        if ((s[i] & 0xc0) != 0x80) {
            *p += i;
            return 0xfffd;
        }
        c = (c << 6) | (s[i] & 0x3f);
    }
    *p += n + 1;
    return c;
}

static int face_for(uint32_t cp, int size)
{
    int i;

    if (cp < 0x80)
        return 0;
    for (i = 0; i < s_nfaces; i++) {
        TTF_Font *f = face_at(i, size);

        if (f && TTF_GlyphIsProvided32(f, cp))
            return i;
    }
    return 0;
}

/* Renders s as runs of the face that has each character, on one baseline. */
static SDL_Surface *render_runs(const char *s, int size, gfx_color c)
{
    SDL_Color col = {c.r, c.g, c.b, 0xff};
    SDL_Surface *parts[64];
    int faces[64], np = 0, w = 0, asc = 0, desc = 0, i, x;
    const char *p = s;
    SDL_Surface *out;
    char *buf;

    if (!s_nfaces || !*s)
        return NULL;
    buf = malloc(strlen(s) + 1);
    if (!buf)
        return NULL;
    while (*p && np < 64) {
        const char *start = p, *q;
        int face = face_for(utf8_next(&p), size);
        TTF_Font *f;

        for (q = p; *q;) {
            const char *save = q;

            if (face_for(utf8_next(&q), size) != face) {
                q = save;
                break;
            }
            p = q;
        }
        memcpy(buf, start, (size_t)(p - start));
        buf[p - start] = '\0';
        f = face_at(face, size);
        parts[np] = f ? TTF_RenderUTF8_Blended(f, buf, col) : NULL;
        if (!parts[np])
            continue;
        faces[np] = face;
        w += parts[np]->w;
        if (TTF_FontAscent(f) > asc)
            asc = TTF_FontAscent(f);
        if (-TTF_FontDescent(f) > desc)
            desc = -TTF_FontDescent(f);
        np++;
    }
    free(buf);
    if (!np)
        return NULL;
    if (np == 1)
        return parts[0];
    out = SDL_CreateRGBSurfaceWithFormat(0, w, asc + desc, 32, SDL_PIXELFORMAT_ARGB8888);
    for (i = 0, x = 0; i < np; i++) {
        if (out) {
            SDL_Rect dst = {x, asc - TTF_FontAscent(face_at(faces[i], size)), parts[i]->w, parts[i]->h};

            SDL_SetSurfaceBlendMode(parts[i], SDL_BLENDMODE_NONE);
            SDL_BlitSurface(parts[i], NULL, out, &dst);
        }
        x += parts[i]->w;
        SDL_FreeSurface(parts[i]);
    }
    return out;
}

static uint32_t hash_text(const char *s, int size, gfx_color c, int maxw)
{
    uint32_t h = 2166136261u;

    for (; *s; s++)
        h = (h ^ (unsigned char)*s) * 16777619u;
    h = (h ^ (uint32_t)size) * 16777619u;
    h = (h ^ (uint32_t)maxw) * 16777619u;
    return (h ^ ((uint32_t)c.r << 16 | (uint32_t)c.g << 8 | c.b)) * 16777619u;
}

static int raw_width(const char *s, int size)
{
    SDL_Surface *surf;
    int w;

    /* Width by rendering is simpler than per-face metrics and is cached by
     * the callers that matter (gfx_text). */
    surf = render_runs(s, size, COL_TEXT);
    w = surf ? surf->w : 0;
    SDL_FreeSurface(surf);
    return w;
}

/* Returns a texture for s, shortened with "..." to fit maxw if given. */
static text_entry *text_get(const char *s, int size, gfx_color c, int maxw)
{
    uint32_t h = hash_text(s, size, c, maxw);
    text_entry *e, *victim = &s_cache[0];
    SDL_Surface *surf;
    int i;

    for (i = 0; i < CACHE_SIZE; i++) {
        e = &s_cache[i];
        if (e->tex && e->hash == h && e->size == size && e->maxw == maxw && !memcmp(&e->c, &c, sizeof(c)) &&
            !strcmp(e->s, s)) {
            e->used = ++s_tick;
            return e;
        }
        if (!e->tex || e->used < victim->used)
            victim = e;
        if (!e->tex)
            break;
    }
    e = victim;
    if (e->tex)
        SDL_DestroyTexture(e->tex);
    free(e->s);
    memset(e, 0, sizeof(*e));

    surf = render_runs(s, size, c);
    if (surf && maxw > 0 && surf->w > maxw) {
        size_t len = strlen(s), lo = 0, hi = len;
        char *buf = malloc(len + 4);

        SDL_FreeSurface(surf);
        surf = NULL;
        if (!buf)
            return NULL;
        /* Longest prefix (on a UTF-8 boundary) that fits with "...". */
        while (lo < hi) {
            size_t mid = (lo + hi + 1) / 2;

            while (mid > 0 && ((unsigned char)s[mid] & 0xc0) == 0x80)
                mid--;
            if (mid <= lo) {
                hi = lo;
                break;
            }
            memcpy(buf, s, mid);
            memcpy(buf + mid, "...", 4);
            if (raw_width(buf, size) <= maxw)
                lo = mid;
            else
                hi = mid - 1;
        }
        while (lo > 0 && ((unsigned char)s[lo] & 0xc0) == 0x80)
            lo--;
        memcpy(buf, s, lo);
        memcpy(buf + lo, "...", 4);
        surf = render_runs(buf, size, c);
        free(buf);
    }
    if (!surf)
        return NULL;
    e->tex = SDL_CreateTextureFromSurface(s_ren, surf);
    e->w = surf->w;
    e->h = surf->h;
    SDL_FreeSurface(surf);
    if (!e->tex)
        return NULL;
    e->s = strdup(s);
    e->hash = h;
    e->size = size;
    e->maxw = maxw;
    e->c = c;
    e->used = ++s_tick;
    return e;
}

int gfx_text(const char *s, int size, int x, int y, gfx_color c, gfx_align align, int maxw)
{
    text_entry *e;
    SDL_Rect dst;

    if (!s || !*s || !(e = text_get(s, size, c, maxw)))
        return 0;
    dst.w = e->w;
    dst.h = e->h;
    dst.x = align == ALIGN_CENTER ? x - e->w / 2 : align == ALIGN_RIGHT ? x - e->w : x;
    dst.y = y;
    SDL_SetTextureAlphaMod(e->tex, c.a);
    SDL_RenderCopy(s_ren, e->tex, NULL, &dst);
    return e->w;
}

int gfx_text_width(const char *s, int size)
{
    text_entry *e;

    if (!s || !*s)
        return 0;
    e = text_get(s, size, COL_TEXT, 0);
    return e ? e->w : 0;
}

int gfx_text_wrap(const char *s, int size, int x, int y, int maxw, gfx_color c)
{
    int line_h = size * 3 / 2, used = 0;
    char line[512];

    while (s && *s) {
        size_t n = 0, last_break = 0;
        const char *p = s;

        /* Grow the line a character at a time; break at the last space,
         * or anywhere for CJK text without spaces. */
        while (*p && *p != '\n') {
            const char *q = p;

            utf8_next(&q);
            if (n + (size_t)(q - p) >= sizeof(line))
                break;
            memcpy(line + n, p, (size_t)(q - p));
            line[n + (size_t)(q - p)] = '\0';
            if (gfx_text_width(line, size) > maxw && n > 0)
                break;
            n += (size_t)(q - p);
            if (*p == ' ')
                last_break = n;
            p = q;
        }
        if (*p && *p != '\n' && last_break > 0) {
            n = last_break;
            p = s + n;
        }
        line[n] = '\0';
        while (n > 0 && line[n - 1] == ' ')
            line[--n] = '\0';
        gfx_text(line, size, x, y + used, c, ALIGN_LEFT, 0);
        used += line_h;
        if (*p == '\n')
            p++;
        while (*p == ' ')
            p++;
        s = p;
    }
    return used;
}

/* ---- shapes --------------------------------------------------------------- */

static SDL_Texture *make_ring(int r, int thick)
{
    int size = 2 * r, x, y;
    SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, size, size, 32, SDL_PIXELFORMAT_ARGB8888);
    SDL_Texture *t;

    if (!s)
        return NULL;
    for (y = 0; y < size; y++) {
        uint32_t *row = (uint32_t *)((uint8_t *)s->pixels + y * s->pitch);

        for (x = 0; x < size; x++) {
            /* 4x4 supersampling for smooth edges. */
            int hits = 0, sx, sy;

            for (sy = 0; sy < 4; sy++)
                for (sx = 0; sx < 4; sx++) {
                    double dx = x + (sx + 0.5) / 4.0 - r, dy = y + (sy + 0.5) / 4.0 - r;
                    double d = sqrt(dx * dx + dy * dy);

                    hits += d <= r && (thick <= 0 || d >= r - thick);
                }
            row[x] = (uint32_t)(hits * 255 / 16) << 24 | 0xffffff;
        }
    }
    t = SDL_CreateTextureFromSurface(s_ren, s);
    SDL_FreeSurface(s);
    if (t)
        SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    return t;
}

static void tex_color(SDL_Texture *t, gfx_color c)
{
    SDL_SetTextureColorMod(t, c.r, c.g, c.b);
    SDL_SetTextureAlphaMod(t, c.a);
}

void gfx_fill(int x, int y, int w, int h, gfx_color c)
{
    SDL_Rect r = {x, y, w, h};

    set_color(c);
    SDL_RenderFillRect(s_ren, &r);
}

/* Draws the four quarters of tex (a circle or ring of radius rad) at the
 * corners of the box. */
static void corners(SDL_Texture *tex, int texr, int x, int y, int w, int h, int r)
{
    SDL_Rect src[4] = {{0, 0, texr, texr}, {texr, 0, texr, texr}, {0, texr, texr, texr}, {texr, texr, texr, texr}};
    SDL_Rect dst[4] = {{x, y, r, r}, {x + w - r, y, r, r}, {x, y + h - r, r, r}, {x + w - r, y + h - r, r, r}};
    int i;

    for (i = 0; i < 4; i++)
        SDL_RenderCopy(s_ren, tex, &src[i], &dst[i]);
}

void gfx_round(int x, int y, int w, int h, int r, gfx_color c)
{
    if (r * 2 > w)
        r = w / 2;
    if (r * 2 > h)
        r = h / 2;
    if (r <= 0 || !s_circle) {
        gfx_fill(x, y, w, h, c);
        return;
    }
    tex_color(s_circle, c);
    corners(s_circle, CIRCLE_R, x, y, w, h, r);
    gfx_fill(x + r, y, w - 2 * r, h, c);
    gfx_fill(x, y + r, r, h - 2 * r, c);
    gfx_fill(x + w - r, y + r, r, h - 2 * r, c);
}

void gfx_frame(int x, int y, int w, int h, int r, int thick, gfx_color c)
{
    ring_entry *e = NULL;
    int i;

    if (r * 2 > w)
        r = w / 2;
    if (r * 2 > h)
        r = h / 2;
    for (i = 0; i < MAX_RINGS; i++) {
        if (s_rings[i].tex && s_rings[i].r == r && s_rings[i].thick == thick) {
            e = &s_rings[i];
            break;
        }
        if (!s_rings[i].tex) {
            s_rings[i].r = r;
            s_rings[i].thick = thick;
            s_rings[i].tex = make_ring(r, thick);
            e = &s_rings[i];
            break;
        }
    }
    if (e && e->tex && r > 0) {
        tex_color(e->tex, c);
        corners(e->tex, r, x, y, w, h, r);
    }
    gfx_fill(x + r, y, w - 2 * r, thick, c);
    gfx_fill(x + r, y + h - thick, w - 2 * r, thick, c);
    gfx_fill(x, y + r, thick, h - 2 * r, c);
    gfx_fill(x + w - thick, y + r, thick, h - 2 * r, c);
}

void gfx_dot(int cx, int cy, int radius, gfx_color c)
{
    SDL_Rect dst = {cx - radius, cy - radius, radius * 2, radius * 2};

    if (!s_circle)
        return;
    tex_color(s_circle, c);
    SDL_RenderCopy(s_ren, s_circle, NULL, &dst);
}

static void thick_line(int x0, int y0, int x1, int y1, gfx_color c)
{
    int d;

    set_color(c);
    for (d = -1; d <= 1; d++) {
        SDL_RenderDrawLine(s_ren, x0 + d, y0, x1 + d, y1);
        SDL_RenderDrawLine(s_ren, x0, y0 + d, x1, y1 + d);
    }
}

void gfx_broken(int cx, int cy, int radius, gfx_color c)
{
    gfx_color dark = {0x10, 0x10, 0x10, 0xff};
    int r = radius;

    /* The dot split by a zigzag crack, with the halves pushed apart. */
    gfx_dot(cx - 2, cy, r, c);
    gfx_dot(cx + 2, cy + 1, r, (gfx_color){(uint8_t)(c.r * 3 / 4), (uint8_t)(c.g * 3 / 4),
                                            (uint8_t)(c.b * 3 / 4), c.a});
    thick_line(cx + r / 3, cy - r, cx - r / 4, cy - r / 4, dark);
    thick_line(cx - r / 4, cy - r / 4, cx + r / 4, cy + r / 5, dark);
    thick_line(cx + r / 4, cy + r / 5, cx - r / 5, cy + r, dark);
    thick_line(cx - r / 4, cy - r / 4, cx - r + 2, cy - r / 8, dark);
    gfx_frame(cx - r - 2, cy - r - 2, 2 * r + 4, 2 * r + 4, r + 2, 2, COL_ERROR);
}

void gfx_play(int cx, int cy, int radius, gfx_color c, gfx_color fg)
{
    /* Triangle drawn column by column, nudged right so it looks centred. */
    int x0 = cx - radius * 3 / 8, x1 = cx + radius * 5 / 8, hh = radius / 2, x;

    gfx_dot(cx, cy, radius, c);
    for (x = x0; x <= x1; x++) {
        int half = hh * (x1 - x) / (x1 - x0);

        gfx_fill(x, cy - half, 1, 2 * half + 1, fg);
    }
}

void gfx_shade(void)
{
    gfx_fill(0, 0, GFX_W, GFX_H, COL_SHADE);
}

/* ---- icons ---------------------------------------------------------------- */

static void box_blur(SDL_Surface *s, int radius)
{
    int w = s->w, h = s->h, pass, x, y, k, ch;
    uint8_t *tmp = malloc((size_t)w * h * 4);
    uint8_t *px = s->pixels;

    if (!tmp)
        return;
    for (pass = 0; pass < 3; pass++) {
        /* Horizontal into tmp, vertical back into the surface. */
        for (y = 0; y < h; y++)
            for (ch = 0; ch < 4; ch++) {
                int sum = 0;

                for (k = -radius; k <= radius; k++)
                    sum += px[y * s->pitch + SDL_clamp(k, 0, w - 1) * 4 + ch];
                for (x = 0; x < w; x++) {
                    tmp[(y * w + x) * 4 + ch] = (uint8_t)(sum / (2 * radius + 1));
                    sum += px[y * s->pitch + SDL_min(x + radius + 1, w - 1) * 4 + ch] -
                           px[y * s->pitch + SDL_max(x - radius, 0) * 4 + ch];
                }
            }
        for (x = 0; x < w; x++)
            for (ch = 0; ch < 4; ch++) {
                int sum = 0;

                for (k = -radius; k <= radius; k++)
                    sum += tmp[(SDL_clamp(k, 0, h - 1) * w + x) * 4 + ch];
                for (y = 0; y < h; y++) {
                    px[y * s->pitch + x * 4 + ch] = (uint8_t)(sum / (2 * radius + 1));
                    sum += tmp[(SDL_min(y + radius + 1, h - 1) * w + x) * 4 + ch] -
                           tmp[(SDL_max(y - radius, 0) * w + x) * 4 + ch];
                }
            }
    }
    free(tmp);
}

bool gfx_icon_create(const uint8_t *jpg, size_t size, SDL_Texture **sharp, SDL_Texture **blurred)
{
    SDL_RWops *rw = SDL_RWFromConstMem(jpg, (int)size);
    SDL_Surface *img = rw ? IMG_Load_RW(rw, 1) : NULL, *rgba, *small;

    *sharp = *blurred = NULL;
    if (!img) {
        GS_LOGW("gfx: icon decode: %s", IMG_GetError());
        return false;
    }
    rgba = SDL_ConvertSurfaceFormat(img, SDL_PIXELFORMAT_ARGB8888, 0);
    SDL_FreeSurface(img);
    if (!rgba)
        return false;
    *sharp = SDL_CreateTextureFromSurface(s_ren, rgba);
    /* Blur a half-size copy: four times less work, and it is scaled up
     * blurred anyway. */
    small = SDL_CreateRGBSurfaceWithFormat(0, rgba->w / 2, rgba->h / 2, 32, SDL_PIXELFORMAT_ARGB8888);
    if (small) {
        SDL_SetSurfaceBlendMode(rgba, SDL_BLENDMODE_NONE);
        SDL_BlitScaled(rgba, NULL, small, NULL);
        box_blur(small, 3);
        *blurred = SDL_CreateTextureFromSurface(s_ren, small);
        SDL_FreeSurface(small);
    }
    SDL_FreeSurface(rgba);
    if (*blurred)
        SDL_SetTextureBlendMode(*blurred, SDL_BLENDMODE_BLEND);
    return *sharp != NULL;
}

void gfx_image(SDL_Texture *t, int x, int y, int w, int h, uint8_t alpha)
{
    SDL_Rect dst = {x, y, w, h};

    if (!t)
        return;
    SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    SDL_SetTextureAlphaMod(t, alpha);
    SDL_RenderCopy(s_ren, t, NULL, &dst);
}

void gfx_default_icon(int x, int y, int size, const char *name, uint8_t alpha)
{
    uint32_t h = hash_text(name ? name : "", 0, COL_TEXT, 0);
    gfx_color bg = {(uint8_t)(0x40 + (h & 0x3f)), (uint8_t)(0x40 + ((h >> 8) & 0x3f)),
                    (uint8_t)(0x50 + ((h >> 16) & 0x3f)), alpha};
    char first[8] = "?";

    if (name && *name) {
        const char *p = name;

        utf8_next(&p);
        memcpy(first, name, (size_t)(p - name) < sizeof(first) - 1 ? (size_t)(p - name) : sizeof(first) - 1);
        first[p - name < 7 ? p - name : 7] = '\0';
    }
    gfx_round(x, y, size, size, size / 10, bg);
    gfx_text(first, 96, x + size / 2, y + size / 2 - 60, (gfx_color){0xff, 0xff, 0xff, alpha}, ALIGN_CENTER, 0);
}

/* ---- setup ---------------------------------------------------------------- */

int gfx_init(void)
{
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER | SDL_INIT_TIMER) < 0) {
        GS_LOGE("gfx: SDL_Init: %s", SDL_GetError());
        return -1;
    }
    s_win = SDL_CreateWindow("NAS Game Shelf for Switch 2", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, GFX_W,
                             GFX_H, 0);
    if (!s_win) {
        GS_LOGE("gfx: window: %s", SDL_GetError());
        return -1;
    }
    s_ren = SDL_CreateRenderer(s_win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!s_ren)
        s_ren = SDL_CreateRenderer(s_win, -1, SDL_RENDERER_SOFTWARE);
    if (!s_ren) {
        GS_LOGE("gfx: renderer: %s", SDL_GetError());
        return -1;
    }
    SDL_RenderSetLogicalSize(s_ren, GFX_W, GFX_H);
    SDL_SetRenderDrawBlendMode(s_ren, SDL_BLENDMODE_BLEND);
    if (TTF_Init() < 0) {
        GS_LOGE("gfx: TTF_Init: %s", TTF_GetError());
        return -1;
    }
    IMG_Init(IMG_INIT_JPG);
    load_fonts();
    if (!s_nfaces)
        GS_LOGE("gfx: no font available, text will be missing");
    s_circle = make_ring(CIRCLE_R, 0);
    {
        SDL_RendererInfo info;

        if (SDL_GetRendererInfo(s_ren, &info) == 0)
            GS_LOGI("gfx: renderer %s, %d font face(s)", info.name, s_nfaces);
    }
    return 0;
}

void gfx_quit(void)
{
    int i, j;

    for (i = 0; i < CACHE_SIZE; i++) {
        if (s_cache[i].tex)
            SDL_DestroyTexture(s_cache[i].tex);
        free(s_cache[i].s);
    }
    memset(s_cache, 0, sizeof(s_cache));
    for (i = 0; i < MAX_RINGS; i++)
        if (s_rings[i].tex)
            SDL_DestroyTexture(s_rings[i].tex);
    memset(s_rings, 0, sizeof(s_rings));
    if (s_circle)
        SDL_DestroyTexture(s_circle);
    s_circle = NULL;
    for (i = 0; i < s_nfaces; i++)
        for (j = 0; j < MAX_SIZES; j++)
            if (s_faces[i].at[j])
                TTF_CloseFont(s_faces[i].at[j]);
    memset(s_faces, 0, sizeof(s_faces));
    s_nfaces = 0;
    free(s_host_font);
    s_host_font = NULL;
    IMG_Quit();
    if (TTF_WasInit())
        TTF_Quit();
    if (s_ren)
        SDL_DestroyRenderer(s_ren);
    if (s_win)
        SDL_DestroyWindow(s_win);
    s_ren = NULL;
    s_win = NULL;
    SDL_Quit();
}

SDL_Renderer *gfx_renderer(void)
{
    return s_ren;
}

void gfx_begin_frame(void)
{
    set_color(COL_BG);
    SDL_RenderClear(s_ren);
}

void gfx_end_frame(void)
{
    SDL_RenderPresent(s_ren);
}
