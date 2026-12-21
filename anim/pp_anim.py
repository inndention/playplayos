#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
"""Render PlayPlay animation shaders (anim/glsl + a scene) on the GPU.

  pp_anim.py check                          compile every library and example
  pp_anim.py still SCENE out.png [--time T] [--size 1920x1080] [--aa 2] [--param a,b,c,d] [--exposure E] [--film FILM.json]
  pp_anim.py depth SCENE out.png out-depth.png [--time T] [--size ...]   (a still and its depth map, for parallax)
  pp_anim.py video SCENE out.mp4 --seconds S [--fps 30] [--size ...] [--film FILM.json]   (needs ffmpeg)

--film runs the frame through pp_film (depth of field, bloom, light shafts,
motion blur, AgX, grading); FILM.json holds any of the keys in FILM_DEFAULTS.

SCENE is a path to a .glsl scene file or the name of one in anim/examples.
Needs the Python modules moderngl and numpy, and an OpenGL 3.3 driver
(Mesa's llvmpipe works without a GPU; on a headless box run under xvfb-run).
"""
import os, struct, subprocess, sys, zlib

HERE = os.path.dirname(os.path.abspath(__file__))
GLSL = os.path.join(HERE, "glsl")
EXAMPLES = os.path.join(HERE, "examples")
# Library order: each one only uses the ones before it.
LIBS = ["pp_core", "pp_surface", "pp_bevel", "pp_triplanar", "pp_pom", "pp_interior", "pp_cards", "pp_sky", "pp_fx"]
VS = "#version 330\nin vec2 p;\nvoid main() { gl_Position = vec4(p, 0., 1.); }\n"


def scene_path(name):
    if os.path.exists(name):
        return name
    p = os.path.join(EXAMPLES, name if name.endswith(".glsl") else name + ".glsl")
    if not os.path.exists(p):
        sys.exit(f"no scene {name}")
    return p


def source(scene_file):
    parts = ["#version 330\n"]
    for i, lib in enumerate(LIBS + ["pp_main"]):
        parts.append(f"#line 1 {i + 1}\n")
        parts.append(open(os.path.join(GLSL, lib + ".glsl")).read())
    parts.append(f"#line 1 {len(LIBS) + 2}\n")
    parts.append(open(scene_file).read())
    return "".join(parts)


def file_names():
    return {str(i + 1): n + ".glsl" for i, n in enumerate(LIBS + ["pp_main"])}


FILM_DEFAULTS = dict(
    exposure=0.0, auto_exposure=0.0,           # stops; eye adaptation 0..1
    bloom=0.35, bloom_threshold=1.2, streaks=0.0,
    focal_mm=35.0, fstop=0.0, focus_m=10.0,    # fstop 0 = everything sharp
    god_rays=0.0, distort=0.0, ca=0.0, vignette=0.25, grain=0.03,
    tonemap="agx",                             # "aces", "agx", "agx-punchy", or "none" for photos
    lift=(0.0, 0.0, 0.0), gamma=(1.0, 1.0, 1.0), gain=(1.0, 1.0, 1.0), saturation=1.0, contrast=1.0,
    shutter=0.5, motion_samples=1, fps=24.0,   # motion blur: sub-frames across the shutter
    crop=(0.5, 0.5, 1.0),                      # 2D camera on the frame: centre x, y (uv) and zoom
)
TONEMAPS = {"aces": 0, "agx": 1, "agx-punchy": 2, "none": 3}


def film_source(define):
    return "#version 330\n#define " + define + "\n" + open(os.path.join(GLSL, "pp_film.glsl")).read()


