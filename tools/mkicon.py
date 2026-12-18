#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 NAS Game Shelf for Switch 2 contributors
#
# Draws the app icon: a flat game shelf with one game case being taken out.
#   python3 tools/mkicon.py [icon.jpg]
# Needs Pillow. Drawn at 4x and scaled down for smooth edges.
import sys

from PIL import Image, ImageDraw

S = 4                       # supersampling factor
W = 256 * S

BG_TOP = (28, 40, 58)
BG_BOTTOM = (16, 24, 36)
SHELF = (196, 140, 92)
SHELF_EDGE = (150, 102, 64)
SHELF_SHADOW = (0, 0, 0, 70)
LABEL = (255, 255, 255, 215)
ARROW = (255, 255, 255)

# Game cases on each shelf: (width, height, colour); heights vary a little.
TOP_ROW = [(30, 62, (46, 139, 87)), (26, 56, (66, 133, 244)), (30, 64, (255, 140, 26)),
           None,                     # gap left by the case being taken out
           (26, 58, (155, 89, 182)), (30, 62, (241, 196, 15))]
BOTTOM_ROW = [(28, 76, (231, 76, 60)), (30, 82, (26, 188, 156)), (26, 72, (255, 140, 26)),
              (30, 80, (46, 139, 87)), (28, 74, (52, 152, 219)), (26, 78, (155, 89, 182))]
PULLED = (32, 66, (230, 0, 18))   # the case in the hand: Switch red


def s(v):
    return int(round(v * S))


def background(img):
    d = ImageDraw.Draw(img)
    for y in range(W):
        t = y / (W - 1)
        c = tuple(int(BG_TOP[i] * (1 - t) + BG_BOTTOM[i] * t) for i in range(3))
        d.line([(0, y), (W, y)], fill=c)


def case(layer, x, base, w, h, colour):
    """A game case standing on a shelf whose top is at y = base."""
    d = ImageDraw.Draw(layer)
    d.rounded_rectangle([s(x), s(base - h), s(x + w), s(base)], radius=s(4), fill=colour)
    # Spine label and a darker spine edge.
    d.rounded_rectangle([s(x + 6), s(base - h + 12), s(x + w - 6), s(base - h + 26)], radius=s(2), fill=LABEL)
    d.rectangle([s(x + w - 4), s(base - h + 3), s(x + w - 1), s(base - 3)], fill=tuple(int(c * 0.78) for c in colour))


def row(layer, items, x0, base):
    x = x0
    gap_x = None
    for it in items:
        if it is None:
            gap_x = x
            x += PULLED[0] + 4
            continue
        w, h, col = it
        case(layer, x, base, w, h, col)
        x += w + 4
    return gap_x


def shelf(layer, y):
    d = ImageDraw.Draw(layer)
    d.rectangle([s(20), s(y + 12), s(236), s(y + 18)], fill=SHELF_SHADOW)
    d.rounded_rectangle([s(16), s(y), s(240), s(y + 12)], radius=s(3), fill=SHELF)
    d.rectangle([s(16), s(y + 9), s(240), s(y + 12)], fill=SHELF_EDGE)


def main(out):
    img = Image.new("RGB", (W, W))
    background(img)
    layer = Image.new("RGBA", (W, W), (0, 0, 0, 0))

    # Shelf frame sides.
    d = ImageDraw.Draw(layer)
    for x in (16, 228):
        d.rounded_rectangle([s(x), s(40), s(x + 12), s(236)], radius=s(3), fill=SHELF_EDGE)

    top_base, bottom_base = 134, 226
    gap_x = row(layer, TOP_ROW, 34, top_base)
    shelf(layer, top_base)
    row(layer, BOTTOM_ROW, 34, bottom_base)
    shelf(layer, bottom_base)

    # The case being taken out: lifted up and out of its gap, tilted.
    w, h, col = PULLED
    piece = Image.new("RGBA", (s(w + 40), s(h + 40)), (0, 0, 0, 0))
    case(piece, 20, h + 20, w, h, col)
    piece = piece.rotate(-12, resample=Image.BICUBIC, expand=True)
    cx, cy = gap_x + w / 2 + 6, top_base - h / 2 - 44
    layer.alpha_composite(piece, (s(cx) - piece.width // 2, s(cy) - piece.height // 2))

    # Motion: speed lines in the empty slot and an up arrow beside the case.
    d = ImageDraw.Draw(layer)
    for i, dx in enumerate((6, 16, 26)):
        top = top_base - 34 + (i % 2) * 6
        d.line([s(gap_x + dx), s(top_base - 8), s(gap_x + dx + 2), s(top)], fill=(255, 255, 255, 150), width=s(3))
    ax, ay = gap_x - 22, 62
    d.line([s(ax), s(ay), s(ax), s(ay - 34)], fill=ARROW, width=s(6))
    d.polygon([(s(ax), s(ay - 46)), (s(ax - 12), s(ay - 30)), (s(ax + 12), s(ay - 30))], fill=ARROW)

    img.paste(layer, (0, 0), layer)
    img = img.resize((256, 256), Image.LANCZOS)
    img.save(out, "JPEG", quality=95)


if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else "icon.jpg")
