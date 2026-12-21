#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
"""The parallax engine: still images animated by a moving camera.

  parallax.py render SPEC.json out.mp4 [--size 1280x720] [--fps 24]
  parallax.py still  SPEC.json out.png [--time T] [--size ...]

SPEC.json, depth mode (one picture, depth map optional):
  {"image": "street.png", "depth": "street-depth.png",
   "strength": 0.06, "seconds": 6,
   "camera": [{"t": 0, "shift": [-0.4, 0], "dolly": 0, "zoom": 1.05, "focus": 0.4},
              {"t": 6, "shift": [0.4, 0.1], "dolly": 0.06, "zoom": 1.12, "ease": "ease"}],
   "fx": [{"kind": "embers", "rect": [0.1, 0.0, 0.3, 0.5]}],
   "film": {"fstop": 2.8, "focus_m": 6}}

Layers mode (cut-outs with alpha, the multiplane camera):
  {"layers": [{"image": "sky.png", "distance": 400}, {"image": "hills.png", "distance": 80},
              {"image": "tree.png", "distance": 12, "offset": [2, -1], "scale": 0.6, "sprite": true}],
   "fov": 40, "overscan": 0.12,
   "camera": [{"t": 0, "pos": [0, 0, 0]}, {"t": 8, "pos": [3, 0.5, 6]}]}

A layer narrower than the frame is stretched to cover it, unless it is a
"sprite" (a character or prop cut-out), which keeps its own size.

Instead of "image" (and "depth"), depth mode can take "scene" (an example
name or .glsl path), with "scene_time" and "scene_param": the scene is
rendered once to a still and its depth map, then animated like a photo.
"image" may also be a numpy RGBA array (rows bottom-up) when called from code.

Camera keys take "ease" (see curves.py). fx kinds: fire, sparks, embers,
smoke, rain, snow, lightning, glow. Rects are x, y, width, height in 0..1
from the bottom left. Image paths are relative to the spec file.
"""
import json, os, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import pp_anim, curves  # noqa: E402

FX_KINDS = {"fire": 0, "sparks": 1, "embers": 2, "smoke": 3, "rain": 4, "snow": 5, "lightning": 6, "glow": 9}
DEPTH_KEYS = {"shift": [0.0, 0.0], "dolly": 0.0, "zoom": 1.0, "roll": 0.0, "focus": 0.5}
LAYER_KEYS = {"pos": [0.0, 0.0, 0.0], "roll": 0.0}
FILM = {"tonemap": "none", "bloom": 0.2, "bloom_threshold": 1.0, "vignette": 0.15, "grain": 0.02}


def lib_source(*files):
    parts = ["#version 330\n"]
    for f in ("pp_core", "pp_fx") + files:
        parts.append(open(os.path.join(pp_anim.GLSL, f + ".glsl")).read())
    return "".join(parts)


