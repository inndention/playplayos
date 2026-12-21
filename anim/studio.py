#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
"""PlayPlay Studio projects: the asset bucket, the shots, every change kept,
and renders that open as an editable timeline in Star Edit (PlayPlay Edit).

A studio file (.ppstudio) is a ZIP holding studio.json (the project as it
stands), history.json (every version, see history.py) and assets/ (the
bucket's files). Renders go next to it in NAME.renders/.

  studio.py new FILE "Title" [--size 1280x720] [--fps 24]
  studio.py asset add FILE PATH|--scene NAME|--fx KIND --role ROLE [--name N] [--tag T]... [--world W]...
  studio.py asset tag FILE ASSET [--tag T]... [--world W]... [--untag T]... [--leave W]...
  studio.py asset add FILE --from LIBRARY_ID [--style S] [--world W]... [--tag T]...
  studio.py asset publish FILE ASSET [--style S] [--as LIBRARY_ID] [--show NAME]...
  studio.py asset list FILE [--world W] [--role R] [--tag T]
  studio.py shot add FILE --world W [--name N] [--seconds S] [--kind scene|parallax] [--with ASSET]...
  studio.py shot list FILE
  studio.py mod FILE SHOT OP [ARGS]     relight N | regrade warmer|cooler|punchy|flat|mono |
                                         push | pull | pan left|right | retime S | speed X |
                                         swap OLD NEW | fx KIND [x y w h] | nofx | set PATH VALUE |
                                         patch JSON (any change, as a list of set/del ops on the shot)
  studio.py undo FILE | redo FILE | checkout FILE VERSION | log FILE
  studio.py render FILE [--shots a,b] [--size WxH] [--edit OUT.starproj]
  studio.py rerender FILE SHOT --edit PROJECT.starproj

Roles: world, character, hero, background, effect, sound, music, prop.
Worlds are assets too (a shader scene, or a background picture or layer
set). Characters, heroes, effects and sounds can belong to any number of
worlds (--world, repeatable) and carry any number of tags.

Assets can come from the master library (library.py), where one identity
(a character, say) has many styles, real-world references and lore across
every project; such assets keep a link to it. Each save registers the
project with the library, so other projects can browse its bucket.

Every command that changes the project is one version in its history, and
render saves the project (tagged "before render") before it draws a frame.
"""
import copy, hashlib, json, os, shutil, sys, tempfile, zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import history  # noqa: E402

ROLES = ("world", "character", "hero", "background", "effect", "sound", "music", "prop")
FX = ("fire", "sparks", "embers", "smoke", "rain", "snow", "lightning", "glow")
IMAGE_EXT = (".png", ".jpg", ".jpeg", ".webp", ".bmp", ".tif", ".tiff")
AUDIO_EXT = (".wav", ".mp3", ".flac", ".ogg", ".m4a", ".aac", ".opus")
VIDEO_EXT = (".mp4", ".mov", ".mkv", ".webm", ".mxf", ".ts")

GRADES = {
    "warmer": {"gain": [1.08, 1.0, 0.9], "lift": [0.02, 0.01, 0.0]},
    "cooler": {"gain": [0.92, 1.0, 1.08], "lift": [0.0, 0.01, 0.025]},
    "punchy": {"tonemap": "agx-punchy", "contrast": 1.1, "saturation": 1.1},
    "flat": {"tonemap": "agx", "contrast": 0.9, "saturation": 0.85, "lift": [0.03, 0.03, 0.03]},
    "mono": {"saturation": 0.0, "contrast": 1.15},
}


FOV = 40.0


def place(i, n, height=0.55):
    """Stand cast member i of n on the ground line, spread across the frame:
    a card `height` of the frame tall, feet near the bottom edge."""
    import math
    dist = 8.0 + 2.5 * i
    half = dist * math.tan(math.radians(FOV) / 2)        # half the frame height at that distance
    card = half * height                                  # half the card height
    x = 0.0 if n == 1 else (i / (n - 1) - 0.5) * 1.5 * half
    return {"distance": dist, "offset": [round(x, 3), round(-half + card * 1.05, 3)], "scale": round(height / 1.2, 3)}


