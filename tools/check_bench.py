#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
"""Compare a benchmark result with the budget for a hardware tier.

usage: check_bench.py budgets.json result.json TIER

Fails if any measured value is over its budget. Zero budgets (heap
allocations, CPU frame copies, program glitches) mean any count fails.
"""
import json
import sys


def main() -> int:
    if len(sys.argv) != 4:
        print(__doc__)
        return 2
    budgets = json.load(open(sys.argv[1]))["tiers"]
    result = json.load(open(sys.argv[2]))
    tier = sys.argv[3]
    if tier not in budgets:
        print(f"unknown tier {tier!r}; known: {', '.join(budgets)}")
        return 2
    failed = False
    for key, limit in budgets[tier].items():
        if key.startswith("_"):
            continue
        if key not in result:
            print(f"FAIL {key}: not reported by the benchmark")
            failed = True
            continue
        value = result[key]
        ok = value <= limit
        failed |= not ok
        print(f"{'ok  ' if ok else 'FAIL'} {key}: {value} (budget {limit})")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
