#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
#
# Lays out an FFmpeg 9 build (from tools/build-ffmpeg.sh) as a tree to add to
# the disk image: the tools and libraries in /usr/lib/playplay/ffmpeg with
# their licences, and ffmpeg and ffprobe linked into /usr/local/bin, which
# comes before /usr/bin on the PATH. Debian's FFmpeg 7.1 stays in /usr/bin
# for anything that names it.
#
#   tools/stage-ffmpeg.sh <ffmpeg-dest> <tree>
set -eu

src=${1:?usage: stage-ffmpeg.sh <ffmpeg-dest> <tree>}
tree=${2:?usage: stage-ffmpeg.sh <ffmpeg-dest> <tree>}
dir=$tree/usr/lib/playplay/ffmpeg

rm -rf "$tree"
mkdir -p "$dir" "$tree/usr/local/bin"
cp -a "$src/bin" "$src/lib" "$dir/"
cp "$src/COPYING.GPLv3" "$src/LICENSE.whisper.cpp" "$dir/"
for t in ffmpeg ffprobe; do
    test -x "$dir/bin/$t"
    ln -s "../../lib/playplay/ffmpeg/bin/$t" "$tree/usr/local/bin/$t"
done
