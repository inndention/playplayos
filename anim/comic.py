#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
"""Motion comics: pages of panels, read by a camera that glides panel to
panel and turns the pages.

  comic.py render BOOK.json out.mp4 [--size 1280x720] [--fps 24]
  comic.py still  BOOK.json out.png --time T [--size ...]

BOOK.json:
  {"page":   {"aspect": 0.7, "paper": [0.96, 0.94, 0.88], "desk": [0.1, 0.1, 0.12], "border": 0.005},
   "style":  {"halftone": 0.35, "dot_pitch": 0.004, "ink": 0.5, "grain": 1.0},
   "timing": {"establish": 1.5, "move": 1.0, "hold": 2.5, "turn": 1.4},
   "pages": [
     {"panels": [
        {"rect": [0.04, 0.03, 0.62, 0.3], "kind": "animated", "scene": "film_shot", "film": {...}},
        {"rect": [...], "kind": "parallax", "parallax": {... a parallax.py spec ...}},
        {"rect": [...], "kind": "still", "image": "splash.png"},
        {"rect": [...], "kind": "still", "scene": "bevel_blocks", "time": 2},
        {"rect": [...], "kind": "element", "scene": "pom_wall", "time": 3,
         "fx": [{"kind": "fire", "rect": [0.1, 0.0, 0.2, 0.4]}]}],
      "transition": "turn"}]}

Panel rects are in page space: x from 0 to the page aspect, y from 0 at the
top to 1 at the bottom (x, y of the top-left corner, then width, height).
Panel kinds: "animated" (a scene that plays), "parallax" (an image or a
scene still moved by the parallax engine), "still", and "element" (a still
with fx on top: fire, sparks, embers, smoke, rain, snow, lightning, glow).
A panel may set "hold" (seconds the camera stays on it), "param",
"speed", and "film" (pp_film settings for animated panels).
Page transitions: "turn" (page curl), "slide" or "cut".
"""
import json, math, os, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import pp_anim, curves, parallax  # noqa: E402

PAGE = {"aspect": 0.7, "paper": [0.96, 0.94, 0.88], "desk": [0.09, 0.09, 0.11], "border": 0.005}
STYLE = {"halftone": 0.35, "dot_pitch": 0.0045, "ink": 0.45, "grain": 1.0}
TIMING = {"establish": 1.5, "move": 1.0, "hold": 2.5, "turn": 1.4, "end": 1.5}


def comic_source(define):
    return ("#version 330\n#define " + define + "\n" + open(os.path.join(pp_anim.GLSL, "pp_core.glsl")).read()
            + open(os.path.join(pp_anim.GLSL, "pp_comic.glsl")).read())


class Panel:
    def __init__(self, r, spec, base, max_w, max_h):
        self.r, self.spec, self.kind = r, spec, spec.get("kind", "still")
        x, y, w, h = spec["rect"]
        self.aspect = w / h
        # The most detail the panel can need: fit to the output frame.
        self.max = (max_w, int(max_w / self.aspect)) if self.aspect >= max_w / max_h else (int(max_h * self.aspect), max_h)
        self.base = base
        self.cached = None
        self.px = None
        self.tex = None
        if self.kind in ("parallax", "element"):
            ps = dict(spec.get("parallax", {}))
            if self.kind == "element":
                ps = {"image": self.still_rgba(), "fx": spec.get("fx", []), "film": spec.get("film", {})}
            self.px = parallax.Parallax(r, ps, base)

    def scene(self):
        s = self.spec["scene"]
        return pp_anim.scene_path(s if os.path.isabs(s) or not s.endswith(".glsl") else os.path.join(self.base, s))

    def still_rgba(self):
        """The panel's still picture (RGBA, rows bottom-up) at full detail."""
        w, h = self.max
        if "image" in self.spec:
            return pp_anim.load_image(os.path.join(self.base, self.spec["image"]))
        img = self.r.frame(self.scene(), w, h, self.spec.get("time", 0.0), 2, tuple(self.spec.get("param", [.5] * 4)))[::-1]
        return self.r.np.concatenate([img, self.r.np.full((h, w, 1), 255, self.r.np.uint8)], axis=2)

    def upload(self, img):
        """img: RGB(A) uint8 rows bottom-up."""
        h, w = img.shape[:2]
        if self.tex is None or self.tex.size != (w, h) or self.tex.components != img.shape[2]:
            if self.tex is not None:
                self.tex.release()
            self.tex = self.r.ctx.texture((w, h), img.shape[2])
            self.tex.repeat_x = self.tex.repeat_y = False
        self.tex.write(self.r.np.ascontiguousarray(img).tobytes())
        return self.tex

    def texture(self, t, on_screen_h):
        """The panel's texture at content time t, about on_screen_h pixels tall."""
        if self.kind == "still":
            if self.cached is None:
                self.cached = self.upload(self.still_rgba())
            return self.cached
        h = int(min(max(on_screen_h, 48), self.max[1]))
        w = max(16, int(h * self.aspect)) // 2 * 2
        h = h // 2 * 2
        t = t * self.spec.get("speed", 1.0) + self.spec.get("time", 0.0)
        if self.kind == "animated":
            param = tuple(self.spec.get("param", [.5] * 4))
            if self.spec.get("film"):
                img = self.r.film_frame(self.scene(), w, h, t, 1, param, self.spec["film"])
            else:
                img = self.r.frame(self.scene(), w, h, t, 1, param)
            return self.upload(img[::-1])
        return self.upload(self.px.frame(t, w, h)[::-1])


