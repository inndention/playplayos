// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The air link: a small shared page in /run that the console and the
// standby engine both keep a heartbeat in.
//
//   The console beats once a frame and says whether it has outputs on air.
//   The standby engine beats ten times a second and says whether it is
//   sending filler to those outputs.
//
// When the console's heartbeat stops (it crashed, hung, or is restarting),
// the standby engine sends filler to the console's network outputs so they
// never go dead. When the console beats again, it holds its own outputs
// until the standby engine has stopped, so the two never send at once.
//
// Everything in the page is a lock-free atomic; a beat is a few stores and
// never blocks or allocates, so the frame clock can call it.
#pragma once

#include <atomic>
#include <cstdint>
#include <string>

namespace playplay::core {

/// The page's layout. Shared between processes, so plain atomics only.
struct AirPage {
    static constexpr std::uint32_t kMagic = 0x50504131; // "PPA1"
    static constexpr std::uint32_t kVersion = 1;
    std::atomic<std::uint32_t> magic;
    std::atomic<std::uint32_t> version;
    // The console's half.
    std::atomic<std::uint64_t> console_seq;
    std::atomic<std::int64_t> console_ns; ///< CLOCK_MONOTONIC of the last beat
    std::atomic<std::int32_t> console_pid;
    std::atomic<std::uint32_t> console_outputs; ///< network outputs it has on
    std::atomic<std::uint32_t> width, height, rate_num, rate_den; ///< its program format
    // The standby engine's half.
    std::atomic<std::uint64_t> standby_seq;
    std::atomic<std::int64_t> standby_ns;
    std::atomic<std::int32_t> standby_pid;
    std::atomic<std::uint32_t> standby_sending;  ///< 1 while it sends filler
    std::atomic<std::uint64_t> standby_takeovers; ///< times it has taken over
};
static_assert(std::atomic<std::uint64_t>::is_always_lock_free, "the air page needs lock-free 64-bit atomics");
static_assert(std::atomic<std::int64_t>::is_always_lock_free, "the air page needs lock-free 64-bit atomics");

/// CLOCK_MONOTONIC in nanoseconds, the clock both sides use.
std::int64_t monotonic_ns() noexcept;

/// The air link's default page: /run/playplay-air/air, or
/// $PLAYPLAY_AIR_LINK when that is set.
std::string default_air_link_path();

class AirLink {
  public:
    /// A beat older than this is stale (the other side is gone or stuck).
    static constexpr std::int64_t kStandbyStaleNs = 500'000'000;

    AirLink() = default;
    ~AirLink();
    AirLink(const AirLink&) = delete;
    AirLink& operator=(const AirLink&) = delete;

    /// Maps the page, making it (mode 0660) if it isn't there. The folder
    /// must exist. False with a reason if it can't.
    bool open(const std::string& path, std::string* error = nullptr);
    bool ok() const noexcept { return page_ != nullptr; }
    const std::string& path() const noexcept { return path_; }

    // ------------------------------------------------------ console side
    /// Once at start: the program format, so filler matches it.
    void console_format(std::uint32_t width, std::uint32_t height, std::uint32_t rate_num,
                        std::uint32_t rate_den) noexcept;
    /// Once a frame. `outputs` = network outputs on air.
    void console_beat(std::uint32_t outputs, std::int64_t now_ns) noexcept;
    /// The console should hold its network outputs: the standby engine is
    /// alive and still sending.
    bool hold_outputs(std::int64_t now_ns) const noexcept;
    /// The standby engine has beaten within kStandbyStaleNs.
    bool standby_alive(std::int64_t now_ns) const noexcept;
    std::uint64_t standby_takeovers() const noexcept;

    // ------------------------------------------------------ standby side
    void standby_beat(bool sending, std::int64_t now_ns) noexcept;
    void count_takeover() noexcept;
    /// Nanoseconds since the console's last beat; -1 if it never beat.
    std::int64_t console_age(std::int64_t now_ns) const noexcept;
    std::uint64_t console_seq() const noexcept;
    std::uint32_t console_outputs() const noexcept;
    /// The console's last program format; false if it never said.
    bool format(std::uint32_t& width, std::uint32_t& height, std::uint32_t& rate_num,
                std::uint32_t& rate_den) const noexcept;

  private:
    AirPage* page_ = nullptr;
    std::string path_;
};

/// Tells systemd something ("READY=1", "WATCHDOG=1", "STATUS=...") over
/// $NOTIFY_SOCKET. False, and nothing sent, when the variable isn't set
/// (not started by systemd) or the send fails. Never blocks.
bool systemd_notify(const std::string& message) noexcept;

} // namespace playplay::core
