// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// H.264 encoding for network screens (casting): smart TVs, Chromecasts and
// browsers all play H.264, where few of them play MPEG-2. It is the same
// patched x262 library as the MPEG-2 encoder, run in its H.264 mode, tuned
// for low delay: no B pictures, a key picture every second or two, Annex B
// with the parameter sets in front of every key picture so a screen can join
// at any key picture.
#pragma once

#include "playplay/core/frame.hpp"

#include <cstdint>
#include <memory>
#include <span>
#include <string>

namespace playplay::encode {

struct H264Config {
    core::FrameDesc input{};       ///< UYVY, progressive; encoded at this size and rate
    int bitrate_kbps = 4'000;
    int keyint_frames = 60;        ///< frames between key pictures (2 s at 30 fps)
    int threads = 0;               ///< 0 = automatic
    const char* preset = "veryfast";
};

/// One coded picture: an Annex B access unit (start codes included).
struct AccessUnit {
    std::span<const std::uint8_t> bytes;
    std::int64_t pts = 0; ///< input frame index
    bool key = false;     ///< an IDR picture with SPS and PPS in front
};

class H264Encoder {
  public:
    static std::unique_ptr<H264Encoder> open(const H264Config& cfg, std::string* error = nullptr);
    ~H264Encoder();
    H264Encoder(const H264Encoder&) = delete;
    H264Encoder& operator=(const H264Encoder&) = delete;

    /// Encodes one frame. Returns true and fills `out` when a picture came
    /// out (its bytes stay valid until the next call), false when the
    /// encoder is still filling or the frame does not match the config.
    bool encode(const core::Frame& frame, AccessUnit& out) noexcept;
    /// Asks for a key picture next (a new screen joined).
    void force_key() noexcept;
    const H264Config& config() const noexcept;

    struct Impl;

  private:
    explicit H264Encoder(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

} // namespace playplay::encode
