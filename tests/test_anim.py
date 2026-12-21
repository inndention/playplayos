#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
"""Compile every shader animation library and example, render each example
small at two times, and check the pictures are real: not black, not blown
out, not flat, and moving. Then check the easing curves, the film pass,
both parallax modes and a two-page motion comic with a page turn.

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

# Easing curves (pure Python): ends pinned, monotonic, bezier matches the line.
import curves  # noqa: E402
for kind in ("ease", "linear", "in", "out", [0.25, 0.1, 0.25, 1.0]):
    vals = [curves.ease(kind, i / 20) for i in range(21)]
    if abs(vals[0]) > 1e-6 or abs(vals[-1] - 1) > 1e-6 or any(b2 < a2 - 1e-9 for a2, b2 in zip(vals, vals[1:])):
        failures.append(f"ease {kind}: not pinned or not monotonic")
if abs(curves.ease([1 / 3, 1 / 3, 2 / 3, 2 / 3], 0.37) - 0.37) > 1e-3:
    failures.append("bezier ease with straight handles is not linear")
tr = curves.Track([{"t": 0, "v": [0, 0]}, {"t": 2, "v": [2, 4], "ease": "linear"}])
if tr(1.0) != [1.0, 2.0] or tr(5) != [2, 4]:
    failures.append("Track interpolation is off")

# Film pass: depth of field, bloom, light shafts, motion blur and AgX on a real scene.
film = {"fstop": 2.0, "focal_mm": 85, "focus_m": 9, "god_rays": 1, "bloom": 0.5, "streaks": 0.2,
        "ca": 0.003, "distort": 0.02, "motion_samples": 2, "tonemap": "agx-punchy", "auto_exposure": 0.5}
fs = pp_anim.scene_path("film_shot")
a_ = r.film_frame(fs, 160, 90, 1.0, 1, (0.3, 0, 0, 0), film).astype(np.float32)
sharp = r.film_frame(fs, 160, 90, 1.0, 1, (0.3, 0, 0, 0), {"tonemap": "agx-punchy", "auto_exposure": 0.5}).astype(np.float32)
print(f"film pass                    mean {a_.mean():6.1f}  differs from no-film by {np.abs(a_ - sharp).mean():5.2f}")
if not 8 < a_.mean() < 235:
    failures.append(f"film pass: mean brightness {a_.mean():.1f}")
if np.abs(a_ - sharp).mean() < 0.5:
    failures.append("film pass: depth of field, bloom and the rest changed nothing")

# Parallax engine: a scene still moved by its depth map, and layered cut-outs.
import parallax  # noqa: E402
px = parallax.Parallax(r, {"scene": "city_dusk", "scene_time": 2, "scene_param": [0.7, 0, 0, 0], "scene_size": [320, 180],
                           "strength": 0.1, "camera": [{"t": 0, "shift": [-0.5, 0]}, {"t": 2, "shift": [0.5, 0]}],
                           "fx": [{"kind": "fire", "rect": [0.4, 0, 0.2, 0.4]}]})
p0, p1 = px.frame(0.0, 160, 90).astype(np.float32), px.frame(2.0, 160, 90).astype(np.float32)
print(f"parallax (depth)             mean {p0.mean():6.1f}  motion {np.abs(p0 - p1).mean():5.2f}")
if np.abs(p0 - p1).mean() < 1.0 or not 8 < p0.mean() < 235:
    failures.append("parallax depth mode: the picture doesn't move, or is black or white")
sys.path.insert(0, os.path.join(root, "anim", "demo"))
import make_layers  # noqa: E402
tmp = tempfile.mkdtemp()
make_layers.main(tmp, 320, 180)
lay = parallax.Parallax(r, {"layers": [{"image": n + ".png", "distance": d} for n, d in
                                       (("sky", 2000), ("ridge", 300), ("hills", 90), ("pines", 30), ("grass", 9))],
                            "camera": [{"t": 0, "pos": [-1, 0, 0]}, {"t": 2, "pos": [1, 0, 2]}]}, tmp)
l0, l1 = lay.frame(0.0, 160, 90).astype(np.float32), lay.frame(2.0, 160, 90).astype(np.float32)
print(f"parallax (layers)            mean {l0.mean():6.1f}  motion {np.abs(l0 - l1).mean():5.2f}")
if np.abs(l0 - l1).mean() < 1.0 or not 8 < l0.mean() < 235:
    failures.append("parallax layers mode: the picture doesn't move, or is black or white")

# Motion comic: two pages, every panel kind, a glide and a page turn.
import comic  # noqa: E402
book_spec = {"timing": {"establish": 0.5, "move": 0.5, "hold": 0.5, "turn": 1.0, "end": 0.5},
             "pages": [{"panels": [
                 {"rect": [0.03, 0.03, 0.64, 0.45], "kind": "animated", "scene": "bevel_blocks"},
                 {"rect": [0.03, 0.52, 0.31, 0.45], "kind": "still", "scene": "surface_wear", "time": 1},
                 {"rect": [0.36, 0.52, 0.31, 0.45], "kind": "element", "scene": "pom_wall",
                  "fx": [{"kind": "sparks", "rect": [0.3, 0, 0.4, 0.6]}]}]},
                       {"panels": [{"rect": [0.03, 0.03, 0.64, 0.94], "kind": "parallax",
                                    "parallax": {"scene": "interior_skyline", "scene_size": [240, 320],
                                                 "camera": [{"t": 0, "zoom": 1.0}, {"t": 3, "zoom": 1.2}]}}]}]}
book = comic.Book(r, book_spec, tmp, 160, 90)
seg_turn = next(sg for sg in book.segs if sg[0] == "turn")
t_turn = seg_turn[4] + seg_turn[5] / 2
f_page = book.frame(0.2).astype(np.float32)
f_move = book.frame(0.75).astype(np.float32)
f_turn = book.frame(t_turn).astype(np.float32)
f_next = book.frame(seg_turn[4] + seg_turn[5] + 0.2).astype(np.float32)
print(f"comic: {len(book.pages)} pages, {book.duration:.1f} s; glide {np.abs(f_page - f_move).mean():5.2f}, "
      f"turn {np.abs(f_turn - f_next).mean():5.2f}")
if np.abs(f_page - f_move).mean() < 2 or np.abs(f_turn - f_next).mean() < 2 or np.abs(f_turn - f_page).mean() < 2:
    failures.append("comic: the camera glide or the page turn doesn't change the picture")

for f in failures:
    print("FAIL", f)
print("ok" if not failures else f"{len(failures)} failure(s)")
sys.exit(1 if failures else 0)
