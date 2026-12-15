// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/core/graph.hpp"

#include <chrono>
#include <utility>

namespace playplay::core {
namespace {

std::int64_t steady_ns() noexcept {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

constexpr NodeId kNone = static_cast<NodeId>(-1);

} // namespace

struct Graph::Impl {
    struct Entry {
        std::unique_ptr<Node> node;
        std::vector<NodeId> sources; // upstream node per input port
        std::vector<FrameRef> in;    // this tick's inputs, sized at build
        FrameRef out;
        NodeStats stats;
        bool air = false;
        bool air_root = false;
    };
    ClockFn clock;
    std::vector<Entry> entries;
    std::vector<NodeId> order;
    bool built = false;
};

Graph::Graph(ClockFn clock) : impl_(std::make_unique<Impl>()) {
    impl_->clock = clock ? clock : &steady_ns;
}
Graph::~Graph() = default;

NodeId Graph::add(std::unique_ptr<Node> node) {
    Impl::Entry e;
    e.sources.assign(node->input_count(), kNone);
    e.node = std::move(node);
    impl_->entries.push_back(std::move(e));
    impl_->built = false;
    return static_cast<NodeId>(impl_->entries.size() - 1);
}

void Graph::connect(NodeId from, NodeId to, std::size_t port) {
    auto& es = impl_->entries;
    if (from < es.size() && to < es.size() && port < es[to].sources.size())
        es[to].sources[port] = from;
    impl_->built = false;
}

void Graph::mark_air(NodeId id) {
    if (id < impl_->entries.size())
        impl_->entries[id].air_root = true;
    impl_->built = false;
}

bool Graph::build(std::string* error) {
    auto& es = impl_->entries;
    const std::size_t n = es.size();
    auto fail = [&](std::string msg) {
        if (error)
            *error = std::move(msg);
        return false;
    };

    std::vector<std::size_t> indegree(n, 0);
    std::vector<std::vector<NodeId>> downstream(n);
    for (NodeId i = 0; i < n; ++i) {
        for (std::size_t p = 0; p < es[i].sources.size(); ++p) {
            const NodeId s = es[i].sources[p];
            if (s == kNone || s >= n)
                return fail("input " + std::to_string(p) + " of '" + es[i].node->name() +
                            "' is not connected");
            downstream[s].push_back(i);
            ++indegree[i];
        }
    }

    // Kahn's algorithm: a stable order where every node runs after its inputs.
    std::vector<NodeId> order;
    order.reserve(n);
    for (NodeId i = 0; i < n; ++i)
        if (indegree[i] == 0)
            order.push_back(i);
    for (std::size_t k = 0; k < order.size(); ++k)
        for (NodeId d : downstream[order[k]])
            if (--indegree[d] == 0)
                order.push_back(d);
    if (order.size() != n)
        return fail("the graph has a cycle");

    // The air path is every node an air output depends on.
    for (auto& e : es)
        e.air = false;
    std::vector<NodeId> stack;
    for (NodeId i = 0; i < n; ++i)
        if (es[i].air_root)
            stack.push_back(i);
    while (!stack.empty()) {
        const NodeId id = stack.back();
        stack.pop_back();
        if (es[id].air)
            continue;
        es[id].air = true;
        for (NodeId s : es[id].sources)
            stack.push_back(s);
    }

    for (auto& e : es)
        e.in.assign(e.sources.size(), FrameRef{});
    impl_->order = std::move(order);
    impl_->built = true;
    return true;
}

void Graph::tick(const Tick& t) noexcept {
    if (!impl_->built)
        return;
    auto& es = impl_->entries;
    const ClockFn now = impl_->clock;
    for (const NodeId id : impl_->order) {
        auto& e = es[id];
        for (std::size_t p = 0; p < e.sources.size(); ++p)
            e.in[p] = es[e.sources[p]].out; // shares the frame, never copies it

        const std::int64_t start = now();
        if (!e.air && t.deadline_ns != 0 && start > t.deadline_ns) {
            // Off-air branch running late: it drops this frame, air does not wait.
            e.out.reset();
            ++e.stats.skipped_late;
        } else {
            e.node->process(t, e.in.data(), e.in.size(), e.out);
            const std::int64_t took = now() - start;
            e.stats.last_ns = took;
            e.stats.total_ns += took;
            if (took > e.stats.max_ns)
                e.stats.max_ns = took;
            ++e.stats.runs;
        }
        for (auto& r : e.in)
            r.reset();
    }
}

const FrameRef& Graph::output(NodeId id) const noexcept { return impl_->entries[id].out; }
const NodeStats& Graph::stats(NodeId id) const noexcept { return impl_->entries[id].stats; }
bool Graph::on_air_path(NodeId id) const noexcept { return impl_->entries[id].air; }
Node& Graph::node(NodeId id) noexcept { return *impl_->entries[id].node; }
std::size_t Graph::size() const noexcept { return impl_->entries.size(); }

} // namespace playplay::core
