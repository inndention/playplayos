#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
"""Make the pictures for the PlayPlay boot screen (the Plymouth theme).

The pictures are committed, so an image build needs no Python imaging. Run
this again after changing the look, with Pillow and the DejaVu fonts installed:

    python3 tools/make_boot_theme.py [FONT.ttf]

The splash is the Titanium sign-in picture (console/share/brand/login.png),
which already carries the logo; the drawn logo.png is the fallback when no
splash is installed. Colours are the Titanium ones: #FF7300 on #090B0E.
"""
import pathlib
import shutil
import sys

from PIL import Image, ImageDraw, ImageFont

ACCENT = (255, 115, 0, 255)
TEXT = (230, 232, 238, 255)
DIM = (140, 146, 160, 255)
TRACK = (46, 50, 58, 255)

ROOT = pathlib.Path(__file__).resolve().parent.parent
OUT = ROOT / "image/mkosi.extra/usr/share/plymouth/themes/playplay"
SPLASH = ROOT / "console/share/brand/login.png"
FONT = sys.argv[1] if len(sys.argv) > 1 else "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"
SMALL = FONT.replace("-Bold", "")

# Drawn at 4x and scaled down for clean edges.
S = 4


def logo() -> Image.Image:
    big = ImageFont.truetype(FONT, 64 * S)
    small = ImageFont.truetype(SMALL, 20 * S)
    word, sub = "PLAYPLAY", "BROADCAST OS"
    tri = 72 * S
    gap = 24 * S
    wb = big.getbbox(word)
    ww, wh = wb[2] - wb[0], wb[3] - wb[1]
    sb = small.getbbox(sub)
    sw = sb[2] - sb[0]
    w = tri + gap + max(ww, sw) + 8 * S
    h = max(tri, wh + 16 * S + (sb[3] - sb[1])) + 8 * S
    img = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    top = (h - tri) // 2
    d.polygon([(0, top), (tri, top + tri // 2), (0, top + tri)], fill=ACCENT)
    x = tri + gap
    d.text((x - wb[0], top - wb[1]), word, font=big, fill=TEXT)
    d.text((x - sb[0] + 2 * S, top + tri - (sb[3] - sb[1]) - sb[1]), sub, font=small, fill=DIM)
    return img.resize((w // S, h // S), Image.LANCZOS)


def solid(colour, size=(8, 8)) -> Image.Image:
    return Image.new("RGBA", size, colour)


def main() -> int:
    OUT.mkdir(parents=True, exist_ok=True)
    logo().save(OUT / "logo.png", optimize=True)
    solid(TRACK).save(OUT / "track.png", optimize=True)
    solid(ACCENT).save(OUT / "fill.png", optimize=True)
    shutil.copyfile(SPLASH, OUT / "splash.png")
    print(f"wrote {OUT}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
