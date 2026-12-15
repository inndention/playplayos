// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Engine-wide counters that CI gates on. The copy counter goes up every time a
// whole frame passes through CPU memory. On the GPU air path the target is
// zero, and CI fails a change that adds one.
#pragma once

#include "playplay/core/frame.hpp"

#include <atomic>
#include <cstdint>

namespace playplay::core {

struct Counters {
    std::atomic<std::uint64_t> cpu_frame_copies{0};
    std::atomic<std::uint64_t> frames_dropped{0};
    std::atomic<std::uint64_t> frames_repeated{0};
    std::atomic<std::uint64_t> deadline_misses{0};
    /// Whole-picture processing passes on the CPU: a key, a dissolve, a format
    /// conversion. Not copies (they make a new picture), but they cost the
    /// same memory bandwidth, so the benchmark reports them. On the GPU path
    /// these become shader passes.
    std::atomic<std::uint64_t> composite_passes{0};
};

/// The process-wide counters.
Counters& counters() noexcept;

/// The only sanctioned way to copy a frame's pixels. It counts the copy, so a
/// copy can never be hidden. `dst` must have the same description as `src`.
void copy_frame_pixels(const Frame& src, Frame& dst) noexcept;

} // namespace playplay::core
