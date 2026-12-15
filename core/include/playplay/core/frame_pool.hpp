// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Frames are allocated once, at start-up, and reused. acquire() never
// allocates or locks; if the pool is empty it returns an empty FrameRef and
// counts the miss, and the caller drops that frame rather than block air.
#pragma once

#include "playplay/core/frame.hpp"
#include "playplay/core/mpmc_queue.hpp"

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

namespace playplay::core {

class FramePool {
  public:
    FramePool(const FrameDesc& desc, std::uint32_t count);
    ~FramePool();
    FramePool(const FramePool&) = delete;
    FramePool& operator=(const FramePool&) = delete;

    /// A free frame with one reference, or an empty ref if none are free.
    FrameRef acquire() noexcept;

    const FrameDesc& desc() const noexcept { return desc_; }
    std::uint32_t size() const noexcept { return static_cast<std::uint32_t>(frames_.size()); }
    std::uint32_t free_count() const noexcept { return free_.load(std::memory_order_relaxed); }
    std::uint64_t exhausted() const noexcept { return exhausted_.load(std::memory_order_relaxed); }

  private:
    friend class FrameRef;
    void recycle(Frame* f) noexcept;

    FrameDesc desc_;
    std::unique_ptr<std::byte[]> storage_;
    std::vector<std::unique_ptr<Frame>> frames_;
    MpmcQueue<Frame*> free_list_;
    std::atomic<std::uint32_t> free_{0};
    std::atomic<std::uint64_t> exhausted_{0};
};

} // namespace playplay::core
