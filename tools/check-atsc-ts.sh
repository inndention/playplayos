#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
#
# Checks an ATSC transport stream with TSDuck, as a receiver and a station's
# analyser would: exact 19.39 Mb/s by the PCRs, no continuity errors, PCR
# jitter under 1 ms, and the PSIP tables (MGT, TVCT, STT, EIT) present and
# readable.
#
#   tools/check-atsc-ts.sh <tsduck-bin-dir> <stream.ts> <major.minor> <short name>
set -eu

bin=${1:?usage: check-atsc-ts.sh <tsduck-bin-dir> <stream.ts> <major.minor> <short name>}
ts=${2:?stream missing}
chan=${3:?channel number missing}
name=${4:?short name missing}
export LD_LIBRARY_PATH="$bin${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
out=$(mktemp -d)
fail=0
need() { # need <file> <fixed text> <what>
    if grep -qF -- "$2" "$out/$1"; then echo "  pass  $3"; else echo "  FAIL  $3"; fail=1; fi
}

"$bin/tsanalyze" "$ts" >"$out/analyze.txt"
"$bin/tstables" --pid 0x1FFB --all-sections --max-tables 200 "$ts" >"$out/psip.txt"
"$bin/tstables" --pid 0x1D00 --max-tables 1 "$ts" >"$out/eit.txt"
"$bin/tstables" --pid 0x0000 --max-tables 1 "$ts" >"$out/pat.txt"
"$bin/tsp" -I file "$ts" -P continuity -P pcrverify -O drop >"$out/tsp.txt" 2>&1

need analyze.txt "Estimated based on PCR's: ............... 19,392,658 b/s" "rate is 19,392,658 b/s by the PCRs"
need analyze.txt "With transport error: ............... 0" "no transport errors"
need analyze.txt "With invalid sync: .................. 0" "every packet in sync"
if grep -E "Unexpect: \.+ *[1-9]" "$out/analyze.txt" >/dev/null; then
    echo "  FAIL  continuity counters"
    fail=1
else
    echo "  pass  continuity counters"
fi
if grep -qiE "^\* continuity:" "$out/tsp.txt"; then
    echo "  FAIL  continuity plugin"
    grep -iE "^\* continuity:" "$out/tsp.txt" | head -n 5
    fail=1
else
    echo "  pass  continuity plugin"
fi
need tsp.txt " 0 with jitter > 27,000" "PCR jitter under 1 ms"
need pat.txt "* PAT" "PAT"
need psip.txt "* MGT (ATSC)" "MGT"
need psip.txt "* TVCT (ATSC)" "TVCT"
need psip.txt "Channel $chan, short name: \"$name\"" "channel $chan named $name"
need psip.txt "* STT (ATSC)" "STT"
need psip.txt "GPS-UTC offset: 0x12 (18)" "STT leap seconds"
need eit.txt "* EIT (ATSC)" "EIT-0"
need eit.txt "ATSC Caption Service" "captions announced in the guide"

if [ "$fail" -ne 0 ]; then
    echo "--- TSDuck analysis ---"
    cat "$out/analyze.txt"
fi
rm -rf "$out"
exit "$fail"
