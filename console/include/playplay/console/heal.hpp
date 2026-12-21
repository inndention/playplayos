// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Self-healing on air. The healer sits between the switcher's program and
// the outputs and watches the program picture itself:
//
//   no signal  the source on program has stopped sending pictures
//   black      the picture has been black (and nobody chose BLACK)
//   frozen     the picture hasn't changed at all (off unless set)
//
// When one lasts past its limit, filler goes to air in its place: the
// station's slate with a line of text. When program is clean again for a
// few seconds, the healer cuts back. An operator can also put filler up or
// take it down by hand, and cutting to BARS, BLACK or COLOUR on purpose
// takes filler down at once.
//
// The standby engine (playplay-standby) covers the other case, when the
// console itself stops: see core/airlink.hpp and docs/self-healing.md.
#pragma once

#include "playplay/core/frame.hpp"
#include "playplay/core/frame_pool.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace playplay::console {

struct HealConfig {
    bool on = true;
    int nosignal_s = 2; ///< 0 = don't watch for it
    int black_s = 8;    ///< 0 = don't watch for it
    int freeze_s = 0;   ///< 0 = don't watch for it (stills are often meant)
    int recover_s = 3;  ///< clean seconds before cutting back
    std::string text = "We'll be right back";
};

enum class HealFault : std::uint8_t { None, NoSignal, Black, Frozen };
const char* heal_fault_name(HealFault f) noexcept; ///< "none", "no signal", "black", "frozen"

/// What is on program this frame, from the switcher.
struct ProgramView {
    std::uint32_t index = 0;
    std::string_view source;  ///< its name, e.g. "CAM 1"
    bool signal = true;       ///< the source sent a picture
};

/// BARS, BLACK and COLOUR: put on air on purpose, never healed.
bool deliberate_source(std::string_view name) noexcept;

struct HealEvent {
    bool filler = false; ///< true: filler went up; false: it came down
    std::string text;    ///< for the operator, e.g. "CAM 1 lost its signal for 2 s: filler is on air"
};

struct HealStatus {
    bool on = true;
    bool filler = false;    ///< filler is on air now
    bool forced = false;    ///< by hand
    HealFault fault = HealFault::None; ///< what put it up (or is being timed)
    std::string source;     ///< program's source
    double fault_s = 0;     ///< how long the fault has lasted
    double filler_s = 0;    ///< how long filler has been up
    std::uint64_t takes = 0;///< times filler has gone up since start
    std::string summary;    ///< one line for System health
};

/// Draws the filler slate into a UYVY frame: the brand picture, the logo
/// and `text`. Used by the healer and the standby engine.
void draw_filler(core::Frame& uyvy, const std::string& text);

/// Engine thread only (pass, force, configure and status are all called on
/// the frame clock's thread).
class Healer {
  public:
    explicit Healer(const core::FrameDesc& video, HealConfig cfg = {});
    ~Healer();
    Healer(const Healer&) = delete;
    Healer& operator=(const Healer&) = delete;

    void configure(HealConfig cfg);
    const HealConfig& config() const noexcept { return cfg_; }

    /// Once a frame: returns program, or filler in its place.
    const core::FrameRef& pass(const core::FrameRef& program, const ProgramView& p, std::int64_t now_ms);

    /// Put filler up by hand (true) or take it down (false).
    void force(bool on, std::int64_t now_ms);
    HealStatus status(std::int64_t now_ms) const;
    bool filler_on() const noexcept { return up_; }
    /// What changed since the last call, for alerts.
    std::vector<HealEvent> take_events();
    const core::FrameRef& filler() noexcept;

  private:
    void up(HealFault why, std::int64_t now_ms, bool forced);
    void down(std::int64_t now_ms, const std::string& why);
    void restart_timers(std::int64_t now_ms) noexcept;

    HealConfig cfg_;
    core::FrameDesc video_;
    std::unique_ptr<core::FramePool> pool_;
    core::FrameRef filler_;
    bool drawn_ = false;
    // What is being watched.
    std::uint32_t index_ = ~0u;
    std::string source_;
    std::int64_t nosignal_since_ = -1, black_since_ = -1, same_since_ = -1, clean_since_ = -1;
    std::uint64_t last_hash_ = 0;
    // Filler.
    bool up_ = false, forced_ = false;
    HealFault why_ = HealFault::None;
    std::int64_t up_since_ = 0;
    std::uint64_t takes_ = 0;
    std::vector<HealEvent> events_;
};

} // namespace playplay::console
