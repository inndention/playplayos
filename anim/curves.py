# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
"""Keyframed values with Blender-style easing.

A track is a list of keys: {"t": seconds, "v": value or list, "ease": ...}.
The ease on a key shapes the move that arrives at it:
  "ease" (default)  slow out of the last key, slow into this one (smootherstep)
  "linear"          constant speed
  "in", "out"       accelerate, or decelerate
  "hold"            stay on the last value, then jump at this key
  [x1, y1, x2, y2]  a cubic bezier, like a Blender F-curve or CSS cubic-bezier
  "spring"          overshoot and settle
"""
import math


def ease(kind, t):
    t = min(max(t, 0.0), 1.0)
    if kind in (None, "ease"):
        return t * t * t * (t * (t * 6 - 15) + 10)
    if kind == "linear":
        return t
    if kind == "in":
        return t ** 3
    if kind == "out":
        return 1 - (1 - t) ** 3
    if kind == "hold":
        return 0.0 if t < 1 else 1.0
    if kind == "spring":
        return 1 - math.exp(-6 * t) * math.cos(10 * t) if t < 1 else 1.0
    if isinstance(kind, (list, tuple)) and len(kind) == 4:
        x1, y1, x2, y2 = kind
        s = t
        for _ in range(8):  # solve x(s) = t
            x = 3 * (1 - s) ** 2 * s * x1 + 3 * (1 - s) * s * s * x2 + s ** 3 - t
            dx = 3 * (1 - s) ** 2 * x1 + 6 * (1 - s) * s * (x2 - x1) + 3 * s * s * (1 - x2)
            s = min(max(s - x / max(dx, 1e-6), 0.0), 1.0)
        return 3 * (1 - s) ** 2 * s * y1 + 3 * (1 - s) * s * s * y2 + s ** 3
    raise ValueError(f"unknown ease {kind!r}")


def lerp(a, b, k):
    if isinstance(a, (list, tuple)):
        return [x + (y - x) * k for x, y in zip(a, b)]
    return a + (b - a) * k


class Track:
    def __init__(self, keys, default=0.0):
        self.keys = sorted(keys, key=lambda k: k["t"]) if keys else [{"t": 0.0, "v": default}]

    def __call__(self, t):
        ks = self.keys
        if t <= ks[0]["t"]:
            return ks[0]["v"]
        for a, b in zip(ks, ks[1:]):
            if t <= b["t"]:
                span = max(b["t"] - a["t"], 1e-9)
                return lerp(a["v"], b["v"], ease(b.get("ease"), (t - a["t"]) / span))
        return ks[-1]["v"]


def tracks(keys, names, defaults):
    """Split keys that set several values ({"t", "shift", "zoom", ...}) into one Track per name."""
    out = {}
    for n in names:
        ks = [{"t": k["t"], "v": k[n], "ease": k.get("ease")} for k in keys if n in k]
        out[n] = Track(ks, defaults[n])
    return out
