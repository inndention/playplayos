#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
"""Fail if a source file is missing its SPDX licence line.

Every C, C++, CMake, Python and shell file must say
'SPDX-License-Identifier: GPL-3.0-or-later' in its first five lines.
"""
import pathlib
import subprocess
import sys

EXTS = {".c", ".h", ".cpp", ".hpp", ".cc", ".py", ".sh", ".cmake", ".glsl"}
NAMES = {"CMakeLists.txt"}
TAG = "SPDX-License-Identifier: GPL-3.0-or-later"


def tracked_files(root: pathlib.Path):
    try:
        out = subprocess.run(["git", "ls-files"], cwd=root, check=True, capture_output=True, text=True)
        return [root / p for p in out.stdout.splitlines()]
    except (OSError, subprocess.CalledProcessError):
        return [p for p in root.rglob("*") if p.is_file() and ".git" not in p.parts]


def main() -> int:
    root = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else ".").resolve()
    missing = []
    for path in tracked_files(root):
        if path.suffix not in EXTS and path.name not in NAMES:
            continue
        if "build" in path.relative_to(root).parts[:1]:
            continue
        head = path.read_text(errors="replace").splitlines()[:5]
        if not any(TAG in line for line in head):
            missing.append(path.relative_to(root))
    for p in missing:
        print(f"missing SPDX line: {p}")
    print(f"{'FAIL' if missing else 'ok'}: {len(missing)} file(s) without a GPL-3.0-or-later SPDX line")
    return 1 if missing else 0


if __name__ == "__main__":
    sys.exit(main())
