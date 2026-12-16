// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/show/raster.hpp"

#include <algorithm>
#include <cmath>

namespace playplay::show::draw {

namespace {

int hexv(char c) {
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

// Lays `cov` sixteenths of colour c over one pixel.
inline void blend(std::uint8_t* p, Colour c, std::uint32_t cov) {
    const std::uint32_t a = (std::uint32_t(c.a) * cov + 8) / 16;
    if (a == 0)
        return;
    const std::uint32_t inv = 255 - a;
    p[0] = std::uint8_t((std::uint32_t(c.b) * a + std::uint32_t(p[0]) * inv + 127) / 255);
    p[1] = std::uint8_t((std::uint32_t(c.g) * a + std::uint32_t(p[1]) * inv + 127) / 255);
    p[2] = std::uint8_t((std::uint32_t(c.r) * a + std::uint32_t(p[2]) * inv + 127) / 255);
    p[3] = std::uint8_t(a + (std::uint32_t(p[3]) * inv + 127) / 255);
}

// Fills the pixels a convex shape covers. `span(y)` gives where the shape
// crosses the line at height y (lo > hi when it doesn't). Each pixel is
// sampled at 4 x 4 points, worked out from the spans of its 4 sample rows:
// pixels wholly inside or outside are known at once, and only edge pixels
// are counted point by point.
struct Span {
    double lo, hi;
};

template <class SpanFn>
void raster(Image& img, double y0, double y1, Colour c, SpanFn span) {
    const int iy0 = std::max(0, int(std::floor(y0))), iy1 = std::min(int(img.height), int(std::ceil(y1)));
    const int W = int(img.width);
    std::uint8_t solid[4] = {std::uint8_t((c.b * c.a + 127) / 255), std::uint8_t((c.g * c.a + 127) / 255),
                             std::uint8_t((c.r * c.a + 127) / 255), c.a};
    for (int y = iy0; y < iy1; ++y) {
        Span sp[4];
        double min_lo = 1e300, max_lo = -1e300, min_hi = 1e300, max_hi = -1e300;
        bool any = false, all = true;
        for (int i = 0; i < 4; ++i) {
            sp[i] = span(y + (i + 0.5) / 4.0);
            const bool has = sp[i].lo <= sp[i].hi;
            any = any || has;
            all = all && has;
            if (has) {
                min_lo = std::min(min_lo, sp[i].lo);
                max_lo = std::max(max_lo, sp[i].lo);
                min_hi = std::min(min_hi, sp[i].hi);
                max_hi = std::max(max_hi, sp[i].hi);
            }
        }
        if (!any)
            continue;
        // Pixels that might be touched, and the run that's wholly inside.
        const int ox0 = std::max(0, int(std::floor(min_lo - 0.125)));
        const int ox1 = std::min(W, int(std::ceil(max_hi + 0.125)));
        int fx0 = ox1, fx1 = ox1;
        if (all) {
            fx0 = std::max(ox0, int(std::ceil(max_lo - 0.125)));
            fx1 = std::min(ox1, int(std::floor(min_hi - 0.875)) + 1);
            if (fx1 < fx0)
                fx0 = fx1 = ox1;
        }
        std::uint8_t* row = img.row(std::uint32_t(y));
        auto edge = [&](int x) {
            std::uint32_t cov = 0;
            for (int i = 0; i < 4; ++i)
                for (int sx = 0; sx < 4; ++sx) {
                    const double px = x + (sx + 0.5) / 4.0;
                    cov += (px >= sp[i].lo && px <= sp[i].hi) ? 1u : 0u;
                }
            if (cov)
                blend(row + std::size_t(x) * 4, c, cov);
        };
        for (int x = ox0; x < fx0; ++x)
            edge(x);
        if (c.a == 255) {
            for (int x = fx0; x < fx1; ++x)
                std::copy(solid, solid + 4, row + std::size_t(x) * 4);
        } else {
            for (int x = fx0; x < fx1; ++x)
                blend(row + std::size_t(x) * 4, c, 16);
        }
        for (int x = std::max(fx1, ox0); x < ox1; ++x)
            edge(x);
    }
}

} // namespace

std::optional<Colour> parse_colour(std::string_view s) {
    if (s.empty() || s[0] != '#' || (s.size() != 7 && s.size() != 9))
        return std::nullopt;
    int v[4] = {0, 0, 0, 255};
    for (std::size_t i = 0; i * 2 + 1 < s.size(); ++i) {
        const int h = hexv(s[1 + i * 2]), l = hexv(s[2 + i * 2]);
        if (h < 0 || l < 0)
            return std::nullopt;
        v[i] = h * 16 + l;
    }
    return Colour{std::uint8_t(v[0]), std::uint8_t(v[1]), std::uint8_t(v[2]), std::uint8_t(v[3])};
}

void fill(Image& img, Colour c) {
    const std::uint8_t a = c.a;
    const std::uint8_t px[4] = {std::uint8_t((c.b * a + 127) / 255), std::uint8_t((c.g * a + 127) / 255),
                                std::uint8_t((c.r * a + 127) / 255), a};
    for (std::size_t i = 0; i + 3 < img.px.size(); i += 4)
        std::copy(px, px + 4, img.px.begin() + std::ptrdiff_t(i));
}

void vertical_gradient(Image& img, Colour top, Colour bottom, int y0, int y1) {
    const int span = std::max(1, y1 - y0);
    for (std::uint32_t y = 0; y < img.height; ++y) {
        const int t = std::clamp((int(y) - y0) * 1024 / span, 0, 1024);
        auto mix = [t](std::uint8_t a, std::uint8_t b) { return std::uint8_t((a * (1024 - t) + b * t + 512) / 1024); };
        const Colour c{mix(top.r, bottom.r), mix(top.g, bottom.g), mix(top.b, bottom.b), mix(top.a, bottom.a)};
        const std::uint8_t px[4] = {std::uint8_t((c.b * c.a + 127) / 255), std::uint8_t((c.g * c.a + 127) / 255),
                                    std::uint8_t((c.r * c.a + 127) / 255), c.a};
        std::uint8_t* row = img.row(y);
        for (std::uint32_t x = 0; x < img.width; ++x)
            std::copy(px, px + 4, row + std::size_t(x) * 4);
    }
}

void fill_ellipse(Image& img, double cx, double cy, double rx, double ry, Colour c) {
    if (rx <= 0 || ry <= 0)
        return;
    raster(img, cy - ry, cy + ry, c, [&](double y) {
        const double dy = (y - cy) / ry;
        if (dy * dy > 1.0)
            return Span{1, 0};
        const double half = rx * std::sqrt(1.0 - dy * dy);
        return Span{cx - half, cx + half};
    });
}

void fill_round_rect(Image& img, double x, double y, double w, double h, double radius, Colour c) {
    if (w <= 0 || h <= 0)
        return;
    const double r = std::clamp(radius, 0.0, std::min(w, h) / 2);
    raster(img, y, y + h, c, [&](double py) {
        if (py < y || py > y + h)
            return Span{1, 0};
        const double qy = std::max({y + r - py, py - (y + h - r), 0.0});
        if (qy > r)
            return Span{1, 0};
        const double e = r - std::sqrt(r * r - qy * qy);
        return Span{x + e, x + w - e};
    });
}

void over(Image& dst, const Image& src) {
    if (dst.width != src.width || dst.height != src.height)
        return;
    for (std::size_t i = 0; i + 3 < dst.px.size(); i += 4) {
        const std::uint32_t a = src.px[i + 3];
        if (a == 0)
            continue;
        const std::uint32_t inv = 255 - a;
        for (int k = 0; k < 4; ++k)
            dst.px[i + std::size_t(k)] =
                std::uint8_t(src.px[i + std::size_t(k)] + (std::uint32_t(dst.px[i + std::size_t(k)]) * inv + 127) / 255);
    }
}

void shade(Image& img, const std::vector<std::uint16_t>& k_row, const std::vector<std::uint16_t>& k_col) {
    if (k_row.size() != img.height || k_col.size() != img.width)
        return;
    for (std::uint32_t y = 0; y < img.height; ++y) {
        std::uint8_t* row = img.row(y);
        const std::uint32_t ky = k_row[y];
        for (std::uint32_t x = 0; x < img.width; ++x) {
            const std::uint32_t k = ky * k_col[x]; // 0 to 65536
            for (int c = 0; c < 3; ++c)
                row[x * 4 + std::uint32_t(c)] = std::uint8_t((row[x * 4 + std::uint32_t(c)] * k + 32768) >> 16);
        }
    }
}

} // namespace playplay::show::draw
