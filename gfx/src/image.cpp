// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/gfx/image.hpp"

#include <png.h>

#include <algorithm>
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
