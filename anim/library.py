#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
"""The master asset library: one place, shared by every studio project, that
holds who and what exists across all the shows, and how each looks.

An entry is an identity (a character, hero, world, effect, sound, prop or
brand), not a file. One identity holds:
- styles: the same likeness drawn many ways ("puppet", "comic", "pixel",
  "photoreal", "logo"...), each a picture, a shader scene, an fx or a sound;
- references: real-world pictures, sounds and clips that it is based on or
  must match;
- lore: dated notes on who it is and what has happened to it, kept in order;
- tags and shows, for browsing; and which studio projects use it.

Studio projects take an identity in a style (`studio.py asset add --from
ID --style S`), keep the link, and can send a new style back (`studio.py
asset publish`). Every studio file that is saved registers itself, so
`library.py browse` lists the assets of every project, and `library.py
sheet ID` prints a reference sheet to brief a writer, an artist or the AI
production team. `export` writes an identity out with a manifest so a game
or any other tool can use it. Every change is a version (history.py).

The library lives in $PLAYPLAY_LIBRARY, or ~/PlayPlay/Library:
library.json (the entries), history.json (every version) and files/ (each
file once, named by its hash).

  library.py add NAME --role ROLE [--tag T]... [--show S]... [--lore TEXT]
  library.py style ID STYLE FILE|--scene NAME|--fx KIND [--note TEXT]
  library.py ref ID FILE [--note TEXT] [--source TEXT]
  library.py lore ID TEXT
  library.py tag ID [--tag T]... [--untag T]... [--show S]... [--alias NAME]...
  library.py find [--role R] [--tag T] [--show S] [--text WORDS]
  library.py sheet ID            a reference sheet: lore, styles, references, where used
  library.py browse [--project NAME] [--role R]   every registered project's assets
  library.py export ID OUT_DIR   files + manifest.json for games and other media
  library.py undo | redo | log
"""
import hashlib, json, os, shutil, sys, time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import history  # noqa: E402

ROLES = ("character", "hero", "world", "background", "effect", "sound", "music", "prop", "brand")
KINDS = {".png": "image", ".jpg": "image", ".jpeg": "image", ".webp": "image", ".bmp": "image",
         ".tif": "image", ".tiff": "image", ".svg": "image",
         ".wav": "audio", ".mp3": "audio", ".flac": "audio", ".ogg": "audio", ".m4a": "audio", ".opus": "audio",
         ".mp4": "video", ".mov": "video", ".mkv": "video", ".webm": "video",
         ".glsl": "scene", ".json": "data", ".txt": "text", ".md": "text"}


def default_root():
    return os.environ.get("PLAYPLAY_LIBRARY") or os.path.join(os.path.expanduser("~"), "PlayPlay", "Library")


def file_kind(path):
    return KINDS.get(os.path.splitext(path)[1].lower(), "file")