class Renderer:
    def __init__(self):
        import moderngl, numpy as np
        self.np = np
        self.mgl = moderngl
        self.ctx = moderngl.create_standalone_context(require=330)
        self.vbo = self.ctx.buffer(np.array([-1, -1, 3, -1, -1, 3], "f4").tobytes())
        self.progs = {}
        self.targets = {}

    def compile(self, key, fragment, names=None):
        """Compile a full-screen fragment program once; key names it in the cache."""
        if key not in self.progs:
            try:
                prog = self.ctx.program(vertex_shader=VS, fragment_shader=fragment)
            except Exception as e:  # moderngl raises a plain Error with the driver log
                msg = str(e)
                for k, v in (names or {}).items():
                    msg = msg.replace(f"{k}:", f"{v}:")
                raise RuntimeError(msg) from None
            self.progs[key] = (prog, self.ctx.simple_vertex_array(prog, self.vbo, "p"))
        return self.progs[key]

    def program(self, scene_file):
        names = file_names()
        names[str(len(LIBS) + 2)] = os.path.basename(scene_file)
        return self.compile(scene_file, source(scene_file), names)

    @staticmethod
    def set(prog, values):
        for k, v in values.items():
            if k in prog:
                prog[k].value = tuple(v) if isinstance(v, (list, tuple)) else v

    def target(self, name, w, h, dtype="f1", mips=False, attachments=1):
        """A reusable render target: textures plus a framebuffer."""
        key = (name, w, h, dtype, attachments)
        if key not in self.targets:
            texs = [self.ctx.texture((w, h), 4, dtype=dtype) for _ in range(attachments)]
            for t in texs:
                t.repeat_x = t.repeat_y = False
                t.filter = (self.mgl.LINEAR_MIPMAP_LINEAR, self.mgl.LINEAR) if mips else (self.mgl.LINEAR, self.mgl.LINEAR)
            self.targets[key] = (texs, self.ctx.framebuffer(texs))
        return self.targets[key]

    def read_rgb(self, fbo, w, h):
        img = self.np.frombuffer(fbo.read(components=3), self.np.uint8).reshape(h, w, 3)
        return img[::-1]  # OpenGL rows run bottom-up

    def frame(self, scene_file, w, h, time=0.0, aa=1, param=(0.5, 0.5, 0.5, 0.5), exposure=0.0, grain=0.03, vignette=0.25):
        """One finished frame, tone mapped in the scene pass (no film pass)."""
        prog, vao = self.program(scene_file)
        _, fbo = self.target("frame", w, h, attachments=2)
        fbo.use()
        self.set(prog, {"uRes": (w, h), "uTime": time, "uExposure": exposure, "uParam": param, "uAA": aa,
                        "uGrain": grain, "uVignette": vignette, "uFilm": 0})
        vao.render()
        return self.read_rgb(fbo, w, h)

    def scene_hdr(self, scene_file, w, h, time, aa, param):
        """Linear HDR colour and depth (float32), plus the sun's screen position."""
        prog, vao = self.program(scene_file)
        (tex, aux), fbo = self.target("hdr", w, h, "f4", attachments=2)
        fbo.use()
        self.set(prog, {"uRes": (w, h), "uTime": time, "uExposure": 0.0, "uParam": param, "uAA": aa,
                        "uGrain": 0.0, "uVignette": 0.0, "uFilm": 1})
        vao.render()
        hdr = self.np.frombuffer(tex.read(), self.np.float32).reshape(h, w, 4)
        sun = self.np.frombuffer(fbo.read(viewport=(0, 0, 1, 1), components=4, attachment=1, dtype="f4"), self.np.float32)[:3]
        return hdr, sun

    def film_frame(self, scene_file, w, h, time=0.0, aa=1, param=(0.5, 0.5, 0.5, 0.5), film=None):
        """A frame through the camera and film pass (pp_film)."""
        f = dict(FILM_DEFAULTS)
        f.update(film or {})
        n = max(1, int(f["motion_samples"]))
        span = f["shutter"] / f["fps"]
        acc, sun = None, None
        for i in range(n):          # motion blur: average sub-frames across the open shutter
            t = time + (span * ((i + 0.5) / n - 0.5) if n > 1 else 0.0)
            hdr, s = self.scene_hdr(scene_file, w, h, t, aa, param)
            if i == n // 2 or sun is None:
                sun, depth = s, hdr[..., 3].copy()
            acc = hdr.copy() if acc is None else acc + hdr
        acc /= n
        acc = self.np.nan_to_num(acc, nan=0.0, posinf=1e5, neginf=0.0)
        acc[..., 3] = depth          # keep the middle sub-frame's depth
        return self.film_hdr(acc, w, h, time, f, sun)

    def film_hdr(self, hdr, w, h, time, f, sun=(0, 0, 0)):
        """Run pp_film on an HDR image (rgb linear, a = depth in metres)."""
        (stex,), sfbo = self.target("film-in", w, h, "f4", mips=True)
        stex.write(self.np.ascontiguousarray(hdr, dtype=self.np.float32).tobytes())
        stex.build_mipmaps()
        bprog, bvao = self.compile("film-bright", film_source("PP_PASS_BRIGHT"))
        (btex,), bfbo = self.target("film-bright", w, h, "f2", mips=True)
        bfbo.use()
        stex.use(0)
        self.set(bprog, {"uScene": 0, "uRes": (w, h), "uBloomThreshold": f["bloom_threshold"]})
        bvao.render()
        btex.build_mipmaps()
        cprog, cvao = self.compile("film-comp", film_source("PP_PASS_COMPOSITE"))
        _, ofbo = self.target("film-out", w, h)
        ofbo.use()
        stex.use(0)
        btex.use(1)
        self.set(cprog, {
            "uScene": 0, "uBright": 1, "uRes": (w, h), "uTime": time,
            "uExposure": f["exposure"], "uAutoExposure": f["auto_exposure"], "uBloom": f["bloom"],
            "uBloomThreshold": f["bloom_threshold"], "uStreaks": f["streaks"], "uFocalMm": f["focal_mm"],
            "uFStop": f["fstop"], "uFocusM": f["focus_m"], "uSun": tuple(float(x) for x in sun),
            "uGodRays": f["god_rays"], "uDistort": f["distort"], "uCA": f["ca"], "uVignette": f["vignette"],
            "uGrain": f["grain"], "uTonemap": TONEMAPS[f["tonemap"]], "uLift": f["lift"], "uGamma": f["gamma"],
            "uGain": f["gain"], "uSaturation": f["saturation"], "uContrast": f["contrast"], "uCrop": f["crop"]})
        cvao.render()
        return self.read_rgb(ofbo, w, h)


