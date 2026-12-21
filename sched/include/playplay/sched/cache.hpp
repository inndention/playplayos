// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The schedule-aware media cache: every file the schedule will air in the
// next day is on this box's own disk before its air time.
//
// From the planned hours it works out which assets air soon and when. A file
// already on a local disk plays where it is. A file on a network share (NFS,
// SMB, a FUSE mount) or on another mesh node is copied into the cache folder,
// soonest air time first, through a .part file so a half copy never plays.
// A copy whose master changed (size or time) is copied again; the old copy
// keeps playing until the new one is whole.
//
// When the cache is over its size limit or the disk is short of room, it
// removes its own copies that nothing in the look-ahead needs, the least
// recently aired first. It never touches a master file or anything else in
// the folder that it didn't copy itself.
//
// Anything airing within the warning window that isn't ready becomes an
// alert, so an operator can act while there's still time.
#pragma once

#include "playplay/sched/sched.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace playplay::sched {

/// One asset the schedule airs within the look-ahead.
struct CacheNeed {
    std::string id;
    std::string title;
    std::string file;       ///< the asset's master file; empty = none known
    std::int64_t air_at = 0; ///< station seconds of its first airing in the window
};

/// What airs between `now` and `now + lookahead_s`, soonest first, one entry
/// per asset (its first airing). An item already playing at `now` counts.
std::vector<CacheNeed> upcoming(const std::vector<Hour>& plan, std::int64_t now, std::int64_t lookahead_s);

enum class CacheState : std::uint8_t {
    Ready,   ///< playable from this box's own disk
    Copying, ///< being copied now
    Waiting, ///< queued for a copy
    Missing, ///< no master file known, or it isn't where the library says
    Failed,  ///< the last copy failed; tried again later
};
const char* cache_state_name(CacheState s) noexcept;

struct CacheEntry {
    std::string id, title, file;
    std::int64_t air_at = 0;
    CacheState state = CacheState::Waiting;
    std::string path;   ///< what to play when Ready
    bool in_place = false; ///< Ready where it is, not copied
    std::uint64_t done = 0, total = 0;
    std::string note;   ///< why it's missing or failed
    bool alert = false; ///< airs within the warning window and isn't ready
};

struct CacheReport {
    std::vector<CacheEntry> entries; ///< soonest first
    int ready = 0, copying = 0, waiting = 0, missing = 0, failed = 0;
    std::uint64_t used = 0, quota = 0; ///< bytes of copies held, and the limit (0 = none)
    /// Airing within the warning window and not ready (assets with no file
    /// in the library are left out: nothing plays them from a file).
    std::vector<std::string> alerts;
    std::string summary() const;       ///< "12 ready, 2 copying, 1 missing"
};

struct CacheOptions {
    std::string dir;                    ///< the cache folder (created if missing)
    std::uint64_t quota = 0;            ///< bytes; 0 = no limit beyond disk room
    std::uint64_t keep_free = 2ull << 30; ///< leave this much room on the disk
    std::int64_t lookahead_s = 24 * 3600;
    std::int64_t warn_s = 30 * 60;      ///< not ready this close to air: alert
    std::uint64_t rate = 0;             ///< copy speed cap, bytes/s; 0 = none
    int retry_s = 60;                   ///< wait after a failed copy
    int recheck_s = 60;                 ///< look at the master files again this often
    /// Folders whose files are always copied, even on a local disk (a USB
    /// drive that may be pulled, say). Network shares are copied anyway.
    std::vector<std::string> copy_from;
};

class MediaCache {
  public:
    using Progress = std::function<bool(std::uint64_t done, std::uint64_t total)>;
    /// Copies a file that isn't on a plain path (mesh://...) to `dest`
    /// (which ends in .part). Returns false with a reason on failure.
    using Fetch = std::function<bool(const std::string& file, const std::string& dest, const Progress& progress,
                                     std::string* error)>;

    explicit MediaCache(CacheOptions o, Fetch remote = {});
    ~MediaCache();
    MediaCache(const MediaCache&) = delete;
    MediaCache& operator=(const MediaCache&) = delete;

    /// What the schedule needs now; replaces the earlier list.
    void want(std::vector<CacheNeed> needs);
    /// Where to play an asset from, if it's ready.
    std::optional<std::string> play_path(const std::string& id) const;
    CacheReport report(std::int64_t now) const;

    /// Does the most urgent piece of work (a copy, or room-making) on this
    /// thread. False when there was nothing to do. `ignore_retry` skips the
    /// wait after a failed copy.
    bool step(bool ignore_retry = false);
    /// A worker thread that calls step() until stopped; it says the Work tier
    /// is its own when `tier` is set.
    void start(std::function<void()> tier = {});
    void stop();

    /// Removes copies the look-ahead doesn't need until `need` more bytes
    /// fit. Returns how many it removed.
    int make_room(std::uint64_t need);

    struct Copy {
        std::string file, path;
        std::uint64_t size = 0, master_size = 0;
        std::int64_t master_mtime = 0, last_air = 0;
    };
    struct Item {
        CacheNeed need;
        CacheState state = CacheState::Waiting;
        std::string path, note;
        bool in_place = false, needs_copy = false, copying = false;
        bool checked = false; ///< looked at since it was wanted
        std::uint64_t done = 0, total = 0;
        std::int64_t retry_at = 0; ///< steady-clock ms
        std::int64_t master_mtime = 0;
        std::uint64_t master_size = 0;
    };

  private:
    struct Probe;
    CacheOptions o_;
    Fetch remote_;
    mutable std::mutex m_;
    std::vector<Item> items_;            ///< what's wanted, soonest first
    std::map<std::string, Copy> copies_; ///< id -> copy held in dir
    std::atomic<bool> run_{false}, stopping_{false};
    std::thread worker_;
    bool dirty_ = true;
    std::int64_t last_pass_ = 0;

    void load_manifest();
    void save_manifest() const;          // m_ held
    std::uint64_t used() const;          // m_ held
    bool fits(std::uint64_t need) const; // m_ held
    int make_room_locked(std::uint64_t need);
    bool check_pass(bool force);
    bool copy_one(bool ignore_retry);
};

} // namespace playplay::sched