class Library:
    def __init__(self, root=None):
        self.root = os.path.abspath(root or default_root())
        os.makedirs(os.path.join(self.root, "files"), exist_ok=True)
        lib, hist = os.path.join(self.root, "library.json"), os.path.join(self.root, "history.json")
        if os.path.exists(lib):
            state = json.load(open(lib))
            self.h = history.History(state, json.load(open(hist)))
        else:
            self.h = history.History({"app": "playplay-library", "version": 1, "identities": {},
                                      "projects": {}, "next": 1})

    @property
    def s(self):
        return self.h.state

    def save(self):
        for name, data in (("library.json", self.s), ("history.json", self.h.to_json())):
            p = os.path.join(self.root, name)
            with open(p + ".new", "w") as f:
                json.dump(data, f, indent=1 if name == "library.json" else None, sort_keys=True)
            os.replace(p + ".new", p)

    # ---- files: each kept once, by its hash ----
    def store(self, path):
        data = open(path, "rb").read()
        sha = hashlib.sha256(data).hexdigest()[:20]
        name = sha + os.path.splitext(path)[1].lower()
        dest = os.path.join(self.root, "files", name)
        if not os.path.exists(dest):
            with open(dest + ".new", "wb") as f:
                f.write(data)
            os.replace(dest + ".new", dest)
        return {"file": "files/" + name, "kind": file_kind(path), "sha": sha, "original": os.path.basename(path)}

    def path(self, rel):
        return os.path.join(self.root, rel)

    # ---- identities ----
    def get(self, ident, st=None):
        st = st or self.s
        if ident in st["identities"]:
            return ident, st["identities"][ident]
        low = ident.lower()
        for iid, e in st["identities"].items():
            if e["name"].lower() == low or low in (a.lower() for a in e.get("aliases", [])):
                return iid, e
        raise KeyError(f"no library entry {ident}")

    def add(self, name, role, tags=(), shows=(), lore=None):
        if role not in ROLES:
            raise ValueError(f"role must be one of {', '.join(ROLES)}")
        out = {}

        def fn(st):
            iid = f"L{st['next']}"
            st["next"] += 1
            st["identities"][iid] = {"name": name, "role": role, "tags": sorted(set(tags)), "shows": sorted(set(shows)),
                                     "aliases": [], "styles": {}, "refs": [], "lore": [], "used_by": []}
            if lore:
                st["identities"][iid]["lore"].append({"date": time.strftime("%Y-%m-%d"), "text": lore})
            out["id"] = iid
        self.h.change(f"Added {role} {name}", fn)
        return out["id"]

    def style(self, ident, style, path=None, scene=None, fx=None, note=None, params=None):
        if path:
            entry = self.store(path)
        elif scene:
            entry = {"kind": "scene", "scene": scene}
            if params:
                entry["param"] = params
        elif fx:
            entry = {"kind": "fx", "fx": fx}
        else:
            raise ValueError("a style needs a file, a scene or an fx kind")
        if note:
            entry["note"] = note

        def fn(st):
            _, e = self.get(ident, st)
            e["styles"][style] = entry
        return self.h.change(f"{self.get(ident)[1]['name']}: {style} style", fn)

    def ref(self, ident, path, note=None, source=None):
        entry = self.store(path)
        if note:
            entry["note"] = note
        if source:
            entry["source"] = source

        def fn(st):
            _, e = self.get(ident, st)
            if not any(r["sha"] == entry["sha"] for r in e["refs"]):
                e["refs"].append(entry)
        return self.h.change(f"{self.get(ident)[1]['name']}: reference {entry['original']}", fn)

    def lore(self, ident, text):
        def fn(st):
            self.get(ident, st)[1]["lore"].append({"date": time.strftime("%Y-%m-%d"), "text": text})
        return self.h.change(f"{self.get(ident)[1]['name']}: lore", fn)

    def tag(self, ident, tags=(), untag=(), shows=(), aliases=()):
        def fn(st):
            e = self.get(ident, st)[1]
            e["tags"] = sorted((set(e["tags"]) | set(tags)) - set(untag))
            e["shows"] = sorted(set(e["shows"]) | set(shows))
            e["aliases"] = sorted(set(e["aliases"]) | set(aliases))
        return self.h.change(f"Tagged {self.get(ident)[1]['name']}", fn)

    def find(self, role=None, tag=None, show=None, text=None):
        out = []
        for iid, e in sorted(self.s["identities"].items(), key=lambda kv: int(kv[0][1:])):
            if role and e["role"] != role or tag and tag not in e["tags"] or show and show not in e["shows"]:
                continue
            if text:
                blob = " ".join([e["name"], *e["aliases"], *e["tags"], *e["shows"],
                                 *(x["text"] for x in e["lore"]), *e["styles"]]).lower()
                if not all(w in blob for w in text.lower().split()):
                    continue
            out.append((iid, e))
        return out

    # ---- projects ----
    def register(self, studio_path, title, uses=()):
        """Note a studio project (called when one is saved) and which identities it uses."""
        studio_path = os.path.abspath(studio_path)
        known = self.s["projects"].get(studio_path)
        uses = sorted(set(uses))
        if known and known["title"] == title and known.get("uses", []) == uses and \
                all(studio_path in self.s["identities"][u]["used_by"] for u in uses if u in self.s["identities"]):
            return None

        def fn(st):
            st["projects"][studio_path] = {"title": title, "uses": uses}
            for iid, e in st["identities"].items():
                if iid in uses and studio_path not in e["used_by"]:
                    e["used_by"].append(studio_path)
                elif iid not in uses and studio_path in e["used_by"]:
                    e["used_by"].remove(studio_path)
        return self.h.change(f"Project {title} uses {len(uses)} library entries", fn)

    def browse(self, project=None, role=None):
        """Every asset of every registered project that still exists."""
        import zipfile
        out = []
        for path, p in sorted(self.s["projects"].items()):
            if project and project.lower() not in (p["title"].lower(), os.path.basename(path).lower()):
                continue
            try:
                with zipfile.ZipFile(path) as z:
                    st = json.loads(z.read("studio.json"))
            except (OSError, KeyError, zipfile.BadZipFile):
                continue
            for aid, a in st["assets"].items():
                if role and a["role"] != role:
                    continue
                worlds = [st["assets"][w]["name"] for w in a.get("worlds", []) if w in st["assets"]]
                out.append({"project": p["title"], "path": path, "asset": aid, "name": a["name"], "role": a["role"],
                            "tags": a.get("tags", []), "worlds": worlds, "identity": a.get("identity")})
        return out

    # ---- reference sheet and export ----
    def sheet(self, ident):
        iid, e = self.get(ident)
        lines = [f"{e['name']} ({e['role']}, {iid})"]
        if e["aliases"]:
            lines.append("Also called: " + ", ".join(e["aliases"]))
        if e["shows"]:
            lines.append("Shows: " + ", ".join(e["shows"]))
        if e["tags"]:
            lines.append("Tags: " + ", ".join(e["tags"]))
        if e["lore"]:
            lines.append("Lore:")
            lines += [f"  {x['date']}  {x['text']}" for x in e["lore"]]
        if e["styles"]:
            lines.append("Styles:")
            for name, s in sorted(e["styles"].items()):
                what = s.get("original") or s.get("scene") or s.get("fx")
                lines.append(f"  {name}: {s['kind']} {what}" + (f"  ({s['note']})" if s.get("note") else ""))
        if e["refs"]:
            lines.append("References:")
            for r in e["refs"]:
                extra = "; ".join(x for x in (r.get("note"), r.get("source") and "from " + r["source"]) if x)
                lines.append(f"  {r['kind']} {r['original']}" + (f"  ({extra})" if extra else ""))
        if e["used_by"]:
            lines.append("Used in: " + ", ".join(self.s["projects"].get(p, {}).get("title", os.path.basename(p))
                                                 for p in e["used_by"]))
        return lines

    def export(self, ident, out):
        """Write an identity's files and a manifest.json that any game engine or tool can read."""
        iid, e = self.get(ident)
        os.makedirs(out, exist_ok=True)
        man = {"app": "playplay-library-export", "version": 1, "id": iid, "name": e["name"], "role": e["role"],
               "tags": e["tags"], "shows": e["shows"], "aliases": e["aliases"], "lore": e["lore"],
               "styles": {}, "refs": []}

        def copy_out(entry, prefix):
            entry = dict(entry)
            if "file" in entry:
                name = f"{prefix}{os.path.splitext(entry['file'])[1]}"
                shutil.copyfile(self.path(entry["file"]), os.path.join(out, name))
                entry["file"] = name
            return entry
        for name, s in e["styles"].items():
            man["styles"][name] = copy_out(s, f"style-{safe(name)}")
        for i, r in enumerate(e["refs"]):
            man["refs"].append(copy_out(r, f"ref-{i + 1}"))
        with open(os.path.join(out, "manifest.json"), "w") as f:
            json.dump(man, f, indent=1)
        return man


