/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
 */
#include "input.h"

#include <SDL.h>

#ifdef __SWITCH__
#include <switch.h>
#endif

#define REPEAT_DELAY_MS 400
#define REPEAT_RATE_MS 90

static unsigned s_held;
static uint32_t s_held_since, s_last_repeat;

#ifdef __SWITCH__
static PadState s_pad;

static unsigned read_held(void)
{
    static const struct {
        uint64_t pad;
        unsigned btn;
    } map[] = {
        {HidNpadButton_A, BTN_A},         {HidNpadButton_B, BTN_B},
        {HidNpadButton_X, BTN_X},         {HidNpadButton_Y, BTN_Y},
        {HidNpadButton_Plus, BTN_PLUS},   {HidNpadButton_Minus, BTN_MINUS},
        {HidNpadButton_AnyUp, BTN_UP},    {HidNpadButton_AnyDown, BTN_DOWN},
        {HidNpadButton_AnyLeft, BTN_LEFT}, {HidNpadButton_AnyRight, BTN_RIGHT},
        {HidNpadButton_L, BTN_L},         {HidNpadButton_R, BTN_R},
    };
    uint64_t h;
    unsigned out = 0;
    size_t i;

    padUpdate(&s_pad);
    h = padGetButtons(&s_pad);
    for (i = 0; i < sizeof(map) / sizeof(map[0]); i++)
        if (h & map[i].pad)
            out |= map[i].btn;
    return out;
}
#else
static unsigned s_keys;

static unsigned key_bit(SDL_Keycode k)
{
    switch (k) {
    case SDLK_RETURN: case SDLK_KP_ENTER: case SDLK_a: return BTN_A;
    case SDLK_ESCAPE: case SDLK_BACKSPACE: case SDLK_b: return BTN_B;
    case SDLK_x: return BTN_X;
    case SDLK_y: return BTN_Y;
    case SDLK_PLUS: case SDLK_EQUALS: case SDLK_KP_PLUS: return BTN_PLUS;
    case SDLK_MINUS: case SDLK_KP_MINUS: return BTN_MINUS;
    case SDLK_UP: return BTN_UP;
    case SDLK_DOWN: return BTN_DOWN;
    case SDLK_LEFT: return BTN_LEFT;
    case SDLK_RIGHT: return BTN_RIGHT;
    case SDLK_q: return BTN_L;
    case SDLK_e: return BTN_R;
    default: return 0;
    }
}

static unsigned read_held(void)
{
    return s_keys;
}
#endif

void input_init(void)
{
#ifdef __SWITCH__
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&s_pad);
#endif
}

unsigned input_poll(void)
{
    const unsigned dirs = BTN_UP | BTN_DOWN | BTN_LEFT | BTN_RIGHT;
    unsigned quit = 0, held, down;
    uint32_t now = SDL_GetTicks();
    SDL_Event ev;

    while (SDL_PollEvent(&ev)) {
        if (ev.type == SDL_QUIT)
            quit = BTN_QUIT;
#ifndef __SWITCH__
        else if (ev.type == SDL_KEYDOWN && !ev.key.repeat)
            s_keys |= key_bit(ev.key.keysym.sym);
        else if (ev.type == SDL_KEYUP)
            s_keys &= ~key_bit(ev.key.keysym.sym);
#endif
    }
#ifdef __SWITCH__
    if (!appletMainLoop())
        quit = BTN_QUIT;
#endif
    held = read_held();
    down = held & ~s_held;
    if ((held & dirs) != (s_held & dirs)) {
        s_held_since = now;
        s_last_repeat = now;
    } else if ((held & dirs) && now - s_held_since >= REPEAT_DELAY_MS && now - s_last_repeat >= REPEAT_RATE_MS) {
        down |= held & dirs;
        s_last_repeat = now;
    }
    s_held = held;
    return down | quit;
}
