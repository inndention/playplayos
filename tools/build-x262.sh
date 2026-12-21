#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
#
# Builds x262 (MPEG-2) with the PlayPlay OS patches into a private prefix, as
# a static, position-independent library. Debian's libx264 has the same name,
# so PlayPlay OS links this one statically and never installs it system-wide.
#
#   tools/build-x262.sh <prefix> [build-dir]
#
# Then configure PlayPlay OS with -DPLAYPLAY_X262_PREFIX=<prefix>.
set -eu

here=$(cd "$(dirname "$0")/.." && pwd)
prefix=${1:?usage: build-x262.sh <prefix> [build-dir]}
work=${2:-${TMPDIR:-/tmp}/playplay-x262}
src=$here/third_party/x262/upstream

if [ ! -f "$src/x264.h" ]; then
    echo "x262 source missing: run 'git submodule update --init third_party/x262/upstream'" >&2
    exit 1
fi

rm -rf "$work"
mkdir -p "$work/src" "$work/build"
# Copy the pinned source so the submodule itself stays untouched.
(cd "$src" && tar --exclude=.git -cf - .) | (cd "$work/src" && tar -xf -)
for p in "$here"/third_party/x262/patches/*.patch; do
    echo "applying $(basename "$p")"
    patch -d "$work/src" -p1 --no-backup-if-mismatch --quiet < "$p"
done

cd "$work/build"
"$work/src/configure" \
    --prefix="$prefix" \
    --enable-mpeg2 --enable-static --disable-cli --enable-pic \
    --bit-depth=8 --chroma-format=all \
    --disable-opencl --disable-lavf --disable-swscale --disable-ffms \
    --disable-gpac --disable-lsmash
make -j"$(nproc)"
make checkasm
./checkasm8
# An inherited DESTDIR (mkosi sets one) would put the prefix inside the image.
make install-lib-static DESTDIR=
grep -Eq '#define X264_MPEG2 +1' "$prefix/include/x264_config.h"
echo "x262 installed to $prefix"
