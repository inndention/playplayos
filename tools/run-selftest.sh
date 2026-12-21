#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
#
# Installed as /usr/libexec/playplay/run-selftest. Runs the core tests and
# the frame graph benchmark on this machine and records the result.
set -u
dir=$(dirname "$0")
out=/var/log/playplay
mkdir -p "$out" 2>/dev/null || out=/tmp
echo "PlayPlay OS self-test on $(uname -n), kernel $(uname -r)"
fail=0
# The CPU plan playplay-tune.service applied at boot.
if command -v playplay-tune >/dev/null 2>&1; then echo "  info  CPU plan $(playplay-tune plan)"; fi
# Each test gets a time limit, so one stuck test can't hold up the rest.
limit=300
for t in test_time test_pool test_graph test_tiers test_airlink test_cache test_air_path test_gfx test_gfx_gate test_console test_heal test_aircheck test_handover test_onair test_command test_tray test_models test_view test_io test_audio test_out_shape test_net test_cast test_atsc test_statmux test_sched test_playout test_edit test_ai test_spot test_mesh test_mesh_connect test_cg test_buses test_show_render test_ledger test_callin test_episode test_puppet; do
    if timeout "$limit" "$dir/$t" >/dev/null 2>"$out/$t.err"; then echo "  pass  $t"; else echo "  FAIL  $t"; head -n 30 "$out/$t.err"; fail=1; fi
done
for t in test_mpeg2 test_cast_encode test_atsc_encode test_statmux_encode; do
    [ -x "$dir/$t" ] || continue
    if timeout "$limit" "$dir/$t" >/dev/null 2>"$out/$t.err"; then echo "  pass  $t"; else echo "  FAIL  $t"; head -n 30 "$out/$t.err"; fail=1; fi
done
# The standby engine end to end: filler over UDP on loopback, then handing back.
if command -v playplay-standby >/dev/null 2>&1 && [ -x "$dir/test_heal" ]; then
    if timeout "$limit" "$dir/test_heal" --standby "$(command -v playplay-standby)" >/dev/null 2>"$out/test_heal_standby.err"; then
        echo "  pass  standby engine"
    else
        echo "  FAIL  standby engine"
        head -n 30 "$out/test_heal_standby.err"
        fail=1
    fi
fi
# Browser input link, using the browser host's built-in test page.
if timeout "$limit" "$dir/test_link" "$dir/playplay-browser-host" >/dev/null 2>"$out/test_link.err"; then
    echo "  pass  test_link"
else
    echo "  FAIL  test_link"
    head -n 30 "$out/test_link.err"
    fail=1
fi
# The ATSC stream checked by TSDuck, where both are installed.
if [ -x "$dir/test_atsc_encode" ] && command -v tsanalyze >/dev/null 2>&1; then
    if timeout "$limit" "$dir/test_atsc_encode" "$out/selftest-atsc.ts" >/dev/null 2>"$out/atsc-tsduck.err" &&
        "$dir/check-atsc-ts" "$(dirname "$(readlink -f "$(command -v tsanalyze)")")" "$out/selftest-atsc.ts" 30.1 PLAYSD >>"$out/atsc-tsduck.err" 2>&1; then
        echo "  pass  ATSC stream checked by TSDuck"
    else
        echo "  FAIL  ATSC stream checked by TSDuck"
        grep FAIL "$out/atsc-tsduck.err" | head -n 20
        fail=1
    fi
    rm -f "$out/selftest-atsc.ts"
fi
# Boot screen, on an installed image only: the theme is in place and chosen.
if [ -d /etc/plymouth ]; then
    theme=/usr/share/plymouth/themes/playplay
    if [ -f "$theme/playplay.script" ] && [ -f "$theme/logo.png" ] && [ -f "$theme/splash.png" ] &&
        grep -qx 'Theme=playplay' /etc/plymouth/plymouthd.conf && [ -x /usr/bin/plymouth ]; then
        echo "  pass  boot screen"
    else
        echo "  FAIL  boot screen: the PlayPlay theme is missing or not chosen"
        fail=1
    fi
