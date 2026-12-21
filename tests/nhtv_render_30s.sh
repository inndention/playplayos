#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
#
# No Humans TV phase 2 acceptance (docs/nhtv.md): the show pack's scene
# renders 30 s at 1080p60 from voice stems, frame-locked, with the same hash
# on every run. With FFmpeg installed it also makes the video, with sound,
# and checks it has every frame.
set -eu
nhtv="$1"
scene="$2"
dir=$(mktemp -d /tmp/pp-nhtv-XXXXXX)
trap 'rm -rf "$dir"' EXIT
"$nhtv" demo-stems "$dir/stems" --seconds 30 >/dev/null
a=$("$nhtv" render "$scene" --stems "$dir/stems" --hash)
echo "$a"
b=$("$nhtv" render "$scene" --stems "$dir/stems" --hash)
case "$a" in "frames 1800 "*) ;; *) echo "expected 1800 frames"; exit 1 ;; esac
ha=$(echo "$a" | awk '{print $4}')
hb=$(echo "$b" | awk '{print $4}')
[ "$ha" = "$hb" ] || { echo "the two renders differ: $ha $hb"; exit 1; }
if command -v ffmpeg >/dev/null 2>&1 && command -v ffprobe >/dev/null 2>&1; then
    "$nhtv" render "$scene" --stems "$dir/stems" --audio "$dir/stems/bus_tx_main.wav" --out "$dir/show.mp4"
    n=$(ffprobe -v error -select_streams v:0 -count_packets -show_entries stream=nb_read_packets -of csv=p=0 "$dir/show.mp4")
    [ "$n" = "1800" ] || { echo "the video has $n frames"; exit 1; }
    ffprobe -v error -select_streams a:0 -show_entries stream=codec_name -of csv=p=0 "$dir/show.mp4" | grep -q aac
fi
echo ok
