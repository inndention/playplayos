# SPDX-License-Identifier: GPL-3.0-or-later
# Upscales SD or 720p to 1920x1080 with Spline36, keeping the shape
# (pillarboxed when the picture is narrower). Progressive sources.
import os, sys
sys.path.insert(0, "/usr/share/playplay/vapoursynth")
sys.path.insert(0, "/usr/local/share/playplay/vapoursynth")
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from _source import core, open_source, vs

W, H = 1920, 1080
clip = open_source(src)  # noqa: F821
sar = clip.get_frame(0).props.get("_SARNum", 1) / max(1, clip.get_frame(0).props.get("_SARDen", 1))
dar = clip.width * sar / clip.height
w = min(W, int(round(H * dar / 2)) * 2)
clip = core.resize.Spline36(clip, width=w, height=H, format=vs.YUV420P8, matrix_s="709")
if w < W:
    pad = (W - w) // 2
    clip = core.std.AddBorders(clip, left=pad, right=W - w - pad, color=[16, 128, 128])
clip = core.std.SetFrameProps(clip, _SARNum=1, _SARDen=1)
clip.set_output()