class Studio:
    def __init__(self, path):
        self.path = os.path.abspath(path)
        with zipfile.ZipFile(self.path) as z:
            state = json.loads(z.read("studio.json"))
            hist = json.loads(z.read("history.json"))
            self.files = {n: z.read(n) for n in z.namelist() if n.startswith("assets/")}
        self.h = history.History(state, hist)

    @staticmethod
    def create(path, title, w=1280, h=720, fps=24):
        state = {"app": "playplay-studio", "version": 1, "title": title,
                 "format": {"width": w, "height": h, "fps": fps}, "assets": {}, "shots": [], "next": 1}
        Studio.write(path, state, history.History(state).to_json(), {})
        return Studio(path)

    @staticmethod
    def write(path, state, hist, files):
        tmp = path + ".new"
        with zipfile.ZipFile(tmp, "w", zipfile.ZIP_DEFLATED) as z:
            z.writestr("studio.json", json.dumps(state, indent=1, sort_keys=True))
            z.writestr("history.json", json.dumps(hist))
            for n, data in files.items():
                z.writestr(n, data)
        os.replace(tmp, path)

    def save(self, library=True):
        Studio.write(self.path, self.h.state, self.h.to_json(), self.files)
        if library and os.environ.get("PLAYPLAY_LIBRARY") != "off":
            # Let the master library know this project and what it takes from it.
            try:
                import library as libmod
                lib = libmod.Library()
                uses = [a["identity"]["id"] for a in self.s["assets"].values() if a.get("identity")]
                if lib.register(self.path, self.s["title"], uses):
                    lib.save()
            except OSError as e:
                print(f"studio: couldn't update the master library: {e}", file=sys.stderr)

    # ---- the master library (library.py) ----
    def add_from_library(self, ident, style=None, role=None, worlds=(), tags=(), lib=None):
        """Take a library identity, in one of its styles, into this project's bucket."""
        import library as libmod
        lib = lib or libmod.Library()
        iid, e = lib.get(ident)
        if not e["styles"]:
            raise ValueError(f"{e['name']} has no styles in the library yet")
        style = style or sorted(e["styles"])[0]
        if style not in e["styles"]:
            raise ValueError(f"{e['name']} has no {style} style (it has {', '.join(sorted(e['styles']))})")
        sty = e["styles"][style]
        role = role or (e["role"] if e["role"] in ROLES else "prop")
        aid = self.add_asset(role, e["name"], path=lib.path(sty["file"]) if "file" in sty else None,
                             scene=sty.get("scene"), fx=sty.get("fx"), tags=set(tags) | set(e["tags"]),
                             worlds=worlds, params=sty.get("param"))
        self.h.change(f"{e['name']} linked to the library ({style})",
                      lambda st: st["assets"][aid].__setitem__("identity", {"id": iid, "style": style}))
        return aid

    def publish(self, aid, style, ident=None, shows=(), lib=None):
        """Send an asset to the master library as a style of an identity (a new
        one, unless the asset is already linked or --as names one)."""
        import library as libmod
        lib = lib or libmod.Library()
        a = self.s["assets"][aid]
        ident = ident or (a.get("identity") or {}).get("id")
        if ident:
            iid = lib.get(ident)[0]
        else:
            iid = lib.add(a["name"], a["role"] if a["role"] in libmod.ROLES else "prop", a["tags"], shows)
        tmp = None
        if "file" in a:
            tmp = tempfile.mkdtemp(prefix="ppstudio-")
            named = os.path.join(tmp, libmod.safe(a["name"]) + os.path.splitext(a["file"])[1])
            shutil.copyfile(self.asset_path(aid, tmp), named)
            lib.style(iid, style, named)
            shutil.rmtree(tmp, ignore_errors=True)
        else:
            lib.style(iid, style, scene=a.get("scene"), fx=a.get("fx"), params=a.get("param"))
        if shows:
            lib.tag(iid, shows=shows)
        lib.save()
        self.h.change(f"{a['name']} published to the library ({style})",
                      lambda st: st["assets"][aid].__setitem__("identity", {"id": iid, "style": style}))
        return iid

    @property
    def s(self):
        return self.h.state

    def renders_dir(self):
        d = os.path.splitext(self.path)[0] + ".renders"
        os.makedirs(d, exist_ok=True)
        return d

    # ---- the asset bucket ----
    def new_id(self, st, prefix):
        n = st["next"]
        st["next"] += 1
        return f"{prefix}{n}"

    def add_asset(self, role, name, path=None, scene=None, fx=None, tags=(), worlds=(), params=None):
        if role not in ROLES:
            raise ValueError(f"role must be one of {', '.join(ROLES)}")
        entry = {"role": role, "name": name, "tags": sorted(set(tags)), "worlds": sorted(set(worlds))}
        if path:
            data = open(path, "rb").read()
            ext = os.path.splitext(path)[1].lower()
            entry["kind"] = "image" if ext in IMAGE_EXT else "audio" if ext in AUDIO_EXT else "video" if ext in VIDEO_EXT else "file"
            entry["sha"] = hashlib.sha256(data).hexdigest()[:16]
        elif scene:
            entry["kind"], entry["scene"] = "scene", scene
            if params:
                entry["param"] = params
        elif fx:
            if fx not in FX:
                raise ValueError(f"fx must be one of {', '.join(FX)}")
            entry["kind"], entry["fx"] = "fx", fx
        else:
            raise ValueError("an asset needs a file, a scene or an fx kind")
        result = {}

        def fn(st):
            for w in entry["worlds"]:
                if st["assets"].get(w, {}).get("role") != "world":
                    raise ValueError(f"{w} is not a world in this project")
            aid = self.new_id(st, "a")
            if path:
                entry["file"] = f"assets/{aid}{os.path.splitext(path)[1].lower()}"
            st["assets"][aid] = entry
            result["id"] = aid
        self.h.change(f"Added {role} {name}", fn)
        if path:
            self.files[entry["file"]] = data
        return result["id"]

    def tag(self, aid, add_tags=(), remove_tags=(), join=(), leave=()):
        def fn(st):
            a = st["assets"][aid]
            for w in join:
                if st["assets"].get(w, {}).get("role") != "world":
                    raise ValueError(f"{w} is not a world in this project")
            a["tags"] = sorted((set(a["tags"]) | set(add_tags)) - set(remove_tags))
            a["worlds"] = sorted((set(a["worlds"]) | set(join)) - set(leave))
        return self.h.change(f"Tagged {self.s['assets'][aid]['name']}", fn)

    def find(self, world=None, role=None, tag=None):
        out = []
        for aid, a in sorted(self.s["assets"].items(), key=lambda kv: int(kv[0][1:])):
            if world and world not in a["worlds"] and aid != world:
                continue
            if role and a["role"] != role:
                continue
            if tag and tag not in a["tags"]:
                continue
            out.append((aid, a))
        return out

    def asset_path(self, aid, tmp):
        """Write an asset's file out (for the renderer) and return its path."""
        a = self.s["assets"][aid]
        p = os.path.join(tmp, os.path.basename(a["file"]))
        if not os.path.exists(p):
            open(p, "wb").write(self.files[a["file"]])
        return p

    # ---- shots ----
    def add_shot(self, world, name=None, seconds=5.0, kind=None, cast=()):
        w = self.s["assets"].get(world)
        if not w or w["role"] != "world":
            raise ValueError(f"{world} is not a world in this project")
        kind = kind or ("scene" if w["kind"] == "scene" and not cast else "parallax")
        result = {}

        def fn(st):
            sid = self.new_id(st, "s")
            shot = {"id": sid, "name": name or f"{w['name']} {sid}", "world": world, "kind": kind,
                    "seconds": float(seconds), "speed": 1.0, "time": 0.0, "param": list(w.get("param", [0.5] * 4)),
                    "film": {}, "crop": [], "fx": [], "cast": []}
            if kind == "parallax":
                shot["camera"] = [{"t": 0, "shift": [-0.4, 0], "zoom": 1.05}, {"t": seconds, "shift": [0.4, 0.1], "zoom": 1.12}]
            for i, aid in enumerate(cast):
                a = st["assets"][aid]
                if world not in a["worlds"]:
                    raise ValueError(f"{a['name']} isn't in world {w['name']}; tag it with --world {world} first")
                shot["cast"].append({"asset": aid, **place(i, len(cast))})
            st["shots"].append(shot)
            result["id"] = sid
        self.h.change(f"Added shot {name or world}", fn)
        return result["id"]

    def shot(self, st, sid):
        for s in st["shots"]:
            if s["id"] == sid or s["name"] == sid:
                return s
        raise KeyError(f"no shot {sid}")

    # ---- scene changes: each one is a version ----
    def mod(self, sid, op, args):
        label = f"{op} {' '.join(args)}".strip()

        def fn(st):
            sh = self.shot(st, sid)
            film = sh.setdefault("film", {})
            if op == "relight":
                v = max(0.0, min(1.0, float(args[0])))
                sh["param"][0] = v                      # a scene world's time of day
                if st["assets"][sh["world"]]["kind"] != "scene" or sh["cast"]:
                    # A picture can't change its sun: darken or brighten it, and cool it towards night.
                    film["exposure"] = round((v - 0.5) * 3, 2)
                    if v < 0.35:
                        film["gain"] = [0.85, 0.95, 1.15]
                    else:
                        film.pop("gain", None)
            elif op == "regrade":
                film.update(copy.deepcopy(GRADES[args[0]]))
            elif op in ("push", "pull", "pan"):
                end = {"push": [0.5, 0.5, 1.25], "pull": [0.5, 0.5, 1.0],
                       "pan": [0.3 if (args and args[0] == "left") else 0.7, 0.5, 1.2]}[op]
                start = [0.5, 0.5, 1.25] if op == "pull" else [0.5, 0.5, 1.0] if op == "push" else \
                    [0.7 if args and args[0] == "left" else 0.3, 0.5, 1.2]
                sh["crop"] = [{"t": 0, "crop": start}, {"t": sh["seconds"], "crop": end, "ease": "ease"}]
            elif op == "retime":
                sh["seconds"] = float(args[0])
            elif op == "speed":
                sh["speed"] = float(args[0])
            elif op == "swap":
                old, new = args
                if st["assets"][new]["role"] == "world":
                    sh["world"] = new
                for c in sh["cast"]:
                    if c["asset"] == old:
                        c["asset"] = new
            elif op == "fx":
                rect = [float(v) for v in args[1:5]] if len(args) >= 5 else [0, 0, 1, 1]
                if args[0] not in FX:
                    raise ValueError(f"fx must be one of {', '.join(FX)}")
                sh["fx"].append({"kind": args[0], "rect": rect})
            elif op == "nofx":
                sh["fx"] = []
            elif op == "set":
                path, value = args[0].split("."), json.loads(args[1])
                target = sh
                for k in path[:-1]:
                    target = target[int(k)] if isinstance(target, list) else target[k]
                last = path[-1]
                target[int(last) if isinstance(target, list) else last] = value
            elif op == "patch":
                history.apply(sh, json.loads(args[0]))
            else:
                raise ValueError(f"unknown change {op}")
        return self.h.change(f"{self.shot(self.s, sid)['name']}: {label}", fn)

    def reorder(self, sid, pos):
        def fn(st):
            sh = self.shot(st, sid)
            st["shots"].remove(sh)
            st["shots"].insert(int(pos), sh)
        return self.h.change(f"Moved shot {sid} to {pos}", fn)

    # ---- rendering ----
    def shot_key(self, sh):
        """A hash of everything that changes the picture: unchanged shots reuse their render."""
        used = {sh["world"]} | {c["asset"] for c in sh["cast"]}
        looks = ("kind", "file", "sha", "scene", "fx", "param", "film")   # names, tags and links don't change pixels
        assets = {a: {k: v for k, v in self.s["assets"][a].items() if k in looks} for a in sorted(used)}
        blob = json.dumps({"shot": {k: v for k, v in sh.items() if k != "name"}, "assets": assets,
                           "format": self.s["format"]}, sort_keys=True)
        return hashlib.sha256(blob.encode()).hexdigest()[:12]

    def render_shot(self, r, sh, size, tmp, log=print):
        import pp_anim, parallax, curves
        W, H = size
        fps = self.s["format"]["fps"]
        out = os.path.join(self.renders_dir(), f"{sh['id']}-{self.shot_key(sh)}.mp4")
        if os.path.exists(out):
            log(f"  {sh['name']}: unchanged, reusing {os.path.basename(out)}")
            return out
        world = self.s["assets"][sh["world"]]
        crop = curves.tracks(sh.get("crop", []), ["crop"], {"crop": [0.5, 0.5, 1.0]})["crop"]
        film = {**pp_anim.FILM_DEFAULTS, **world.get("film", {}), **sh.get("film", {}), "fps": fps}
        frames = int(round(sh["seconds"] * fps))
        v = pp_anim.Video(out + ".part.mp4", W, H, fps)
        if world["kind"] == "scene" and not sh["cast"]:
            scene = pp_anim.scene_path(world["scene"])
            for i in range(frames):
                t = i / fps
                film["crop"] = crop(t)
                v.add(r.film_frame(scene, W, H, sh["time"] + t * sh["speed"], 1, tuple(sh["param"]), film))
        else:
            # A parallax shot: the world as the back plate (a picture, or a
            # scene still) and the cast as cut-out cards in front of it.
            if world["kind"] == "scene":
                spec = {"scene": world["scene"], "scene_time": sh["time"], "scene_param": sh["param"],
                        "scene_size": [W, H]}
            else:
                spec = {"image": self.asset_path(sh["world"], tmp)}
            if sh["cast"]:
                layers = [{"image": spec["image"] if "image" in spec else self._scene_plate(r, world, sh, W, H, tmp),
                           "distance": 400.0}]
                for c in sh["cast"]:
                    layers.append({"image": self.asset_path(c["asset"], tmp), "distance": c["distance"],
                                   "offset": c["offset"], "scale": c["scale"], "sprite": True})
                spec = {"layers": layers, "overscan": 0.2,
                        "fov": FOV,
                        "camera": sh.get("layer_camera") or
                        [{"t": 0, "pos": [-0.5, 0, 0]}, {"t": sh["seconds"], "pos": [0.5, 0.1, 1.0], "ease": "ease"}]}
            else:
                spec["camera"] = sh.get("camera", [])
            spec["fx"] = sh["fx"]
            # Pictures are already graded: keep them as drawn unless the shot regrades them.
            spec["film"] = {**parallax.FILM, **world.get("film", {}), **sh.get("film", {}), "fps": fps}
            px = parallax.Parallax(r, spec, tmp)
            for i in range(frames):
                t = i / fps
                px.film["crop"] = crop(t)
                v.add(px.frame(sh["time"] + t * sh["speed"], W, H))
        if v.close() != 0:
            raise RuntimeError(f"ffmpeg failed on {sh['name']}")
        os.replace(out + ".part.mp4", out)
        log(f"  {sh['name']}: rendered {os.path.basename(out)}")
        return out

    def _scene_plate(self, r, world, sh, W, H, tmp):
        import pp_anim
        p = os.path.join(tmp, f"plate-{sh['id']}.png")
        img = r.frame(pp_anim.scene_path(world["scene"]), W, H, sh["time"], 2, tuple(sh["param"]))
        pp_anim.write_png(p, img)
        return p

    def render(self, shots=None, size=None, edit=None, log=print):
        """Save first, render the shots, and lay them out as a Star Edit timeline."""
        import pp_anim
        self.h.tag("before render")
        self.save()
        size = size or (self.s["format"]["width"], self.s["format"]["height"])
        r = pp_anim.Renderer()
        tmp = tempfile.mkdtemp(prefix="ppstudio-")
        try:
            files = {}
            for sh in self.s["shots"]:
                if shots and sh["id"] not in shots and sh["name"] not in shots:
                    continue
                files[sh["id"]] = self.render_shot(r, sh, size, tmp, log)
        finally:
            shutil.rmtree(tmp, ignore_errors=True)
        if edit:
            write_timeline(self, files, edit)
        return files


