// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// AC-3 (A/52) audio for ATSC, on libavcodec's encoder. One call takes one
// frame of 1536 samples per channel at 48 kHz and gives back one AC-3 frame
// of a fixed size, ready for AtscMux::push_audio. Dialogue level (dialnorm)
// is set from the programme loudness, -24 LKFS by A/85.
#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <string>

namespace playplay::atsc {

struct Ac3Config {
    int channels = 2;     ///< 2 (stereo) or 6 (5.1)
    int kbps = 192;       ///< 192 suits stereo, 384 suits 5.1
    int dialnorm = -24;   ///< -31 .. -1, the programme loudness in LKFS
};

class Ac3Encoder {
  public:
    static constexpr int kSampleRate = 48000;
    static constexpr int kFrameSamples = 1536; ///< 32 ms
    static constexpr std::int64_t kFrame90k = 2880;

    /// Returns null and fills `error` if libavcodec has no AC-3 encoder or
    /// refuses the settings.
    static std::unique_ptr<Ac3Encoder> open(const Ac3Config& cfg, std::string* error = nullptr);
    ~Ac3Encoder();
    Ac3Encoder(const Ac3Encoder&) = delete;
    Ac3Encoder& operator=(const Ac3Encoder&) = delete;

    /// Encodes one frame: kFrameSamples * channels interleaved samples in
    /// [-1, 1]. Returns the coded frame, valid until the next call; empty
    /// while the encoder fills its delay or on an error.
    std::span<const std::uint8_t> encode(std::span<const float> interleaved) noexcept;

    /// Bytes in every coded frame (kbps * 4 at 48 kHz).
    std::size_t frame_bytes() const noexcept;
    const Ac3Config& config() const noexcept;

  private:
    struct Impl;
    explicit Ac3Encoder(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

} // namespace playplay::atsc