def still_and_depth(r, scene, w, h, t=0.0, param=(0.5, 0.5, 0.5, 0.5), aa=2):
    """A finished still of a scene and its depth map (white near, black far),
    both as RGBA uint8 with rows bottom-up, ready to use as textures."""
    import numpy as np
    img = r.frame(scene, w, h, t, aa, param)[::-1]
    hdr, _ = r.scene_hdr(scene, w, h, t, aa, param)
    d = hdr[..., 3]
    far_mask = d >= 1e4
    near = float(np.percentile(d, 1))
    far = float(np.percentile(d[~far_mask], 99)) if (~far_mask).any() else 100.0
    v = 1 - (np.log(np.clip(d, near, far)) - np.log(near)) / max(np.log(far) - np.log(near), 1e-6)
    v[far_mask] = 0
    dep = (v * 255 + .5).astype(np.uint8)
    rgba = np.concatenate([img, np.full(img.shape[:2] + (1,), 255, np.uint8)], axis=2)
    return np.ascontiguousarray(rgba), np.ascontiguousarray(np.repeat(dep[..., None], 4, axis=2))


def load_image(path):
    """Any image ffmpeg can read, as RGBA uint8 rows bottom-up (ready for a texture)."""
    import numpy as np
    probe = subprocess.run(["ffprobe", "-v", "error", "-select_streams", "v:0", "-show_entries",
                            "stream=width,height", "-of", "csv=p=0", path], capture_output=True, text=True, check=True)
    w, h = (int(x) for x in probe.stdout.strip().split(",")[:2])
    raw = subprocess.run(["ffmpeg", "-v", "error", "-i", path, "-frames:v", "1", "-f", "rawvideo", "-pix_fmt", "rgba", "-"],
                         capture_output=True, check=True).stdout
    return np.frombuffer(raw, np.uint8).reshape(h, w, 4)[::-1].copy()


