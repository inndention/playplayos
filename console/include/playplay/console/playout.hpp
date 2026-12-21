// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The playout channel: the rundown (sched/playout.hpp) driven by the clock
// and the schedule, and a player that puts the item on air into the
// PLAYOUT source of the switcher.
//
// With "follow the schedule" on, the channel plays the planned hours: it
// fills the rundown from the week grid up to the end of the next hour,
// starts by itself, and lines back up with the clock whenever the schedule
// changes. Items the operator adds by hand stay in front of the scheduled
// ones. The player is ffmpeg, started at the item's in point plus however
// far the item has run, so a hold, a resume or a restart picks up where the
// clock says. Each item that leaves air is written to the day's as-run file.
#pragma once

#include "playplay/core/frame.hpp"
#include "playplay/sched/playout.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace playplay::console {

class CameraSource;

struct PlayoutConfig {
    /// Where the as-run files go (one CSV a day); empty: none written.
    std::string asrun_dir;
    /// Where the item's sound goes: "alsa:DEVICE", "pulse" or "off".
    std::string audio = "off";
    /// Where to play an item from; empty or a missing file: nothing to play
    /// (the item still runs its length, on a plain plate).
    std::function<std::optional<std::string>(const sched::RunItem&)> resolve;
    /// Wall clock in epoch ms; tests set their own.
    std::function<std::int64_t()> clock;
};

struct PlayoutRow {
    std::string id, title, category;
    sched::Ms length = 0;
    std::int64_t due = 0; ///< when it starts (epoch ms), if nothing changes
    bool manual = false;
    bool ready = false;   ///< a file to play is there
};

struct PlayoutView {
    sched::RunState state = sched::RunState::Stopped;
    bool follow = false;
    std::optional<PlayoutRow> current;
    sched::Ms position = 0, remaining = 0;
    std::vector<PlayoutRow> next;     ///< up to 60
    sched::Ms queued = 0;             ///< everything after the item on air
    std::string player;               ///< what the player is doing, in words
    std::vector<sched::AsRun> recent; ///< newest first, up to 20
    std::int64_t now = 0;
    std::uint64_t frames = 0;
};

/// Another box's channel, as playout.mirror reads it, in this box's clock.
struct MirrorState {
    sched::RunState state = sched::RunState::Stopped;
    std::optional<sched::RunItem> on_air;
    sched::Ms position = 0; ///< how far into on_air at `at`
    std::int64_t at = 0;    ///< this box's epoch ms when `position` held
    std::vector<sched::RunItem> next;
};

class Playout {
  public:
    explicit Playout(PlayoutConfig cfg);
    ~Playout();
    Playout(const Playout&) = delete;
    Playout& operator=(const Playout&) = delete;

    /// Starts the player thread, feeding `source` (UYVY at `video`).
    void start(CameraSource* source, const core::FrameDesc& video);
    void stop();

    /// A copy of the schedule to follow; call again whenever it changes.
    void set_schedule(const sched::Schedule& s);
    void set_follow(bool on);
    bool follow() const;
    /// Moves the sound ("alsa:DEVICE", "pulse" or "off"); the item on air
    /// opens again with it, so the picture may skip a frame or two.
    void set_audio(std::string where);
    std::string audio() const;

    bool take();
    bool skip();
    bool skip_next();
    bool hold();
    bool resume();
    void halt();
    /// Adds an asset by hand: after the item on air (`next`) or at the end.
    bool add(const sched::Asset& a, bool next);
    /// Lines this channel up with another box's: the same item on air at
    /// the same point (re-joined when more than `slack_ms` apart), held or
    /// stopped when it is, and the same list to come. Following the schedule
    /// is turned off. True when the item on air had to be (re)started.
    bool mirror(const MirrorState& m, sched::Ms slack_ms = 400);
    /// Puts copied items in the list to come: in place of it (`replace`) or
    /// at the end. Returns how many went in (items with no length don't).
    std::size_t copy_in(std::vector<sched::RunItem> items, bool replace);
    bool remove(std::size_t i);
    bool move(std::size_t from, std::size_t to);

    PlayoutView view() const;

    /// One step of the clock: advance, follow the schedule, write the
    /// as-run. The thread calls it; tests call it with no thread.
    void step();

  private:
    struct Player;
    void refill(std::int64_t now);
    std::int64_t now() const;
    void write_asrun(const std::vector<sched::AsRun>& lines);
    PlayoutRow row(const sched::RunItem& it, std::int64_t due) const;

    PlayoutConfig cfg_;
    mutable std::mutex m_;
    sched::Rundown run_;
    std::shared_ptr<const sched::Schedule> sched_;
    std::uint64_t sched_version_ = 0, planned_version_ = 0;
    bool follow_ = false;
    std::int64_t refill_at_ = 0;
    std::vector<sched::AsRun> recent_;
    std::string player_ = "off";
    std::uint64_t frames_ = 0;

    std::unique_ptr<Player> p_;
    std::thread t_;
    std::atomic<bool> run_thread_{false};
};

/// The local date and the epoch ms of that hour's :00 for a wall time.
struct LocalHour {
    sched::Date date;
    int hour = 0;
    std::int64_t start = 0;
};
LocalHour local_hour(std::int64_t epoch_ms);

} // namespace playplay::console
