# SPDX-License-Identifier: GPL-3.0-or-later
# A starting point: the file as it is. Copy this to
# ~/PlayPlay/VapourSynth/NAME.vpy (or the console's state folder's
# vapoursynth folder), change the middle, and it shows in render.scripts.
import os, sys
sys.path.insert(0, "/usr/share/playplay/vapoursynth")
sys.path.insert(0, "/usr/local/share/playplay/vapoursynth")
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from _source import core, open_source, vs

clip = open_source(src)  # noqa: F821  (src comes from vspipe -a)

# ... filters go here ...

clip = core.resize.Bicubic(clip, format=vs.YUV420P8, matrix_s="709")
clip.set_output()
