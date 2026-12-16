#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
#
# Builds sherpa-onnx (Apache-2.0), the offline speech engine PlayPlay uses to
# speak with the Kokoro voices (Apache-2.0), from a pinned release. Its build
# brings ONNX Runtime (MIT) and espeak-ng (GPL 3, for turning words into
# sounds). Only the text-to-speech tool is kept; the voice files themselves
# are downloaded on the box from Settings, never shipped in the image.
#
#   tools/build-sherpa.sh <dest>
#
# <dest>/bin/sherpa-onnx-offline-tts and <dest>/lib: run it with
# LD_LIBRARY_PATH=<dest>/lib until it is installed (RUNPATH=$ORIGIN/../lib).
set -eu

dest=${1:?usage: build-sherpa.sh <dest>}
tag=v1.13.8
commit=11afbd009a7f8c08f4bcf2fc1b265d0df4670fbf
work=${TMPDIR:-/tmp}/playplay-sherpa

rm -rf "$work"
git clone --quiet --depth 1 --branch "$tag" https://github.com/k2-fsa/sherpa-onnx.git "$work/src"
got=$(git -C "$work/src" rev-parse HEAD)
if [ "$got" != "$commit" ]; then
    echo "sherpa-onnx $tag is $got, expected $commit" >&2
    exit 1
fi
cmake -S "$work/src" -B "$work/build" -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="$work/prefix" -DCMAKE_INSTALL_RPATH='$ORIGIN/../lib' \
    -DBUILD_SHARED_LIBS=ON -DSHERPA_ONNX_ENABLE_TTS=ON -DSHERPA_ONNX_ENABLE_BINARY=ON \
    -DSHERPA_ONNX_ENABLE_PYTHON=OFF -DSHERPA_ONNX_ENABLE_TESTS=OFF -DSHERPA_ONNX_ENABLE_CHECK=OFF \
    -DSHERPA_ONNX_ENABLE_PORTAUDIO=OFF -DSHERPA_ONNX_ENABLE_WEBSOCKET=OFF \
    -DSHERPA_ONNX_ENABLE_GPU=OFF -DSHERPA_ONNX_ENABLE_C_API=OFF \
    >"$work/cmake.log" 2>&1 || { tail -n 40 "$work/cmake.log" >&2; exit 1; }
cmake --build "$work/build" -j"$(nproc)" --target sherpa-onnx-offline-tts \
    >"$work/build.log" 2>&1 || { tail -n 40 "$work/build.log" >&2; exit 1; }

rm -rf "$dest"
mkdir -p "$dest/bin" "$dest/lib"
cp "$work/build/bin/sherpa-onnx-offline-tts" "$dest/bin/"
# The shared libraries the tool needs, from the build tree (ONNX Runtime's
# comes prebuilt from its own release).
find "$work/build" \( -name '*.so' -o -name '*.so.*' \) -type f -exec cp {} "$dest/lib/" \;
for l in "$dest"/lib/*.so.*; do
    [ -e "$l" ] || continue
    base=$(basename "$l" | sed 's/\.so\..*/.so/')
    [ -e "$dest/lib/$base" ] || ln -s "$(basename "$l")" "$dest/lib/$base"
done
cp "$work/src/LICENSE" "$dest/LICENSE.sherpa-onnx"
if LD_LIBRARY_PATH="$dest/lib" ldd "$dest/bin/sherpa-onnx-offline-tts" | grep 'not found' >&2; then
    echo "sherpa-onnx-offline-tts is missing libraries" >&2
    exit 1
fi
LD_LIBRARY_PATH="$dest/lib" "$dest/bin/sherpa-onnx-offline-tts" --help 2>&1 | grep -qi kokoro || {
    echo "sherpa-onnx-offline-tts does not run, or has no Kokoro options" >&2
    exit 1
}
echo "sherpa-onnx $tag built"