class Video:
    """Frames in, an H.264 file out (ffmpeg)."""
    def __init__(self, path, w, h, fps):
        self.p = subprocess.Popen(["ffmpeg", "-y", "-loglevel", "error", "-f", "rawvideo", "-pix_fmt", "rgb24",
                                   "-s", f"{w}x{h}", "-r", str(fps), "-i", "-", "-c:v", "libx264", "-crf", "18",
                                   "-preset", "medium", "-pix_fmt", "yuv420p", "-movflags", "+faststart", path],
                                  stdin=subprocess.PIPE)

    def add(self, img):
        self.p.stdin.write(img.tobytes())

    def close(self):
        self.p.stdin.close()
        return self.p.wait()


def write_png(path, img):
    """8-bit RGB or RGBA (or grey, h x w) PNG, rows top-down."""
    if img.ndim == 2:
        img = img[..., None]
    h, w, ch = img.shape
    ctype = {1: 0, 3: 2, 4: 6}[ch]
    raw = b"".join(b"\x00" + img[y].tobytes() for y in range(h))
    def chunk(t, d):
        c = struct.pack(">I", len(d)) + t + d
        return c + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, ctype, 0, 0, 0))
                + chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b""))


def all_scenes():
    return sorted(os.path.join(EXAMPLES, f) for f in os.listdir(EXAMPLES) if f.endswith(".glsl"))


def opt(args, name, default):
    if name in args:
        i = args.index(name)
        v = args[i + 1]
        del args[i:i + 2]
        return v
    return default


def main(argv):
    if not argv:
        sys.exit(__doc__)
    cmd, args = argv[0], argv[1:]
    size = opt(args, "--size", "1280x720")
    w, h = (int(x) for x in size.split("x"))
    aa = int(opt(args, "--aa", "1"))
    param = tuple(float(x) for x in opt(args, "--param", "0.5,0.5,0.5,0.5").split(","))
    exposure = float(opt(args, "--exposure", "0"))
    film_file = opt(args, "--film", None)
    film = None
    if film_file:
        import json
        film = json.load(open(film_file))
    r = Renderer()
    np = r.np

    def render(scene, t):
        if film is not None:
            return r.film_frame(scene, w, h, t, aa, param, film)
        return r.frame(scene, w, h, t, aa, param, exposure)
    if cmd == "check":
        bad = 0
        for s in all_scenes():
            try:
                r.program(s)
                print("ok   ", os.path.basename(s))
            except RuntimeError as e:
                bad += 1
                print("FAIL ", os.path.basename(s), "\n", e)
        sys.exit(1 if bad else 0)
    if cmd == "still":
        t = float(opt(args, "--time", "0"))
        write_png(args[1], render(scene_path(args[0]), t))
        return
    if cmd == "depth":
        t = float(opt(args, "--time", "0"))
        scene = scene_path(args[0])
        img, dep = still_and_depth(r, scene, w, h, t, param, aa)
        write_png(args[1], img[::-1, :, :3])
        write_png(args[2], dep[::-1, :, 0])      # white near, black far, log scale
        return
    if cmd == "video":
        secs = float(opt(args, "--seconds", "5"))
        fps = int(opt(args, "--fps", "30"))
        if film is not None:
            film.setdefault("fps", fps)
        scene = scene_path(args[0])
        v = Video(args[1], w, h, fps)
        for i in range(int(secs * fps)):
            v.add(render(scene, i / fps))
        sys.exit(v.close())
    sys.exit(__doc__)


if __name__ == "__main__":
    main(sys.argv[1:])
