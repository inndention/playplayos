// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Renders a few program pictures to PNG files through the real graph: bars
// with a lower third and a crawl keyed on, a dissolve caught halfway, and a
// browser input (the built-in test page) keyed over bars.
//   gfx_demo OUTPUT_DIR [BROWSER_HOST]
#include "playplay/core/graph.hpp"
#include "playplay/gfx/image.hpp"
#include "playplay/gfx/layer.hpp"
#include "playplay/gfx/nodes.hpp"
#include "playplay/gfx/pixels.hpp"
#include "playplay/link/browser.hpp"

#include <cstdio>
#include <memory>
#include <string>
#include <unistd.h>

using namespace playplay;
using namespace playplay::gfx;

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: gfx_demo OUTPUT_DIR [BROWSER_HOST]\n");
        return 2;
    }
    const std::string dir = argv[1];
    const core::FrameDesc video{1280, 720, core::PixelFormat::UYVY};
    const core::FrameDesc bgra{1280, 720, core::PixelFormat::BGRA8};
    core::FramePool bars_pool(video, 1), b_pool(video, 1), mix_pool(video, 4), k1_pool(video, 4),
        k2_pool(video, 4), layer_pool(bgra, 4), crawl_pool(bgra, 4);
    {
        core::FrameRef f = b_pool.acquire();
        fill_uyvy(*f, to_ycbcr709(18, 40, 96));
    }
    GraphicLayer layer(layer_pool);
    core::Graph g;
    auto bars = g.add(std::make_unique<BarsSource>("bars", bars_pool));
    struct Plate final : core::Node { // a flat colour source
        core::FrameRef f;
        explicit Plate(core::FramePool& p) : Node("plate", 0), f(p.acquire()) { fill_uyvy(*f, to_ycbcr709(18, 40, 96)); }
        void process(const core::Tick&, const core::FrameRef*, std::size_t, core::FrameRef& out) noexcept override { out = f; }
    };
    auto plate = g.add(std::make_unique<Plate>(b_pool));
    auto mix = g.add(std::make_unique<Mixer>("mixer", mix_pool));
    auto lt = g.add(std::make_unique<LayerSource>("lower third", layer));
    auto dsk1 = g.add(std::make_unique<DownstreamKeyer>("dsk1", k1_pool));
    Ticker::Style st;
    st.band_y = 660;
    st.band_h = 48;
    st.speed = 6;
    auto crawl = g.add(std::make_unique<Ticker>("crawl", crawl_pool, st));
    auto dsk2 = g.add(std::make_unique<DownstreamKeyer>("dsk2", k2_pool));
    g.connect(bars, mix, 0);
    g.connect(plate, mix, 1);
    g.connect(mix, dsk1, 0);
    g.connect(lt, dsk1, 1);
    g.connect(dsk1, dsk2, 0);
    g.connect(crawl, dsk2, 1);
    g.mark_air(dsk2);
    if (!g.build())
        return 1;

    Template l3 = Template::lower_third(1280, 720);
    l3.set("name", "PlayPlay OS");
    l3.set("title", "Graphics engine test: keyer, templates, crawl");
    l3.render(layer);
    static_cast<Ticker&>(g.node(crawl)).set_text(
        "PlayPlay OS  •  frame graph, zero-copy air path  •  lower thirds, crawls and browser inputs  •  ");
    static_cast<DownstreamKeyer&>(g.node(dsk1)).cut_on();
    static_cast<DownstreamKeyer&>(g.node(dsk2)).cut_on();

    std::int64_t i = 0;
    for (; i < 160; ++i)
        g.tick({i, core::rates::p30, 0});
    bool ok = save_png(dir + "/1-bars-lower-third-crawl.png", *g.output(dsk2));
    static_cast<Mixer&>(g.node(mix)).take(Transition::Dissolve, 30);
    for (int k = 0; k < 15; ++k, ++i)
        g.tick({i, core::rates::p30, 0});
    ok = save_png(dir + "/2-dissolve-halfway.png", *g.output(dsk2)) && ok;
    static_cast<Mixer&>(g.node(mix)).take(Transition::Wipe, 30, 48);
    for (int k = 0; k < 15 + 30; ++k, ++i)
        g.tick({i, core::rates::p30, 0});
    static_cast<Mixer&>(g.node(mix)).take(Transition::Wipe, 30, 48);
    for (int k = 0; k < 12; ++k, ++i)
        g.tick({i, core::rates::p30, 0});
    ok = save_png(dir + "/3-wipe.png", *g.output(dsk2)) && ok;

    if (argc > 2) { // a browser input, keyed over bars
        link::BrowserConfig cfg;
        cfg.backend = "test";
        cfg.host_path = argv[2];
        cfg.url = "demo";
        cfg.format.width = 1280;
        cfg.format.height = 720;
        cfg.transparent = true;
        link::BrowserInput in(cfg);
        std::string err;
        if (!in.start(&err)) {
            std::fprintf(stderr, "%s\n", err.c_str());
            return 1;
        }
        core::FramePool kp(video, 4), bars2_pool(video, 1);
        core::Graph g2;
        auto b2 = g2.add(std::make_unique<BarsSource>("bars", bars2_pool));
        auto web = g2.add(std::make_unique<link::LinkSource>("browser", in.receiver()));
        auto k = g2.add(std::make_unique<DownstreamKeyer>("dsk", kp));
        g2.connect(b2, k, 0);
        g2.connect(web, k, 1);
        g2.mark_air(k);
        g2.build();
        static_cast<DownstreamKeyer&>(g2.node(k)).cut_on();
        for (std::int64_t j = 0; j < 20; ++j) {
            usleep(33'000);
            g2.tick({j, core::rates::p30, 0});
        }
        ok = g2.output(k) && save_png(dir + "/4-browser-input-keyed.png", *g2.output(k)) && ok;
    }
    std::puts(ok ? "wrote demo pictures" : "failed to write pictures");
    return ok ? 0 : 1;
}
