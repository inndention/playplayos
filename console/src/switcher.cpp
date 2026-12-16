// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/console/console.hpp"
#include "playplay/console/io.hpp"
#include "playplay/gfx/pixels.hpp"
#include "playplay/link/browser.hpp"

#include <cstdio>

namespace playplay::console {

namespace {

class Plate final : public core::Node {
  public:
    Plate(std::string name, core::FramePool& pool, gfx::YCbCr c) : Node(std::move(name), 0), f_(pool.acquire()) {
        if (f_)
            gfx::fill_uyvy(*f_, c);
    }
    void process(const core::Tick&, const FrameRef*, std::size_t, FrameRef& out) noexcept override { out = f_; }

  private:
    FrameRef f_;
};

std::string rate_text(core::Rate r) {
    char b[32];
    if (r.den == 1)
        std::snprintf(b, sizeof b, "%lld", static_cast<long long>(r.num));
    else
        std::snprintf(b, sizeof b, "%.2f", double(r.num) / double(r.den));
    return b;
}

} // namespace

Router::Router(std::string name, std::size_t inputs, core::FramePool& pool)
    : Node(std::move(name), inputs), slate_(pool.acquire()) {
    if (slate_)
        gfx::fill_uyvy(*slate_, gfx::to_ycbcr709(40, 40, 44));
}

void Router::process(const core::Tick&, const FrameRef* in, std::size_t n, FrameRef& out) noexcept {
    live_ = sel_ < n && in[sel_];
    if (live_)
        out = in[sel_];
    else
        out = slate_;
}

Switcher::Switcher(SwitcherConfig cfg) : cfg_(std::move(cfg)) {
    video_ = {cfg_.width, cfg_.height, core::PixelFormat::UYVY};
    video_.rate = cfg_.rate;
    bgra_ = {cfg_.width, cfg_.height, core::PixelFormat::BGRA8};
    bgra_.rate = cfg_.rate;
}

Switcher::~Switcher() = default;

bool Switcher::build(std::string* error) {
    auto pool = [&](const core::FrameDesc& d, std::uint32_t n) -> core::FramePool& {
        pools_.push_back(std::make_unique<core::FramePool>(d, n));
        return *pools_.back();
    };
    auto add_source = [&](std::string name, std::unique_ptr<core::Node> node) {
        sources_.push_back(g_.add(std::move(node)));
        names_.push_back(std::move(name));
    };
    add_source("BARS", std::make_unique<gfx::BarsSource>("bars", pool(video_, 1)));
    add_source("BLACK", std::make_unique<Plate>("black", pool(video_, 1), gfx::YCbCr{16, 128, 128}));
    add_source("COLOUR", std::make_unique<Plate>("colour", pool(video_, 1), gfx::to_ycbcr709(18, 40, 96)));

    if (cfg_.browser) {
        link::BrowserConfig bc;
        bc.backend = cfg_.browser_backend;
        bc.url = cfg_.browser_url.empty() ? "file://" PLAYPLAY_CONSOLE_SHARE_DIR "/clock.html" : cfg_.browser_url;
        bc.host_path = cfg_.browser_host;
        bc.format.width = cfg_.width;
        bc.format.height = cfg_.height;
        bc.format.rate = cfg_.rate;
        bc.transparent = false;
        browser_url_ = bc.url;
        browser_ = std::make_unique<link::BrowserInput>(bc);
        std::string err;
        if (browser_->start(&err)) {
            browser_status_ = "starting";
        } else {
            browser_status_ = "failed: " + err;
            std::fprintf(stderr, "playplay-console: browser input: %s\n", err.c_str());
        }
        auto web = g_.add(std::make_unique<link::LinkSource>("browser", browser_->receiver()));
        auto conv = g_.add(std::make_unique<gfx::BgraToVideo>("browser to video", pool(video_, 4)));
        g_.connect(web, conv, 0);
        sources_.push_back(conv);
        names_.push_back("BROWSER");
    }

    for (std::uint32_t c = 0; c < cfg_.cameras; ++c) {
        auto cam = std::make_unique<CameraSource>("camera " + std::to_string(c + 1), video_);
        cams_.push_back(cam.get());
        add_source("CAM " + std::to_string(c + 1), std::move(cam));
    }
    if (cfg_.playout) {
        auto po = std::make_unique<CameraSource>("playout", video_);
        playout_ = po.get();
        add_source("PLAYOUT", std::move(po));
    }

    for (int b = 0; b < 2; ++b) {
        bus_[b] = g_.add(std::make_unique<Router>(b ? "bus b" : "bus a", sources_.size(), pool(video_, 1)));
        for (std::size_t i = 0; i < sources_.size(); ++i)
            g_.connect(sources_[i], bus_[b], i);
    }
    static_cast<Router&>(g_.node(bus_[0])).select(0);
    static_cast<Router&>(g_.node(bus_[1])).select(2);

    mix_ = g_.add(std::make_unique<gfx::Mixer>("mixer", pool(video_, 4)));
    g_.connect(bus_[0], mix_, 0);
    g_.connect(bus_[1], mix_, 1);

    l3_layer_ = std::make_unique<gfx::GraphicLayer>(pool(bgra_, 4));
    l3_ = std::make_unique<gfx::Template>(gfx::Template::lower_third(cfg_.width, cfg_.height));
    l3_->set("name", l3_name_);
    l3_->set("title", l3_title_);
    l3_->render(*l3_layer_);
    auto lt = g_.add(std::make_unique<gfx::LayerSource>("lower third", *l3_layer_));
    dsk1_ = g_.add(std::make_unique<gfx::DownstreamKeyer>("dsk1", pool(video_, 4)));
    g_.connect(mix_, dsk1_, 0);
    g_.connect(lt, dsk1_, 1);

    gfx::Ticker::Style st;
    st.band_h = cfg_.height / 15;
    st.band_y = cfg_.height - st.band_h - cfg_.height / 20;
    st.speed = cfg_.width / 320 + 1;
    crawl_ = g_.add(std::make_unique<gfx::Ticker>("crawl", pool(bgra_, 4), st));
    crawl_text_ = "PlayPlay OS  \xE2\x80\xA2  operator console  \xE2\x80\xA2  frame graph, zero-copy air path  \xE2\x80\xA2  ";
    static_cast<gfx::Ticker&>(g_.node(crawl_)).set_text(crawl_text_);
    dsk2_ = g_.add(std::make_unique<gfx::DownstreamKeyer>("dsk2", pool(video_, 4)));
    g_.connect(dsk1_, dsk2_, 0);
    g_.connect(crawl_, dsk2_, 1);

    // The CG channel: its player draws only while a graphic moves, and its
    // keyer stays on (an empty picture keys nothing).
    cg_layer_ = std::make_unique<gfx::GraphicLayer>(pool(bgra_, 4));
    const double fps = cfg_.rate.valid() ? double(cfg_.rate.num) / double(cfg_.rate.den) : 30.0;
    cg_ = std::make_unique<cg::Player>(*cg_layer_, fps);
    auto cgs = g_.add(std::make_unique<gfx::LayerSource>("cg", *cg_layer_));
    dsk3_ = g_.add(std::make_unique<gfx::DownstreamKeyer>("dsk3", pool(video_, 4)));
    g_.connect(dsk2_, dsk3_, 0);
    g_.connect(cgs, dsk3_, 1);
    static_cast<gfx::DownstreamKeyer&>(g_.node(dsk3_)).cut_on();
    g_.mark_air(dsk3_);
    return g_.build(error);
}

void Switcher::tick(std::int64_t index) noexcept {
    g_.tick({index, cfg_.rate, 0});
    ++frames_;
}

std::uint32_t Switcher::preview_bus() const noexcept {
    return static_cast<gfx::Mixer&>(const_cast<core::Graph&>(g_).node(mix_)).program() ^ 1u;
}

void Switcher::apply(const Command& c) {
    auto& mix = static_cast<gfx::Mixer&>(g_.node(mix_));
    switch (c.op) {
    case Op::Preview:
        if (c.value < sources_.size() && !mix.in_transition())
            static_cast<Router&>(g_.node(bus_[preview_bus()])).select(c.value);
        break;
    case Op::Cut:
        mix.take(gfx::Transition::Cut, 0);
        break;
    case Op::Auto:
        mix.take(gfx::Transition::Dissolve, 30);
        break;
    case Op::Wipe:
        mix.take(gfx::Transition::Wipe, 30, 48);
        break;
    case Op::SetLowerThird:
        l3_name_ = c.text;
        l3_title_ = c.text2;
        l3_->set("name", l3_name_);
        l3_->set("title", l3_title_);
        l3_->render(*l3_layer_);
        break;
    case Op::LowerThird: {
        auto& k = static_cast<gfx::DownstreamKeyer&>(g_.node(dsk1_));
        l3_on_ = !l3_on_;
        if (l3_on_) {
            l3_->render(*l3_layer_);
            k.mix_on(10);
        } else {
            k.mix_off(10);
        }
        break;
    }
    case Op::SetCrawl:
        crawl_text_ = c.text;
        static_cast<gfx::Ticker&>(g_.node(crawl_)).set_text(crawl_text_);
        break;
    case Op::Crawl: {
        auto& k = static_cast<gfx::DownstreamKeyer&>(g_.node(dsk2_));
        crawl_on_ = !crawl_on_;
        if (crawl_on_)
            k.cut_on();
        else
            k.cut_off();
        break;
    }
    case Op::BrowserUrl:
        if (browser_ && !c.text.empty() && browser_->navigate(c.text))
            browser_url_ = c.text;
        break;
    case Op::BrowserReload:
        if (browser_)
            browser_->reload();
        break;
    case Op::CastScan:
    case Op::CastStart:
    case Op::CastStop:
        break; // the console's cast hub handles these
    case Op::CgLoad:
        if (cg_) {
            if (auto v = json::parse(c.text))
                if (auto gr = cg::from_json(*v))
                    cg_->load(std::move(*gr));
        }
        break;
    case Op::CgIn:
        if (cg_)
            cg_->take_in();
        break;
    case Op::CgOut:
        if (cg_)
            cg_->take_out();
        break;
    case Op::CgToggle:
        if (cg_)
            cg_->toggle();
        break;
    case Op::CgField:
        if (cg_ && !c.text.empty())
            cg_->set_field(c.text, c.text2);
        break;
    }
}

void Switcher::poll() {
    if (!browser_)
        return;
    browser_->poll();
    if (browser_->running())
        browser_status_ = browser_->restarts() ? "running (restarted " + std::to_string(browser_->restarts()) + ")"
                                               : "running";
    else if (browser_status_.rfind("failed", 0) != 0)
        browser_status_ = "restarting";
}

const FrameRef& Switcher::source(std::size_t i) const noexcept { return g_.output(sources_[i]); }
const FrameRef& Switcher::program() const noexcept { return g_.output(dsk3_); }
const FrameRef& Switcher::preview() const noexcept { return g_.output(bus_[preview_bus()]); }

std::uint32_t Switcher::program_index() const noexcept {
    if (names_.empty())
        return 0;
    auto& g = const_cast<core::Graph&>(g_);
    return static_cast<Router&>(g.node(bus_[preview_bus() ^ 1u])).selected();
}

bool Switcher::program_live() const noexcept {
    if (names_.empty())
        return false;
    auto& g = const_cast<core::Graph&>(g_);
    return static_cast<Router&>(g.node(bus_[preview_bus() ^ 1u])).live();
}

const std::string& Switcher::source_name(std::size_t i) const noexcept {
    static const std::string none;
    return i < names_.size() ? names_[i] : none;
}

State Switcher::state() const {
    State s;
    s.sources = names_;
    auto& g = const_cast<core::Graph&>(g_);
    auto& mix = static_cast<gfx::Mixer&>(g.node(mix_));
    const std::uint32_t pgm_bus = mix.program();
    s.program = static_cast<Router&>(g.node(bus_[pgm_bus])).selected();
    s.preview = static_cast<Router&>(g.node(bus_[pgm_bus ^ 1u])).selected();
    s.in_transition = mix.in_transition();
    s.lower_third = l3_on_;
    s.crawl = crawl_on_;
    s.l3_name = l3_name_;
    s.l3_title = l3_title_;
    s.crawl_text = crawl_text_;
    if (cg_) {
        const auto ps = cg_->state();
        s.cg_name = ps.graphic;
        static const char* const kPhase[] = {"off", "in", "on", "out"};
        s.cg_phase = kPhase[static_cast<int>(ps.phase)];
    }
    s.format = std::to_string(cfg_.width) + "x" + std::to_string(cfg_.height) + " " + rate_text(cfg_.rate);
    s.browser = browser_ ? browser_status_ : "off";
    s.browser_url = browser_url_;
    s.selftest = selftest;
    s.frames = frames_;
    s.late = late;
    s.tick_us = tick_us;
    return s;
}

} // namespace playplay::console
