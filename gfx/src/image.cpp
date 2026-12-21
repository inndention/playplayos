// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/gfx/image.hpp"

#include <png.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>
#include <cstdio>
#include <memory>
#include <sys/stat.h>

namespace playplay::gfx {

void Image::view(Frame& f) noexcept {
    f.desc.width = width;
    f.desc.height = height;
    f.desc.format = core::PixelFormat::BGRA8;
    f.data = reinterpret_cast<std::byte*>(px.data());
    f.stride = width * 4;
    f.active = core::Rect{};
}

Image load_png(const std::string& path, std::string* error) {
    png_image pi{};
    pi.version = PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_file(&pi, path.c_str())) {
        if (error)
            *error = pi.message;
        return {};
    }
    pi.format = PNG_FORMAT_BGRA;
    Image img(pi.width, pi.height);
    if (!png_image_finish_read(&pi, nullptr, img.px.data(), 0, nullptr)) {
        if (error)
            *error = pi.message;
        png_image_free(&pi);
        return {};
    }
    for (std::size_t i = 0; i < img.px.size(); i += 4) { // premultiply
        const unsigned a = img.px[i + 3];
        for (int c = 0; c < 3; ++c)
            img.px[i + c] = static_cast<std::uint8_t>((img.px[i + c] * a + 127) / 255);
    }
    return img;
}

bool save_png(const std::string& path, const Frame& f, std::string* error) {
    const std::uint32_t w = f.desc.width, h = f.desc.height;
    std::vector<std::uint8_t> rgba(std::size_t(w) * h * 4);
    const auto* base = reinterpret_cast<const std::uint8_t*>(f.data);
    for (std::uint32_t y = 0; y < h; ++y) {
        const std::uint8_t* s = base + std::size_t(y) * f.stride;
        std::uint8_t* d = rgba.data() + std::size_t(y) * w * 4;
        if (f.desc.format == core::PixelFormat::BGRA8) {
            for (std::uint32_t x = 0; x < w; ++x) {
                const unsigned a = s[x * 4 + 3];
                for (int c = 0; c < 3; ++c) { // un-premultiply
                    const unsigned v = a ? (s[x * 4 + 2 - c] * 255u + a / 2) / a : 0;
                    d[x * 4 + c] = static_cast<std::uint8_t>(std::min(255u, v));
                }
                d[x * 4 + 3] = static_cast<std::uint8_t>(a);
            }
        } else if (f.desc.format == core::PixelFormat::UYVY) {
            for (std::uint32_t x = 0; x < w; ++x) {
                const std::uint8_t* p = s + (x & ~1u) * 2;
                const double Y = (s[x * 2 + 1] - 16) / 219.0;
                const double cb = (p[0] - 128) / 224.0, cr = (p[2] - 128) / 224.0;
                const double r = Y + 1.5748 * cr, b = Y + 1.8556 * cb;
                const double g = (Y - 0.2126 * r - 0.0722 * b) / 0.7152;
                auto q = [](double v) {
                    return static_cast<std::uint8_t>(std::clamp(v * 255.0 + 0.5, 0.0, 255.0));
                };
                d[x * 4] = q(r);
                d[x * 4 + 1] = q(g);
                d[x * 4 + 2] = q(b);
                d[x * 4 + 3] = 255;
            }
        } else {
            if (error)
                *error = "save_png handles BGRA8 and UYVY frames";
            return false;
        }
    }
    png_image pi{};
    pi.version = PNG_IMAGE_VERSION;
    pi.width = w;
    pi.height = h;
    pi.format = PNG_FORMAT_RGBA;
    if (!png_image_write_to_file(&pi, path.c_str(), 0, rgba.data(), 0, nullptr)) {
        if (error)
            *error = pi.message;
        return false;
    }
    return true;
}