# ---- Star Edit projects (.starproj: a ZIP with project.json) ----

def _read_starproj(path):
    with zipfile.ZipFile(path) as z:
        return json.loads(z.read("project.json")), {n: z.read(n) for n in z.namelist() if n != "project.json"}


def _write_starproj(path, proj, extra_files=None):
    tmp = path + ".new"
    with zipfile.ZipFile(tmp, "w", zipfile.ZIP_DEFLATED) as z:
        z.writestr("project.json", json.dumps(proj, indent=1))
        for n, d in (extra_files or {}).items():
            z.writestr(n, d)
    os.replace(tmp, path)


def _us(seconds):
    return int(round(seconds * 1_000_000))


def blank_project(st):
    f = st["format"]
    tracks = [{"name": n, "kind": k, "mute": False, "locked": False, "clips": []}
              for n, k in (("V1", "video"), ("V2", "video"), ("CG", "overlay"), ("Voice", "voice"),
                           ("Music", "music"), ("FX", "effects"))]
    return {"app": "playplay-star-edit", "version": 1, "title": st["title"],
            "video": {"width": f["width"], "height": f["height"], "fps": f"{f['fps']}/1", "sampleRate": 48000},
            "media": [], "tracks": tracks, "markers": [], "nextId": 1}


def scene_link(studio, sh):
    return {"studio": studio.path, "shot": sh["id"], "name": sh["name"], "state": studio.h.head,
            "key": studio.shot_key(sh)}


