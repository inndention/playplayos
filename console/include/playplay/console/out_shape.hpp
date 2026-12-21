// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Shaping a picture on its way out: stretch it to another size with a
// classic resampling filter, and change its frame rate (repeating frames, or
// blending neighbours for smooth motion). Used by the outputs that copy
// pictures (NDI, display, virtual camera).
#pragma once

#include "playplay/core/frame.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace playplay::console {

/// The resampling filters, quickest first: nearest, bilinear, bicubic
/// (Catmull-Rom), lanczos (three lobes, the sharpest).
const std::vector<std::string>& stretch_filters();
bool known_stretch(std::string_view name) noexcept;

/// "1920x1080" -> 1920, 1080. Widths are even (pictures are UYVY), 16 to
/// 7680 wide and 16 to 4320 high. Empty is "keep the source's size".
bool parse_out_size(std::string_view s, std::uint32_t& w, std::uint32_t& h) noexcept;
/// "59.94", "50", "29.97", "25", "24", "23.976", "30", "60" (or n/d) to a rate.
/// Empty is "keep the source's rate".
bool parse_out_rate(std::string_view s, core::Rate& r) noexcept;
/// The ways a rate changes: repeat (drop or repeat whole frames) or blend
/// (each new frame mixes its two neighbours by time: smooth motion, no
/// judder, a frame of delay).
const std::vector<std::string>& retime_modes();

/// A ready-made shape for an output, for one-press choices on the Outputs tab.
struct ShapePreset {
    std::string size, stretch, rate, retime;
};
/// The presets, in the order the Shape button steps through them. The first
/// is "as it comes" (no stretch, no rate change).
const std::vector<ShapePreset>& shape_presets();
/// Short words for a shape: "as it comes", "1920x1080 lanczos",
/// "1920x1080 bicubic, 59.94 blended", "59.94 repeated".
std::string shape_label(const std::string& size, const std::string& stretch, const std::string& rate,
                        const std::string& retime);

/// A separable resampler for UYVY pictures. Set it up once per size pair,
/// then run it per picture. Not thread-safe; one per output.
class Stretcher {
  public:
    /// False for a filter it doesn't know or a size it can't do.
    bool setup(std::uint32_t sw, std::uint32_t sh, std::uint32_t dw, std::uint32_t dh, std::string_view filter);
    /// `dst` holds dw*2*dh bytes (rows packed tight).
    void run(const std::uint8_t* src, std::uint32_t src_stride, std::uint8_t* dst);
    std::uint32_t out_w() const noexcept { return dw_; }
    std::uint32_t out_h() const noexcept { return dh_; }

    /// One output sample: its first source sample and Q14 weights.
    struct Taps {
        std::uint32_t first = 0;
        std::vector<std::int16_t> w;
    };
    /// The taps for one direction (exposed for the tests).
    static std::vector<Taps> taps(std::uint32_t src, std::uint32_t dst, std::string_view filter);

  private:
    std::uint32_t sw_ = 0, sh_ = 0, dw_ = 0, dh_ = 0;
    std::vector<Taps> hy_, hc_, vy_;          // luma across, chroma across, both down
    std::vector<std::uint8_t> y_, u_, v_;     // after the across pass: dw (or dw/2) x sh
};

/// Changes the frame rate of a stream of pictures. push() each picture as it
/// arrives with the time it arrived; at() makes the picture for an output
/// time. Blending lags one source frame so it always has both neighbours.
class Retimer {
  public:
    void reset(core::Rate out, bool blend);
    /// A copy of a picture (rows packed tight, w*2*h bytes).
    void push(const std::uint8_t* pic, std::uint32_t w, std::uint32_t h, std::int64_t t_ns);
    bool ready() const noexcept { return have_ > 0; }
    /// The picture for output time `t_ns` into `out` (w*2*h bytes); false
    /// before the first push.
    bool at(std::int64_t t_ns, std::vector<std::uint8_t>& out) const;
    std::int64_t period_ns() const noexcept { return period_; }
    std::uint32_t w() const noexcept { return w_; }
    std::uint32_t h() const noexcept { return h_; }

  private:
    std::int64_t period_ = 0;
    bool blend_ = true;
    int have_ = 0;
    std::uint32_t w_ = 0, h_ = 0;
    std::vector<std::uint8_t> prev_, cur_;
    std::int64_t t_prev_ = 0, t_cur_ = 0, gap_ = 0;
};

} // namespace playplay::console
