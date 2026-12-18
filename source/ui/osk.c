/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 */
#include "osk.h"

#include <string.h>

#include "../core/strutil.h"
#include "gfx.h"
#include "input.h"

#define OSK_MAX 512
#define COLS 13

static const char *const k_rows[2][4] = {
    {"1234567890-=\\", "qwertyuiop[]/", "asdfghjkl;'@:", "zxcvbnm,._~#$"},
    {"!\"%&*()_+{}|?", "QWERTYUIOP<>^", "ASDFGHJKL`'@:", "ZXCVBNM,.-~#$"},
};
/* Bottom row: special keys. */
enum { K_SHIFT, K_SPACE, K_DEL, K_LEFT, K_RIGHT, K_OK, K_CANCEL, K_NSPECIAL };
static const char *const k_special[K_NSPECIAL] = {"Shift (Y)", "Space (X)", "Del (B)", "<", ">", "OK (+)", "Cancel (-)"};

static struct {
    char title[96];
    char text[OSK_MAX];
    size_t len, cursor, max;
    bool password, shift;
    int row, col; /* row 4 = special keys */
} s;

void osk_open(const char *title, const char *text, size_t max_len, bool password)
{
    memset(&s, 0, sizeof(s));
    gs_strlcpy(s.title, title, sizeof(s.title));
    gs_strlcpy(s.text, text ? text : "", sizeof(s.text));
    s.len = s.cursor = strlen(s.text);
    s.max = max_len && max_len < OSK_MAX ? max_len : OSK_MAX - 1;
    s.password = password;
    s.row = 1;
}

const char *osk_text(void)
{
    return s.text;
}

void osk_clear(void)
{
    memset(s.text, 0, sizeof(s.text));
    s.len = s.cursor = 0;
}

static void insert(char c)
{
    if (s.len >= s.max)
        return;
    memmove(s.text + s.cursor + 1, s.text + s.cursor, s.len - s.cursor + 1);
    s.text[s.cursor++] = c;
    s.len++;
}

static void backspace(void)
{
    if (!s.cursor)
        return;
    /* Remove a whole UTF-8 character. */
    size_t from = s.cursor - 1;

    while (from > 0 && ((unsigned char)s.text[from] & 0xc0) == 0x80)
        from--;
    memmove(s.text + from, s.text + s.cursor, s.len - s.cursor + 1);
    s.len -= s.cursor - from;
    s.cursor = from;
}

static void move_cursor(int d)
{
    if (d < 0 && s.cursor > 0) {
        s.cursor--;
        while (s.cursor > 0 && ((unsigned char)s.text[s.cursor] & 0xc0) == 0x80)
            s.cursor--;
    } else if (d > 0 && s.cursor < s.len) {
        s.cursor++;
        while (s.cursor < s.len && ((unsigned char)s.text[s.cursor] & 0xc0) == 0x80)
            s.cursor++;
    }
}

osk_status osk_update(unsigned b)
{
    int ncols = s.row == 4 ? K_NSPECIAL : COLS;

    if (b & BTN_UP)
        s.row = (s.row + 4) % 5;
    if (b & BTN_DOWN)
        s.row = (s.row + 1) % 5;
    ncols = s.row == 4 ? K_NSPECIAL : COLS;
    if (s.col >= ncols)
        s.col = ncols - 1;
    if (b & BTN_LEFT)
        s.col = (s.col + ncols - 1) % ncols;
    if (b & BTN_RIGHT)
        s.col = (s.col + 1) % ncols;
    if (b & BTN_L)
        move_cursor(-1);
    if (b & BTN_R)
        move_cursor(1);
    if (b & BTN_Y)
        s.shift = !s.shift;
    if (b & BTN_X)
        insert(' ');
    if (b & BTN_B)
        backspace();
    if (b & BTN_PLUS)
        return OSK_DONE;
    if (b & BTN_MINUS)
        return OSK_CANCELED;
    if (b & BTN_A) {
        if (s.row < 4) {
            insert(k_rows[s.shift][s.row][s.col]);
        } else {
            switch (s.col) {
            case K_SHIFT: s.shift = !s.shift; break;
            case K_SPACE: insert(' '); break;
            case K_DEL: backspace(); break;
            case K_LEFT: move_cursor(-1); break;
            case K_RIGHT: move_cursor(1); break;
            case K_OK: return OSK_DONE;
            case K_CANCEL: return OSK_CANCELED;
            }
        }
    }
    return OSK_RUNNING;
}