def write_timeline(studio, files, edit_path):
    """Lay every rendered shot on V1, in shot order, as clips that know where
    they came from (studio file, shot, version). An existing project keeps
    its own edits: its scene clips just point at the new renders."""
    st = studio.s
    if os.path.exists(edit_path):
        proj, extra = _read_starproj(edit_path)
        update_clips(studio, proj, files)
        _write_starproj(edit_path, proj, extra)
        return
    proj = blank_project(st)
    at = 0
    for sh in st["shots"]:
        if sh["id"] not in files:
            continue
        mid = f"m{proj['nextId']}"
        proj["nextId"] += 1
        length = _us(sh["seconds"])
        proj["media"].append({"id": mid, "path": files[sh["id"]], "name": sh["name"], "kind": "video", "length": length})
        proj["tracks"][0]["clips"].append({"id": proj["nextId"], "media": mid, "start": at, "in": 0, "length": length,
                                           "label": sh["name"], "scene": scene_link(studio, sh)})
        proj["nextId"] += 1
        at += length
    proj["markers"].append({"at": 0, "label": f"Proposed render of {st['title']} (version {studio.h.head})"})
    _write_starproj(edit_path, proj)


def update_clips(studio, proj, files):
    """Point every clip made from a re-rendered shot at its new render,
    keeping where the editor put it and how it was trimmed."""
    for sh in studio.s["shots"]:
        if sh["id"] not in files:
            continue
        clips = [c for t in proj["tracks"] for c in t["clips"]
                 if c.get("scene", {}).get("shot") == sh["id"]
                 and os.path.abspath(c["scene"].get("studio", "")) == studio.path]
        same = {m["id"] for m in proj["media"] if m["path"] == files[sh["id"]]}
        if not clips:            # a shot added since the timeline was made: put it at the end of V1
            mid = f"m{proj['nextId']}"
            proj["nextId"] += 1
            length = _us(sh["seconds"])
            proj["media"].append({"id": mid, "path": files[sh["id"]], "name": sh["name"], "kind": "video",
                                  "length": length})
            v1 = proj["tracks"][0]["clips"]
            at = max((c["start"] + c["length"] for c in v1), default=0)
            v1.append({"id": proj["nextId"], "media": mid, "start": at, "in": 0, "length": length,
                       "label": sh["name"], "scene": scene_link(studio, sh)})
            proj["nextId"] += 1
            proj["markers"].append({"at": at, "label": f"New shot {sh['name']} (version {studio.h.head})"})
            continue
        if all(c["media"] in same for c in clips):
            for c in clips:      # same picture: just note the version it now matches
                c["scene"] = scene_link(studio, sh)
            continue
        mid = f"m{proj['nextId']}"
        proj["nextId"] += 1
        length = _us(sh["seconds"])
        proj["media"].append({"id": mid, "path": files[sh["id"]], "name": sh["name"], "kind": "video", "length": length})
        for c in clips:
            c["media"] = mid
            c["length"] = min(c["length"], max(length - c.get("in", 0), 1))
            c["scene"] = scene_link(studio, sh)
        proj["markers"].append({"at": min(c["start"] for c in clips),
                                "label": f"Re-render of {sh['name']} (version {studio.h.head})"})
    used = {c.get("media") for t in proj["tracks"] for c in t["clips"]}
    proj["media"] = [m for m in proj["media"] if m["id"] in used or not m["path"].endswith(".mp4")
                     or ".renders" not in m["path"]]