def safe(name):
    return "".join(c if c.isalnum() or c in "-_" else "-" for c in name.lower())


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
    cmd, args = argv[0], list(argv[1:])
    lib = Library(pop(args, "--library"))
    if cmd == "add":
        print(lib.add(args[0], pop(args, "--role", "character"), pop_all(args, "--tag"), pop_all(args, "--show"),
                      pop(args, "--lore")))
    elif cmd == "style":
        scene, fx, note, param = pop(args, "--scene"), pop(args, "--fx"), pop(args, "--note"), pop(args, "--param")
        lib.style(args[0], args[1], args[2] if len(args) > 2 else None, scene, fx, note,
                  [float(x) for x in param.split(",")] if param else None)
    elif cmd == "ref":
        note, source = pop(args, "--note"), pop(args, "--source")
        lib.ref(args[0], args[1], note, source)
    elif cmd == "lore":
        lib.lore(args[0], " ".join(args[1:]))
    elif cmd == "tag":
        lib.tag(args[0], pop_all(args, "--tag"), pop_all(args, "--untag"), pop_all(args, "--show"),
                pop_all(args, "--alias"))
    elif cmd == "find":
        for iid, e in lib.find(pop(args, "--role"), pop(args, "--tag"), pop(args, "--show"), pop(args, "--text")):
            print(f"{iid:5s} {e['role']:10s} {e['name']:22s} styles: {', '.join(sorted(e['styles'])) or '-'}"
                  f"  refs: {len(e['refs'])}  tags: {', '.join(e['tags']) or '-'}")
        return
    elif cmd == "sheet":
        print("\n".join(lib.sheet(args[0])))
        return
    elif cmd == "browse":
        for a in lib.browse(pop(args, "--project"), pop(args, "--role")):
            link = f"  = library {a['identity']['id']} ({a['identity']['style']})" if a["identity"] else ""
            print(f"{a['project'][:20]:20s} {a['asset']:5s} {a['role']:10s} {a['name']:20s}"
                  f" {', '.join(a['tags']) or '-'}{'  worlds: ' + ', '.join(a['worlds']) if a['worlds'] else ''}{link}")
        return
    elif cmd == "export":
        man = lib.export(args[0], args[1])
        print(f"wrote {len(man['styles'])} styles and {len(man['refs'])} references to {args[1]}")
        return
    elif cmd in ("undo", "redo"):
        ok = lib.h.undo() if cmd == "undo" else lib.h.redo()
        print(f"at version {lib.h.head}: {lib.h.nodes[lib.h.head]['label']}" if ok else f"nothing to {cmd}")
    elif cmd == "log":
        print("\n".join(lib.h.log()))
        return
    else:
        sys.exit(__doc__)
    lib.save()


if __name__ == "__main__":
    try:
        main(sys.argv[1:])
    except (ValueError, KeyError, FileNotFoundError, IndexError) as e:
        sys.exit(f"library: {e.args[0] if e.args else e}")
