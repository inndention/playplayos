// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The rundown: what is on air now, what plays next, and the as-run log.
//
// The rundown holds one item on air and a list of items to come. When the
// item on air reaches its end the next one starts on the same millisecond,
// so a channel never stops between items. The operator can take the next
// item early, skip it, hold the one on air (the picture freezes and the
// clock stops) and resume it. Each item that leaves air writes one as-run
// line: when it started, how long it played and how it ended.
//
// Times are wall-clock milliseconds (Unix epoch) passed in by the caller, so
// the rundown is plain logic with no clock or thread of its own.
#pragma once

#include "playplay/sched/sched.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace playplay::sched {

struct RunItem {
    std::string id;
    std::string title;
    std::string category;
    std::string file;       ///< empty: no file known (the item still runs its length)
    Ms length = 0;          ///< how long it plays, from `in`
    Ms in = 0;              ///< where in the file to start
    std::int64_t planned = 0; ///< when the schedule planned it (epoch ms), 0 for added by hand
    bool manual = false;    ///< added by the operator, not by the schedule
};

enum class RunState : std::uint8_t { Stopped, Playing, Held };

struct AsRun {
    std::int64_t start = 0; ///< epoch ms
    Ms played = 0;
    std::string id, title, category;
    std::string how; ///< "played", "taken", "skipped", "stopped", "replaced"
    bool manual = false;
};

class Rundown {
  public:
    // ---- the list to come
    const std::vector<RunItem>& upcoming() const noexcept { return next_; }
    /// Replaces the items the schedule added; items added by hand stay, in
    /// front of them.
    void load_schedule(std::vector<RunItem> items);
    bool append(RunItem it);
    bool insert_next(RunItem it);
    bool remove(std::size_t i);
    bool move(std::size_t from, std::size_t to);
    void clear_upcoming() { next_.clear(); }
    /// Replaces the whole list to come (items with no length are left out).
    void set_upcoming(std::vector<RunItem> items);

    // ---- transport
    /// Starts the next item now. When nothing is on air this starts the
    /// channel. False when there is nothing to take.
    bool take(std::int64_t now);
    /// Drops the next item without playing it. False when there is none.
    bool skip_next(std::int64_t now);
    /// Ends the item on air and starts the next at once.
    bool skip(std::int64_t now);
    bool hold(std::int64_t now);
    bool resume(std::int64_t now);
    void stop(std::int64_t now);
    /// Puts `it` on air as if it had started at `started` (epoch ms), ending
    /// the item on air as "replaced". Keeps a channel in step with another
    /// box's. False (and nothing changes) when the item would already have
    /// ended by `now`.
    bool join(RunItem it, std::int64_t started, std::int64_t now);
    /// Advances when the item on air has ended. True when the item on air
    /// changed. Holds never advance.
    bool tick(std::int64_t now);

    RunState state() const noexcept { return state_; }
    const RunItem* current() const noexcept { return on_ ? &cur_ : nullptr; }
    /// How far into the item on air (from its in point), for the player.
    Ms position(std::int64_t now) const noexcept;
    Ms remaining(std::int64_t now) const noexcept;
    /// When the item on air started (epoch ms).
    std::int64_t started() const noexcept { return start_; }
    /// When each upcoming item is due to start, if nothing changes.
    std::vector<std::int64_t> due(std::int64_t now) const;
    /// Changes whenever the player has to (re)open: a new item, a hold or a
    /// resume.
    std::uint64_t serial() const noexcept { return serial_; }
    /// How much the list holds after the item on air.
    Ms queued() const noexcept;

    /// The as-run lines since the last call.
    std::vector<AsRun> take_asrun();

  private:
    void end_current(std::int64_t now, const char* how);
    bool start_next(std::int64_t now);
    std::vector<RunItem> next_;
    RunItem cur_;
    bool on_ = false;
    RunState state_ = RunState::Stopped;
    std::int64_t start_ = 0;   ///< when the item started
    Ms held_ms_ = 0;           ///< time spent held, not counted as played
    std::int64_t held_at_ = 0;
    std::uint64_t serial_ = 0;
    std::vector<AsRun> asrun_;
};

/// The items of a planned hour that end after `from` (epoch ms), with their
/// planned start times. `hour_start` is the hour's :00 in epoch ms. The
/// first item, if already running, is trimmed so it ends on its mark.
std::vector<RunItem> run_items(const Hour& h, std::int64_t hour_start, std::int64_t from);

/// One as-run line as CSV: start (ISO 8601 UTC), seconds played, id, title,
/// category, how it ended, "manual" or "schedule".
std::string asrun_csv(const AsRun& a);
inline constexpr const char* kAsRunHeader = "start_utc,seconds,id,title,category,ended,source";

} // namespace playplay::sched
