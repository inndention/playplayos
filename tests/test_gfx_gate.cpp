// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The air-path gate with pictures on it: two sources into the mixer, a
// graphics layer and a crawl keyed downstream. Dissolves, wipes, key fades
// and crawls must make zero heap allocations and zero CPU frame copies.
#include "../testing/alloc_counter.hpp"
#include "check.hpp"
#include "playplay/core/counters.hpp"
#include "playplay/core/nodes.hpp"
#include "playplay/gfx/layer.hpp"
#include "playplay/gfx/nodes.hpp"

#include <memory>

using namespace playplay;
using namespace playplay::gfx;

int main() {
    const core::FrameDesc video{640, 360, core::PixelFormat::UYVY};
    const core::FrameDesc bgra{640, 360, core::PixelFormat::BGRA8};
    core::FramePool bars_pool(video, 1), mix_pool(video, 4), key_pool(video, 4), crawl_pool(video, 4);
    core::FramePool layer_pool(bgra, 4), ticker_pool(bgra, 4), black_pool(video, 1);
    GraphicLayer layer(layer_pool);

    core::Graph g;
    auto a = g.add(std::make_unique<BarsSource>("bars", bars_pool));
    auto b = g.add(std::make_unique<BarsSource>("bars2", black_pool));
    auto mix = g.add(std::make_unique<Mixer>("mixer", mix_pool));
    auto lay = g.add(std::make_unique<LayerSource>("lower third", layer));
    auto dsk1 = g.add(std::make_unique<DownstreamKeyer>("dsk1", key_pool));
    Ticker::Style st;
    st.band_y = 300;
    st.band_h = 40;
    auto crawl = g.add(std::make_unique<Ticker>("crawl", ticker_pool, st));
    auto dsk2 = g.add(std::make_unique<DownstreamKeyer>("dsk2", crawl_pool));
    auto out = g.add(std::make_unique<core::nodes::PassThrough>("program"));
    g.connect(a, mix, 0);
    g.connect(b, mix, 1);
    g.connect(mix, dsk1, 0);
    g.connect(lay, dsk1, 1);
    g.connect(dsk1, dsk2, 0);
    g.connect(crawl, dsk2, 1);
    g.connect(dsk2, out, 0);
    g.mark_air(out);
    CHECK(g.build());

    // Control-thread set-up (may allocate).
    const bool have_font = !default_font_path().empty();
    Template lt = Template::lower_third(640, 360);
    lt.set("name", "PlayPlay OS");
    lt.set("title", "graphics gate");
    if (have_font) {
        CHECK(lt.render(layer));
        CHECK(static_cast<Ticker&>(g.node(crawl)).set_text("crawl text for the gate test"));
    }
    auto& m = static_cast<Mixer&>(g.node(mix));
    auto& k1 = static_cast<DownstreamKeyer&>(g.node(dsk1));
    auto& k2 = static_cast<DownstreamKeyer&>(g.node(dsk2));
    k2.cut_on();
    for (std::int64_t i = 0; i < 50; ++i)
        g.tick({i, core::rates::ntsc_29_97, 0});

    const auto allocs = testing::heap_allocations();
    const auto copies = core::counters().cpu_frame_copies.load();
    const auto drops = core::counters().frames_dropped.load();
    for (std::int64_t i = 50; i < 5050; ++i) {
        if (i % 200 == 0) // the control thread's commands; queue pushes don't allocate
            m.take(i % 400 == 0 ? Transition::Dissolve : Transition::Wipe, 30);
        if (i % 300 == 0)
            k1.mix_on(15);
        if (i % 300 == 150)
            k1.mix_off(15);
        g.tick({i, core::rates::ntsc_29_97, 0});
    }
    const auto new_allocs = testing::heap_allocations() - allocs;
    const auto new_copies = core::counters().cpu_frame_copies.load() - copies;
    const auto new_drops = core::counters().frames_dropped.load() - drops;
    std::printf("graphics air path: %llu heap allocations, %llu CPU frame copies, %llu drops in 5000 ticks\n",
                static_cast<unsigned long long>(new_allocs), static_cast<unsigned long long>(new_copies),
                static_cast<unsigned long long>(new_drops));
    CHECK_EQ(new_allocs, 0u);
    CHECK_EQ(new_copies, 0u);
    CHECK_EQ(new_drops, 0u);
    CHECK(g.output(out));
    CHECK_DONE();
}
