#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
#
# Every test the image's self-test runs has to be installed into the image,
# or the self-test fails on the box with "No such file or directory".
import re
import sys

sys.dont_write_bytecode = True
root = sys.argv[1]

with open(root + "/tools/run-selftest.sh", encoding="utf-8") as f:
    script = f.read()
m = re.search(r"^for t in ([^;]+); do", script, re.M)
assert m, "run-selftest.sh has no test loop"
wanted = m.group(1).split()

with open(root + "/CMakeLists.txt", encoding="utf-8") as f:
    cmake = f.read()
installed = set()
for block in re.findall(r"install\(TARGETS([^)]*)RUNTIME", cmake):
    installed.update(w for w in block.split() if w.startswith("test_"))

missing = [t for t in wanted if t not in installed]
if missing:
    print("run by the self-test but not installed:", " ".join(missing))
    sys.exit(1)
print("ok")
