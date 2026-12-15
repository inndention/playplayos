// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "check.hpp"
#include "playplay/core/counters.hpp"
#include "playplay/core/nodes.hpp"

#include <memory>
#include <string>

using namespace playplay::core;
using namespace playplay::core::nodes;

static void build_errors() {
    {
        Graph g;
        g.add(std::make_unique<PassThrough>("dangling"));
        std::string err;
        CHECK(!g.build(&err));
        CHECK(err.find("not connected") != std::string::npos);
    }
    {
        Graph g;
        auto a = g.add(std::make_unique<PassThrough>("a"));
        auto b = g.add(std::make_unique<PassThrough>("b"));
        g.connect(a, b, 0);
        g.connect(b, a, 0);
        std::string err;
        CHECK(!g.build(&err));
        CHECK(err.find("cycle") != std::string::npos);
    }
}

static void fan_out_without_copies() {
    FramePool pool({1280, 720, PixelFormat::NV12}, 4);
    Graph g;
    auto src = g.add(std::make_unique<PatternSource>("player", pool));
    auto proc = g.add(std::make_unique<PassThrough>("keyer"));
    auto program = g.add(std::make_unique<Sink>("program"));
    auto preview = g.add(std::make_unique<Sink>("preview"));
    auto recorder = g.add(std::make_unique<Sink>("recorder"));
    g.connect(src, proc, 0);
    g.connect(proc, program, 0);
    g.connect(proc, preview, 0);
    g.connect(src, recorder, 0);
    g.mark_air(program);
    CHECK(g.build());
    CHECK(g.on_air_path(src) && g.on_air_path(proc) && g.on_air_path(program));
    CHECK(!g.on_air_path(preview) && !g.on_air_path(recorder));

    const auto copies_before = counters().cpu_frame_copies.load();
    for (std::int64_t i = 0; i < 1000; ++i)
        g.tick({i, rates::ntsc_29_97, 0});
    CHECK_EQ(counters().cpu_frame_copies.load() - copies_before, 0u);

    auto& p = static_cast<Sink&>(g.node(program));
    auto& r = static_cast<Sink&>(g.node(recorder));
    CHECK_EQ(p.received, 1000u);
    CHECK_EQ(r.received, 1000u);
    CHECK_EQ(p.gaps + p.repeats + p.missing, 0u);
    // One decode fans out to three outputs: they all hold the same frame.
    CHECK(g.output(program).get() == g.output(recorder).get());
    CHECK_EQ(pool.exhausted(), 0u);
}

static void copies_are_counted() {
    FramePool pool({640, 360, PixelFormat::NV12}, 4);
    Graph g;
    auto src = g.add(std::make_unique<PatternSource>("player", pool));
    auto copy = g.add(std::make_unique<CpuCopy>("sdi-edge", pool));
    auto out = g.add(std::make_unique<Sink>("sdi"));
    g.connect(src, copy, 0);
    g.connect(copy, out, 0);
    g.mark_air(out);
    CHECK(g.build());
    const auto before = counters().cpu_frame_copies.load();
    for (std::int64_t i = 0; i < 10; ++i)
        g.tick({i, rates::ntsc_29_97, 0});
    CHECK_EQ(counters().cpu_frame_copies.load() - before, 10u);
}

static std::int64_t g_fake_now = 0;
static std::int64_t fake_clock() noexcept { return g_fake_now; }

static void late_branch_drops_not_air() {
    FramePool pool({640, 360, PixelFormat::NV12}, 4);
    Graph g(&fake_clock);
    auto src = g.add(std::make_unique<PatternSource>("player", pool));
    auto program = g.add(std::make_unique<Sink>("program"));
    auto preview = g.add(std::make_unique<Sink>("preview"));
    g.connect(src, program, 0);
    g.connect(src, preview, 0);
    g.mark_air(program);
    CHECK(g.build());

    g_fake_now = 2000; // already past the deadline below
    for (std::int64_t i = 0; i < 5; ++i)
        g.tick({i, rates::ntsc_29_97, 1000});
    auto& p = static_cast<Sink&>(g.node(program));
    auto& v = static_cast<Sink&>(g.node(preview));
    CHECK_EQ(p.received, 5u);           // air always runs
    CHECK_EQ(v.received, 0u);           // the late preview branch is skipped
    CHECK_EQ(g.stats(preview).skipped_late, 5u);
}

int main() {
    build_errors();
    fan_out_without_copies();
    copies_are_counted();
    late_branch_drops_not_air();
    CHECK_DONE();
}
