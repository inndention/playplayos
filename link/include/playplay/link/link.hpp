// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The frame link: how a separate process (a browser, a capture agent, a
// third-party renderer) hands pictures and sound to the engine without the
// engine copying them and without the engine trusting it.
//
// The engine makes one shared-memory block per input (a sealed memfd, so the
// other side cannot shrink it under us) and gives the other process a file
// descriptor for it, either at spawn or over a Unix socket. The block holds a
// small header, a ring of picture slots and an audio ring. The sender draws
// into a free slot and marks it ready; on each tick the engine takes the
// newest ready slot and wraps it in a FrameRef that points straight at the
// shared pixels. Slots pass between the two sides through one atomic state
// word each (free -> writing -> ready -> reading -> free), so neither side
// ever waits for the other and no lock is shared with an untrusted process.
//
// The sender can write anything into the block, so the engine checks every
// index and size it reads from it, and a sender that stops (crashes, hangs,
// page stuck loading) just leaves the last good picture on the input.
#pragma once

#include "playplay/core/frame_pool.hpp"
#include "playplay/core/graph.hpp"
#include "playplay/core/rational_time.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace playplay::link {

inline constexpr std::uint32_t kMagic = 0x4b4e4c50; // "PLNK"
inline constexpr std::uint32_t kVersion = 1;
inline constexpr std::uint32_t kMaxSlots = 8;

enum SlotState : std::uint32_t { Free = 0, Writing = 1, Ready = 2, Reading = 3 };

/// The shared header. Plain data and lock-free atomics only: both processes
/// map it. Written once by the engine before the sender sees it, apart from
/// the atomics.
struct Header {
    std::uint32_t magic;
    std::uint32_t version;
    std::uint32_t width, height, stride; ///< picture size; BGRA8 premultiplied
    std::uint32_t rate_num, rate_den;    ///< the input's frame rate (the house rate)
    std::uint32_t slots;
    std::uint64_t slot_bytes;            ///< page-aligned bytes per slot
    std::uint64_t slots_offset;          ///< from the start of the block
    std::uint32_t audio_rate, audio_channels;
    std::uint32_t audio_capacity;        ///< in sample frames
    std::uint32_t reserved0;
    std::uint64_t audio_offset;          ///< float32 interleaved ring
    std::uint64_t total_bytes;

    std::array<std::atomic<std::uint32_t>, kMaxSlots> state;
    std::array<std::atomic<std::uint64_t>, kMaxSlots> seq; ///< picture number in each slot
    std::atomic<std::int32_t> latest;                      ///< newest ready slot, -1 = none
    std::atomic<std::uint64_t> pictures_sent;
    std::atomic<std::uint64_t> pictures_dropped_by_sender; ///< no free slot when it drew
    std::atomic<std::int64_t> heartbeat_ns;                ///< sender's CLOCK_MONOTONIC, any write
    std::atomic<std::uint64_t> audio_write;                ///< sample frames written, ever
    std::atomic<std::uint64_t> audio_read;                 ///< sample frames read, ever
    std::atomic<std::uint32_t> stop;                       ///< engine asks the sender to quit
    std::atomic<std::uint32_t> sender_state;               ///< 0 starting, 1 running, 2 error
    char status[128];                                      ///< sender's last status line
};
static_assert(std::atomic<std::uint64_t>::is_always_lock_free, "the link needs lock-free 64-bit atomics");

struct Format {
    std::uint32_t width = 1920, height = 1080;
    core::Rate rate = core::rates::ntsc_29_97;
    std::uint32_t slots = 6;            ///< engine holds up to 3, sender needs 1 free, 1 ready
    std::uint32_t audio_rate = 48000, audio_channels = 2;
    std::uint32_t audio_capacity = 16384; ///< sample frames, about a third of a second
};

/// Engine side of one link. Makes and owns the shared block, and the frame
/// pool that wraps its slots.
class Receiver {
  public:
    explicit Receiver(const Format& f);
    ~Receiver();
    Receiver(const Receiver&) = delete;
    Receiver& operator=(const Receiver&) = delete;

    bool ok() const noexcept { return hdr_ != nullptr; }
    const std::string& error() const noexcept { return error_; }
    /// The block's file descriptor, to pass to a sender at spawn (inherit it)
    /// or with send_fd(). Close-on-exec is set; dup it to inherit.
    int fd() const noexcept { return fd_; }
    /// Send the block's descriptor over a connected Unix socket.
    bool send_fd(int socket) noexcept;

