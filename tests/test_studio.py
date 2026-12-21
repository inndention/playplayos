#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
"""PlayPlay Studio: the undo tree, studio files, the asset bucket and its
worlds, the master library, and renders handed to Star Edit as a timeline.

The history, bucket and library checks are plain Python and always run.
Rendering needs moderngl, numpy, ffmpeg and OpenGL 3.3 (xvfb-run on a box
with no display); without them that part reports a skip, unless --require.

  test_studio.py [--require] SOURCE_DIR
"""
import json, os, shutil, sys, tempfile, zipfile

sys.dont_write_bytecode = True
args = [a for a in sys.argv[1:] if a != "--require"]
require = "--require" in sys.argv
root = args[0] if args else os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
sys.path.insert(0, os.path.join(root, "anim"))
tmp = tempfile.mkdtemp(prefix="test-studio-")
os.environ["PLAYPLAY_LIBRARY"] = os.path.join(tmp, "library")
import history, library, studio  # noqa: E402

failures = []


def check(ok, what):
    if not ok:
        failures.append(what)


# ---- the undo tree ----
h = history.History({"a": 1, "list": [1, 2], "d": {"x": 1}})
v1 = h.change("one", lambda s: s.update(a=2))
v2 = h.change("two", lambda s: s["list"].append(3))
check(h.state == {"a": 2, "list": [1, 2, 3], "d": {"x": 1}}, "history: changes didn't apply")
check(h.change("nothing", lambda s: None) is None, "history: a change that changes nothing made a version")
h.undo()
check(h.state["list"] == [1, 2], "history: undo didn't take the last change back")
v3 = h.change("branch", lambda s: s["d"].pop("x"))
check(h.state == {"a": 2, "list": [1, 2], "d": {}}, "history: a change after undo went wrong")
check(v2 in h.nodes, "history: a change after undo threw the old branch away")
h.checkout(v2)
check(h.state == {"a": 2, "list": [1, 2, 3], "d": {"x": 1}}, "history: checkout of the old branch is wrong")
h.checkout(v3)
check(h.state["d"] == {}, "history: checkout back to the new branch is wrong")
while h.undo():
    pass
check(h.state == {"a": 1, "list": [1, 2], "d": {"x": 1}}, "history: undo all the way isn't the start")
h.redo()
check(h.state["a"] == 2, "history: redo didn't step forward")
h2 = history.History(h.state, json.loads(json.dumps(h.to_json())))
h2.checkout(v2)
check(h2.state["list"] == [1, 2, 3], "history: a saved history doesn't replay")
log = "\n".join(h.log())
check("one" in log and "branch" in log and "*" in log, "history: the log is missing versions or the current mark")

# ---- a studio file: the bucket, worlds, shots and changes ----
png = os.path.join(tmp, "cut.png")
with open(png, "wb") as f:   # a tiny real PNG (2x2 RGBA)
    import struct, zlib
    raw = b"".join(b"\x00" + bytes([200, 40, 40, 255] * 2) for _ in range(2))
    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)
    f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 2, 2, 8, 6, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b""))
wav = os.path.join(tmp, "zap.wav")
with open(wav, "wb") as f:
    f.write(b"RIFF\x24\x00\x00\x00WAVEfmt \x10\x00\x00\x00\x01\x00\x01\x00\x44\xac\x00\x00\x88\x58\x01\x00"
            b"\x02\x00\x10\x00data\x00\x00\x00\x00")

