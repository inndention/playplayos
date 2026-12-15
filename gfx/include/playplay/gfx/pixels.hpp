// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Pixel maths for the CPU picture path: colour bars, keying premultiplied
// BGRA graphics over 4:2:2 video, dissolves, wipes and BGRA-to-video
// conversion. All BT.709, limited range (Y 16-235, C 16-240), the way SDI and
// broadcast files carry it. None of these allocate. On the GPU path (phase 1)
// each one becomes a shader with the same maths and the same tests.
#pragma once

#include "playplay/core/frame.hpp"

#include <cstdint>

namespace playplay::gfx {

using core::Frame;
using core::Rect;

/// A straight (not premultiplied) 8-bit colour.
struct Colour {
    std::uint8_t r = 0, g = 0, b = 0, a = 255;
};

/// One BT.709 limited-range Y'CbCr sample.
struct YCbCr {
    std::uint8_t y = 16, cb = 128, cr = 128;
};

YCbCr to_ycbcr709(std::uint8_t r, std::uint8_t g, std::uint8_t b) noexcept;

/// SMPTE-style 75% colour bars into a UYVY frame: seven bars over the top two
/// thirds, then reverse blue bars, then -I, white, +Q, black and PLUGE.
void draw_bars_uyvy(Frame& f) noexcept;

/// Fill a UYVY frame with one colour.
void fill_uyvy(Frame& f, YCbCr c) noexcept;

/// Fill a rectangle of a BGRA8 frame with a colour (stored premultiplied).
void fill_rect_bgra(Frame& f, Rect r, Colour c) noexcept;

/// Clear a BGRA8 frame to fully transparent.
void clear_bgra(Frame& f) noexcept;

/// The smallest rectangle holding every pixel of `f` with any coverage.
Rect coverage_bgra(const Frame& f) noexcept;

/// dst = key over video, where `key` is premultiplied BGRA8 the same size as
/// `video` (UYVY) and `opacity` (0-255) fades the whole key. Only `key.active`
/// is blended; the rest of `dst` comes straight from `video`. `dst` may be
/// `video` itself to key in place.
void key_bgra_over_uyvy(const Frame& video, const Frame& key, std::uint8_t opacity,
                        Frame& dst) noexcept;

/// dst = a + (b - a) * mix / 256, for two UYVY frames (a dissolve).
void dissolve_uyvy(const Frame& a, const Frame& b, std::uint32_t mix, Frame& dst) noexcept;

/// Left-to-right wipe from `a` to `b`. `pos` is 0-65536 across the picture;
/// `softness` is the edge width in pixels (0 = hard edge).
void wipe_uyvy(const Frame& a, const Frame& b, std::uint32_t pos, std::uint32_t softness,
               Frame& dst) noexcept;

/// Convert a premultiplied BGRA8 frame to UYVY, over black.
void bgra_to_uyvy(const Frame& src, Frame& dst) noexcept;

} // namespace playplay::gfx
