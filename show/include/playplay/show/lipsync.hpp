// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Lip sync from a voice stem (docs/nhtv.md). Each video frame reads exactly
// the samples that play during it (frame * 48000 / fps up to the next frame),
// so a mouth can never drift from its voice. How loud those samples are sets
// how far the mouth opens; how often the wave crosses zero tells bright
// sounds (ee, s) from dark ones (oo, oh), which set its shape.
#pragma once

#include "playplay/show/wav.hpp"

#include <cstdint>
#include <vector>

namespace playplay::show {

enum class Viseme : std::uint8_t { Rest, Small, Open, Wide, Round };
const char* viseme_name(Viseme v) noexcept;

struct LipFrame {
    float open = 0.0f; ///< 0 closed to 1 wide open
    Viseme shape = Viseme::Rest;
    float level_db = -96.0f; ///< the frame's loudness (RMS)
};

class LipTrack {
  public:
    LipTrack() = default;
    /// Works out `frames` frames from a 48 kHz clip at fps_num/fps_den.
    static LipTrack from_clip(const WavClip& clip, int fps_num, int fps_den, std::uint64_t frames);
    /// Past the end (or with no clip): resting.
    LipFrame at(std::uint64_t frame) const noexcept;
    std::size_t size() const noexcept { return f_.size(); }

  private:
    std::vector<LipFrame> f_;
};

} // namespace playplay::show
