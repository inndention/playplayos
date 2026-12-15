// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The CI gate for the air path: once a graph is built, ticking it must make
// zero heap allocations and zero CPU frame copies.
#include "../testing/alloc_counter.hpp"
#include "check.hpp"
#include "playplay/core/counters.hpp"
#include "playplay/core/nodes.hpp"

#include <memory>

using namespace playplay::core;
using namespace playplay::core::nodes;

int main() {
    FramePool pool({1920, 1080, PixelFormat::P010, ColourSpace::BT709, Transfer::SDR,
                    FieldOrder::Progressive, rates::ntsc_59_94},
                   6);
    Graph g;
    auto src = g.add(std::make_unique<PatternSource>("player", pool));
    auto a = g.add(std::make_unique<PassThrough>("scaler"));
    auto b = g.add(std::make_unique<PassThrough>("keyer"));
    auto program = g.add(std::make_unique<Sink>("program"));
    auto preview = g.add(std::make_unique<Sink>("preview"));
    g.connect(src, a, 0);
    g.connect(a, b, 0);
    g.connect(b, program, 0);
    g.connect(src, preview, 0);
    g.mark_air(program);
    CHECK(g.build());

    for (std::int64_t i = 0; i < 100; ++i) // warm up
        g.tick({i, rates::ntsc_59_94, 0});

    const auto allocs = playplay::testing::heap_allocations();
    const auto copies = counters().cpu_frame_copies.load();
    for (std::int64_t i = 100; i < 50100; ++i)
        g.tick({i, rates::ntsc_59_94, 0});
    const auto new_allocs = playplay::testing::heap_allocations() - allocs;
    const auto new_copies = counters().cpu_frame_copies.load() - copies;

    std::printf("air path: %llu heap allocations, %llu CPU frame copies in 50000 ticks\n",
                static_cast<unsigned long long>(new_allocs),
                static_cast<unsigned long long>(new_copies));
    CHECK_EQ(new_allocs, 0u);
    CHECK_EQ(new_copies, 0u);
    auto& p = static_cast<Sink&>(g.node(program));
    CHECK_EQ(p.gaps + p.repeats + p.missing, 0u);
    CHECK_DONE();
}