class Parallax:
    def __init__(self, r, spec, base_dir="."):
        self.r, self.spec, self.np = r, spec, r.np
        self.layered = "layers" in spec
        path = lambda p: p if os.path.isabs(p) else os.path.join(base_dir, p)  # noqa: E731
        if self.layered:
            self.layers = []
            for L in spec["layers"]:
                img = pp_anim.load_image(path(L["image"]))
                self.layers.append((L, self.texture(img)))
            self.cam = curves.tracks(spec.get("camera", []), LAYER_KEYS, LAYER_KEYS)
        else:
            dep = None
            if "scene" in spec:
                sw, sh = spec.get("scene_size", [1600, 900])
                img, dep = pp_anim.still_and_depth(r, pp_anim.scene_path(spec["scene"]), sw, sh,
                                                   spec.get("scene_time", 0.0), tuple(spec.get("scene_param", [.5] * 4)))
            elif isinstance(spec["image"], str):
                img = pp_anim.load_image(path(spec["image"]))
                if spec.get("depth"):
                    dep = pp_anim.load_image(path(spec["depth"]))
            else:
                img = spec["image"]
            self.size = (img.shape[1], img.shape[0])
            self.image = self.texture(img, mips=True)
            self.depth = self.texture(dep) if dep is not None else None
            self.cam = curves.tracks(spec.get("camera", []), DEPTH_KEYS, DEPTH_KEYS)
        self.film = dict(FILM)
        self.film.update(spec.get("film", {}))

    def texture(self, img, mips=False):
        h, w = img.shape[:2]
        t = self.r.ctx.texture((w, h), 4, img.tobytes())
        t.repeat_x = t.repeat_y = False
        if mips:
            t.build_mipmaps()
            t.filter = (self.r.mgl.LINEAR_MIPMAP_LINEAR, self.r.mgl.LINEAR)
        return t

    def hdr(self, t, w, h):
        """Linear colour and depth (metres) for time t, as float32 h x w x 4 (rows bottom-up)."""
        r = self.r
        (ctex, dtex), fbo = r.target("parallax", w, h, "f4", attachments=2)
        fbo.use()
        fbo.clear(0, 0, 0, 0)
        if self.layered:
            prog, vao = r.compile("pp-layer", lib_source("pp_parallax_layer"))
            r.ctx.enable(r.mgl.BLEND)
            r.ctx.blend_func = r.mgl.ONE, r.mgl.ONE_MINUS_SRC_ALPHA
            pos = self.cam["pos"](t)
            for L, tex in sorted(self.layers, key=lambda x: -x[0]["distance"]):
                tex.use(0)
                r.set(prog, {"uLayer": 0, "uRes": (w, h), "uImgSize": tex.size, "uCam": pos,
                             "uRoll": self.cam["roll"](t), "uDist": float(L["distance"]),
                             "uTanHalf": __import__("math").tan(__import__("math").radians(self.spec.get("fov", 40)) / 2),
                             "uOffset": L.get("offset", [0, 0]), "uScale": L.get("scale", 1.0),
                             "uOverscan": self.spec.get("overscan", 0.12), "uSprite": 1 if L.get("sprite") else 0})
                vao.render()
            r.ctx.disable(r.mgl.BLEND)
        else:
            prog, vao = r.compile("pp-parallax", lib_source("pp_parallax"))
            self.image.use(0)
            if self.depth:
                self.depth.use(1)
            c = {k: tr(t) for k, tr in self.cam.items()}
            r.set(prog, {"uImage": 0, "uDepthMap": 1, "uHasDepth": 1 if self.depth else 0, "uRes": (w, h),
                         "uImgSize": self.size, "uTime": t, "uShift": c["shift"], "uDolly": c["dolly"],
                         "uZoom": c["zoom"], "uRoll": c["roll"], "uFocus": c["focus"],
                         "uStrength": self.spec.get("strength", 0.06),
                         "uNearM": self.spec.get("near_m", 3.0), "uFarM": self.spec.get("far_m", 200.0)})
            vao.render()
        self.draw_fx(t, w, h)
        col = self.np.frombuffer(ctex.read(), self.np.float32).reshape(h, w, 4).copy()
        dep = self.np.frombuffer(dtex.read(), self.np.float32).reshape(h, w, 4)
        cov = self.np.maximum(dep[..., 3], 1e-4)
        col[..., 3] = self.np.where(dep[..., 3] > 1e-3, dep[..., 0] / cov, 1e5)
        return col

    def draw_fx(self, t, w, h):
        fx = self.spec.get("fx", [])
        if not fx:
            return
        r = self.r
        prog, vao = r.compile("pp-fx-overlay", lib_source("pp_fx_overlay"))
        r.ctx.enable(r.mgl.BLEND)
        r.ctx.blend_func = r.mgl.ONE, r.mgl.ONE_MINUS_SRC_ALPHA
        for i, e in enumerate(fx):
            r.set(prog, {"uRes": (w, h), "uTime": t, "uKind": FX_KINDS[e["kind"]], "uRect": e["rect"],
                         "uTint": e.get("tint", [1, 1, 1]), "uSeed": e.get("seed", i * 1.7),
                         "uDepthM": e.get("depth_m", 10.0)})
            vao.render()
        r.ctx.disable(r.mgl.BLEND)

    def frame(self, t, w, h):
        return self.r.film_hdr(self.hdr(t, w, h), w, h, t, {**pp_anim.FILM_DEFAULTS, **self.film})


def main(argv):
    if len(argv) < 3:
        sys.exit(__doc__)
    cmd, spec_path, out = argv[0], argv[1], argv[2]
    args = argv[3:]
    w, h = (int(x) for x in pp_anim.opt(args, "--size", "1280x720").split("x"))
    fps = int(pp_anim.opt(args, "--fps", "24"))
    spec = json.load(open(spec_path))
    r = pp_anim.Renderer()
    px = Parallax(r, spec, os.path.dirname(os.path.abspath(spec_path)))
    if cmd == "still":
        pp_anim.write_png(out, px.frame(float(pp_anim.opt(args, "--time", "0")), w, h))
    elif cmd == "render":
        v = pp_anim.Video(out, w, h, fps)
        for i in range(int(spec.get("seconds", 6) * fps)):
            v.add(px.frame(i / fps, w, h))
        sys.exit(v.close())
    else:
        sys.exit(__doc__)


if __name__ == "__main__":
    main(sys.argv[1:])
