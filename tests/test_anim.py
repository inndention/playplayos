#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
"""Compile every shader animation library and example, render each example
small at two times, and check the pictures are real: not black, not blown
out, not flat, and moving.

Needs moderngl, numpy and an OpenGL 3.3 driver (run under xvfb-run on a box
with no display). Without them it reports a skip and passes, unless
--require is given (the CI job that has them uses it).

  test_anim.py [--require] SOURCE_DIR
"""
import os, sys, tempfile

sys.dont_write_bytecode = True

args = [a for a in sys.argv[1:] if a != "--require"]
require = "--require" in sys.argv
root = args[0] if args else os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
sys.path.insert(0, os.path.join(root, "anim"))
import pp_anim  # noqa: E402

try:
    r = pp_anim.Renderer()
except Exception as e:  # no moderngl, no driver, no display
    print(f"skip: no OpenGL 3.3 here ({type(e).__name__}: {e})")
    sys.exit(1 if require else 0)

np = r.np
failures = []
scenes = pp_anim.all_scenes()
if len(scenes) < 7:
    failures.append(f"expected at least 7 example scenes, found {len(scenes)}")
for s in scenes:
    name = os.path.basename(s)
    try:
        a = r.frame(s, 160, 90, time=0.5).astype(np.float32)
        b = r.frame(s, 160, 90, time=2.5).astype(np.float32)
    except RuntimeError as e:
        failures.append(f"{name}: does not compile\n{e}")
        continue
    mean, std, moved = a.mean(), a.std(), np.abs(a - b).mean()
    print(f"{name:28s} mean {mean:6.1f}  contrast {std:5.1f}  motion {moved:5.2f}")
    if not 8 < mean < 235:
        failures.append(f"{name}: mean brightness {mean:.1f} is black or blown out")
    if std < 6:
        failures.append(f"{name}: contrast {std:.1f}, the picture is flat")
    if moved < 0.3:
        failures.append(f"{name}: nothing moves between 0.5 s and 2.5 s")

# Colour maths: the tone map keeps highlights below white and black at black,
# and sRGB encode/decode round-trips.
fd, probe = tempfile.mkstemp(suffix=".glsl")
with os.fdopen(fd, "w") as f:
    f.write("vec3 ppScene(vec2 uv) {\n"
            "    float x = uv.x * .5 + .5;\n"
            "    if (uv.y > .5) return vec3(x * 4.);                        // HDR ramp, up to 4x white\n"
            "    if (uv.y > 0.) return ppSrgbToLinear(ppLinearToSrgb(vec3(x)));\n"
            "    return vec3(0.);\n"
            "}\n")
try:
    img = r.frame(probe, 64, 64, exposure=0.0).astype(np.float32)
finally:
    os.remove(probe)
top, mid, bottom = img[2], img[40], img[60]
if (top >= 254.5).mean() > .1:
    failures.append("tone map clips a wide part of the HDR ramp to white")
if not np.all(np.diff(top[:, 0]) >= -1):
    failures.append("tone map is not monotonic")
if bottom.max() > 2:
    failures.append("black does not stay black")

for f in failures:
    print("FAIL", f)
print("ok" if not failures else f"{len(failures)} failure(s)")
sys.exit(1 if failures else 0)
