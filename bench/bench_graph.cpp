// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Times one tick of a small playout graph (player -> scaler -> keyer ->
// program, with preview and recorder fanned out) and prints JSON that
// tools/check_bench.py compares with bench/budgets.json.
#include "../testing/alloc_counter.hpp"
#include "playplay/core/counters.hpp"
#include "playplay/core/nodes.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <vector>

using namespace playplay::core;
using namespace playplay::core::nodes;

int main(int argc, char** argv) {
    const std::int64_t ticks = argc > 1 ? std::atoll(argv[1]) : 200000;

    FramePool pool({1920, 1080, PixelFormat::NV12, ColourSpace::BT709, Transfer::SDR,
                    FieldOrder::TopFieldFirst, rates::ntsc_29_97},
                   8);
    Graph g;
    auto src = g.add(std::make_unique<PatternSource>("player", pool));
    auto scaler = g.add(std::make_unique<PassThrough>("scaler"));
    auto keyer = g.add(std::make_unique<PassThrough>("keyer"));
    auto program = g.add(std::make_unique<Sink>("program"));
    auto preview = g.add(std::make_unique<Sink>("preview"));
    auto recorder = g.add(std::make_unique<Sink>("recorder"));
    g.connect(src, scaler, 0);
    g.connect(scaler, keyer, 0);
    g.connect(keyer, program, 0);
    g.connect(keyer, preview, 0);
    g.connect(src, recorder, 0);
    g.mark_air(program);
    if (!g.build())
        return 1;

    for (std::int64_t i = 0; i < 1000; ++i)
        g.tick({i, rates::ntsc_29_97, 0});

    std::vector<std::int64_t> samples(static_cast<std::size_t>(ticks));
    const auto allocs0 = playplay::testing::heap_allocations();
    const auto copies0 = counters().cpu_frame_copies.load();
    for (std::int64_t i = 0; i < ticks; ++i) {
        const auto t0 = std::chrono::steady_clock::now();
        g.tick({1000 + i, rates::ntsc_29_97, 0});
        const auto t1 = std::chrono::steady_clock::now();
        samples[static_cast<std::size_t>(i)] =
            std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count();
    }
    const auto allocs = playplay::testing::heap_allocations() - allocs0;
    const auto copies = counters().cpu_frame_copies.load() - copies0;

    std::sort(samples.begin(), samples.end());
    auto pct = [&](double p) {
        return samples[static_cast<std::size_t>(p * static_cast<double>(samples.size() - 1))];
    };
    const auto& p = static_cast<const Sink&>(g.node(program));
    std::printf("{\n"
                "  \"bench\": \"graph_tick\",\n"
                "  \"ticks\": %lld,\n"
                "  \"p50_ns\": %lld,\n"
                "  \"p99_ns\": %lld,\n"
                "  \"p999_ns\": %lld,\n"
                "  \"heap_allocations\": %llu,\n"
                "  \"cpu_frame_copies\": %llu,\n"
                "  \"program_glitches\": %llu\n"
                "}\n",
                static_cast<long long>(ticks), static_cast<long long>(pct(0.50)),
                static_cast<long long>(pct(0.99)), static_cast<long long>(pct(0.999)),
                static_cast<unsigned long long>(allocs), static_cast<unsigned long long>(copies),
                static_cast<unsigned long long>(p.gaps + p.repeats + p.missing));
    return 0;
}
