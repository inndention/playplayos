// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/console/console.hpp"
#include "playplay/gfx/pixels.hpp"

#include <linux/input-event-codes.h>

#include <algorithm>
#include <cstring>
#include <ctime>
#include <vector>

namespace playplay::console {

namespace {

inline std::uint8_t clamp8(int v) noexcept { return static_cast<std::uint8_t>(v < 0 ? 0 : v > 255 ? 255 : v); }

const gfx::Colour kBg{14, 16, 22, 255}, kPanel{28, 31, 40, 255}, kText{230, 232, 238, 255},
    kDim{140, 146, 160, 255}, kRed{220, 30, 40, 255}, kGreen{30, 190, 80, 255}, kAccent{255, 115, 0, 255};

void frame_rect(Frame& f, core::Rect r, std::uint32_t t, gfx::Colour c) noexcept {
    if (r.w < 2 * t || r.h < 2 * t)
        return;
    gfx::fill_rect_bgra(f, {r.x, r.y, r.w, t}, c);
    gfx::fill_rect_bgra(f, {r.x, r.y + r.h - t, r.w, t}, c);
    gfx::fill_rect_bgra(f, {r.x, r.y, t, r.h}, c);
    gfx::fill_rect_bgra(f, {r.x + r.w - t, r.y, t, r.h}, c);
}

} // namespace

void blit_scaled(const Frame& src, Frame& dst, core::Rect area) noexcept {
    if (!src.data || !dst.data || area.empty() || src.desc.width == 0 || src.desc.height == 0)
        return;
    area.w = std::min(area.w, dst.desc.width > area.x ? dst.desc.width - area.x : 0);
    area.h = std::min(area.h, dst.desc.height > area.y ? dst.desc.height - area.y : 0);
    if (area.empty())
        return;
    // Keep the picture's shape: fit inside the area, centred.
    std::uint32_t w = area.w, h = static_cast<std::uint32_t>(std::uint64_t(area.w) * src.desc.height / src.desc.width);
    if (h > area.h) {
        h = area.h;
        w = static_cast<std::uint32_t>(std::uint64_t(area.h) * src.desc.width / src.desc.height);
    }
    const std::uint32_t x0 = area.x + (area.w - w) / 2, y0 = area.y + (area.h - h) / 2;
    gfx::fill_rect_bgra(dst, area, {0, 0, 0, 255});
    static thread_local std::vector<std::uint32_t> xmap;
    xmap.resize(w);
    for (std::uint32_t x = 0; x < w; ++x)
        xmap[x] = static_cast<std::uint32_t>((std::uint64_t(x) * src.desc.width + src.desc.width / 2) / w);
    const bool uyvy = src.desc.format == core::PixelFormat::UYVY;
    for (std::uint32_t y = 0; y < h; ++y) {
        const std::uint32_t sy = static_cast<std::uint32_t>((std::uint64_t(y) * src.desc.height) / h);
        const auto* s = reinterpret_cast<const std::uint8_t*>(src.data) + std::size_t(sy) * src.stride;
        auto* d = reinterpret_cast<std::uint8_t*>(dst.data) + std::size_t(y0 + y) * dst.stride + std::size_t(x0) * 4;
        if (uyvy) {
            for (std::uint32_t x = 0; x < w; ++x) {
                const std::uint32_t sx = std::min(xmap[x], src.desc.width - 1);
                const std::uint8_t* p = s + (sx / 2) * 4;
                const int c = 298 * (int(p[1 + (sx & 1u) * 2]) - 16);
                const int u = int(p[0]) - 128, v = int(p[2]) - 128;
                d[0] = clamp8((c + 541 * u + 128) >> 8);
                d[1] = clamp8((c - 55 * u - 136 * v + 128) >> 8);
                d[2] = clamp8((c + 459 * v + 128) >> 8);
                d[3] = 255;
                d += 4;
            }
        } else if (src.desc.format == core::PixelFormat::BGRA8) {
            for (std::uint32_t x = 0; x < w; ++x) {
                const std::uint8_t* p = s + std::size_t(std::min(xmap[x], src.desc.width - 1)) * 4;
                d[0] = p[0];
                d[1] = p[1];
                d[2] = p[2];
                d[3] = 255;
                d += 4;
            }
        }
    }
}

bool command_for_key(int key, Command& out) {
    out = {};
    switch (key) {
    case KEY_1: case KEY_KP1: out.op = Op::Preview; out.value = 0; return true;
    case KEY_2: case KEY_KP2: out.op = Op::Preview; out.value = 1; return true;
    case KEY_3: case KEY_KP3: out.op = Op::Preview; out.value = 2; return true;
    case KEY_4: case KEY_KP4: out.op = Op::Preview; out.value = 3; return true;
    case KEY_5: case KEY_KP5: out.op = Op::Preview; out.value = 4; return true;
    case KEY_6: case KEY_KP6: out.op = Op::Preview; out.value = 5; return true;
    case KEY_SPACE: case KEY_ENTER: case KEY_KPENTER: out.op = Op::Cut; return true;
    case KEY_A: out.op = Op::Auto; return true;
    case KEY_W: out.op = Op::Wipe; return true;
    case KEY_L: out.op = Op::LowerThird; return true;
    case KEY_C: out.op = Op::Crawl; return true;
    default: return false;
    }
}

struct Multiviewer::Fonts {
    std::uint32_t scale = 0; // screen height the fonts were made for
    std::unique_ptr<gfx::TextRenderer> big, label, small;
};

Multiviewer::Multiviewer() : f_(std::make_unique<Fonts>()) {}
Multiviewer::~Multiviewer() = default;

void Multiviewer::draw(Frame& screen, const Switcher& sw, const State& st) {
    const std::uint32_t W = screen.desc.width, H = screen.desc.height;
    if (f_->scale != H) {
        const std::string font = gfx::default_font_path();
        f_->big = std::make_unique<gfx::TextRenderer>(font, std::max(14u, H / 30));
        f_->label = std::make_unique<gfx::TextRenderer>(font, std::max(11u, H / 48));
        f_->small = std::make_unique<gfx::TextRenderer>(font, std::max(10u, H / 60));
        f_->scale = H;
    }
    const bool text = f_->big->ok();
    auto put = [&](gfx::TextRenderer& t, std::uint32_t x, std::uint32_t y_top, const std::string& s, gfx::Colour c) {
        if (text)
            t.draw(screen, static_cast<std::int32_t>(x), static_cast<std::int32_t>(y_top + t.ascender()), s, c);
    };

    gfx::fill_rect_bgra(screen, {0, 0, W, H}, kBg);
    const std::uint32_t m = std::max(6u, W / 96);

    // Header: name, clock, format.
    const std::uint32_t hh = H / 18;
    gfx::fill_rect_bgra(screen, {0, 0, W, hh}, kPanel);
    const std::uint32_t ty = (hh - (text ? f_->big->line_height() : 0)) / 2;
    put(*f_->big, m, ty, "PlayPlay OS", kAccent);
    if (text) {
        char clock[64];
        std::time_t now = std::time(nullptr);
        std::tm tm{};
        localtime_r(&now, &tm);
        std::strftime(clock, sizeof clock, "%H:%M:%S %Z", &tm);
        const std::string right = std::string(clock);
        put(*f_->big, W - m - f_->big->measure(right), ty, right, kText);
        const std::string mid = st.format + "   \xE2\x80\xA2   operator console";
        put(*f_->label, (W - f_->label->measure(mid)) / 2, (hh - f_->label->line_height()) / 2, mid, kDim);
    }

    // Preview and program.
    const std::uint32_t lh = H / 26;
    const std::uint32_t ww = (W - 3 * m) / 2;
    std::uint32_t wh = ww * 9 / 16;
    const std::uint32_t legend_h = 2 * (text ? f_->small->line_height() : 12) + 2 * m;
    const std::uint32_t n = static_cast<std::uint32_t>(sw.source_count());
    std::uint32_t tw = n ? (W - (n + 1) * m) / n : 0;
    tw = std::min(tw, ww / 2);
    std::uint32_t th = tw * 9 / 16;
    // Shrink everything if the screen is short.
    const std::uint32_t need = hh + m + lh + wh + m + lh + th + legend_h;
    if (need > H) {
        const std::uint32_t over = need - H;
        const std::uint32_t cut = std::min(over, wh / 3);
        wh -= cut;
        th = th > (over - cut) ? th - (over - cut) : th / 2;
    }
    const std::uint32_t wy = hh + m;
    struct Win {
        const char* label;
        const FrameRef& f;
        gfx::Colour tally;
        std::uint32_t x;
        std::uint32_t src;
    };
    const Win wins[2] = {{"PREVIEW", sw.preview(), kGreen, m, st.preview}, {"PROGRAM", sw.program(), kRed, 2 * m + ww, st.program}};
    for (const Win& w : wins) {
        gfx::fill_rect_bgra(screen, {w.x, wy, ww, lh}, w.tally);
        std::string lab = w.label;
        if (w.src < st.sources.size())
            lab += "   " + st.sources[w.src];
        if (std::strcmp(w.label, "PROGRAM") == 0 && st.in_transition)
            lab += "   (in transition)";
        if (std::strcmp(w.label, "PROGRAM") == 0 && st.filler)
            lab += "   FILLER ON AIR";
        put(*f_->label, w.x + m / 2, wy + (lh - (text ? f_->label->line_height() : 0)) / 2, lab, kText);
        const core::Rect area{w.x, wy + lh, ww, wh};
        if (w.f)
            blit_scaled(*w.f, screen, area);
        else
            gfx::fill_rect_bgra(screen, area, {0, 0, 0, 255});
        frame_rect(screen, {w.x, wy, ww, lh + wh}, std::max(2u, m / 4), w.tally);
    }

    // Sources.
    const std::uint32_t sy = wy + lh + wh + m;
    for (std::uint32_t i = 0; i < n; ++i) {
        const std::uint32_t x = m + i * (tw + m);
        const bool pgm = i == st.program, pvw = i == st.preview;
        const gfx::Colour bar = pgm ? kRed : pvw ? kGreen : kPanel;
        gfx::fill_rect_bgra(screen, {x, sy, tw, lh}, bar);
        const std::string lab = std::to_string(i + 1) + "  " + (i < st.sources.size() ? st.sources[i] : "");
        put(*f_->label, x + m / 2, sy + (lh - (text ? f_->label->line_height() : 0)) / 2, lab, kText);
        const core::Rect area{x, sy + lh, tw, th};
        if (sw.source(i))
            blit_scaled(*sw.source(i), screen, area);
        if (pgm || pvw)
            frame_rect(screen, {x, sy, tw, lh + th}, std::max(2u, m / 5), bar);
    }

    // Status and keys.
    if (text) {
        const std::uint32_t by = H - legend_h + m / 2;
        std::string status = "Lower third " + std::string(st.lower_third ? "ON" : "off") + "   Crawl " +
                             (st.crawl ? "ON" : "off") + "   Browser " + st.browser + "   Frames " +
                             std::to_string(st.frames) + "   Late " + std::to_string(st.late) + "   Tick " +
                             std::to_string(st.tick_us / 1000) + "." + std::to_string((st.tick_us / 100) % 10) + " ms";
        if (!st.selftest.empty())
            status += "   Self-test " + st.selftest;
        put(*f_->small, m, by, status, kText);
        put(*f_->small, m, by + f_->small->line_height() + m / 2,
            "Keys:  1-" + std::to_string(n) + " preview    SPACE cut    A auto (dissolve)    W wipe    L lower third    C crawl",
            kDim);
    }
}

} // namespace playplay::console
