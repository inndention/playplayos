# SPDX-License-Identifier: GPL-3.0-or-later
# Interlaced to progressive at double rate (59.94i becomes 59.94p): a
# simple bob that needs no extra plugins. Top field first; change tff
# for bottom-field-first sources (most DV).
import os, sys
sys.path.insert(0, "/usr/share/playplay/vapoursynth")
sys.path.insert(0, "/usr/local/share/playplay/vapoursynth")
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from _source import core, open_source, vs

clip = open_source(src)  # noqa: F821
clip = core.resize.Bob(clip, filter="bicubic", tff=True)
clip = core.resize.Bicubic(clip, format=vs.YUV420P8)
clip.set_output()
