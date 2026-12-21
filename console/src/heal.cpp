// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/console/heal.hpp"

#include "playplay/console/brand.hpp"
#include "playplay/gfx/image.hpp"
#include "playplay/gfx/pixels.hpp"

#include <algorithm>
#include <cstdio>

namespace playplay::console {

const char* heal_fault_name(HealFault f) noexcept {
    switch (f) {
    case HealFault::NoSignal: return "no signal";
    case HealFault::Black: return "black";
    case HealFault::Frozen: return "frozen";
    case HealFault::None: break;
    }
    return "none";
}

bool deliberate_source(std::string_view name) noexcept {
    return name == "BARS" || name == "BLACK" || name == "COLOUR";
}

void draw_filler(core::Frame& uyvy, const std::string& text) {
    const std::uint32_t w = uyvy.desc.width, h = uyvy.desc.height;
    gfx::Image img(w, h);
    core::Frame f;
    img.view(f);
    gfx::fill_rect_bgra(f, {0, 0, w, h}, kBrandBackground);
    Brand& brand = Brand::get();
    if (const gfx::Image* wall = brand.wallpaper(w, h))
        gfx::draw_image(f, *wall, 0, 0, 110);
    std::uint32_t y = h * 2 / 5;
    if (const gfx::Image* logo = brand.logo(std::max(40u, h / 5))) {
        gfx::draw_image(f, *logo, static_cast<std::int32_t>((w - std::min(w, logo->width)) / 2),
                        static_cast<std::int32_t>(h * 2 / 5 - std::min(h * 2 / 5, logo->height / 2)));
        y = h * 2 / 5 + logo->height / 2 + h / 12;
    }
    // A thin accent line, then the text centred under it.
    gfx::fill_rect_bgra(f, {w / 2 - w / 12, y, w / 6, std::max(2u, h / 270)}, kBrandAccent);
    if (!text.empty()) {
        gfx::TextRenderer t(gfx::default_font_path(), std::max(20u, h / 16));
        if (t.ok()) {
            const std::uint32_t tw = std::min(w, t.measure(text));
            t.draw(f, static_cast<std::int32_t>((w - tw) / 2),
                   static_cast<std::int32_t>(y + h / 30 + t.ascender()), text, {235, 237, 240, 255});
        }
    }
    gfx::bgra_to_uyvy(f, uyvy);
}

namespace {

/// A sparse look at a UYVY picture: how much of it is black, and a hash
/// that changes whenever the picture does.
struct Look {
    bool black = false;
    std::uint64_t hash = 0;
};

Look look_at(const core::Frame& f) noexcept {
    Look l;
    if (f.desc.format != core::PixelFormat::UYVY || !f.data || f.desc.width < 2 || f.desc.height < 2)
        return l;
    constexpr std::uint32_t kCols = 40, kRows = 24;
    std::uint64_t h = 1469598103934665603ULL;
    std::uint32_t dark = 0, n = 0;
    const std::uint32_t pairs = f.desc.width / 2;
    for (std::uint32_t r = 0; r < kRows; ++r) {
        const std::uint32_t y = (f.desc.height - 1) * (2 * r + 1) / (2 * kRows);
        const auto* row = reinterpret_cast<const std::uint8_t*>(f.data) + std::size_t(y) * f.stride;
        for (std::uint32_t c = 0; c < kCols; ++c) {
            const std::uint32_t px = (pairs - 1) * (2 * c + 1) / (2 * kCols);
            const std::uint8_t* p = row + std::size_t(px) * 4; // U Y0 V Y1
            for (int k = 0; k < 4; ++k) {
                h ^= p[k];
                h *= 1099511628211ULL;
            }
            dark += (p[1] <= 40) + (p[3] <= 40);
            n += 2;
        }
    }
    // Black: nearly every sample dark (a small logo bug still counts).
    l.black = dark * 100 >= n * 98;
    l.hash = h;
    return l;
}

} // namespace

Healer::Healer(const core::FrameDesc& video, HealConfig cfg) : cfg_(std::move(cfg)), video_(video) {
    video_.format = core::PixelFormat::UYVY;
    pool_ = std::make_unique<core::FramePool>(video_, 2);
}

Healer::~Healer() {
    filler_.reset();
}

const core::FrameRef& Healer::filler() noexcept {
    if (!drawn_) {
        drawn_ = true;
        core::FrameRef f = pool_->acquire();
        if (f) {
            try {
                draw_filler(*f, cfg_.text);
            } catch (...) {
                gfx::fill_uyvy(*f, gfx::to_ycbcr709(kBrandBackground.r, kBrandBackground.g, kBrandBackground.b));
            }
            filler_ = std::move(f);
        }
    }
    return filler_;
}

void Healer::configure(HealConfig cfg) {
    cfg.nosignal_s = std::clamp(cfg.nosignal_s, 0, 600);
    cfg.black_s = std::clamp(cfg.black_s, 0, 600);
    cfg.freeze_s = std::clamp(cfg.freeze_s, 0, 3600);
    cfg.recover_s = std::clamp(cfg.recover_s, 1, 60);
    if (cfg.text.size() > 80)
        cfg.text.resize(80);
    const bool redraw = cfg.text != cfg_.text;
    cfg_ = std::move(cfg);
    if (redraw) {
        // The old slate may still be queued at an encoder: draw a fresh one.
        filler_.reset();
        drawn_ = false;
    }
}

void Healer::restart_timers(std::int64_t now_ms) noexcept {
    nosignal_since_ = black_since_ = clean_since_ = -1;
    same_since_ = now_ms;
}

void Healer::up(HealFault why, std::int64_t now_ms, bool forced) {
    if (!up_) {
        up_since_ = now_ms;
        ++takes_;
    }
    up_ = true;
    forced_ = forced;
    why_ = why;
    clean_since_ = -1;
    HealEvent e;
    e.filler = true;
    if (forced) {
        e.text = "Filler is on air (put up by hand)";
    } else {
        const char* what = why == HealFault::NoSignal ? " lost its signal"
                           : why == HealFault::Black  ? " went black"
                                                      : " froze";
        const int secs = why == HealFault::NoSignal ? cfg_.nosignal_s
                         : why == HealFault::Black  ? cfg_.black_s
                                                    : cfg_.freeze_s;
        e.text = source_ + what + " for " + std::to_string(secs) + " s: filler is on air";
    }
    events_.push_back(std::move(e));
}

void Healer::down(std::int64_t now_ms, const std::string& why) {
    if (!up_)
        return;
    up_ = forced_ = false;
    why_ = HealFault::None;
    restart_timers(now_ms);
    events_.push_back({false, why});
}

void Healer::force(bool on, std::int64_t now_ms) {
    if (on)
        up(HealFault::None, now_ms, true);
    else
        down(now_ms, "Filler is off air (taken down by hand)");
}

const core::FrameRef& Healer::pass(const core::FrameRef& program, const ProgramView& p, std::int64_t now_ms) {
    // A new source on program: time it from scratch.
    if (p.index != index_) {
        index_ = p.index;
        source_ = std::string(p.source);
        restart_timers(now_ms);
        if (up_ && !forced_ && deliberate_source(p.source))
            down(now_ms, "Filler is off air: " + source_ + " was put on program");
    }
    if (!cfg_.on) {
        if (up_ && !forced_)
            down(now_ms, "Filler is off air: self-healing was turned off");
        return up_ ? filler() : program;
    }

    const bool deliberate = deliberate_source(p.source);
    const bool signal = p.signal && program;
    Look l;
    if (signal && !deliberate)
        l = look_at(*program);
    // Time each kind of trouble.
    nosignal_since_ = signal ? -1 : (nosignal_since_ < 0 ? now_ms : nosignal_since_);
    black_since_ = (signal && !deliberate && l.black) ? (black_since_ < 0 ? now_ms : black_since_) : -1;
    if (!signal || deliberate || l.hash != last_hash_)
        same_since_ = now_ms;
    last_hash_ = l.hash;

    auto lasted = [&](std::int64_t since, int limit_s) {
        return limit_s > 0 && since >= 0 && now_ms - since >= std::int64_t(limit_s) * 1000;
    };
    HealFault fault = HealFault::None;
    if (lasted(nosignal_since_, cfg_.nosignal_s))
        fault = HealFault::NoSignal;
    else if (lasted(black_since_, cfg_.black_s))
        fault = HealFault::Black;
    else if (!deliberate && signal && lasted(same_since_, cfg_.freeze_s))
        fault = HealFault::Frozen;

    if (!up_) {
        if (fault != HealFault::None)
            up(fault, now_ms, false);
    } else if (!forced_) {
        // Clean: a picture that isn't black and (when freezes are watched)
        // has moved in the last second.
        const bool clean = signal && black_since_ < 0 &&
                           (cfg_.freeze_s == 0 || deliberate || now_ms - same_since_ < 1000);
        if (!clean) {
            clean_since_ = -1;
        } else {
            if (clean_since_ < 0)
                clean_since_ = now_ms;
            if (now_ms - clean_since_ >= std::int64_t(cfg_.recover_s) * 1000)
                down(now_ms, source_ + " is back: filler is off air");
        }
    }
    return up_ ? filler() : program;
}

HealStatus Healer::status(std::int64_t now_ms) const {
    HealStatus s;
    s.on = cfg_.on;
    s.filler = up_;
    s.forced = forced_;
    s.source = source_;
    s.takes = takes_;
    if (up_) {
        s.fault = why_;
        s.filler_s = double(now_ms - up_since_) / 1000.0;
    } else if (nosignal_since_ >= 0) {
        s.fault = HealFault::NoSignal;
        s.fault_s = double(now_ms - nosignal_since_) / 1000.0;
    } else if (black_since_ >= 0) {
        s.fault = HealFault::Black;
        s.fault_s = double(now_ms - black_since_) / 1000.0;
    }
    char buf[160];
    if (!cfg_.on)
        std::snprintf(buf, sizeof buf, "off");
    else if (up_ && forced_)
        std::snprintf(buf, sizeof buf, "filler on air (by hand) for %.0f s", s.filler_s);
    else if (up_)
        std::snprintf(buf, sizeof buf, "filler on air for %.0f s: %s %s", s.filler_s, source_.c_str(),
                      heal_fault_name(why_));
    else if (s.fault != HealFault::None)
        std::snprintf(buf, sizeof buf, "watching %s: %s for %.0f s", source_.c_str(), heal_fault_name(s.fault),
                      s.fault_s);
    else
        std::snprintf(buf, sizeof buf, "watching program%s", takes_ ? "" : ", no filler needed yet");
    s.summary = buf;
    return s;
}

std::vector<HealEvent> Healer::take_events() {
    std::vector<HealEvent> out;
    out.swap(events_);
    return out;
}

} // namespace playplay::console