void draw_image(Frame& dst, const Image& img, std::int32_t x, std::int32_t y) noexcept {
    const std::int32_t dw = static_cast<std::int32_t>(dst.desc.width);
    const std::int32_t dh = static_cast<std::int32_t>(dst.desc.height);
    const std::int32_t x0 = std::max(0, x), y0 = std::max(0, y);
    const std::int32_t x1 = std::min(dw, x + static_cast<std::int32_t>(img.width));
    const std::int32_t y1 = std::min(dh, y + static_cast<std::int32_t>(img.height));
    auto* base = reinterpret_cast<std::uint8_t*>(dst.data);
    for (std::int32_t yy = y0; yy < y1; ++yy) {
        const std::uint8_t* s = img.row(static_cast<std::uint32_t>(yy - y));
        std::uint8_t* d = base + std::size_t(yy) * dst.stride;
        for (std::int32_t xx = x0; xx < x1; ++xx) {
            const std::uint8_t* p = s + std::size_t(xx - x) * 4;
            std::uint8_t* q = d + std::size_t(xx) * 4;
            const unsigned ia = 255u - p[3];
            for (int c = 0; c < 4; ++c)
                q[c] = static_cast<std::uint8_t>(p[c] + (q[c] * ia + 127) / 255);
        }
    }
}

void draw_image(Frame& dst, const Image& img, std::int32_t x, std::int32_t y, std::uint8_t alpha) noexcept {
    if (alpha == 255) {
        draw_image(dst, img, x, y);
        return;
    }
    const std::int32_t dw = static_cast<std::int32_t>(dst.desc.width);
    const std::int32_t dh = static_cast<std::int32_t>(dst.desc.height);
    const std::int32_t x0 = std::max(0, x), y0 = std::max(0, y);
    const std::int32_t x1 = std::min(dw, x + static_cast<std::int32_t>(img.width));
    const std::int32_t y1 = std::min(dh, y + static_cast<std::int32_t>(img.height));
    auto* base = reinterpret_cast<std::uint8_t*>(dst.data);
    for (std::int32_t yy = y0; yy < y1; ++yy) {
        const std::uint8_t* s = img.row(static_cast<std::uint32_t>(yy - y));
        std::uint8_t* d = base + std::size_t(yy) * dst.stride;
        for (std::int32_t xx = x0; xx < x1; ++xx) {
            const std::uint8_t* p = s + std::size_t(xx - x) * 4;
            std::uint8_t* q = d + std::size_t(xx) * 4;
            unsigned pc[4];
            for (int c = 0; c < 4; ++c)
                pc[c] = (p[c] * unsigned(alpha) + 127) / 255;
            const unsigned ia = 255u - pc[3];
            for (int c = 0; c < 4; ++c)
                q[c] = static_cast<std::uint8_t>(pc[c] + (q[c] * ia + 127) / 255);
        }
    }
}

namespace {

// One axis of a resize: for each output position, the source positions it
// reads and how much each counts. Shrinking takes the area under the output
// pixel; growing takes the two nearest neighbours.
struct Tap {
    std::uint32_t first = 0;
    std::vector<float> w;
};

std::vector<Tap> taps(std::uint32_t from, std::uint32_t to) {
    std::vector<Tap> out(to);
    const double scale = double(from) / double(to);
    for (std::uint32_t o = 0; o < to; ++o) {
        Tap& t = out[o];
        if (scale > 1.0) {
            const double a = o * scale, b = (o + 1) * scale;
            const auto i0 = static_cast<std::uint32_t>(a);
            const auto i1 = std::min<std::uint32_t>(from, static_cast<std::uint32_t>(std::ceil(b)));
            t.first = i0;
            for (std::uint32_t i = i0; i < i1; ++i) {
                const double lo = std::max(a, double(i)), hi = std::min(b, double(i + 1));
                t.w.push_back(static_cast<float>((hi - lo) / scale));
            }
        } else {
            double c = (o + 0.5) * scale - 0.5;
            c = std::clamp(c, 0.0, double(from - 1));
            const auto i0 = static_cast<std::uint32_t>(c);
            const double f = c - i0;
            t.first = i0;
            t.w.push_back(static_cast<float>(1.0 - f));
            if (i0 + 1 < from)
                t.w.push_back(static_cast<float>(f));
        }
    }
    return out;
}

} // namespace

