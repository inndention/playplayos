// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The ATSC transport stream multiplexer: one or more channels (MPEG-2 video
// and AC-3 audio each) in a constant-rate stream, 19.39 Mb/s by default.
//
// Every output packet has a fixed time slot, so the clock (PCR) follows the
// packet count exactly. Each slot goes, in this order, to a table that is due
// (PAT, PMT, MGT, TVCT, STT, EIT at the A/53 and A/65 rates), the clock when
// it is due, the waiting picture or audio packet with the earliest deadline,
// or a null packet. A stream that stops sending never holds the others up.
//
// Input timestamps are on the 90 kHz clock and only need to be steady; the
// mux moves them onto its own clock with a fixed delay when the first one
// arrives. No allocation happens per packet once the queues have grown.
#pragma once

#include "playplay/atsc/psip.hpp"

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <span>
#include <string>
#include <vector>

namespace playplay::atsc {

struct MuxOptions {
    std::uint16_t tsid = 1;
    std::uint64_t rate_bps = kAtscMuxRate;
    std::vector<Channel> channels;
    /// From the first input to its decode time, on the 90 kHz clock. Room for
    /// the decoder buffer: 0.7 s suits MPEG-2 at broadcast rates.
    std::int64_t delay_90k = 63000;
    /// How long a packet may sit in the stream before its decode time. Also
    /// the furthest ahead a stream is sent, so the decoder buffer cannot fill.
    std::int64_t max_ahead_90k = 63000;
    /// UTC now, in Unix seconds, for the STT. Defaults to the wall clock.
    std::function<std::int64_t()> utc_now;
};

struct MuxStats {
    std::uint64_t packets = 0;
    std::uint64_t null_packets = 0;
    std::uint64_t table_packets = 0;
    std::uint64_t late_packets = 0;    ///< sent after their decode time
    std::uint64_t dropped_packets = 0; ///< thrown away because a queue was full
    std::uint64_t video_pictures = 0;
    std::uint64_t audio_frames = 0;
};

class AtscMux {
  public:
    explicit AtscMux(MuxOptions opt);

    /// One coded picture for channel `ch`. pts and dts on the 90 kHz clock.
    void push_video(std::size_t ch, std::span<const std::uint8_t> picture, std::int64_t pts, std::int64_t dts);
    /// One AC-3 frame (1536 samples) for the channel's audio stream `stream`.
    void push_audio(std::size_t ch, std::size_t stream, std::span<const std::uint8_t> frame, std::int64_t pts);

    /// Replaces a channel's guide (EIT-0: now and the next three hours).
    void set_events(std::size_t ch, std::vector<Event> events);

    /// Writes the next `count` packets (count * 188 bytes) to `out`.
    void produce(std::size_t count, std::vector<std::uint8_t>& out);
    /// Packets that make up `seconds` of output at the mux rate.
    std::size_t packets_for(double seconds) const noexcept;

    /// The PCR (27 MHz) that the next packet slot carries.
    std::int64_t now_27m() const noexcept;
    const MuxStats& stats() const noexcept { return stats_; }
    const MuxOptions& options() const noexcept { return opt_; }

  private:
    struct Pkt {
        std::int64_t deadline_27m; ///< decode time on the mux clock
        std::array<std::uint8_t, 188> bytes;
    };
    struct Stream {
        std::uint16_t pid = 0;
        std::uint8_t stream_id = 0;
        std::uint8_t cc = 0;         ///< next counter, given when a packet is queued
        std::uint8_t sent_cc = 0x0F; ///< counter of the last packet sent
        std::deque<Pkt> queue;
    };
    enum class Kind { Pat, Pmt, Mgt, Tvct, Stt, Eit };
    struct Table {
        Kind kind = Kind::Pat;
        std::size_t index = 0; ///< channel for a PMT, k for EIT-k
        std::uint16_t pid = 0;
        std::int64_t period_27m = 0;
        std::int64_t next_27m = 0;
        std::vector<std::uint8_t> packets; ///< one repetition; continuity counters set when sent
        std::size_t at = 0;                ///< next packet of the repetition
    };

    void build_tables();
    void rebuild_eits(std::int64_t utc);
    void set_packets(Table& t, std::span<const Bytes> sections);
    void enqueue_pes(Stream& s, std::span<const std::uint8_t> payload, std::int64_t pts, std::int64_t dts, bool with_dts);
    std::int64_t to_mux(std::int64_t t90) noexcept;
    void write_packet(std::uint8_t* p);
    std::uint8_t& pid_cc(std::uint16_t pid);
    std::int64_t utc() const;

    MuxOptions opt_;
    MuxStats stats_;
    std::vector<Stream> streams_;           ///< per channel: video, then its audio
    std::vector<std::size_t> first_stream_; ///< each channel's video stream
    std::vector<Table> tables_;
    std::vector<std::vector<Event>> events_;
    std::vector<std::pair<std::uint16_t, std::uint8_t>> table_cc_;
    std::int64_t offset_90k_ = 0;
    bool started_ = false;
    std::uint64_t slot_ = 0;
    std::int64_t next_pcr_27m_ = 0;
    std::uint8_t eit_version_ = 0;
    std::int64_t eit_base_utc_ = -1;
    bool eit_dirty_ = true;
    std::size_t max_queue_ = 60000; ///< packets per stream (about 2.5 s at 35 Mb/s)
};

} // namespace playplay::atsc