fi
# Media tools, on an installed image only: FFmpeg 9 first on the PATH with
# the whisper and zscale filters, and the Kokoro speech engine.
if [ -d /usr/lib/playplay/ffmpeg ]; then
    filters=$(timeout 30 ffmpeg -hide_banner -filters 2>/dev/null)
    if ffmpeg -hide_banner -version 2>/dev/null | head -n 1 | grep -q 'ffmpeg version n9\.' &&
        echo "$filters" | grep -q ' whisper ' && echo "$filters" | grep -q ' zscale ' &&
        echo "$filters" | grep -q ' scale '; then
        echo "  pass  FFmpeg 9 with whisper and scaling filters"
    else
        echo "  FAIL  FFmpeg 9: not first on the PATH, or a filter is missing"
        ffmpeg -hide_banner -version 2>&1 | head -n 1
        fail=1
    fi
fi
if [ -d /usr/lib/playplay/sherpa ]; then
    if timeout 30 sherpa-onnx-offline-tts --help 2>&1 | grep -qi kokoro; then
        echo "  pass  Kokoro speech engine"
    else
        echo "  FAIL  Kokoro speech engine does not start"
        fail=1
    fi
fi
# PlayPlay and PlayPlay Edit in Plasma's app menu, on an installed image.
if [ -d /usr/share/plasma ]; then
    if [ -x /usr/bin/playplay-view ] && /usr/bin/playplay-view --help >/dev/null 2>&1 &&
        [ -f /usr/share/applications/playplay.desktop ] && [ -f /usr/share/applications/playplay-edit.desktop ]; then
        echo "  pass  PlayPlay and PlayPlay Edit in the Plasma menu"
    else
        echo "  FAIL  PlayPlay or PlayPlay Edit is missing from the Plasma menu"
        fail=1
    fi
fi
# Virtual cameras and the loopback sound card, on an installed image.
if [ -f /etc/modprobe.d/playplay-virtual.conf ]; then
    cams=$(grep -l "^PlayPlay Out" /sys/class/video4linux/video*/name 2>/dev/null | wc -l)
    if [ "$cams" -ge 1 ] && [ -e /proc/asound/PlayPlay ]; then
        echo "  pass  virtual cameras ($cams) and virtual microphone"
    else
        echo "  FAIL  virtual devices: $cams PlayPlay cameras, loopback sound card $([ -e /proc/asound/PlayPlay ] && echo found || echo missing)"
        fail=1
    fi
fi
# The show's audio buses in the show's own PipeWire, on an installed image.
if [ -f /etc/systemd/system/playplay-show-audio.service ] && command -v pw-cli >/dev/null 2>&1; then
    found=0
    for _ in 1 2 3 4 5 6 7 8 9 10; do
        found=$(PIPEWIRE_RUNTIME_DIR=/run/playplay-pw timeout 5 pw-cli ls Node 2>/dev/null |
            grep -c -E 'node.name = "BUS_(TX_MAIN|CALLER_MIXMINUS|TALKBACK_IFB|RADIO_DOWNTHEDIAL)"')
        [ "$found" -ge 4 ] && break
        sleep 1
    done
    if [ "$found" -ge 4 ]; then
        echo "  pass  show audio buses in PipeWire"
    else
        echo "  FAIL  show audio buses: $found of 4 found in the show's PipeWire"
        fail=1
    fi
fi
timeout "$limit" "$dir/bench_gfx" 100 >"$out/selftest-gfx.json" && cat "$out/selftest-gfx.json"
timeout "$limit" "$dir/bench_graph" 200000 >"$out/selftest.json"
cat "$out/selftest.json"
if [ -x /usr/bin/python3 ] && [ -f /usr/share/playplay/budgets.json ]; then
    python3 /usr/share/playplay/check_bench.py /usr/share/playplay/budgets.json "$out/selftest.json" ci || fail=1
fi
[ "$fail" = 0 ] && result=passed || result=FAILED
echo "PlayPlay self-test $result"
# The operator console shows this on its status line.
mkdir -p /run/playplay 2>/dev/null && echo "$result" >/run/playplay/selftest-result 2>/dev/null || true
exit "$fail"
