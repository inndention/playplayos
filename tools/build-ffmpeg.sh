#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
#
# Builds FFmpeg 9 (GPL 3) with the whisper speech-to-text filter, from pinned
# releases of FFmpeg and whisper.cpp (MIT). Debian 13 ships FFmpeg 7.1; this
# build sits beside it in /usr/lib/playplay/ffmpeg and wins on the PATH
# through /usr/local/bin, while GIMP and VLC keep Debian's libraries.
#
# It links the same codec libraries Debian's own FFmpeg uses (x264, x265,
# libvpx, dav1d, SVT-AV1, Opus, LAME, Vorbis, zimg, libass, SRT, soxr,
# Rubber Band, vid.stab, PulseAudio, ALSA, VA-API), so the image already has
# every one of them at run time. Nothing non-free is enabled.
#
#   tools/build-ffmpeg.sh <dest> [minimal]
#
# <dest>/bin, <dest>/lib: the tools and their shared libraries, found through
# RUNPATH=/usr/lib/playplay/ffmpeg/lib once installed (LD_LIBRARY_PATH before
# that). "minimal" leaves out every optional codec library
# (for a quick check on a machine without them).
set -eu

dest=${1:?usage: build-ffmpeg.sh <dest> [minimal]}
mode=${2:-full}
ff_tag=n9.1
ff_commit=74e4393595cf2b5857f0da925c4e0dd74ea306e5
wh_tag=v1.9.6
wh_commit=96ec4d9823e9d0211944172da35f9f29134af990
work=${TMPDIR:-/tmp}/playplay-ffmpeg
jobs=$(nproc)

fetch() { # url tag commit dir
    rm -rf "$4"
    git clone --quiet --depth 1 --branch "$2" "$1" "$4"
    got=$(git -C "$4" rev-parse HEAD)
    if [ "$got" != "$3" ]; then
        echo "$1 $2 is $got, expected $3" >&2
        exit 1
    fi
}

rm -rf "$work"
mkdir -p "$work"
fetch https://github.com/ggml-org/whisper.cpp.git "$wh_tag" "$wh_commit" "$work/whisper"
fetch https://github.com/FFmpeg/FFmpeg.git "$ff_tag" "$ff_commit" "$work/ffmpeg"

# whisper.cpp, static and position-independent, linked into libavfilter.
# GGML_NATIVE=OFF: the image runs on any x86-64 PC, not only the builder's.
cmake -S "$work/whisper" -B "$work/whisper-build" -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="$work/whisper-prefix" -DBUILD_SHARED_LIBS=OFF \
    -DCMAKE_POSITION_INDEPENDENT_CODE=ON -DGGML_NATIVE=OFF -DGGML_OPENMP=OFF \
    -DWHISPER_BUILD_TESTS=OFF -DWHISPER_BUILD_EXAMPLES=OFF -DWHISPER_BUILD_SERVER=OFF \
    >"$work/whisper.log" 2>&1 || { tail -n 40 "$work/whisper.log" >&2; exit 1; }
cmake --build "$work/whisper-build" -j"$jobs" >>"$work/whisper.log" 2>&1 || { tail -n 40 "$work/whisper.log" >&2; exit 1; }
cmake --install "$work/whisper-build" >>"$work/whisper.log" 2>&1
pc=$(find "$work/whisper-prefix" -name whisper.pc | head -n1)
test -n "$pc" || { echo "whisper.cpp installed no whisper.pc" >&2; exit 1; }
# A static libwhisper needs ggml's libraries after it on the link line.
# libggml registers the backends, so it comes first and ggml-base last.
libdir=$(cd "$(dirname "$pc")/.." && pwd)
ggml_libs="-lggml"
for f in "$libdir"/libggml-*.a; do
    case $(basename "$f") in libggml-base.a) continue ;; esac
    ggml_libs="$ggml_libs -l$(basename "$f" .a | sed 's/^lib//')"
done
ggml_libs="$ggml_libs -lggml-base"
sed -i "s|^Libs:.*|Libs: -L\${libdir} -lwhisper $ggml_libs -lstdc++ -lm -lpthread|" "$pc"

prefix=/usr/lib/playplay/ffmpeg
set -- --prefix="$prefix" --enable-gpl --enable-version3 --enable-shared --disable-static \
    --disable-debug --disable-doc --disable-htmlpages --disable-manpages --disable-podpages \
    --disable-txtpages --enable-pic --extra-ldflags="-Wl,-rpath,$prefix/lib" \
    --enable-whisper
if [ "$mode" != minimal ]; then
    set -- "$@" --enable-libx264 --enable-libx265 --enable-libvpx --enable-libdav1d \
        --enable-libsvtav1 --enable-libopus --enable-libmp3lame --enable-libvorbis \
        --enable-libzimg --enable-libass --enable-libfreetype --enable-libfontconfig \
        --enable-libharfbuzz --enable-libfribidi --enable-libsrt --enable-libsoxr \
        --enable-librubberband --enable-libvidstab --enable-libpulse --enable-libv4l2 \
        --enable-gnutls --enable-vaapi --enable-libdrm
fi
cd "$work/ffmpeg"
PKG_CONFIG_PATH="$(dirname "$pc")${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}" ./configure "$@" \
    >"$work/configure.log" 2>&1 || { tail -n 60 ffbuild/config.log >&2 2>/dev/null || tail -n 40 "$work/configure.log" >&2; exit 1; }
make -j"$jobs" >"$work/make.log" 2>&1 || { tail -n 40 "$work/make.log" >&2; exit 1; }
rm -rf "$work/stage"
make install DESTDIR="$work/stage" >>"$work/make.log" 2>&1

rm -rf "$dest"
mkdir -p "$dest"
cp -a "$work/stage$prefix/bin" "$work/stage$prefix/lib" "$dest/"
rm -rf "$dest/lib/pkgconfig"
cp "$work/ffmpeg/COPYING.GPLv3" "$dest/COPYING.GPLv3"
cp "$work/whisper/LICENSE" "$dest/LICENSE.whisper.cpp"
ff() { LD_LIBRARY_PATH="$dest/lib" "$dest/bin/ffmpeg" -hide_banner "$@"; }
ff -version | head -n1
ff -filters | grep -q ' whisper ' || { echo "the whisper filter is missing" >&2; exit 1; }
ff -filters | grep -q ' scale ' || { echo "the scale filter is missing" >&2; exit 1; }
