#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
#
# Lays out a sherpa-onnx build (from tools/build-sherpa.sh) as a tree to add
# to the disk image: the speech tool and its libraries in
# /usr/lib/playplay/sherpa with the licence, and the tool linked into
# /usr/local/bin. The Kokoro voice files are not in the image; Settings
# downloads them to /var/lib/playplay/models/kokoro.
#
#   tools/stage-sherpa.sh <sherpa-dest> <tree>
set -eu

src=${1:?usage: stage-sherpa.sh <sherpa-dest> <tree>}
tree=${2:?usage: stage-sherpa.sh <sherpa-dest> <tree>}
dir=$tree/usr/lib/playplay/sherpa

rm -rf "$tree"
mkdir -p "$dir" "$tree/usr/local/bin"
cp -a "$src/bin" "$src/lib" "$dir/"
cp "$src/LICENSE.sherpa-onnx" "$dir/"
test -x "$dir/bin/sherpa-onnx-offline-tts"
ln -s ../../lib/playplay/sherpa/bin/sherpa-onnx-offline-tts "$tree/usr/local/bin/sherpa-onnx-offline-tts"
