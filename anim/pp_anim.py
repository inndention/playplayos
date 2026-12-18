#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
"""Render PlayPlay animation shaders (anim/glsl + a scene) on the GPU.

  pp_anim.py check                          compile every library and example
  pp_anim.py still SCENE out.png [--time T] [--size 1920x1080] [--aa 2] [--param a,b,c,d] [--exposure E]
  pp_anim.py video SCENE out.mp4 --seconds S [--fps 30] [--size ...]   (needs ffmpeg)

SCENE is a path to a .glsl scene file or the name of one in anim/examples.
Needs the Python modules moderngl and numpy, and an OpenGL 3.3 driver
(Mesa's llvmpipe works without a GPU; on a headless box run under xvfb-run).
"""
import os, struct, subprocess, sys, zlib

HERE = os.path.dirname(os.path.abspath(__file__))
GLSL = os.path.join(HERE, "glsl")
EXAMPLES = os.path.join(HERE, "examples")
# Library order: each one only uses the ones before it.
LIBS = ["pp_core", "pp_surface", "pp_bevel", "pp_triplanar", "pp_pom", "pp_interior", "pp_cards"]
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


class Renderer:
    def __init__(self):
        import moderngl, numpy as np
        self.np = np
        self.ctx = moderngl.create_standalone_context(require=330)
        self.vbo = self.ctx.buffer(np.array([-1, -1, 3, -1, -1, 3], "f4").tobytes())
        self.progs = {}

    def program(self, scene_file):
        if scene_file not in self.progs:
            try:
                prog = self.ctx.program(vertex_shader=VS, fragment_shader=source(scene_file))
            except Exception as e:  # moderngl raises a plain Error with the driver log
                names = file_names()
                names[str(len(LIBS) + 2)] = os.path.basename(scene_file)
                msg = str(e)
                for k, v in names.items():
                    msg = msg.replace(f"{k}:", f"{v}:")
                raise RuntimeError(msg) from None
            self.progs[scene_file] = (prog, self.ctx.simple_vertex_array(prog, self.vbo, "p"))
        return self.progs[scene_file]

    def frame(self, scene_file, w, h, time=0.0, aa=1, param=(0.5, 0.5, 0.5, 0.5), exposure=0.0, grain=0.03, vignette=0.25):
        prog, vao = self.program(scene_file)
        fbo = self.ctx.simple_framebuffer((w, h), components=4)
        fbo.use()
        for k, v in {"uRes": (w, h), "uTime": time, "uExposure": exposure, "uParam": tuple(param), "uAA": aa,
                     "uGrain": grain, "uVignette": vignette}.items():
            if k in prog:
                prog[k].value = v
        vao.render()
        data = fbo.read(components=3)
        fbo.release()
        img = self.np.frombuffer(data, self.np.uint8).reshape(h, w, 3)
        return img[::-1]  # OpenGL rows run bottom-up


def write_png(path, img):
    h, w, _ = img.shape
    raw = b"".join(b"\x00" + img[y].tobytes() for y in range(h))
    def chunk(t, d):
        c = struct.pack(">I", len(d)) + t + d
        return c + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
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
    r = Renderer()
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
        img = r.frame(scene_path(args[0]), w, h, t, aa, param, exposure)
        write_png(args[1], img)
        return
    if cmd == "video":
        secs = float(opt(args, "--seconds", "5"))
        fps = int(opt(args, "--fps", "30"))
        scene = scene_path(args[0])
        ff = subprocess.Popen(["ffmpeg", "-y", "-loglevel", "error", "-f", "rawvideo", "-pix_fmt", "rgb24",
                               "-s", f"{w}x{h}", "-r", str(fps), "-i", "-", "-c:v", "libx264", "-crf", "18",
                               "-pix_fmt", "yuv420p", args[1]], stdin=subprocess.PIPE)
        for i in range(int(secs * fps)):
            ff.stdin.write(r.frame(scene, w, h, i / fps, aa, param, exposure).tobytes())
        ff.stdin.close()
        sys.exit(ff.wait())
    sys.exit(__doc__)


if __name__ == "__main__":
    main(sys.argv[1:])
