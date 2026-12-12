/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 *
 * Gamepad input: libnx pad on the console, the keyboard on a PC (arrows,
 * Enter = A, Esc/Backspace = B, X, Y, +/= and -, Q/E = L/R).
 */
#ifndef GS_INPUT_H
#define GS_INPUT_H

#include <stdbool.h>

enum {
    BTN_A = 1u << 0,
    BTN_B = 1u << 1,
    BTN_X = 1u << 2,
    BTN_Y = 1u << 3,
    BTN_PLUS = 1u << 4,
    BTN_MINUS = 1u << 5,
    BTN_UP = 1u << 6,
    BTN_DOWN = 1u << 7,
    BTN_LEFT = 1u << 8,
    BTN_RIGHT = 1u << 9,
    BTN_L = 1u << 10,
    BTN_R = 1u << 11,
    BTN_QUIT = 1u << 31, /* window closed / applet exit */
};

void input_init(void);
/* Buttons pressed this frame; held directions repeat. */
unsigned input_poll(void);

#endif /* GS_INPUT_H */
