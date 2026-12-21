#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
"""Paint the cut-out layers for the layered parallax demo (a valley at dusk)
with numpy, so the demo needs no image files: sky, far ridge, mid hills,
a near hill with pines, and foreground grass.

  make_layers.py OUT_DIR [--size 1920x1080]
"""
import os, sys
import numpy as np

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import pp_anim  # noqa: E402


def noise1(x, seed, octaves=5):
    rng = np.random.default_rng(seed)
    out = np.zeros_like(x)
    amp, freq = 1.0, 1.0
    for _ in range(octaves):
        pts = rng.random(int(7 * freq) + 2)
        xi = x * freq * 7
        i = np.floor(xi).astype(int) % (len(pts) - 1)
        f = xi - np.floor(xi)
        f = f * f * (3 - 2 * f)
        out += amp * (pts[i] * (1 - f) + pts[i + 1] * f)
        amp *= 0.5
        freq *= 2
    return out / 1.9


def ridge(w, h, base, rough, seed, colour, top_colour=None, pines=0):
    x = np.linspace(0, 1, w)
    edge = base + rough * (noise1(x, seed) - 0.5)
    if pines:
        rng = np.random.default_rng(seed + 9)
        for px in rng.random(pines):
            ph = 0.06 + 0.08 * rng.random()
            width = 0.012 + 0.01 * rng.random()
            tri = np.clip(1 - np.abs(x - px) / width, 0, 1) * ph
            edge = np.maximum(edge, base + rough * (noise1(np.array([px]), seed)[0] - 0.5) + tri)
    y = np.linspace(1, 0, h)[:, None]           # 1 at the top row
    a = np.clip((edge[None, :] - y) * h / 2.0, 0, 1)
    img = np.zeros((h, w, 4))
    shade = np.clip((edge[None, :] - y) * 3, 0, 1)
    top = np.array(top_colour if top_colour else colour)
    img[..., :3] = top * (1 - shade[..., None]) + np.array(colour) * shade[..., None]
    img[..., 3] = a
    return img


def main(out, w, h):
    os.makedirs(out, exist_ok=True)
    y = np.linspace(1, 0, h)[:, None, None]
    sky = np.concatenate([np.clip(np.array([0.95, 0.55, 0.35]) * (1 - y) + np.array([0.18, 0.2, 0.42]) * y, 0, 1)
                          * np.ones((1, w, 1)), np.ones((h, w, 1))], axis=2)
    rng = np.random.default_rng(3)
    for _ in range(300):                          # a few early stars in the upper sky
        sx, sy = rng.integers(0, w), rng.integers(0, h // 3)
        sky[sy, sx, :3] = 1.0
    layers = {
        "sky": sky,
        "ridge": ridge(w, h, 0.42, 0.25, 1, [0.42, 0.33, 0.45], [0.55, 0.4, 0.45]),
        "hills": ridge(w, h, 0.3, 0.2, 2, [0.22, 0.2, 0.3], [0.32, 0.25, 0.32]),
        "pines": ridge(w, h, 0.2, 0.12, 3, [0.08, 0.1, 0.12], [0.12, 0.12, 0.15], pines=40),
        "grass": ridge(w, h, 0.08, 0.06, 4, [0.03, 0.04, 0.04], pines=120),
    }
    for name, img in layers.items():
        pp_anim.write_png(os.path.join(out, name + ".png"), (np.clip(img, 0, 1) * 255 + 0.5).astype(np.uint8))


if __name__ == "__main__":
    args = sys.argv[1:]
    size = pp_anim.opt(args, "--size", "1920x1080")
    w, h = (int(v) for v in size.split("x"))
    main(args[0], w, h)
