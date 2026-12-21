// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// ATSC tables: the MPEG PAT and PMT (A/53 Part 3) and the PSIP tables of
// A/65 that a receiver needs to find and name a channel and show its guide:
// MGT, TVCT, STT and EIT. Each builder returns one complete section with its
// CRC. All text is Latin-1 in one English string, as most stations send.
#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace playplay::atsc {

using Bytes = std::vector<std::uint8_t>;

/// CRC-32/MPEG-2, as every section carries.
std::uint32_t crc32_mpeg(std::span<const std::uint8_t> bytes) noexcept;
/// True when the section's own CRC matches.
bool section_crc_ok(std::span<const std::uint8_t> section) noexcept;

// --- PIDs and table ids ---------------------------------------------------
inline constexpr std::uint16_t kPatPid = 0x0000;
inline constexpr std::uint16_t kPsipPid = 0x1FFB; ///< MGT, TVCT, STT (and RRT)
inline constexpr std::uint16_t kNullPid = 0x1FFF;
inline constexpr std::uint16_t kEitPidBase = 0x1D00; ///< EIT-k on 0x1D00 + k here

inline constexpr std::uint8_t kTidPat = 0x00, kTidPmt = 0x02;
inline constexpr std::uint8_t kTidMgt = 0xC7, kTidTvct = 0xC8, kTidEit = 0xCB, kTidStt = 0xCD;

inline constexpr std::uint8_t kStreamMpeg2Video = 0x02;
inline constexpr std::uint8_t kStreamAc3 = 0x81;

/// ATSC's full rate for one 6 MHz 8-VSB channel.
inline constexpr std::uint64_t kAtscMuxRate = 19392658;

/// Seconds between 1980-01-06 (GPS epoch) and 1970-01-01, and the GPS-UTC
/// leap second count since 2017.
inline constexpr std::int64_t kGpsEpochUnix = 315964800;
inline constexpr std::uint8_t kGpsUtcOffset = 18;

/// UTC (Unix seconds) to the GPS seconds that STT and EIT carry.
inline std::uint32_t gps_seconds(std::int64_t unix_utc) noexcept {
    return static_cast<std::uint32_t>(unix_utc - kGpsEpochUnix + kGpsUtcOffset);
}

// --- What goes into the tables ----------------------------------------------

struct AudioStream {
    std::uint16_t pid = 0;
    std::string language = "eng"; ///< three letters
    std::uint8_t channels = 2;    ///< 2 or 6 (5.1)
    std::uint16_t kbps = 192;     ///< AC-3 rate
};

/// One virtual channel (one MPEG program) in the multiplex.
struct Channel {
    std::uint16_t program_number = 1;
    std::uint16_t source_id = 1;
    std::uint16_t major = 2; ///< 2..69 for terrestrial
    std::uint16_t minor = 1;
    std::string short_name = "PLAY"; ///< up to 7 characters
    std::uint16_t pmt_pid = 0x30;
    std::uint16_t pcr_pid = 0x31;
    std::uint16_t video_pid = 0x31;
    std::vector<AudioStream> audio;
    bool captions = true; ///< CEA-708 in the video, announced in PMT and EIT
};

/// One guide entry, from the schedule.
struct Event {
    std::uint16_t event_id = 0;
    std::int64_t start_utc = 0; ///< Unix seconds
    std::uint32_t seconds = 0;
    std::string title;
};

// --- Section builders ---------------------------------------------------------

Bytes make_pat(std::uint16_t tsid, std::span<const Channel> channels, std::uint8_t version = 0);
Bytes make_pmt(const Channel& ch, std::uint8_t version = 0);
/// Lists the TVCT and EIT-0 .. EIT-n-1 (on kEitPidBase + k) with their sizes
/// and versions; `version` is the MGT's own.
Bytes make_mgt(std::uint32_t tvct_bytes, std::uint8_t tvct_version, std::span<const std::uint32_t> eit_bytes,
               std::uint8_t eit_version, std::uint8_t version);
Bytes make_tvct(std::uint16_t tsid, std::span<const Channel> channels, std::uint8_t version = 0);
Bytes make_stt(std::int64_t unix_utc);
/// One EIT section for one channel and one three-hour slot (EIT-k).
Bytes make_eit(const Channel& ch, std::span<const Event> events, std::uint8_t version = 0);

/// The Latin-1 bytes of a UTF-8 string; characters outside Latin-1 become '?'.
std::string to_latin1(const std::string& utf8);

/// Cuts a section into 188-byte packets on `pid` (pointer field in the
/// first, 0xFF stuffing in the last). `cc` is the PID's continuity counter.
void packetize_section(std::uint16_t pid, std::span<const std::uint8_t> section, std::uint8_t& cc, Bytes& out);

} // namespace playplay::atsc