# ---- command line ----

def pop_all(args, flag):
    out = []
    while flag in args:
        i = args.index(flag)
        out.append(args[i + 1])
        del args[i:i + 2]
    return out


def pop(args, flag, default=None):
    v = pop_all(args, flag)
    return v[-1] if v else default


def main(argv):
    if not argv:
        sys.exit(__doc__)
    cmd, args = argv[0], argv[1:]
    if cmd == "new":
        size = pop(args, "--size", "1280x720")
        w, h = (int(x) for x in size.split("x"))
        Studio.create(args[0], args[1] if len(args) > 1 else "Untitled", w, h, int(pop(args, "--fps", "24")))
        print(f"made {args[0]}")
        return
    if cmd == "asset":
        sub, path, rest = args[0], args[1], args[2:]
        st = Studio(path)
        if sub == "add" and "--from" in rest:
            aid = st.add_from_library(pop(rest, "--from"), pop(rest, "--style"), pop(rest, "--role"),
                                      pop_all(rest, "--world"), pop_all(rest, "--tag"))
            st.save()
            print(aid)
        elif sub == "publish":
            iid = st.publish(rest[0], pop(rest, "--style", "default"), pop(rest, "--as"), pop_all(rest, "--show"))
            st.save()
            print(iid)
        elif sub == "add":
            role = pop(rest, "--role")
            scene, fx, name = pop(rest, "--scene"), pop(rest, "--fx"), pop(rest, "--name")
            tags, worlds = pop_all(rest, "--tag"), pop_all(rest, "--world")
            param = pop(rest, "--param")
            src = rest[0] if rest else None
            aid = st.add_asset(role, name or (os.path.splitext(os.path.basename(src))[0] if src else scene or fx),
                               path=src, scene=scene, fx=fx, tags=tags, worlds=worlds,
                               params=[float(x) for x in param.split(",")] if param else None)
            st.save()
            print(aid)
        elif sub == "tag":
            aid = rest.pop(0)
            st.tag(aid, pop_all(rest, "--tag"), pop_all(rest, "--untag"), pop_all(rest, "--world"), pop_all(rest, "--leave"))
            st.save()
        elif sub == "list":
            for aid, a in st.find(pop(rest, "--world"), pop(rest, "--role"), pop(rest, "--tag")):
                worlds = ", ".join(st.s["assets"][w]["name"] for w in a["worlds"])
                print(f"{aid:5s} {a['role']:10s} {a['name']:24s} tags: {', '.join(a['tags']) or '-'}"
                      f"{'  worlds: ' + worlds if worlds else ''}"
                      f"{'  = library ' + a['identity']['id'] + ' (' + a['identity']['style'] + ')' if a.get('identity') else ''}")
        return
    if cmd == "shot":
        sub, path, rest = args[0], args[1], args[2:]
        st = Studio(path)
        if sub == "add":
            sid = st.add_shot(pop(rest, "--world"), pop(rest, "--name"), float(pop(rest, "--seconds", "5")),
                              pop(rest, "--kind"), pop_all(rest, "--with"))
            st.save()
            print(sid)
        elif sub == "list":
            for sh in st.s["shots"]:
                print(f"{sh['id']:5s} {sh['name']:28s} {sh['kind']:9s} {sh['seconds']:5.1f} s  world "
                      f"{st.s['assets'][sh['world']]['name']}  cast {len(sh['cast'])}  fx {len(sh['fx'])}")
        elif sub == "move":
            st.reorder(rest[0], rest[1])
            st.save()
        return
    if cmd == "mod":
        st = Studio(args[0])
        nid = st.mod(args[1], args[2], args[3:])
        st.save()
        print(f"version {nid}" if nid else "nothing changed")
        return
    if cmd in ("undo", "redo"):
        st = Studio(args[0])
        ok = st.h.undo() if cmd == "undo" else st.h.redo()
        st.save()
        print(f"at version {st.h.head}: {st.h.nodes[st.h.head]['label']}" if ok else f"nothing to {cmd}")
        return
    if cmd == "checkout":
        st = Studio(args[0])
        st.h.checkout(args[1])
        st.save()
        print(f"at version {st.h.head}: {st.h.nodes[st.h.head]['label']}")
        return
    if cmd == "log":
        print("\n".join(Studio(args[0]).h.log()))
        return
    if cmd in ("render", "rerender"):
        path = args[0]
        edit = pop(args, "--edit")
        size = pop(args, "--size")
        shots = pop(args, "--shots")
        st = Studio(path)
        if cmd == "rerender":
            shots = args[1]
        st.render(shots.split(",") if shots else None, tuple(int(x) for x in size.split("x")) if size else None, edit)
        if edit:
            print(f"timeline: {edit}")
        return
    sys.exit(__doc__)


if __name__ == "__main__":
    try:
        main(sys.argv[1:])
    except (ValueError, KeyError, FileNotFoundError, IndexError) as e:
        sys.exit(f"studio: {e.args[0] if e.args else e}")
