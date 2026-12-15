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
for t in test_time test_pool test_graph test_air_path; do
    if "$dir/$t" >/dev/null 2>"$out/$t.err"; then echo "  pass  $t"; else echo "  FAIL  $t"; fail=1; fi
done
"$dir/bench_graph" 200000 >"$out/selftest.json"
cat "$out/selftest.json"
if [ -x /usr/bin/python3 ] && [ -f /usr/share/playplay/budgets.json ]; then
    python3 /usr/share/playplay/check_bench.py /usr/share/playplay/budgets.json "$out/selftest.json" ci || fail=1
fi
[ "$fail" = 0 ] && echo "PlayPlay self-test passed" || echo "PlayPlay self-test FAILED"
exit "$fail"
