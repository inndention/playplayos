// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/gfx/pixels.hpp"

#include <algorithm>
#include <cstring>

namespace playplay::gfx {
namespace {

using core::PixelFormat;

// BT.709 limited range, Q16 fixed point. Y = 16 + 219 * (Kr R + Kg G + Kb B)/255,
// Cb = 128 + 224 * (B - Y')/(1.8556 * 255), Cr = 128 + 224 * (R - Y')/(1.5748 * 255).
constexpr std::int32_t kYR = 11966, kYG = 40254, kYB = 4064;    // 219/255 * Kx * 65536
constexpr std::int32_t kCbR = -6596, kCbG = -22189, kCbB = 28784; // 224/255 / 1.8556
constexpr std::int32_t kCrR = 28784, kCrG = -26145, kCrB = -2639; // 224/255 / 1.5748

inline std::uint8_t clamp8(std::int32_t v) noexcept {
    return static_cast<std::uint8_t>(std::clamp(v, 0, 255));
}

inline std::uint8_t* row(Frame& f, std::uint32_t y) noexcept {
    return reinterpret_cast<std::uint8_t*>(f.data) + std::size_t(y) * f.stride;
}
inline const std::uint8_t* row(const Frame& f, std::uint32_t y) noexcept {
    return reinterpret_cast<const std::uint8_t*>(f.data) + std::size_t(y) * f.stride;
}

void fill_span_uyvy(std::uint8_t* p, std::uint32_t x0, std::uint32_t x1, YCbCr c) noexcept {
    x0 &= ~1u; // pixel pairs share chroma
    for (std::uint32_t x = x0; x < x1; x += 2) {
        std::uint8_t* q = p + x * 2;
        q[0] = c.cb;
        q[1] = c.y;
        q[2] = c.cr;
        q[3] = c.y;
    }
}

Rect clip(Rect r, std::uint32_t w, std::uint32_t h) noexcept {
    if (r.empty())
        return Rect{0, 0, w, h};
    const std::uint32_t x0 = std::min(r.x, w), y0 = std::min(r.y, h);
    const std::uint32_t x1 = std::min(r.x + r.w, w), y1 = std::min(r.y + r.h, h);
    return Rect{x0, y0, x1 - x0, y1 - y0};
}

} // namespace

YCbCr to_ycbcr709(std::uint8_t r, std::uint8_t g, std::uint8_t b) noexcept {
    const std::int32_t y = 16 + ((kYR * r + kYG * g + kYB * b + 32768) >> 16);
    const std::int32_t cb = 128 + ((kCbR * r + kCbG * g + kCbB * b + 32768) >> 16);
    const std::int32_t cr = 128 + ((kCrR * r + kCrG * g + kCrB * b + 32768) >> 16);
    return YCbCr{clamp8(y), clamp8(cb), clamp8(cr)};
}

void fill_uyvy(Frame& f, YCbCr c) noexcept {
    for (std::uint32_t y = 0; y < f.desc.height; ++y)
        fill_span_uyvy(row(f, y), 0, f.desc.width, c);
}

void draw_bars_uyvy(Frame& f) noexcept {
    const std::uint32_t w = f.desc.width, h = f.desc.height;
    constexpr std::uint8_t k75 = 191; // 75% of 255
    const YCbCr bars[7] = {
        to_ycbcr709(k75, k75, k75), to_ycbcr709(k75, k75, 0), to_ycbcr709(0, k75, k75),
        to_ycbcr709(0, k75, 0),     to_ycbcr709(k75, 0, k75), to_ycbcr709(k75, 0, 0),
        to_ycbcr709(0, 0, k75)};
    const YCbCr reverse[7] = {bars[6], to_ycbcr709(0, 0, 0), bars[4], to_ycbcr709(0, 0, 0),
                              bars[2], to_ycbcr709(0, 0, 0), bars[0]};
    const YCbCr black = to_ycbcr709(0, 0, 0), white = to_ycbcr709(255, 255, 255);
    const YCbCr minus_i{16, 158, 95}, plus_q{16, 174, 149}; // approximately, as SMPTE EG 1
    const YCbCr sub_black{7, 128, 128}, super_black{25, 128, 128};

    const std::uint32_t top = h * 2 / 3, mid = h * 3 / 4;
    for (std::uint32_t y = 0; y < h; ++y) {
        std::uint8_t* p = row(f, y);
        for (std::uint32_t i = 0; i < 7; ++i) {
            const std::uint32_t x0 = w * i / 7, x1 = w * (i + 1) / 7;
            if (y < top)
                fill_span_uyvy(p, x0, x1, bars[i]);
            else if (y < mid)
                fill_span_uyvy(p, x0, x1, reverse[i]);
        }
        if (y >= mid) {
            const std::uint32_t b = w * 5 / 28; // bottom row cells
            fill_span_uyvy(p, 0, b, minus_i);
            fill_span_uyvy(p, b, 2 * b, white);
            fill_span_uyvy(p, 2 * b, 3 * b, plus_q);
            fill_span_uyvy(p, 3 * b, w * 5 / 7, black);
            const std::uint32_t pl = w * 5 / 7, step = w / 21;
            fill_span_uyvy(p, pl, pl + step, sub_black);
            fill_span_uyvy(p, pl + step, pl + 2 * step, black);
            fill_span_uyvy(p, pl + 2 * step, pl + 3 * step, super_black);
            fill_span_uyvy(p, pl + 3 * step, w, black);
        }
    }
}

void clear_bgra(Frame& f) noexcept {
    for (std::uint32_t y = 0; y < f.desc.height; ++y)
        std::memset(row(f, y), 0, std::size_t(f.desc.width) * 4);
    f.active = Rect{0, 0, 0, 0};
}

void fill_rect_bgra(Frame& f, Rect r, Colour c) noexcept {
    const Rect k = clip(r, f.desc.width, f.desc.height);
    const std::uint8_t pr = static_cast<std::uint8_t>((c.r * c.a + 127) / 255);
    const std::uint8_t pg = static_cast<std::uint8_t>((c.g * c.a + 127) / 255);
    const std::uint8_t pb = static_cast<std::uint8_t>((c.b * c.a + 127) / 255);
    for (std::uint32_t y = k.y; y < k.y + k.h; ++y) {
        std::uint8_t* p = row(f, y) + std::size_t(k.x) * 4;
        for (std::uint32_t x = 0; x < k.w; ++x, p += 4) {
            p[0] = pb;
            p[1] = pg;
            p[2] = pr;
            p[3] = c.a;
        }
    }
}

Rect coverage_bgra(const Frame& f) noexcept {
    std::uint32_t x0 = f.desc.width, y0 = f.desc.height, x1 = 0, y1 = 0;
    for (std::uint32_t y = 0; y < f.desc.height; ++y) {
        const std::uint8_t* p = row(f, y);
        for (std::uint32_t x = 0; x < f.desc.width; ++x) {
            if (p[x * 4 + 3] != 0) {
                x0 = std::min(x0, x);
                x1 = std::max(x1, x + 1);
                y0 = std::min(y0, y);
                y1 = std::max(y1, y + 1);
            }
        }
    }
    if (x1 <= x0 || y1 <= y0)
        return Rect{0, 0, 0, 0};
    return Rect{x0, y0, x1 - x0, y1 - y0};
}

namespace {
// Blend one premultiplied key sample over a destination sample. `off` is the
// limited-range offset (16 for Y', 128 for Cb/Cr), `term` the colour term of
// the premultiplied RGB, `a` the key alpha 0-255.
inline std::uint8_t over(std::int32_t off, std::int32_t term, std::int32_t a,
                         std::uint8_t dst) noexcept {
    return clamp8((off * a + 127) / 255 + term + (dst * (255 - a) + 127) / 255);
}
inline std::int32_t yterm(std::int32_t r, std::int32_t g, std::int32_t b) noexcept {
    return (kYR * r + kYG * g + kYB * b + 32768) >> 16;
}
inline std::int32_t cbterm(std::int32_t r, std::int32_t g, std::int32_t b) noexcept {
    return (kCbR * r + kCbG * g + kCbB * b + 32768) >> 16;
}
inline std::int32_t crterm(std::int32_t r, std::int32_t g, std::int32_t b) noexcept {
    return (kCrR * r + kCrG * g + kCrB * b + 32768) >> 16;
}
} // namespace

void key_bgra_over_uyvy(const Frame& video, const Frame& key, std::uint8_t opacity,
                        Frame& dst) noexcept {
    const std::uint32_t w = video.desc.width, h = video.desc.height;
    if (&dst != &video) {
        for (std::uint32_t y = 0; y < h; ++y)
            std::memcpy(row(dst, y), row(video, y), std::size_t(w) * 2);
    }
    const Rect a = clip(key.active, std::min(w, key.desc.width), std::min(h, key.desc.height));
    if (a.empty() || opacity == 0)
        return;
    const std::uint32_t x0 = a.x & ~1u, x1 = std::min(w & ~1u, (a.x + a.w + 1) & ~1u);
    const std::int32_t op = opacity + (opacity >> 7); // 0-256

    for (std::uint32_t y = a.y; y < a.y + a.h; ++y) {
        const std::uint8_t* k = row(key, y);
        std::uint8_t* q = row(dst, y) + std::size_t(x0) * 2;
        for (std::uint32_t x = x0; x < x1; x += 2, q += 4) {
            const std::uint8_t* k0 = k + std::size_t(x) * 4;
            const std::uint8_t* k1 = k0 + 4;
            const std::int32_t a0 = (k0[3] * op) >> 8, a1 = (k1[3] * op) >> 8;
            if ((a0 | a1) == 0)
                continue;
            const std::int32_t b0 = (k0[0] * op) >> 8, g0 = (k0[1] * op) >> 8, r0 = (k0[2] * op) >> 8;
            const std::int32_t b1 = (k1[0] * op) >> 8, g1 = (k1[1] * op) >> 8, r1 = (k1[2] * op) >> 8;
            q[1] = over(16, yterm(r0, g0, b0), a0, q[1]);
            q[3] = over(16, yterm(r1, g1, b1), a1, q[3]);
            // 4:2:2: the pair shares chroma, so blend it with the pair's average.
            const std::int32_t am = (a0 + a1 + 1) >> 1;
            const std::int32_t rm = (r0 + r1 + 1) >> 1, gm = (g0 + g1 + 1) >> 1, bm = (b0 + b1 + 1) >> 1;
            q[0] = over(128, cbterm(rm, gm, bm), am, q[0]);
            q[2] = over(128, crterm(rm, gm, bm), am, q[2]);
        }
    }
}

void dissolve_uyvy(const Frame& a, const Frame& b, std::uint32_t mix, Frame& dst) noexcept {
    // UYVY is linear in every byte (the chroma offsets cancel), so a dissolve
    // is a straight per-byte mix.
    const std::int32_t m = static_cast<std::int32_t>(std::min(mix, 256u));
    const std::size_t n = std::size_t(a.desc.width) * 2;
    for (std::uint32_t y = 0; y < a.desc.height; ++y) {
        const std::uint8_t* pa = row(a, y);
        const std::uint8_t* pb = row(b, y);
        std::uint8_t* pd = row(dst, y);
        for (std::size_t i = 0; i < n; ++i)
            pd[i] = static_cast<std::uint8_t>(pa[i] + (((pb[i] - pa[i]) * m) >> 8));
    }
}

void wipe_uyvy(const Frame& a, const Frame& b, std::uint32_t pos, std::uint32_t softness,
               Frame& dst) noexcept {
    const std::uint32_t w = a.desc.width;
    // Edge centre in pixels, travelling from -softness to w + softness so the
    // wipe starts and ends clean.
    const std::int64_t span = std::int64_t(w) + 2 * std::int64_t(softness);
    const std::int64_t edge = -std::int64_t(softness) + (span * std::min(pos, 65536u)) / 65536;
    for (std::uint32_t y = 0; y < a.desc.height; ++y) {
        const std::uint8_t* pa = row(a, y);
        const std::uint8_t* pb = row(b, y);
        std::uint8_t* pd = row(dst, y);
        for (std::uint32_t x = 0; x < w; x += 2) {
            std::int32_t m; // 0 = all a, 256 = all b
            const std::int64_t d = edge - std::int64_t(x);
            if (softness == 0)
                m = d > 0 ? 256 : 0;
            else
                m = static_cast<std::int32_t>(
                    std::clamp<std::int64_t>(128 + d * 128 / std::int64_t(softness), 0, 256));
            const std::size_t i = std::size_t(x) * 2;
            for (std::size_t j = i; j < i + 4; ++j)
                pd[j] = static_cast<std::uint8_t>(pa[j] + (((pb[j] - pa[j]) * m) >> 8));
        }
    }
}

void bgra_to_uyvy(const Frame& src, Frame& dst) noexcept {
    const std::uint32_t w = std::min(src.desc.width, dst.desc.width) & ~1u;
    const std::uint32_t h = std::min(src.desc.height, dst.desc.height);
    for (std::uint32_t y = 0; y < h; ++y) {
        const std::uint8_t* s = row(src, y);
        std::uint8_t* d = row(dst, y);
        for (std::uint32_t x = 0; x < w; x += 2) {
            const std::uint8_t* p0 = s + std::size_t(x) * 4;
            const std::uint8_t* p1 = p0 + 4;
            // Premultiplied over black is just the premultiplied colour.
            d[x * 2 + 1] = clamp8(16 + yterm(p0[2], p0[1], p0[0]));
            d[x * 2 + 3] = clamp8(16 + yterm(p1[2], p1[1], p1[0]));
            const std::int32_t r = (p0[2] + p1[2] + 1) >> 1, g = (p0[1] + p1[1] + 1) >> 1,
                               b = (p0[0] + p1[0] + 1) >> 1;
            d[x * 2] = clamp8(128 + cbterm(r, g, b));
            d[x * 2 + 2] = clamp8(128 + crterm(r, g, b));
        }
    }
}

} // namespace playplay::gfx
