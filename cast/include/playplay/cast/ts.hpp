// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// A small MPEG transport stream muxer for one video stream: what network
// screens are sent. PAT and PMT go in front of every key picture, so a
// screen (or an HLS segment) can start there; the PCR rides on the video PID.
#pragma once

#include <cstdint>
#include <span>
#include <vector>

namespace playplay::cast {

/// CRC-32/MPEG-2, as PSI sections use.
std::uint32_t crc32_mpeg(std::span<const std::uint8_t> bytes) noexcept;

class TsMuxer {
  public:
    static constexpr std::uint16_t kPmtPid = 0x1000;
    static constexpr std::uint16_t kVideoPid = 0x0100;
    static constexpr std::uint8_t kH264 = 0x1B;
    static constexpr std::uint8_t kMpeg2Video = 0x02;

    explicit TsMuxer(std::uint8_t stream_type = kH264) : type_(stream_type) {}

    /// Appends one access unit as 188-byte packets to `out`. `pts90k` is on
    /// the 90 kHz clock; with no B pictures the decode time equals it.
    void write(std::span<const std::uint8_t> au, std::int64_t pts90k, bool key,
               std::vector<std::uint8_t>& out);
    /// The PAT and PMT packets alone (each new client starts with them).
    void write_tables(std::vector<std::uint8_t>& out);

  private:
    void section_packet(std::uint16_t pid, std::span<const std::uint8_t> section,
                        std::vector<std::uint8_t>& out);
    std::uint8_t cc(std::uint16_t pid) noexcept;
    std::uint8_t type_;
    std::uint8_t cc_pat_ = 0, cc_pmt_ = 0, cc_vid_ = 0;
};

} // namespace playplay::cast