class Book:
    def __init__(self, r, spec, base, W, H):
        self.r, self.W, self.H = r, W, H
        self.page = {**PAGE, **spec.get("page", {})}
        self.style = {**STYLE, **spec.get("style", {})}
        self.timing = {**TIMING, **spec.get("timing", {})}
        self.pages = []
        for p in spec["pages"]:
            panels = [Panel(r, ps, base, W, H) for ps in p["panels"]]
            self.pages.append((p, panels))
        self.build_timeline()

    # ---- the camera's path through the book ----
    def page_view(self):
        a = self.page["aspect"]
        return (a / 2, 0.5, max(1.0, a / (self.W / self.H)) * 1.06)

    def panel_view(self, rect):
        x, y, w, h = rect
        return (x + w / 2, y + h / 2, max(h, w / (self.W / self.H)) * 1.12)

    def build_timeline(self):
        T, segs, t = self.timing, [], 0.0
        self.page_start = []
        for i, (p, panels) in enumerate(self.pages):
            self.page_start.append(t)
            full = self.page_view()
            segs.append(("hold", i, full, full, t, T["establish"])); t += T["establish"]
            cur = full
            for pan in panels:
                v = self.panel_view(pan.spec["rect"])
                segs.append(("move", i, cur, v, t, T["move"])); t += T["move"]
                hold = pan.spec.get("hold", T["hold"])
                segs.append(("hold", i, v, v, t, hold)); t += hold
                cur = v
            segs.append(("move", i, cur, full, t, T["move"])); t += T["move"]
            if i + 1 < len(self.pages):
                segs.append((p.get("transition", "turn"), i, full, full, t, T["turn"])); t += T["turn"]
        segs.append(("hold", len(self.pages) - 1, self.page_view(), self.page_view(), t, T["end"])); t += T["end"]
        self.segs, self.duration = segs, t

    @staticmethod
    def glide(a, b, k):
        """Smooth camera move: eased centre, zoom in log space, and a little
        pull-back in the middle when the move is long, so it reads as a glide."""
        e = curves.ease("ease", k)
        cx, cy = a[0] + (b[0] - a[0]) * e, a[1] + (b[1] - a[1]) * e
        z = math.exp(math.log(a[2]) + (math.log(b[2]) - math.log(a[2])) * e)
        dist = math.hypot(b[0] - a[0], b[1] - a[1])
        z *= 1 + 0.35 * min(dist / max(min(a[2], b[2]), 1e-3), 1.5) * math.sin(math.pi * e) * 0.5
        return (cx, cy, z)

    def at(self, t):
        for s in self.segs:
            if t < s[4] + s[5]:
                return s, (t - s[4]) / s[5]
        return self.segs[-1], 1.0

    # ---- drawing ----
    def draw_page(self, i, cam, t, target=None):
        r = self.r
        p, panels = self.pages[i]
        prog, vao = r.compile("comic-page", comic_source("PP_COMIC_PAGE"))
        ct = t - self.page_start[i]
        rects, texs = [], []
        for k, pan in enumerate(panels[:8]):
            x, y, w, h = pan.spec["rect"]
            rects.append((x, y, w, h))
            visible = abs(x + w / 2 - cam[0]) < w / 2 + cam[2] * self.W / self.H / 2 and abs(y + h / 2 - cam[1]) < h / 2 + cam[2] / 2
            # Panels off screen keep their last picture; the rest render now.
            texs.append(pan.texture(ct, h / cam[2] * self.H) if visible or pan.tex is None else pan.tex)
        # Bind only after every panel has rendered: rendering uses texture units too.
        for k, tex in enumerate(texs):
            tex.use(k)
        while len(rects) < 8:
            rects.append((0, 0, 0, 0))
        if target is None:
            _, fbo = r.target("comic-out", self.W, self.H)
        else:
            fbo = target
        fbo.use()
        vals = {"uRes": (self.W, self.H), "uTime": t, "uCount": min(len(panels), 8), "uAspect": self.page["aspect"],
                "uCam": cam, "uPaper": self.page["paper"], "uDesk": self.page["desk"], "uBorder": self.page["border"],
                "uHalftone": self.style["halftone"], "uDotPitch": self.style["dot_pitch"], "uInk": self.style["ink"],
                "uGrain": self.style["grain"]}
        for k in range(8):
            vals[f"uP{k}"] = k
        r.set(prog, vals)
        prog["uRect"].write(r.np.array(rects, "f4").tobytes())
        vao.render()
        return fbo

    def frame(self, t):
        r = self.r
        s, k = self.at(t)
        kind, i, a, b = s[0], s[1], s[2], s[3]
        if kind in ("hold", "move"):
            fbo = self.draw_page(i, self.glide(a, b, k) if kind == "move" else a, t)
            return r.read_rgb(fbo, self.W, self.H)
        # Page change: draw both pages at the page view, then blend them.
        (ta,), fa = r.target("comic-a", self.W, self.H)
        (tb,), fb = r.target("comic-b", self.W, self.H)
        self.draw_page(i, a, t, fa)
        self.draw_page(i + 1, a, max(t, self.page_start[i + 1]), fb)
        if kind == "cut":
            return r.read_rgb(fb if k > 0.5 else fa, self.W, self.H)
        prog, vao = r.compile("comic-turn", comic_source("PP_COMIC_TURN"))
        _, fbo = r.target("comic-out", self.W, self.H)
        fbo.use()
        ta.use(0)
        tb.use(1)
        aspect = self.W / self.H
        cx, cy, z = a
        x0 = 0.5 + (0 - cx) / (z * aspect)
        x1 = 0.5 + (self.page["aspect"] - cx) / (z * aspect)
        y0, y1 = 0.5 - (1 - cy) / z, 0.5 + cy / z
        if kind == "slide":
            e = curves.ease("ease", k)
            img_a, img_b = r.read_rgb(fa, self.W, self.H), r.read_rgb(fb, self.W, self.H)
            shift = int(e * self.W)
            out = r.np.concatenate([img_a[:, shift:], img_b[:, :shift]], axis=1) if shift else img_a
            return out
        r.set(prog, {"uA": 0, "uB": 1, "uRes": (self.W, self.H), "uTime": t, "uProgress": k,
                     "uPageRect": (x0, y0, x1, y1), "uPaper": self.page["paper"]})
        vao.render()
        return r.read_rgb(fbo, self.W, self.H)


def main(argv):
    if len(argv) < 3:
        sys.exit(__doc__)
    cmd, book_path, out = argv[0], argv[1], argv[2]
    args = argv[3:]
    W, H = (int(x) for x in pp_anim.opt(args, "--size", "1280x720").split("x"))
    fps = int(pp_anim.opt(args, "--fps", "24"))
    r = pp_anim.Renderer()
    book = Book(r, json.load(open(book_path)), os.path.dirname(os.path.abspath(book_path)), W, H)
    if cmd == "still":
        pp_anim.write_png(out, book.frame(float(pp_anim.opt(args, "--time", "0"))))
    elif cmd == "render":
        v = pp_anim.Video(out, W, H, fps)
        n = int(book.duration * fps)
        for f in range(n):
            v.add(book.frame(f / fps))
            if f % fps == 0:
                print(f"{f / fps:6.1f} / {book.duration:.1f} s", flush=True)
        sys.exit(v.close())
    elif cmd == "info":
        print(f"{len(book.pages)} pages, {book.duration:.1f} s")
    else:
        sys.exit(__doc__)


if __name__ == "__main__":
    main(sys.argv[1:])
