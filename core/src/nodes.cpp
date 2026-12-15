// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/core/nodes.hpp"

#include "playplay/core/counters.hpp"

#include <cstring>

namespace playplay::core::nodes {

void PatternSource::process(const Tick& t, const FrameRef*, std::size_t, FrameRef& out) noexcept {
    FrameRef f = pool_.acquire();
    if (!f) {
        counters().frames_dropped.fetch_add(1, std::memory_order_relaxed);
        out.reset();
        return;
    }
    f->index = t.index;
    f->anc.timecode = frame_to_timecode(t.index, t.rate, /*drop=*/true);
    if (f->data) // stamp the frame number into the first bytes; not a frame copy
        std::memcpy(f->data, &t.index, sizeof t.index);
    out = std::move(f);
}

void CpuCopy::process(const Tick&, const FrameRef* in, std::size_t, FrameRef& out) noexcept {
    if (!in[0]) {
        out.reset();
        return;
    }
    FrameRef f = pool_.acquire();
    if (!f) {
        counters().frames_dropped.fetch_add(1, std::memory_order_relaxed);
        out.reset();
        return;
    }
    copy_frame_pixels(*in[0], *f);
    f->index = in[0]->index;
    f->anc = in[0]->anc;
    out = std::move(f);
}

void Sink::process(const Tick&, const FrameRef* in, std::size_t, FrameRef& out) noexcept {
    if (!in[0]) {
        ++missing;
        out.reset();
        return;
    }
    ++received;
    const std::int64_t idx = in[0]->index;
    if (last_index >= 0) {
        if (idx == last_index)
            ++repeats;
        else if (idx > last_index + 1)
            gaps += static_cast<std::uint64_t>(idx - last_index - 1);
    }
    last_index = idx;
    out = in[0];
}

} // namespace playplay::core::nodes
