#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
"""Which No Humans TV episodes a CI run renders (.github/workflows/episode.yml).

By hand (ASKED set): that one episode. On a push: every episode script the
push changed, and every episode of a show whose scene.json changed; a change
to the workflow alone renders the newest episode of each show. Prints
`episodes=<JSON list>` for $GITHUB_OUTPUT.
"""
import json
import os
import pathlib
import re
import subprocess
import sys

PACK = pathlib.Path("show/pack")
EP = re.compile(r"^show/pack/[^/]+/ep[^/]*\.json$")


def changed(before: str) -> list[str]:
    zero = not before or set(before) == {"0"}
    cmd = ["git", "diff", "--name-only", "HEAD~1", "HEAD"] if zero else ["git", "diff", "--name-only", before, "HEAD"]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        return []
    return [line.strip() for line in r.stdout.splitlines() if line.strip()]


def episodes_of(show: pathlib.Path) -> list[str]:
    return sorted(str(p) for p in show.glob("ep*.json"))


def pick(asked: str, files: list[str]) -> list[str]:
    if asked:
        return [asked] if EP.match(asked) and pathlib.Path(asked).is_file() else []
    out: set[str] = set()
    for f in files:
        if EP.match(f) and pathlib.Path(f).is_file():
            out.add(f)
        elif f.startswith("show/pack/") and f.endswith("/scene.json"):
            out.update(episodes_of(pathlib.Path(f).parent))
        elif f == ".github/workflows/episode.yml":
            for show in sorted(p for p in PACK.iterdir() if p.is_dir()):
                eps = episodes_of(show)
                if eps:
                    out.add(eps[-1])
    return sorted(out)


def main() -> int:
    eps = pick(os.environ.get("ASKED", ""), changed(os.environ.get("BEFORE", "")))
    print("episodes=" + json.dumps(eps))
    return 0


if __name__ == "__main__":
    sys.exit(main())
