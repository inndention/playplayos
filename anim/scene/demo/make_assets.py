# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
"""Procedural, seamless test textures (numpy): stone diffuse + height, a fine detail texture, bricks."""
import os, sys, numpy as np
from PIL import Image
OUT = 'assets'

def tile_noise(n, cells, rng):
    g = rng.random((cells, cells))
    big = np.tile(g, (3, 3))
    im = Image.fromarray((big * 255).astype(np.uint8)).resize((n * 3, n * 3), Image.BICUBIC)
    return np.asarray(im, np.float32)[n:2 * n, n:2 * n] / 255.

def fbm(n, rng, base=4, octs=6, gain=.5):
    s = np.zeros((n, n)); a = 1.; tot = 0.
    for o in range(octs):
        s += a * tile_noise(n, base * 2 ** o, rng); tot += a; a *= gain
    return s / tot

def save(name, arr):
    Image.fromarray(np.clip(arr * 255, 0, 255).astype(np.uint8)).save(os.path.join(OUT, name))

def main(out=None):
    global OUT
    OUT = out or (sys.argv[1] if len(sys.argv) > 1 else 'assets')
    os.makedirs(OUT, exist_ok=True)
    rng = np.random.default_rng(7); n = 512
    h = fbm(n, rng, 4, 7)
    cracks = np.abs(fbm(n, rng, 6, 4) - .5); cracks = np.clip(1 - cracks * 14, 0, 1) ** 3
    height = np.clip((h - h.min()) / (h.max() - h.min()) - cracks * .35, 0, 1)
    save('stone_height.png', height)
    tint = fbm(n, rng, 3, 3)
    col = np.stack([.42 + .25 * height + .08 * tint, .39 + .22 * height + .05 * tint, .35 + .18 * height], -1)
    col *= (1 - cracks * .55)[..., None]
    moss = np.clip((fbm(n, rng, 5, 4) - .58) * 6, 0, 1)[..., None] * np.clip(1 - height, 0, 1)[..., None]
    col = col * (1 - moss) + np.array([.18, .26, .1]) * moss
    save('stone_diffuse.png', col)
    d = fbm(256, rng, 32, 3, .6)
    d = .5 + (d - d.mean()) * 2.2
    save('grain_detail.png', np.stack([d, d, d], -1))
    # bricks
    n2 = 512; y, x = np.mgrid[0:n2, 0:n2] / n2
    row = np.floor(y * 8); xo = x * 4 + (row % 2) * .5
    fx, fy = xo % 1, (y * 8) % 1
    mortar = ((fx < .04) | (fy < .08)).astype(float)
    bid = (np.floor(xo) * 7 + row * 13) % 5 / 5
    base = np.stack([.55 + .15 * bid, .25 + .05 * bid, .18 + .03 * bid], -1) * (.85 + .3 * fbm(n2, rng, 16, 3))[..., None]
    save('brick_diffuse.png', base * (1 - mortar[..., None]) + np.array([.7, .68, .62]) * mortar[..., None])
    save('brick_height.png', (1 - mortar) * (.8 + .2 * fbm(n2, rng, 32, 3)))
    print('assets in', OUT)

if __name__ == '__main__':
    main()
