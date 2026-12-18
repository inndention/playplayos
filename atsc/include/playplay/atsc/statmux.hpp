// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Statistical multiplexing for several channels in one ATSC transport.
//
// Every channel's encoder reports each coded picture (type, size, quantiser).
// Bits times quantiser step is the picture's complexity: how many bits it
// would need at a quantiser of one. The statmux keeps a running demand per
// channel, gives the shared video pool out in proportion to demand times the
// channel's weight (so channels of equal weight get about equal quality),
// and hands back a rate for each encoder's set_rate().
//
// What keeps it safe on air:
//   - each channel stays between its floor and its ceiling, and a channel
//     marked fixed keeps its own rate outside the pool;
//   - small changes are held back (hysteresis) and rises are slew-limited;
//   - break before make: a rate that falls frees its bandwidth only on the
//     next decision, so during a change old and new rates never add up to
//     more than the pool;
//   - squeeze: when the multiplexer reports little spare room (few null
//     packets, or a packet sent late) the pool shrinks, and it grows back
//     slowly once there is room again;
//   - a scene cut (a picture far more complex than usual) is answered at
//     once, with a short boost, instead of waiting for the average to move;
//   - no channel is given more than it can use: once its pictures would come
//     out at the finest useful quantiser, extra bits only make padding, so
//     that rate is its ceiling for now and the rest goes to the others (or
//     stays spare, as null packets, when nobody needs it).
//
// Plain arithmetic, no threads and no clock of its own: the caller feeds
// pictures as they come out of the encoders and calls step() on a timer
// (every half second is usual). Not thread safe; one caller drives it.
#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace playplay::atsc {

struct StatmuxChannel {
    std::string name;
    int min_kbps = 1'500;  ///< floor, also the rate while the channel has no pictures yet
    int max_kbps = 15'000; ///< ceiling (also the most vbv_maxrate is ever set to)
    double weight = 1.0;   ///< priority: 2 asks for twice the bits at the same complexity
    int fixed_kbps = 0;    ///< above 0: constant rate, taken off the pool first
};

struct StatmuxConfig {
    /// Bits for video, all channels together. statmux_pool_kbps() works it
    /// out from the mux rate, the audio and the tables.
    int pool_kbps = 0;
    std::vector<StatmuxChannel> channels;
    /// Changes smaller than this share of the current rate are left alone.
    double hysteresis = 0.04;
    /// The most a channel's rate may rise per second.
    int slew_kbps_per_s = 6'000;
    /// vbv_maxrate = rate x this (never above the channel's ceiling).
    double maxrate_headroom = 1.15;
    /// A picture this many times its type's average complexity is a scene cut.
    double scene_cut_ratio = 2.5;
    /// Extra demand after a scene cut, and for how many decisions.
    double scene_cut_boost = 1.6;
    int scene_cut_steps = 2;
    /// Averaging: share of the newest picture in the running complexity.
    double smoothing = 0.12;
    /// Pictures per second (for turning complexity into kb/s).
    double picture_rate = 30000.0 / 1001.0;
    /// Below this quantiser step more bits buy nothing visible; a channel is
    /// never given more than its pictures need at this step (plus 15 %).
    double best_qscale = 2.0;
    /// Spare room the mux should keep, as a share of its packets (null
    /// packets). Below it the pool is squeezed.
    double min_slack = 0.005;
    /// The pool never squeezes below this share of pool_kbps.
    double squeeze_floor = 0.85;
};

/// What one encoder should run at.
struct StatmuxRate {
    int bitrate_kbps = 0;
    int vbv_maxrate_kbps = 0;
};

struct StatmuxChannelStats {
    double demand = 0;          ///< smoothed complexity per picture (bits x qscale)
    double share = 0;           ///< this channel's share of the pool at the last decision
    int useful_kbps = 0;        ///< the most this channel can use right now
    int target_kbps = 0;        ///< what the water fill asked for
    int rate_kbps = 0;          ///< what the encoder was told
    std::uint64_t pictures = 0;
    std::uint64_t scene_cuts = 0;
    int boost_left = 0;         ///< decisions still boosted after a scene cut
};

/// Bits per second left for video in a mux of `mux_rate_bps`, after the
/// audio (total of every AC-3 stream), the tables and the transport and PES
/// overhead, with a safety margin. Rounded down to whole kb/s.
int statmux_pool_kbps(std::uint64_t mux_rate_bps, int audio_kbps_total, int table_kbps = 120,
                      double safety = 0.97);

class Statmux {
  public:
    /// Checks a configuration: an empty reason means it is usable.
    static std::string check(const StatmuxConfig& cfg);

    /// The configuration must pass check(); every channel starts at its floor
    /// (or its fixed rate).
    explicit Statmux(StatmuxConfig cfg);

    /// One coded picture from channel `ch`'s encoder. `type` is 'I', 'P' or
    /// 'B'; `qscale` is the picture's average quantiser step.
    void picture(std::size_t ch, char type, std::uint32_t bytes, double qscale);

    /// What the multiplexer sent since the last report (deltas, not totals).
    void mux_report(std::uint64_t packets, std::uint64_t null_packets, std::uint64_t late_packets);

    /// Runs one decision, `elapsed_s` after the last. Returns true when any
    /// encoder's rate changed; rates() then holds the new values.
    bool step(double elapsed_s);

    const std::vector<StatmuxRate>& rates() const noexcept { return rates_; }
    const StatmuxChannelStats& stats(std::size_t ch) const { return stats_.at(ch); }
    const StatmuxConfig& config() const noexcept { return cfg_; }
    /// The pool after any squeeze.
    int pool_now_kbps() const noexcept;
    double squeeze() const noexcept { return squeeze_; }
    /// Sum of every channel's rate, fixed ones included.
    int total_kbps() const noexcept;
    /// One line per channel, for logs and the status page.
    std::string describe() const;

  private:
    struct TypeAverage {
        double complexity = 0;
        double qscale = 0;
        bool seen = false;
    };
    struct Track {
        TypeAverage i, p, b;
        double frac_i = 0, frac_p = 0, frac_b = 0; ///< running share of each picture type
        bool any = false;
    };

    double channel_demand(std::size_t ch) const;
    int useful_kbps(std::size_t ch) const;
    std::vector<int> water_fill(int pool) const;

    StatmuxConfig cfg_;
    std::vector<Track> tracks_;
    std::vector<StatmuxChannelStats> stats_;
    std::vector<StatmuxRate> rates_;
    double squeeze_ = 1.0;
    std::uint64_t rep_packets_ = 0, rep_null_ = 0, rep_late_ = 0;
};

} // namespace playplay::atsc
