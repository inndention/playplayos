// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Pictures that graphics are built from: an owned premultiplied BGRA8 image,
// PNG load and save, and drawing images and text into BGRA8 frames. These run
// on the control thread when a graphic changes, never on the tick.
#pragma once

#include "playplay/core/frame.hpp"
#include "playplay/gfx/pixels.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace playplay::gfx {

/// An owned premultiplied BGRA8 picture.
struct Image {
    std::uint32_t width = 0, height = 0;
    std::vector<std::uint8_t> px; ///< width * height * 4 bytes, premultiplied BGRA

    Image() = default;
    Image(std::uint32_t w, std::uint32_t h) : width(w), height(h), px(std::size_t(w) * h * 4, 0) {}
    std::uint8_t* row(std::uint32_t y) noexcept { return px.data() + std::size_t(y) * width * 4; }
    const std::uint8_t* row(std::uint32_t y) const noexcept {
        return px.data() + std::size_t(y) * width * 4;
    }
    /// Point `f` at this image's pixels (no copy). The image must outlive it.
    void view(Frame& f) noexcept;
};

/// Load a PNG (any colour type) as premultiplied BGRA8. Empty image on error,
/// with `error` filled in.
Image load_png(const std::string& path, std::string* error = nullptr);

/// Save a BGRA8 frame (premultiplied) or a UYVY frame as an RGBA PNG.
bool save_png(const std::string& path, const Frame& f, std::string* error = nullptr);

/// Draw `img` over `dst` (BGRA8) with its top-left at (x, y), premultiplied
/// "over". Clipped to `dst`.
void draw_image(Frame& dst, const Image& img, std::int32_t x, std::int32_t y) noexcept;

/// A copy of `src` resized to w x h. Shrinking averages every source pixel
/// that falls under a destination pixel (so a 256 px icon stays clean at
/// 24 px); growing interpolates between neighbours. Empty if either size is 0.
Image scale_image(const Image& src, std::uint32_t w, std::uint32_t h);

/// `src` scaled to fill w x h without stretching, centred, with whatever
/// sticks out trimmed off (like a wallpaper set to "fill").
Image cover_image(const Image& src, std::uint32_t w, std::uint32_t h);

/// Draw `img` with every pixel's strength scaled by alpha/255.
void draw_image(Frame& dst, const Image& img, std::int32_t x, std::int32_t y, std::uint8_t alpha) noexcept;

/// Glyph rendering through FreeType. One renderer per font and pixel size.
class TextRenderer {
  public:
    TextRenderer(const std::string& font_path, std::uint32_t pixel_size);
    ~TextRenderer();
    TextRenderer(const TextRenderer&) = delete;
    TextRenderer& operator=(const TextRenderer&) = delete;

    bool ok() const noexcept;
    const std::string& error() const noexcept { return error_; }

    /// Width in pixels of `utf8` set on one line.
    std::uint32_t measure(const std::string& utf8);
    std::uint32_t ascender() const noexcept;
    std::uint32_t line_height() const noexcept;

    /// Draw `utf8` with its baseline at y and its left edge at x. Returns the
    /// x after the last glyph.
    std::int32_t draw(Frame& dst, std::int32_t x, std::int32_t baseline, const std::string& utf8,
                      Colour c);
    /// Same, into an owned image.
    std::int32_t draw(Image& dst, std::int32_t x, std::int32_t baseline, const std::string& utf8,
                      Colour c);

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    std::string error_;
};

/// A font that ships with Debian, for defaults and tests. Empty if none found.
std::string default_font_path();

} // namespace playplay::gfx
