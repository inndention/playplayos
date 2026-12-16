# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
#
# Opens the file PlayPlay hands a VapourSynth script. The render queue runs
#   vspipe -c y4m -a src=FILE SCRIPT.vpy -
# so the file's path arrives as the global `src`. This tries the source
# plugins Debian and most VapourSynth installs have, best first.
import vapoursynth as vs

core = vs.core


def open_source(path):
    if isinstance(path, bytes):
        path = path.decode("utf-8")
    tried = []
    for ns, fn in (("bs", "VideoSource"), ("lsmas", "LWLibavSource"), ("ffms2", "Source")):
        plugin = getattr(core, ns, None)
        if plugin is None:
            tried.append(ns)
            continue
        return getattr(plugin, fn)(path)
    raise vs.Error("no source plugin for video files (tried " + ", ".join(tried) + "): install "
                   "vapoursynth-bestsource, vapoursynth-lsmash or vapoursynth-ffms2")
