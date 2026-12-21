// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The look of a spot: one full-frame picture per scene, drawn from the
// brief's colours (or its photo) with the scene's words set on it.
#include "playplay/gfx/image.hpp"
#include "playplay/spot/spot.hpp"

#include <algorithm>
#include <cmath>
#include <memory>

namespace playplay::spot {

std::pair<int, int> frame_size(std::string_view aspect) {
    if (aspect == "9:16") return {1080, 1920};
    if (aspect == "1:1") return {1080, 1080};
    if (aspect == "4:5") return {1080, 1350};
    return {1920, 1080};
}

namespace {

void set_px(gfx::Image& im, std::uint32_t x, std::uint32_t y, double r, double g, double b) {
    auto* p = im.row(y) + std::size_t(x) * 4;
    p[0] = std::uint8_t(std::clamp(b, 0.0, 255.0));
    p[1] = std::uint8_t(std::clamp(g, 0.0, 255.0));
    p[2] = std::uint8_t(std::clamp(r, 0.0, 255.0));
    p[3] = 255;
}

double ch(std::uint32_t c, int shift) { return double((c >> shift) & 0xFF); }

void gradient(gfx::Image& im, std::uint32_t a, std::uint32_t b) {
    for (std::uint32_t y = 0; y < im.height; ++y)
        for (std::uint32_t x = 0; x < im.width; ++x) {
            // diagonal, top-left to bottom-right, with a soft light at the top
            double t = (double(y) / im.height * 0.75 + double(x) / im.width * 0.25);
            double glow = 1.0 + 0.12 * std::exp(-std::pow((double(y) / im.height) * 3, 2));
            set_px(im, x, y, (ch(a, 16) * (1 - t) + ch(b, 16) * t) * glow, (ch(a, 8) * (1 - t) + ch(b, 8) * t) * glow,
                   (ch(a, 0) * (1 - t) + ch(b, 0) * t) * glow);
        }
}

/// The photo scaled to cover the frame (cropped, never stretched), darkened
/// so words read on it.
bool photo(gfx::Image& im, const std::string& path, std::string* error) {
    gfx::Image src = gfx::load_png(path, error);
    if (src.width == 0) return false;
    double s = std::max(double(im.width) / src.width, double(im.height) / src.height);
    double ox = (src.width * s - im.width) / 2, oy = (src.height * s - im.height) / 2;
    for (std::uint32_t y = 0; y < im.height; ++y) {
        auto sy = std::uint32_t(std::clamp((y + oy) / s, 0.0, double(src.height - 1)));
        const std::uint8_t* row = src.row(sy);
        double dark = 0.45 + 0.2 * (1.0 - double(y) / im.height);
        for (std::uint32_t x = 0; x < im.width; ++x) {
            auto sx = std::uint32_t(std::clamp((x + ox) / s, 0.0, double(src.width - 1)));
            const std::uint8_t* p = row + std::size_t(sx) * 4;
            set_px(im, x, y, p[2] * dark, p[1] * dark, p[0] * dark);
        }
    }
    return true;
}

void rect(gfx::Image& im, int x0, int y0, int x1, int y1, std::uint32_t c, double alpha = 1) {
    x0 = std::max(0, x0);
    y0 = std::max(0, y0);
    x1 = std::min(int(im.width), x1);
    y1 = std::min(int(im.height), y1);
    for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x) {
            auto* p = im.row(std::uint32_t(y)) + std::size_t(x) * 4;
            p[0] = std::uint8_t(p[0] * (1 - alpha) + ch(c, 0) * alpha);
            p[1] = std::uint8_t(p[1] * (1 - alpha) + ch(c, 8) * alpha);
            p[2] = std::uint8_t(p[2] * (1 - alpha) + ch(c, 16) * alpha);
        }
}

std::vector<std::string> wrap(gfx::TextRenderer& tr, const std::string& text, std::uint32_t width) {
    std::vector<std::string> lines;
    std::string line;
    std::size_t i = 0;
    while (i < text.size()) {
        while (i < text.size() && text[i] == ' ') ++i;
        std::size_t j = text.find(' ', i);
        if (j == std::string::npos) j = text.size();
        std::string word = text.substr(i, j - i);
        i = j;
        if (word.empty()) continue;
        std::string trial = line.empty() ? word : line + " " + word;
        if (!line.empty() && tr.measure(trial) > width) {
            lines.push_back(line);
            line = word;
        } else {
            line = trial;
        }
    }
    if (!line.empty()) lines.push_back(line);
    return lines;
}

struct Set {
    std::unique_ptr<gfx::TextRenderer> tr;
    std::vector<std::string> lines;
};

/// The biggest size up to `size` at which `text` fits in `max_lines` lines.
Set fit(const std::string& font, const std::string& text, std::uint32_t size, std::uint32_t width, std::size_t max_lines) {
    Set s;
    for (std::uint32_t px = size;; px = std::max<std::uint32_t>(12, px * 7 / 8)) {
        s.tr = std::make_unique<gfx::TextRenderer>(font, px);
        if (!s.tr->ok()) return s;
        s.lines = wrap(*s.tr, text, width);
        bool wide = std::any_of(s.lines.begin(), s.lines.end(), [&](const std::string& l) { return s.tr->measure(l) > width; });
        if ((s.lines.size() <= max_lines && !wide) || px <= 12) return s;
    }
}

} // namespace

