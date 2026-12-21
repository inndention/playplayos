#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
"""Paint cut-out characters for the studio demo with numpy (no image files
needed): CRT-headed robot puppets, drawn as RGBA with soft edges.

  make_cast.py OUT_DIR
"""
import os, sys
import numpy as np

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import pp_anim  # noqa: E402


def rbox(X, Y, cx, cy, hw, hh, r):
    """Signed distance to a rounded box (pixels)."""
    qx = np.abs(X - cx) - hw + r
    qy = np.abs(Y - cy) - hh + r
    return np.hypot(np.maximum(qx, 0), np.maximum(qy, 0)) + np.minimum(np.maximum(qx, qy), 0) - r


def robot(w, h, body, screen, eye, antenna=True):
    Y, X = np.mgrid[0:h, 0:w].astype(np.float32)
    rgb = np.zeros((h, w, 3), np.float32)
    a = np.zeros((h, w), np.float32)

    def paint(d, col, soft=1.5):
        k = np.clip(0.5 - d / soft, 0, 1)
        rgb[:] = rgb * (1 - k[..., None]) + np.array(col, np.float32) * k[..., None]
        a[:] = np.maximum(a, k)

    cx = w / 2
    paint(rbox(X, Y, cx - w * .13, h * .88, w * .05, h * .12, 6), [c * .6 for c in body])   # legs
    paint(rbox(X, Y, cx + w * .13, h * .88, w * .05, h * .12, 6), [c * .6 for c in body])
    paint(rbox(X, Y, cx, h * .62, w * .28, h * .2, 18), body)                                 # torso
    paint(rbox(X, Y, cx, h * .62, w * .2, h * .02, 4), [c * .5 for c in body])               # panel seam
    paint(rbox(X, Y, cx - w * .36, h * .6, w * .05, h * .16, 10), [c * .8 for c in body])     # arms
    paint(rbox(X, Y, cx + w * .36, h * .6, w * .05, h * .16, 10), [c * .8 for c in body])
    paint(rbox(X, Y, cx, h * .41, w * .06, h * .03, 4), [.2, .2, .22])                        # neck
    paint(rbox(X, Y, cx, h * .26, w * .36, h * .15, 20), [.18, .18, .2])                      # CRT case
    paint(rbox(X, Y, cx, h * .26, w * .3, h * .115, 26), screen)                              # glass
    for ex in (-1, 1):                                                                        # eyes
        paint(np.hypot(X - cx - ex * w * .11, Y - h * .25) - w * .05, eye)
    if antenna:
        paint(rbox(X, Y, cx, h * .07, w * .008, h * .05, 2), [.3, .3, .32])
        paint(np.hypot(X - cx, Y - h * .025) - w * .025, eye)
    # scanlines on the glass
    glass = rbox(X, Y, cx, h * .26, w * .3, h * .115, 26) < 0
    rgb[glass] *= (0.85 + 0.15 * (np.sin(Y[glass] * 1.3) > 0))[..., None]
    img = np.concatenate([rgb * a[..., None], a[..., None]], -1)       # premultiplied for clean edges
    img[..., :3] = np.where(a[..., None] > 0, img[..., :3] / np.maximum(a[..., None], 1e-4), 0)
    return (np.clip(img, 0, 1) * 255).astype(np.uint8)


CAST = {
    "gary.png": ([.55, .58, .62], [.1, .25, .18], [.5, 1, .6]),
    "vixen.png": ([.72, .3, .38], [.25, .08, .2], [1, .55, .8]),
    "bolt.png": ([.95, .7, .2], [.08, .12, .3], [.5, .8, 1]),
}

if __name__ == "__main__":
    out = sys.argv[1] if len(sys.argv) > 1 else "cast"
    os.makedirs(out, exist_ok=True)
    for name, (body, screen, eye) in CAST.items():
        pp_anim.write_png(os.path.join(out, name), robot(360, 520, body, screen, eye))
        print(os.path.join(out, name))
