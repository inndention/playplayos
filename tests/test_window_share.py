# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
# playplay-window-share without a desktop: finding the cameras, keeping the
# shares, and the GStreamer line it starts.
import os
import stat
import sys
import tempfile
from importlib.machinery import SourceFileLoader
from importlib.util import module_from_spec, spec_from_loader

sys.dont_write_bytecode = True  # nothing written beside the tool
tool = sys.argv[1]
root = tempfile.mkdtemp()
sysfs = os.path.join(root, "sys")
for node, label in [("video40", "PlayPlay Out 1"), ("video44", "PlayPlay Window 1"),
                    ("video45", "PlayPlay Window 2"), ("video0", "USB Camera"), ("videoX", "PlayPlay Window 9")]:
    os.makedirs(os.path.join(sysfs, node))
    with open(os.path.join(sysfs, node, "name"), "w") as f:
        f.write(label + "\n")
os.environ["PLAYPLAY_V4L_SYS"] = sysfs
os.environ["PLAYPLAY_V4L_DEV"] = "/dev"
os.environ["XDG_CONFIG_HOME"] = os.path.join(root, "cfg")
loader = SourceFileLoader("window_share", tool)
ws = module_from_spec(spec_from_loader("window_share", loader))
loader.exec_module(ws)

failed = 0


def check(ok, what):
    global failed
    if not ok:
        print("CHECK failed:", what)
        failed += 1


check(ws.cameras() == {1: "/dev/video44", 2: "/dev/video45"}, "only the PlayPlay Window cameras")
check(ws.free_slot([]) == 1 and ws.free_slot([{"slot": 1}]) == 2, "the next free camera")
check(ws.free_slot([{"slot": 1}, {"slot": 2}]) is None, "none free")
ws.save([{"slot": 1, "kind": "window", "token": "t"}])
check(ws.load() == [{"slot": 1, "kind": "window", "token": "t"}], "shares are kept")
check(stat.S_IMODE(os.stat(ws.CONF).st_mode) == 0o600, "the share file is the user's alone")
line = ws.pipeline(7, 42, "/dev/video44")
check(line[:3] == ["gst-launch-1.0", "-q", "pipewiresrc"] and "fd=7" in line and "path=42" in line, "the source")
check(line[-2:] == ["device=/dev/video44", "sync=false"] and "format=UYVY" in line[-5], "the camera end")
with open(ws.CONF, "w") as f:
    f.write("not json")
check(ws.load() == [], "a broken file is no shares")
print("failed" if failed else "ok")
sys.exit(1 if failed else 0)
