# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
"""Render styles that run on the CPU after the GPU passes: the NES look and high-resolution sprite sheets.

nes(frame, width=256, ...)  -> frame that follows the real NES picture rules closely enough to read as one:
  * 256 pixels across (the console's width), square pixels scaled up with no smoothing
  * only colours from the 2C02 PPU palette (54 usable colours)
  * one shared backdrop colour, at most 12 other colours on screen at once (4 sub-palettes x 3)
  * every 16x16 block uses the backdrop plus 3 colours (the attribute-table limit)
  * ordered (Bayer) dithering for gradients, optional scanlines
sprite_sheet(frames, ...)   -> one PNG sheet of transparent sprites (from the sprite style with alpha).
"""
import numpy as np
from PIL import Image

# 2C02 palette (common emulator approximation), index 0x00..0x3F
_NES_HEX = (
    '626262 001fb2 2404c8 5200b2 730076 800024 730b00 522800 244400 005700 005c00 005324 003c76 000000 000000 000000 '
    'ababab 0d57ff 4b30ff 8a13ff bc08d6 d21269 c72e00 9d5400 607b00 209800 00a300 009942 007db4 000000 000000 000000 '
    'ffffff 53aeff 9085ff d365ff ff57ff ff5dcf ff7757 fa9e00 bdc700 7ae700 43f611 26ef7e 2cd5f6 4e4e4e 000000 000000 '
    'ffffff b6e1ff ced1ff e9c3ff ffbcff ffbdf4 ffc6c3 ffd59a e9e681 cef481 b6fb9a a9fac3 a9f0f4 b8b8b8 000000 000000')
NES_PALETTE = np.array([[int(h[i:i + 2], 16) for i in (0, 2, 4)] for h in _NES_HEX.split()], np.float32)
# drop the duplicate blacks so "black" is one entry (0x0F is the usual backdrop black)
_USABLE = [i for i in range(64) if not (i in (0x0D, 0x0E, 0x1E, 0x1F, 0x2E, 0x2F, 0x3E, 0x3F) or (i in (0x1D, 0x2D, 0x3D) and False))]
_W = np.array([2., 4., 3.], np.float32)   # perceptual-ish RGB weights (keeps hue, not just brightness)

BAYER4 = (np.array([[0, 8, 2, 10], [12, 4, 14, 6], [3, 11, 1, 9], [15, 7, 13, 5]], np.float32) + .5) / 16 - .5


def _nearest(px, idx):
    pal = NES_PALETTE[idx]
    d = (((px[:, None, :] - pal[None, :, :]) ** 2) * _W).sum(-1)
    return np.asarray(idx)[d.argmin(1)]


def nes(frame, width=256, dither=.45, scanlines=.1, out_size=None, colours_on_screen=12, block=16, backdrop=None):
    """frame: HxWx3 uint8. Returns uint8 frame at out_size (default: input size)."""
    H, W = frame.shape[:2]
    out_size = out_size or (W, H)
    h = max(8, int(round(width * H / W)))
    small = np.asarray(Image.fromarray(frame).resize((width, h), Image.BOX), np.float32)
    # dithered match against the full palette
    th = np.tile(BAYER4, (h // 4 + 1, width // 4 + 1))[:h, :width, None] * dither * 48.
    flat = (small + th).reshape(-1, 3)
    idx_all = _nearest(flat, _USABLE).reshape(h, width)
    # backdrop = most common dark colour; then keep the most used colours on screen
    counts = np.bincount(idx_all.ravel(), minlength=64)
    if backdrop is None:
        darkness = NES_PALETTE @ np.array([.3, .59, .11])
        cand = np.argsort(-counts)[:6]
        backdrop = int(min(cand, key=lambda i: darkness[i] - counts[i] * 1e-6 if counts[i] else 1e9))
    counts[backdrop] = 0
    screen = [int(i) for i in np.argsort(-counts)[:colours_on_screen] if counts[i] > 0]
    out_idx = np.empty_like(idx_all)
    for by in range(0, h, block):
        for bx in range(0, width, block):
            tile = small[by:by + block, bx:bx + block]
            t_th = th[by:by + block, bx:bx + block]
            # this block's three colours: the screen colours its pixels want most
            want = _nearest((tile + t_th).reshape(-1, 3), screen + [backdrop])
            c = np.bincount(want, minlength=64); c[backdrop] = 0
            three = [int(i) for i in np.argsort(-c)[:3] if c[i] > 0] or [backdrop]
            sub = [backdrop] + three
            out_idx[by:by + block, bx:bx + block] = _nearest((tile + t_th).reshape(-1, 3), sub).reshape(tile.shape[:2])
    img = NES_PALETTE[out_idx].astype(np.uint8)
    big = np.asarray(Image.fromarray(img).resize(out_size, Image.NEAREST), np.float32)
    if scanlines > 0:
        rows = np.arange(out_size[1]) * h / out_size[1]
        line = 1. - scanlines * (np.sin((rows % 1.) * np.pi) < .5)
        big *= line[:, None, None]
    return np.clip(big, 0, 255).astype(np.uint8)


def nes_palette_count(frame_out):
    """How many distinct colours a frame really uses (for tests)."""
    return len(np.unique(frame_out.reshape(-1, 3), axis=0))


def sprite_sheet(frames, path, cols=8, pad=8, trim=True):
    """frames: list of HxWx4 uint8 (RGBA). Packs them on a transparent sheet and writes a PNG + a JSON frame map."""
    import json
    ims = [Image.fromarray(f, 'RGBA') for f in frames]
    if trim:
        boxes = [im.getbbox() or (0, 0, 1, 1) for im in ims]
        x0 = min(b[0] for b in boxes); y0 = min(b[1] for b in boxes)
        x1 = max(b[2] for b in boxes); y1 = max(b[3] for b in boxes)
        ims = [im.crop((x0, y0, x1, y1)) for im in ims]
    w, h = ims[0].size
    rows = (len(ims) + cols - 1) // cols
    sheet = Image.new('RGBA', (cols * (w + pad) + pad, rows * (h + pad) + pad), (0, 0, 0, 0))
    meta = []
    for i, im in enumerate(ims):
        x = pad + (i % cols) * (w + pad); y = pad + (i // cols) * (h + pad)
        sheet.paste(im, (x, y)); meta.append(dict(i=i, x=x, y=y, w=w, h=h))
    sheet.save(path)
    with open(path.rsplit('.', 1)[0] + '.json', 'w') as f:
        json.dump(dict(frame_w=w, frame_h=h, frames=meta), f)
    return sheet.size