    /// Tick side. Take the newest picture if a new one is ready, else keep
    /// the last one. Never blocks or allocates. Returns true if `out` is a new
    /// picture this tick.
    bool take(const core::Tick& t, core::FrameRef& out) noexcept;

    /// Tick side. Pull `n` sample frames (interleaved, `channels()` each) for
    /// this tick into `dst`; fills silence where the sender fell behind.
    void pull_audio(float* dst, std::uint32_t n) noexcept;

    /// True if the sender has written anything in the last `ns` nanoseconds.
    bool alive(std::int64_t now_ns, std::int64_t ns = 1'000'000'000) const noexcept;
    void request_stop() noexcept;
    std::string sender_status() const;

    std::uint32_t channels() const noexcept { return channels_; }
    const core::FrameDesc& desc() const noexcept { return desc_; }

    struct Stats {
        std::uint64_t pictures = 0;      ///< new pictures taken
        std::uint64_t repeats = 0;       ///< ticks that showed the last picture again
        std::uint64_t skipped = 0;       ///< sender pictures never shown (sender faster than the house rate)
        std::uint64_t empty = 0;         ///< ticks with no picture yet
        std::uint64_t bad_header = 0;    ///< out-of-range values found in the shared block
        std::uint64_t audio_underruns = 0;
        std::uint64_t audio_resyncs = 0; ///< sender ran ahead and the reader jumped forward
    };
    const Stats& stats() const noexcept { return stats_; }

  private:
    void sweep() noexcept;

    Header* hdr_ = nullptr;
    std::byte* base_ = nullptr;
    std::size_t bytes_ = 0;
    int fd_ = -1;
    std::string error_;
    core::FrameDesc desc_{};
    std::uint32_t slots_ = 0, channels_ = 2, audio_cap_ = 0;
    std::array<std::byte*, kMaxSlots> slot_ptr_{};
    std::array<bool, kMaxSlots> mine_{}; ///< slots this side moved to Reading
    std::unique_ptr<core::FramePool> pool_;
    core::FrameRef current_;
    std::uint64_t last_seq_ = 0;
    std::uint64_t audio_read_ = 0;
    Stats stats_{};
};

/// Sender side. Maps a block it was given and draws into it.
class Sender {
  public:
    /// Map the block behind `fd` (takes ownership of the descriptor).
    explicit Sender(int fd);
    /// Connect to a Unix socket and receive the block's descriptor.
    static std::unique_ptr<Sender> connect(const std::string& socket_path, std::string* error);
    ~Sender();
    Sender(const Sender&) = delete;
    Sender& operator=(const Sender&) = delete;

    bool ok() const noexcept { return hdr_ != nullptr; }
    const std::string& error() const noexcept { return error_; }
    std::uint32_t width() const noexcept { return w_; }
    std::uint32_t height() const noexcept { return h_; }
    std::uint32_t stride() const noexcept { return stride_; }
    core::Rate rate() const noexcept { return rate_; }
    std::uint32_t audio_rate() const noexcept { return audio_rate_; }
    std::uint32_t audio_channels() const noexcept { return channels_; }

    /// A free slot to draw into (BGRA8 premultiplied, stride() bytes per row),
    /// or nullptr if the engine is holding every slot (skip this picture).
    std::uint8_t* begin_picture() noexcept;
    /// Publish the slot from begin_picture() as the newest picture.
    void end_picture() noexcept;

    /// Append interleaved float samples. Returns how many sample frames fit.
    std::uint32_t push_audio(const float* samples, std::uint32_t frames) noexcept;

    void heartbeat() noexcept;
    bool stop_requested() const noexcept;
    void set_status(std::uint32_t state, const std::string& text) noexcept;

  private:
    bool map(int fd);
    Header* hdr_ = nullptr;
    std::byte* base_ = nullptr;
    std::size_t bytes_ = 0;
    std::string error_;
    std::uint32_t w_ = 0, h_ = 0, stride_ = 0, slots_ = 0, audio_rate_ = 0, channels_ = 0, cap_ = 0;
    core::Rate rate_{};
    std::int32_t writing_ = -1;
    std::uint64_t next_seq_ = 1;
};

/// Monotonic clock in nanoseconds.
std::int64_t now_ns() noexcept;

} // namespace playplay::link
