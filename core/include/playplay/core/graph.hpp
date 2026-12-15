// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The frame graph. Every picture moves through one graph of sources,
// processors and outputs. The player, switcher and schedule never push pixels;
// they send commands to nodes. A graph is built once (which may allocate) and
// then ticked once per output frame (which must not allocate, lock or copy).
//
// Nodes on the air path always run. A node that is not on the air path is
// skipped once its tick is past the deadline, so a late preview or recorder
// drops its own frames and never the program output.
#pragma once

#include "playplay/core/frame.hpp"
#include "playplay/core/rational_time.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace playplay::core {

/// One tick of the house clock.
struct Tick {
    std::int64_t index = 0;       ///< frame number on the house clock
    Rate rate = rates::ntsc_29_97;
    std::int64_t deadline_ns = 0; ///< monotonic time the output frame is due; 0 = none
};

class Node {
  public:
    Node(std::string name, std::size_t inputs) : name_(std::move(name)), inputs_(inputs) {}
    virtual ~Node() = default;
    Node(const Node&) = delete;
    Node& operator=(const Node&) = delete;

    /// Produce this tick's output. `in` holds the outputs of the connected
    /// upstream nodes for this tick (an input may be empty if upstream dropped
    /// its frame). Pass frames on by reference: `out = in[0]` costs no copy.
    /// Must not allocate, lock or block.
    virtual void process(const Tick& t, const FrameRef* in, std::size_t n, FrameRef& out) noexcept = 0;

    const std::string& name() const noexcept { return name_; }
    std::size_t input_count() const noexcept { return inputs_; }

  private:
    std::string name_;
    std::size_t inputs_;
};

struct NodeStats {
    std::uint64_t runs = 0;
    std::uint64_t skipped_late = 0; ///< ticks skipped because the branch was late
    std::int64_t last_ns = 0;
    std::int64_t max_ns = 0;
    std::int64_t total_ns = 0;
};

using NodeId = std::uint32_t;

class Graph {
  public:
    using ClockFn = std::int64_t (*)() noexcept;

    /// `clock` returns monotonic nanoseconds; tests pass a fake one.
    explicit Graph(ClockFn clock = nullptr);
    ~Graph();

    NodeId add(std::unique_ptr<Node> node);
    /// Feed `from`'s output into input `port` of `to`.
    void connect(NodeId from, NodeId to, std::size_t port);
    /// Mark `id` as a program output. It and everything upstream of it are the air path.
    void mark_air(NodeId id);

    /// Validate and order the graph. Returns false and fills `error` on a cycle,
    /// an unconnected input or a bad id.
    bool build(std::string* error = nullptr);

    /// Run every node once, in order. No allocation, no locks.
    void tick(const Tick& t) noexcept;

    const FrameRef& output(NodeId id) const noexcept;
    const NodeStats& stats(NodeId id) const noexcept;
    bool on_air_path(NodeId id) const noexcept;
    Node& node(NodeId id) noexcept;
    std::size_t size() const noexcept;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace playplay::core
