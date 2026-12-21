#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
#
# Lays out a TSDuck build (from tools/build-tsduck.sh) as a tree to add to the
# disk image: the tools, their libraries and data files in /usr/lib/tsduck,
# with TSDuck's own BSD-2-Clause licence beside them, and every tool linked
# into /usr/bin. The tools find their libraries through RUNPATH=$ORIGIN.
#
#   tools/stage-tsduck.sh <tsduck-dest> <tree>
set -eu

src=${1:?usage: stage-tsduck.sh <tsduck-dest> <tree>}
tree=${2:?usage: stage-tsduck.sh <tsduck-dest> <tree>}
lib=$tree/usr/lib/tsduck

rm -rf "$tree"
mkdir -p "$lib" "$tree/usr/bin"
for f in "$src"/bin/*; do
    case $(basename "$f") in
        objs-*|include|*.a) continue ;;
    esac
    cp -a "$f" "$lib/"
done
cp "$src/LICENSE.txt" "$lib/LICENSE.txt"
for f in "$lib"/ts*; do
    case $f in *.names|*.xml) continue ;; esac
    if [ -f "$f" ] && [ -x "$f" ]; then
        ln -s "../lib/tsduck/$(basename "$f")" "$tree/usr/bin/$(basename "$f")"
    fi
done
test -x "$lib/tsp" && test -x "$lib/tsanalyze" && test -f "$lib/libtsduck.so"
