#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
"""The scene renderer (anim/scene): render the demo world small with each
look and check the pictures, then the motion, ragdoll and fluid sims, the
mood LUTs, the NES palette rules, the spatial audio and the review notes.

The GPU part needs moderngl, numpy and an OpenGL 4.5 driver with tessellation
(run under xvfb-run on a box with no display); without them it is skipped and
passes, unless --require is given. Everything else needs numpy, Pillow and
ffmpeg; without numpy or Pillow the whole test is skipped the same way.

  test_scene.py [--require] SOURCE_DIR
"""
import json, math, os, shutil, subprocess, sys, tempfile, zipfile

sys.dont_write_bytecode = True

args = [a for a in sys.argv[1:] if a != "--require"]
require = "--require" in sys.argv
root = args[0] if args else os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
sys.path.insert(0, os.path.join(root, "anim"))
try:
    import numpy as np  # noqa: E402
    from scene import audio, fluid, looks, mood, motion, ragdoll, review  # noqa: E402
except ImportError as e:  # no numpy or Pillow here
    print(f"skip: {e}")
    sys.exit(1 if require else 0)

failures = []
tmp = tempfile.mkdtemp(prefix="pp-scene-")


def check(ok, what):
    print(("ok   " if ok else "FAIL ") + what)
    if not ok:
        failures.append(what)


# ---- motion: planted feet, bones keep their length, the ragdoll falls and stays whole
an = motion.Animator(motion.line_path((0, -2), (0, 4), 0, 4, ease=False))
plants = []
for i in range(60):
    j = an.update(i / 30, 1 / 30, {"walk": 1.})
    if i == 38:
        prev = j.copy()
    plants.append(j[13].copy())
check(j.shape == (20, 3) and np.isfinite(j).all(), "walk gives 20 finite joints")
lens = [np.linalg.norm(j[a] - j[b]) for a, b in motion.BONES]
check(min(lens) > .02, "no bone collapses while walking")
rd = ragdoll.Ragdoll(j, prev, 1 / 30)
rest = rd.rest.copy()
rd.impulse(j[2], (0, 1, -6))
for _ in range(90):
    x = rd.step(1 / 30)
stretch = max(abs(np.linalg.norm(x[a] - x[b]) - rest[k]) / rest[k] for k, (a, b) in enumerate(motion.BONES))
check(np.isfinite(x).all() and x[:, 1].min() > -.01, "ragdoll falls and stays above the ground")
check(stretch < .03, f"ragdoll bones stretch under 3% ({stretch * 100:.1f}%)")

# ---- fluids: smoke rises, liquid settles inside its box
sm = fluid.Smoke2D(64)
for _ in range(40):
    sm.emit(.5, .1, .06, 1., 1., (0, .3))
    sm.step(1 / 30)
cy = (sm.d * sm.gy).sum() / sm.d.sum() / 64
check(np.isfinite(sm.d).all() and cy > .25, f"smoke rises (centre at {cy:.2f} of the height)")
rng = np.random.default_rng(1)
liq = fluid.Particles(rng.normal(size=(32, 3)) * .08 + [0, 1., 0])
liq.set_box((-.3, 0, -.3), (.3, 2, .3))
for _ in range(60):
    liq.step(1 / 30)
check(np.isfinite(liq.x).all() and liq.x[:, 1].max() < .6, "liquid falls and settles")

# ---- moods: every mood differs from neutral and exports a LUT
for name in mood.MOODS:
    if name == "neutral":
        continue
    p = mood.grade(name)
    if all(p[k] == mood.NEUTRAL[k] for k in mood.NEUTRAL):
        failures.append(f"mood {name} is the same as neutral")
lut = mood.export_cube(mood.grade("awe"), os.path.join(tmp, "awe.cube"))
rows = [line for line in open(lut) if line[:1].isdigit() or line[:1] == "0" or line[:1] == "1"]
check(len(rows) == 33 ** 3, "a mood exports a 33-point .cube LUT")
blend = mood.grade({"joy": .5, "melancholy": .5})
check(blend != mood.grade("neutral"), "a blend of moods is not neutral")

# ---- NES: palette colours only, at most backdrop + 3 per 16x16 block
img = (np.random.default_rng(2).random((180, 320, 3)) * 255).astype(np.uint8)
img[:, :160] = [200, 40, 40]
nes = looks.nes(img, scanlines=0)
pal = {tuple(int(v) for v in c) for c in looks.NES_PALETTE}
used = {tuple(c) for c in np.unique(nes.reshape(-1, 3), axis=0)}
check(used <= pal, "NES look uses only the PPU palette")
check(len(used) <= 13, f"NES look keeps to 13 colours on screen ({len(used)})")

# ---- audio: width, a moving source, rooms, a phaser
sr = 48000
t = np.arange(sr * 2) / sr
x = np.stack([np.sin(2 * np.pi * 220 * t) * .3, np.sin(2 * np.pi * 330 * t) * .3], 1).astype(np.float32)
w = audio.widen(x, sr, width=1.6)
side = lambda y: float(((y[:, 0] - y[:, 1]) ** 2).mean() / (((y[:, 0] + y[:, 1]) ** 2).mean() + 1e-12))
check(side(w) > side(x), "widen adds side energy")
mono = np.repeat(x[:, :1], 2, 1)
left = audio.pan_track(mono, sr, [dict(t=0, pan=-1), dict(t=2, pan=-1)])
check((left[:, 0] ** 2).sum() > 2 * (left[:, 1] ** 2).sum(), "a source panned left is louder on the left")
check(audio.rt60_estimate(audio.make_ir(sr, "hall"), sr) > audio.rt60_estimate(audio.make_ir(sr, "capsule"), sr),
      "a hall rings longer than a capsule")
