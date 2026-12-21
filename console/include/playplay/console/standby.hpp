// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The standby engine (playplay-standby): a small second program that keeps
// the console's network outputs on air when the console itself stops.
//
// It watches the console's heartbeat on the air link (core/airlink.hpp).
// When the heartbeat has been gone for take_ms (a crash, a hang the system
// watchdog is about to end, a restart), it sends the filler slate to every
// UDP output the console has switched on. When the console beats steadily
// again for give_ms, it stops, and only then does the console send again.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace playplay::console {

struct StandbyOptions {
    int take_ms = 1500; ///< console heartbeat gone this long: take over
    int give_ms = 500;  ///< console beating this long again: give back
};

/// The decisions, with no clock or network of its own (tests drive it).
class StandbyBrain {
  public:
    explicit StandbyBrain(StandbyOptions o, std::int64_t start_ns);

    /// One look at the air link. `console_age_ns` is -1 when the console has
    /// never beaten; `targets` is whether there are outputs to send to.
    /// Returns whether to be sending filler now.
    bool step(std::int64_t console_age_ns, std::uint64_t console_seq, bool targets, std::int64_t now_ns);

    bool sending() const noexcept { return sending_; }
    std::uint64_t takeovers() const noexcept { return takeovers_; }
    /// For the log: "watching", "sending filler: ...", ...
    const std::string& state() const noexcept { return state_; }
    /// True once per change of sending(), for the log.
    bool take_changed() noexcept;

  private:
    StandbyOptions o_;
    std::int64_t start_ns_;
    bool sending_ = false, changed_ = false;
    std::uint64_t seen_seq_ = 0;
    std::int64_t fresh_since_ = -1;
    std::uint64_t takeovers_ = 0;
    std::string state_ = "watching";
};

/// A UDP output the console has switched on, from its io.conf.
struct StandbyTarget {
    std::string name, target; ///< target: host:port
    int kbps = 6000;
};
/// The UDP outputs that are on in `io_conf` (the console's I/O settings).
std::vector<StandbyTarget> standby_targets(const std::string& io_conf);

} // namespace playplay::console
