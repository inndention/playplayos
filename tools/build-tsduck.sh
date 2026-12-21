#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
#
# Builds TSDuck (BSD-2-Clause), the transport stream analyser that checks the
# ATSC mux in CI, from a pinned release. "nodep" leaves out every optional
# library, and with it DekTec's closed DTAPI, which TSDuck would otherwise
# download: nothing closed is fetched or built.
#
#   tools/build-tsduck.sh <dest>
#
# The tools and libraries land in <dest>/bin; run them with
# LD_LIBRARY_PATH=<dest>/bin.
set -eu

dest=${1:?usage: build-tsduck.sh <dest>}
tag=v3.46-5001
commit=ade941832de5c0d240a6d2bdc598abfc9a4c9cc9
work=${TMPDIR:-/tmp}/playplay-tsduck

rm -rf "$work"
git clone --quiet --depth 1 --branch "$tag" https://github.com/tsduck/tsduck.git "$work"
got=$(git -C "$work" rev-parse HEAD)
if [ "$got" != "$commit" ]; then
    echo "TSDuck $tag is $got, expected $commit" >&2
    exit 1
fi
make -C "$work" -j"$(nproc)" nodep NODTAPI=1 NODOC=1 NOTEST=1 >"$work.log" 2>&1 || {
    tail -n 40 "$work.log" >&2
    exit 1
}
rm -rf "$dest/bin"
mkdir -p "$dest/bin"
# The tools, libraries and data files; not the object files or headers.
for f in "$work"/bin/release-*/*; do
    case $(basename "$f") in
        objs-*|include|*.a) continue ;;
    esac
    cp -a "$f" "$dest/bin/"
done
cp "$work/LICENSE.txt" "$dest/LICENSE.txt"
LD_LIBRARY_PATH="$dest/bin" "$dest/bin/tsp" --version