y = audio.process(x, sr, dict(reverb="cathedral", widen=1.3, phaser=True))
check(np.isfinite(y).all() and np.abs(y).max() <= 1., "the full chain stays finite and under full scale")

# ---- review notes: by shot, captions and into a Star Edit project
doc = dict(format="playplay-review/1", fps=24, duration=12.5, notes=[
    dict(id="a", t=5., t2=None, cat="timing", text="cut earlier", done=False),
    dict(id="b", t=9., t2=10.5, cat="look", text="too dark", done=False),
    dict(id="c", t=1., cat="other", text="old", done=True)])
nf = os.path.join(tmp, "n.review.json")
json.dump(doc, open(nf, "w"))
sl = dict(fps=24, frames=[dict(shot=dict(world="pad" if i < 100 else "cabin" if i < 200 else "orbit", var=0, seed=1))
                          for i in range(300)])
slf = os.path.join(tmp, "shots.json")
json.dump(sl, open(slf, "w"))
bs = review.by_shot(review.load(nf), review.shots_from_shotlist(slf))
check({k: v["shot"]["world"] for k, v in bs.items()} == {1: "cabin", 2: "orbit"}, "open notes land on their shots")
review.to_vtt(review.load(nf), os.path.join(tmp, "n.vtt"))
check(open(os.path.join(tmp, "n.vtt")).read().startswith("WEBVTT"), "notes become WebVTT captions")
proj = os.path.join(tmp, "t.starproj")
with zipfile.ZipFile(proj, "w") as z:
    z.writestr("project.json", json.dumps(dict(app="playplay-star-edit", version=1, tracks=[],
                                               markers=[dict(at=1000, label="keep")])))
review.to_starproj(review.load(nf), proj)
pj = json.loads(zipfile.ZipFile(proj).read("project.json"))
check([m["label"] for m in pj["markers"]] == ["keep", "[note timing] cut earlier", "[note look] too dark"],
      "notes become Star Edit markers, the project's own marker kept")
check(len(pj.get("reviewNotes", [])) == 3 and os.path.exists(proj + ".before-notes"), "full notes kept, backup made")

# ---- the GPU: every look on the demo world
try:
    from scene.render import Renderer
    r = Renderer(240, 136)
    r.mesh_ok = r.ctx.version_code >= 400
except Exception as e:  # no moderngl, no driver, no display
    print(f"skip GPU part: no OpenGL here ({type(e).__name__}: {e})")
    r = None
    if require:
        failures.append("no OpenGL, and --require was given")

if r is not None:
    J = motion.Animator(lambda t: (-.3, 1.2, .4))
    for i in range(10):
        jj = J.update(i / 30, 1 / 30, {"idle": 1.})
    shot = dict(world="demo", var=5, cam=dict(pos=(0, 1.55, 3.4), target=(0, 1.4, 0), fov=60), rigs=[jj], time=1.)
    looks_to_try = {
        "film": {}, "dof": dict(dof=dict(focus="auto", fstop=1.4, focal=85, bokeh="hex")),
        "mood dread": dict(grade="dread"), "auto grade": dict(grade=dict(auto=True, mood="calm")),
        "sprite": dict(style="sprite"), "nes": dict(style="nes"),
    }
    frames = {}
    for name, look in looks_to_try.items():
        try:
            a = r.frame(shot, look).astype(np.float32)
        except Exception as e:
            failures.append(f"look {name}: {type(e).__name__}: {e}")
            continue
        frames[name] = a
        check(8 < a.mean() < 245 and a.std() > 4, f"look {name}: a real picture (mean {a.mean():.0f}, contrast {a.std():.0f})")
    if "film" in frames:
        for name in ("mood dread", "sprite", "nes", "dof"):
            if name in frames:
                check(np.abs(frames[name] - frames["film"]).mean() > 2, f"look {name} differs from the plain frame")
    for var in range(5):
        try:
            a = r.frame(dict(world="demo", var=var, cam=dict(pos=(2.5, 1.6, 3.5), target=(0, 1., 0), fov=65),
                             rigs=[jj], time=1., k=[1, 1, 1, 1], fluid=sm.texture(), blobs=liq.blobs()), {})
            check(8 < a.mean() < 245, f"demo scene {var} renders")
        except Exception as e:
            failures.append(f"demo scene {var}: {type(e).__name__}: {e}")
    if r.mesh_ok:
        from scene import mesh as M
        m = dict(mesh=M.rock(1, .35), model=M.translate(0, 1., 0), tess=dict(max=16), wire=.5)
        a = r.frame(dict(world="demo", var=0, cam=dict(pos=(0, 1.2, 1.5), target=(0, 1., 0), fov=60), meshes=[m],
                         time=1.), {})
        check(8 < a.mean() < 245, "a tessellated mesh renders inside a raymarched world")
    # existing footage through the looks
    still = frames.get("film")
    if still is not None:
        back = r.frame_from_image(still.astype(np.uint8), dict(grade="neutral", finish=dict(uGrain=0, uVignette=0)))
        check(np.abs(back.astype(np.float32) - still).mean() < 4, "footage through a neutral grade comes back the same")

shutil.rmtree(tmp, ignore_errors=True)
if failures:
    print("\n".join(["", "FAILED:"] + failures))
sys.exit(1 if failures else 0)