Image scale_image(const Image& src, std::uint32_t w, std::uint32_t h) {
    if (w == 0 || h == 0 || src.width == 0 || src.height == 0)
        return {};
    if (w == src.width && h == src.height)
        return src;
    const auto tx = taps(src.width, w), ty = taps(src.height, h);
    // Across first, into floats, then down.
    std::vector<float> mid(std::size_t(w) * src.height * 4);
    for (std::uint32_t y = 0; y < src.height; ++y) {
        const std::uint8_t* s = src.row(y);
        float* m = mid.data() + std::size_t(y) * w * 4;
        for (std::uint32_t x = 0; x < w; ++x) {
            float acc[4] = {0, 0, 0, 0};
            const Tap& t = tx[x];
            for (std::size_t k = 0; k < t.w.size(); ++k) {
                const std::uint8_t* p = s + (std::size_t(t.first) + k) * 4;
                for (int c = 0; c < 4; ++c)
                    acc[c] += t.w[k] * p[c];
            }
            for (int c = 0; c < 4; ++c)
                m[std::size_t(x) * 4 + std::size_t(c)] = acc[c];
        }
    }
    Image out(w, h);
    for (std::uint32_t y = 0; y < h; ++y) {
        const Tap& t = ty[y];
        std::uint8_t* d = out.row(y);
        for (std::uint32_t x = 0; x < w; ++x) {
            float acc[4] = {0, 0, 0, 0};
            for (std::size_t k = 0; k < t.w.size(); ++k) {
                const float* m = mid.data() + ((std::size_t(t.first) + k) * w + x) * 4;
                for (int c = 0; c < 4; ++c)
                    acc[c] += t.w[k] * m[c];
            }
            for (int c = 0; c < 4; ++c)
                d[std::size_t(x) * 4 + std::size_t(c)] =
                    static_cast<std::uint8_t>(std::clamp(acc[c] + 0.5f, 0.0f, 255.0f));
            // Premultiplied: no colour may exceed its alpha.
            for (int c = 0; c < 3; ++c)
                d[std::size_t(x) * 4 + std::size_t(c)] = std::min(d[std::size_t(x) * 4 + std::size_t(c)], d[std::size_t(x) * 4 + 3]);
        }
    }
    return out;
}

Image cover_image(const Image& src, std::uint32_t w, std::uint32_t h) {
    if (w == 0 || h == 0 || src.width == 0 || src.height == 0)
        return {};
    // The largest piece of the source with the target's shape, centred.
    std::uint32_t cw = src.width, ch = src.height;
    if (std::uint64_t(src.width) * h > std::uint64_t(src.height) * w)
        cw = std::max<std::uint32_t>(1, static_cast<std::uint32_t>(std::uint64_t(src.height) * w / h));
    else
        ch = std::max<std::uint32_t>(1, static_cast<std::uint32_t>(std::uint64_t(src.width) * h / w));
    Image crop(cw, ch);
    const std::uint32_t ox = (src.width - cw) / 2, oy = (src.height - ch) / 2;
    for (std::uint32_t y = 0; y < ch; ++y)
        std::memcpy(crop.row(y), src.row(oy + y) + std::size_t(ox) * 4, std::size_t(cw) * 4);
    return scale_image(crop, w, h);
}

std::string default_font_path() {
    static const char* const kFonts[] = {
        "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf",
        "/usr/share/fonts/truetype/freefont/FreeSansBold.ttf",
    };
    struct stat st{};
    for (const char* p : kFonts)
        if (::stat(p, &st) == 0)
            return p;
    return {};
}

} // namespace playplay::gfx
