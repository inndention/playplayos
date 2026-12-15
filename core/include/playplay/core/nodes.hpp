// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Basic nodes used by tests, benchmarks and as examples for new nodes.
#pragma once

#include "playplay/core/frame_pool.hpp"
#include "playplay/core/graph.hpp"

#include <cstdint>

namespace playplay::core::nodes {

/// Takes a frame from a pool each tick and stamps it with the tick index.
/// Stands in for a decoder: it produces frames without copying any.
class PatternSource final : public Node {
  public:
    PatternSource(std::string name, FramePool& pool) : Node(std::move(name), 0), pool_(pool) {}
    void process(const Tick& t, const FrameRef*, std::size_t, FrameRef& out) noexcept override;

  private:
    FramePool& pool_;
};

/// Hands its input straight on. The cheapest possible processor.
class PassThrough final : public Node {
  public:
    explicit PassThrough(std::string name) : Node(std::move(name), 1) {}
    void process(const Tick&, const FrameRef* in, std::size_t, FrameRef& out) noexcept override {
        out = in[0];
    }
};

/// Copies its input into a new frame through CPU memory. Counted by the copy
/// counter. Exists so tests can prove the counter catches copies; real edge
/// copies (SDI hand-off, NDI) look like this.
class CpuCopy final : public Node {
  public:
    CpuCopy(std::string name, FramePool& pool) : Node(std::move(name), 1), pool_(pool) {}
    void process(const Tick& t, const FrameRef* in, std::size_t, FrameRef& out) noexcept override;

  private:
    FramePool& pool_;
};

/// An output. Counts frames and notices dropped or repeated frames by
/// checking that each frame's index is one more than the last.
class Sink final : public Node {
  public:
    explicit Sink(std::string name) : Node(std::move(name), 1) {}
    void process(const Tick& t, const FrameRef* in, std::size_t, FrameRef& out) noexcept override;

    std::uint64_t received = 0;
    std::uint64_t missing = 0;  ///< ticks with no frame
    std::uint64_t gaps = 0;     ///< frames whose index skipped ahead
    std::uint64_t repeats = 0;  ///< frames whose index did not advance
    std::int64_t last_index = -1;
};

} // namespace playplay::core::nodes
