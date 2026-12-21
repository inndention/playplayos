#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
"""Scan the tree and the whole git history for things that must never go public.

Built-in checks: private keys, common API token shapes, passwords in config,
and Tailscale (100.64.0.0/10) and private LAN addresses.

Station-specific words (station call signs, host names, domains, people)
are listed one per line in .scrub-deny.local, which is git-ignored so the list
itself is never published. Lines starting with # are comments.

usage: scrub_scan.py [--history] [--deny FILE]
Exit status 1 if anything is found.
"""
import argparse
import pathlib
import re
import subprocess
import sys

PATTERNS = {
    "private key": re.compile(r"-----BEGIN [A-Z ]*PRIVATE KEY-----"),
    "github token": re.compile(r"\bgh[pousr]_[A-Za-z0-9]{36,}\b"),
    "openai-style key": re.compile(r"\bsk-[A-Za-z0-9_-]{20,}\b"),
    "google api key": re.compile(r"\bAIza[0-9A-Za-z_-]{35}\b"),
    "aws access key": re.compile(r"\bAKIA[0-9A-Z]{16}\b"),
    "slack token": re.compile(r"\bxox[abprs]-[A-Za-z0-9-]{10,}\b"),
    "tailscale auth key": re.compile(r"\btskey-[A-Za-z0-9-]{10,}\b"),
    "password assignment": re.compile(r"(?i)\b(pass(word)?|pwd|secret|token)\s*[=:]\s*['\"][^'\"\s]{6,}['\"]"),
    "tailscale address": re.compile(r"\b100\.(6[4-9]|[7-9][0-9]|1[01][0-9]|12[0-7])\.\d{1,3}\.\d{1,3}\b"),
    "private LAN address": re.compile(r"\b(10\.\d{1,3}\.\d{1,3}\.\d{1,3}|192\.168\.\d{1,3}\.\d{1,3}|172\.(1[6-9]|2\d|3[01])\.\d{1,3}\.\d{1,3})\b"),
}

# Files that legitimately describe the patterns above.
SELF = {"tools/scrub_scan.py"}


def load_deny(path: pathlib.Path):
    if not path.exists():
        return []
    words = []
    for line in path.read_text().splitlines():
        line = line.strip()
        if line and not line.startswith("#"):
            words.append(re.compile(re.escape(line), re.IGNORECASE))
    return words


def scan_text(name: str, text: str, deny, hits, path: str = ""):
    if (path or name) in SELF:
        return
    for lineno, line in enumerate(text.splitlines(), 1):
        for label, rx in PATTERNS.items():
            if rx.search(line):
                hits.append(f"{name}:{lineno}: {label}")
        for rx in deny:
            if rx.search(line):
                hits.append(f"{name}:{lineno}: denied word ({rx.pattern})")


def git(root, *args):
    return subprocess.run(["git", *args], cwd=root, check=True, capture_output=True, text=True,
                          errors="replace").stdout


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--history", action="store_true", help="also scan every commit in git history")
    ap.add_argument("--deny", default=".scrub-deny.local")
    ap.add_argument("root", nargs="?", default=".")
    a = ap.parse_args()
    root = pathlib.Path(a.root).resolve()
    deny = load_deny(root / a.deny)
    hits = []

    for rel in git(root, "ls-files").splitlines():
        p = root / rel
        if p.is_file() and p.stat().st_size < 5_000_000:
            scan_text(rel, p.read_text(errors="replace"), deny, hits)

    if a.history:
        for commit in git(root, "rev-list", "--all").split():
            for entry in git(root, "ls-tree", "-r", commit).splitlines():
                meta, rel = entry.split("\t", 1)
                if meta.split()[1] != "blob":
                    continue  # submodules are scanned in their own repositories
                blob = git(root, "show", f"{commit}:{rel}")
                scan_text(f"{commit[:10]}:{rel}", blob, deny, hits, rel)
            scan_text(f"{commit[:10]}:message", git(root, "log", "-1", "--format=%B", commit), deny, hits)

    for h in sorted(set(hits)):
        print(h)
    print(f"{'FAIL' if hits else 'ok'}: {len(set(hits))} finding(s); "
          f"{len(deny)} local deny word(s) loaded{'' if deny else ' (none: create .scrub-deny.local)'}")
    return 1 if hits else 0


if __name__ == "__main__":
    sys.exit(main())