void osk_draw(void)
{
    const int kw = 72, kh = 60, gap = 8, x0 = (GFX_W - (COLS * kw + (COLS - 1) * gap)) / 2, y0 = 300;
    char shown[OSK_MAX * 3 + 4];
    size_t i, n = 0, cur = 0;
    int r, c, tw;

    gfx_shade();
    gfx_round(60, 80, GFX_W - 120, GFX_H - 120, 18, COL_PANEL);
    gfx_text(s.title, FS_TITLE, 100, 110, COL_TEXT, ALIGN_LEFT, 0);

    /* The text line; passwords as dots. */
    for (i = 0; i <= s.len; i++) {
        if (i == s.cursor)
            cur = n;
        if (i == s.len)
            break;
        if (s.password) {
            if (((unsigned char)s.text[i] & 0xc0) != 0x80) {
                memcpy(shown + n, "\xe2\x80\xa2", 3); /* U+2022 */
                n += 3;
            }
        } else {
            shown[n++] = s.text[i];
        }
    }
    shown[n] = '\0';
    gfx_round(100, 170, GFX_W - 200, 64, 10, COL_BG);
    {
        char before[sizeof(shown)];
        int bx;

        memcpy(before, shown, cur);
        before[cur] = '\0';
        bx = gfx_text_width(before, FS_LABEL);
        /* Scroll long text so the cursor stays visible. */
        tw = GFX_W - 240;
        if (bx > tw) {
            size_t skip = 0;

            while (skip < cur && gfx_text_width(before + skip, FS_LABEL) > tw)
                skip++;
            while (skip < cur && ((unsigned char)before[skip] & 0xc0) == 0x80)
                skip++;
            gfx_text(shown + skip, FS_LABEL, 120, 186, COL_TEXT, ALIGN_LEFT, GFX_W - 240);
            bx = gfx_text_width(before + skip, FS_LABEL);
        } else {
            gfx_text(shown, FS_LABEL, 120, 186, COL_TEXT, ALIGN_LEFT, GFX_W - 240);
        }
        gfx_fill(120 + bx, 182, 3, 40, COL_ACCENT);
    }
    gfx_text(s.shift ? "SHIFT" : "", FS_SMALL, GFX_W - 110, 246, COL_WARN, ALIGN_RIGHT, 0);

    for (r = 0; r < 4; r++)
        for (c = 0; c < COLS; c++) {
            int x = x0 + c * (kw + gap), y = y0 + r * (kh + gap);
            bool focus = r == s.row && c == s.col;
            char key[2] = {k_rows[s.shift][r][c], 0};

            gfx_round(x, y, kw, kh, 8, focus ? COL_ACCENT : COL_PANEL2);
            gfx_text(key, FS_LABEL, x + kw / 2, y + 14, focus ? COL_BG : COL_TEXT, ALIGN_CENTER, 0);
        }
    {
        int total = COLS * kw + (COLS - 1) * gap, sw = (total - (K_NSPECIAL - 1) * gap) / K_NSPECIAL;

        for (c = 0; c < K_NSPECIAL; c++) {
            int x = x0 + c * (sw + gap), y = y0 + 4 * (kh + gap);
            bool focus = s.row == 4 && c == s.col;

            gfx_round(x, y, sw, kh, 8, focus ? COL_ACCENT : COL_PANEL2);
            gfx_text(k_special[c], FS_BODY, x + sw / 2, y + 18, focus ? COL_BG : COL_TEXT, ALIGN_CENTER, sw - 8);
        }
    }
    gfx_text("L/R move cursor", FS_SMALL, 100, GFX_H - 70, COL_DIM, ALIGN_LEFT, 0);
}