path = os.path.join(tmp, "show.ppstudio")
st = studio.Studio.create(path, "Test show", 160, 90, 12)
w1 = st.add_asset("world", "Arch", scene="film_shot", tags=["dusk"])
w2 = st.add_asset("world", "Valley", path=png)
w3 = st.add_asset("world", "City", scene="city_dusk")
hero = st.add_asset("hero", "Vixen", path=png, tags=["robot"], worlds=[w2, w3])
snd = st.add_asset("sound", "Zap", path=wav, worlds=[w2, w3], tags=["electric"])
fx = st.add_asset("effect", "sparks", fx="sparks", worlds=[w2, w3])
check([a for a, _ in st.find(world=w3, role="hero")] == [hero], "bucket: a hero isn't found in its second world")
check({a for a, _ in st.find(world=w2)} == {w2, hero, snd, fx}, "bucket: a world doesn't list its members")
check([a for a, _ in st.find(tag="electric")] == [snd], "bucket: a tag search is wrong")
try:
    st.add_asset("character", "Nobody", path=png, worlds=[hero])
    failures.append("bucket: an asset joined something that isn't a world")
except ValueError:
    pass
st.tag(hero, ["host"], [], [w1], [w3])
check(st.s["assets"][hero]["worlds"] == sorted([w1, w2]) and "host" in st.s["assets"][hero]["tags"],
      "bucket: tagging didn't join and leave worlds")
s1 = st.add_shot(w1, "Arch reveal", 1.0)
s2 = st.add_shot(w2, "Valley", 1.0, cast=[hero])
check(st.shot(st.s, s1)["kind"] == "scene" and st.shot(st.s, s2)["kind"] == "parallax", "shots: wrong kinds")
try:
    st.add_shot(w3, "City", 1.0, cast=[hero])
    failures.append("shots: a cast member was put in a world they aren't in")
except ValueError:
    pass
key0 = st.shot_key(st.shot(st.s, s1))
st.mod(s1, "push", [])
st.mod(s1, "regrade", ["warmer"])
check(st.shot(st.s, s1)["film"].get("gain") == studio.GRADES["warmer"]["gain"], "mods: regrade didn't set the grade")
check(st.shot_key(st.shot(st.s, s1)) != key0, "mods: a change didn't change the render key")
st.h.undo()
st.mod(s1, "regrade", ["cooler"])            # a branch
st.mod(s2, "fx", ["sparks", "0.1", "0.1", "0.3", "0.3"])
check(len(st.shot(st.s, s2)["fx"]) == 1, "mods: fx wasn't added")
st.tag(hero, [], ["host"])                   # names and tags don't change pictures
k2 = st.shot_key(st.shot(st.s, s2))
st.tag(hero, ["host"])
check(st.shot_key(st.shot(st.s, s2)) == k2, "mods: a tag change made the shot render again")
st.save(library=False)
again = studio.Studio(path)
check(again.s == st.s and again.h.head == st.h.head, "studio file: didn't load back the same")
check(set(again.files) == set(st.files) and len(again.files) == 3, "studio file: asset files missing")
with zipfile.ZipFile(path) as z:
    check({"studio.json", "history.json"} <= set(z.namelist()), "studio file: wrong layout")

# ---- the master library ----
lib = library.Library()
gid = lib.add("Gary", "character", ["robot"], ["No Humans TV"], "Hosts the late block.")
lib.style(gid, "puppet", png)
lib.style(gid, "shader", scene="city_dusk")
lib.ref(gid, png, "the real CRT", "prop shelf")
lib.ref(gid, png)                            # the same file again: kept once
lib.lore(gid, "Hates being called a TV.")
lib.tag(gid, aliases=["G-Bot"])
lib.save()
lib = library.Library()
check(lib.get("g-bot")[0] == gid, "library: an alias doesn't find the entry")
e = lib.s["identities"][gid]
check(set(e["styles"]) == {"puppet", "shader"} and len(e["refs"]) == 1 and len(e["lore"]) == 2,
      "library: styles, references or lore are wrong")