bool draw_scene(const std::string& path, const Scene& s, const Brief& b, int index, int count, std::string* error) {
    auto [w, h] = frame_size(b.aspect);
    gfx::Image im{std::uint32_t(w), std::uint32_t(h)};
    if (b.look.photo.empty() || !photo(im, b.look.photo, nullptr)) gradient(im, b.look.colour_a, b.look.colour_b);

    std::string font = b.look.font.empty() ? gfx::default_font_path() : b.look.font;
    if (font.empty()) {
        if (error) *error = "no font found for the words";
        return false;
    }
    const int unit = std::min(w, h);
    const bool center = b.look.layout == "center";
    const bool lower = b.look.layout == "lower";
    const int margin = int(w * (w > h ? 0.09 : 0.08));
    const auto text_w = std::uint32_t(w - 2 * margin - (center ? 0 : unit / 40));
    const gfx::Colour white{255, 255, 255, 255};
    const gfx::Colour soft{225, 232, 240, 255};

    Set head = fit(font, s.headline, std::uint32_t(unit * 0.095), text_w, 3);
    Set sub = fit(font, s.sub, std::uint32_t(unit * 0.05), text_w, 2);
    if (!head.tr || !head.tr->ok()) {
        if (error) *error = "can't load the font " + font;
        return false;
    }
    const int hl = int(head.tr->line_height() * 1.08);
    const int sl = sub.tr && sub.tr->ok() ? int(sub.tr->line_height() * 1.1) : 0;
    const int block = hl * int(head.lines.size()) + (s.sub.empty() ? 0 : int(unit * 0.03) + sl * int(sub.lines.size()));

    int top;
    if (lower) {
        int band = std::max(int(h * 0.32), block + int(unit * 0.12));
        rect(im, 0, h - band, w, h, 0x000000, 0.55);
        rect(im, 0, h - band, w, h - band + std::max(4, unit / 160), b.look.accent);
        top = h - band + (band - block) / 2;
    } else {
        top = (h - block) / 2 - (center ? 0 : int(h * 0.04));
    }
    if (!center && !lower) rect(im, margin - unit / 30, top, margin - unit / 30 + std::max(6, unit / 120), top + block, b.look.accent);

    int y = top;
    for (const auto& line : head.lines) {
        int lw = int(head.tr->measure(line));
        int x = center ? (w - lw) / 2 : margin;
        head.tr->draw(im, x, y + int(head.tr->ascender()), line, white);
        y += hl;
    }
    if (!s.sub.empty() && sub.tr && sub.tr->ok()) {
        y += int(unit * 0.03);
        for (const auto& line : sub.lines) {
            int lw = int(sub.tr->measure(line));
            int x = center ? (w - lw) / 2 : margin;
            sub.tr->draw(im, x, y + int(sub.tr->ascender()), line, soft);
            y += sl;
        }
    }
    // where we are in the spot: a thin line along the bottom
    if (count > 1) {
        int bar_h = std::max(4, unit / 200);
        rect(im, 0, h - bar_h, w * (index + 1) / count, h, b.look.accent, 0.85);
    }
    gfx::Frame f;
    im.view(f);
    return gfx::save_png(path, f, error);
}

} // namespace playplay::spot
