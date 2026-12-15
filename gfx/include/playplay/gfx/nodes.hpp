// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Picture nodes: bars, the downstream keyer, the program/preset mixer with
// its transitions, and the node that turns a BGRA graphic or browser page
// into a video source. Commands (cut, auto, key on/off) come from the control
// thread through lock-free queues, so the tick never waits on an operator.
#pragma once

#include "playplay/core/frame_pool.hpp"
#include "playplay/core/graph.hpp"
#include "playplay/core/mpmc_queue.hpp"

#include <atomic>
#include <cstdint>

namespace playplay::gfx {

using core::FramePool;
using core::FrameRef;
using core::Node;
using core::Tick;

/// Colour bars. Drawn once into one frame at start-up; every tick hands out
/// the same frame, so bars cost nothing on air.
class BarsSource final : public Node {
  public:
    BarsSource(std::string name, FramePool& pool);
    void process(const Tick& t, const FrameRef*, std::size_t, FrameRef& out) noexcept override;

  private:
    FrameRef bars_;
};

/// Downstream keyer. Input 0 is the video (UYVY), input 1 a premultiplied
/// BGRA8 graphic of the same size (a graphics layer, a ticker or a browser
/// page). Off, or with no graphic, the video passes through untouched at no
/// cost. On, it keys the graphic's active rectangle over the video. A mix
/// on/off fades the key over `fade_frames`.
class DownstreamKeyer final : public Node {
  public:
    DownstreamKeyer(std::string name, FramePool& video_pool);
    void process(const Tick& t, const FrameRef* in, std::size_t n, FrameRef& out) noexcept override;

    // Control thread.
    void cut_on() noexcept { cmd(1, 0); }
    void cut_off() noexcept { cmd(2, 0); }
    void mix_on(std::uint32_t frames) noexcept { cmd(3, frames); }
    void mix_off(std::uint32_t frames) noexcept { cmd(4, frames); }
    bool on_air() const noexcept { return level_.load(std::memory_order_relaxed) > 0; }

  private:
    struct Command {
        std::uint32_t op = 0, frames = 0;
    };
    void cmd(std::uint32_t op, std::uint32_t frames) noexcept { (void)queue_.try_push({op, frames}); }

    FramePool& pool_;
    core::MpmcQueue<Command> queue_{64};
    std::int32_t target_ = 0;    // 0 or 256
    std::int32_t step_ = 0;      // level change per frame while fading
    std::int32_t level_now_ = 0; // 0-256
    std::atomic<std::int32_t> level_{0};
};

enum class Transition : std::uint8_t { Cut, Dissolve, Wipe };

/// Program/preset mixer: input 0 is A, input 1 is B. Program shows one of
/// them; a take swaps them with a cut, a dissolve or a wipe. On a cut, and
/// whenever no transition is running, the program frame is the source frame
/// itself: no copy, no pass.
class Mixer final : public Node {
  public:
    Mixer(std::string name, FramePool& pool);
    void process(const Tick& t, const FrameRef* in, std::size_t n, FrameRef& out) noexcept override;

    // Control thread.
    void take(Transition kind, std::uint32_t frames, std::uint32_t wipe_softness = 32) noexcept {
        (void)queue_.try_push({kind, frames, wipe_softness});
    }
    std::uint32_t program() const noexcept { return program_.load(std::memory_order_relaxed); }
    bool in_transition() const noexcept { return busy_.load(std::memory_order_relaxed); }

  private:
    struct Command {
        Transition kind = Transition::Cut;
        std::uint32_t frames = 0, softness = 0;
    };
    FramePool& pool_;
    core::MpmcQueue<Command> queue_{64};
    std::atomic<std::uint32_t> program_{0};
    std::atomic<bool> busy_{false};
    Command running_{};
    std::uint32_t elapsed_ = 0;
};

/// Turns a premultiplied BGRA8 picture (a graphic or a browser page shown
/// full screen) into UYVY video, over black.
class BgraToVideo final : public Node {
  public:
    BgraToVideo(std::string name, FramePool& video_pool) : Node(std::move(name), 1), pool_(video_pool) {}
    void process(const Tick& t, const FrameRef* in, std::size_t n, FrameRef& out) noexcept override;

  private:
    FramePool& pool_;
    FrameRef last_in_, last_out_;
};

} // namespace playplay::gfx