check(os.path.exists(lib.path(e["styles"]["puppet"]["file"])), "library: a style's file wasn't stored")
check([i for i, _ in lib.find(text="late block")] == [gid], "library: text search misses the lore")
st = studio.Studio(path)
linked = st.add_from_library("Gary", "puppet", worlds=[w2], lib=lib)
check(st.s["assets"][linked]["identity"] == {"id": gid, "style": "puppet"}, "library: the asset lost its link")
vid = st.publish(hero, "puppet", shows=["No Humans TV"], lib=lib)
st.save()
lib = library.Library()
check(lib.s["identities"][vid]["name"] == "Vixen", "library: publishing didn't make an entry")
check(path in lib.s["identities"][gid]["used_by"], "library: the project isn't listed as using Gary")
names = {(a["project"], a["name"]) for a in lib.browse()}
check(("Test show", "Valley") in names, "library: browse doesn't list the project's assets")
sheet = "\n".join(lib.sheet(gid))
check("Hates being called a TV." in sheet and "Used in: Test show" in sheet, "library: the sheet is incomplete")
out = os.path.join(tmp, "export")
man = lib.export(gid, out)
check(json.load(open(os.path.join(out, "manifest.json")))["name"] == "Gary" and
      all(os.path.exists(os.path.join(out, s["file"])) for s in man["styles"].values() if "file" in s),
      "library: export is missing files")
lib.undo() if hasattr(lib, "undo") else lib.h.undo()
check(len(lib.h.nodes) > 5, "library: no history")
print(f"history, bucket, library: {len(failures)} problem(s)")

# ---- rendering and the Star Edit timeline ----
try:
    import pp_anim
    r = pp_anim.Renderer()
    del r
    can_render = shutil.which("ffmpeg") is not None
except Exception as e:  # no moderngl, driver or display
    can_render = False
    print(f"skip rendering: no OpenGL 3.3 here ({type(e).__name__}: {e})")
if can_render:
    st = studio.Studio(path)
    edit = os.path.join(tmp, "show.starproj")
    files = st.render(size=(160, 90), edit=edit, log=lambda *a: None)
    check(len(files) == 2 and all(os.path.getsize(f) > 0 for f in files.values()), "render: missing videos")
    with zipfile.ZipFile(edit) as z:
        proj = json.loads(z.read("project.json"))
    v1 = proj["tracks"][0]["clips"]
    check([c["scene"]["shot"] for c in v1] == [s1, s2] and v1[1]["start"] == v1[0]["length"],
          "timeline: shots aren't laid out in order on V1")
    check(any("before render" in n["tags"] for n in studio.Studio(path).h.nodes.values()),
          "render: the project wasn't saved before rendering")
    # An editor trims the second clip; a change re-renders only that shot and keeps the trim.
    v1[1]["length"] = 500_000
    with zipfile.ZipFile(edit, "w") as z:
        z.writestr("project.json", json.dumps(proj))
    st.mod(s2, "relight", ["0.2"])
    again = st.render([s2], (160, 90), edit, log=lambda *a: None)
    with zipfile.ZipFile(edit) as z:
        proj2 = json.loads(z.read("project.json"))
    c = proj2["tracks"][0]["clips"][1]
    check(c["length"] == 500_000 and [m["path"] for m in proj2["media"] if m["id"] == c["media"]] == [again[s2]],
          "timeline: a re-render lost the trim or kept the old picture")
    check(proj2["tracks"][0]["clips"][0]["media"] == v1[0]["media"], "timeline: an unchanged shot was replaced")
    check(any("Re-render" in m["label"] for m in proj2["markers"]), "timeline: no marker for the re-render")
    st.add_shot(w2, "Late shot", 0.5)
    st.render(size=(160, 90), edit=edit, log=lambda *a: None)
    with zipfile.ZipFile(edit) as z:
        check(len(json.loads(z.read("project.json"))["tracks"][0]["clips"]) == 3,
              "timeline: a new shot wasn't added to the end")
    print("render and timeline checked")
elif require:
    failures.append("rendering was required but can't run here")

shutil.rmtree(tmp, ignore_errors=True)
for f in failures:
    print("FAIL", f)
print("ok" if not failures else f"{len(failures)} failure(s)")
sys.exit(1 if failures else 0)
