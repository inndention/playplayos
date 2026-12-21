// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Feeds the program to the cast stream: the engine thread offers each
// program frame, a thread of its own encodes H.264 and hands the pictures to
// the LiveStream. The engine never waits; if the encoder falls behind,
// frames are dropped from the cast and only from the cast.
// Built when x262 is (PLAYPLAY_CAST_HAVE_ENCODER).
#pragma once

#include "playplay/cast/stream.hpp"
#include "playplay/core/frame.hpp"
#include "playplay/core/mpmc_queue.hpp"

#include <atomic>
#include <memory>
#include <string>
#include <thread>

namespace playplay::core {
class FramePool;
}
namespace playplay::encode {
class H264Encoder;
}

namespace playplay::cast {

class ProgramFeed {
  public:
    /// `desc` is the program format (UYVY, progressive).
    ProgramFeed(LiveStream& s, const core::FrameDesc& desc, int bitrate_kbps = 4000);
    ~ProgramFeed();
    ProgramFeed(const ProgramFeed&) = delete;
    ProgramFeed& operator=(const ProgramFeed&) = delete;

    bool ok() const noexcept { return enc_ != nullptr; }
    const std::string& error() const noexcept { return error_; }
    /// Engine thread: one program frame. Never blocks or allocates.
    void offer(const core::FrameRef& f) noexcept;

    std::atomic<std::uint64_t> encoded{0}, dropped{0};

  private:
    void run() noexcept;
    LiveStream& s_;
    core::FrameDesc desc_;
    std::unique_ptr<encode::H264Encoder> enc_;
    std::unique_ptr<core::FramePool> pool_;
    std::int64_t next_index_ = 0;
    std::int64_t keyint_ = 1;   ///< pictures between key pictures, by picture number
    std::int64_t next_key_ = 0; ///< picture number that gets the next key picture
    std::string error_;
    core::MpmcQueue<core::FrameRef> q_;
    std::atomic<bool> stop_{false};
    std::thread th_;
};

} // namespace playplay::cast
