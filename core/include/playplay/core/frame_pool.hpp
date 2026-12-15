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
    /// A pool over memory someone else owns, such as a shared-memory ring a
    /// browser process draws into. Frames are taken by slot with
    /// acquire_slot(), never with acquire(), so slot i always means buffer i.
    /// `buffers` must outlive the pool; `stride` is bytes per row.
    FramePool(const FrameDesc& desc, std::byte* const* buffers, std::uint32_t count,
              std::uint32_t stride);
    ~FramePool();
    FramePool(const FramePool&) = delete;
    FramePool& operator=(const FramePool&) = delete;

    /// A free frame with one reference, or an empty ref if none are free.
    FrameRef acquire() noexcept;

    /// Slot pools only: frame `slot` with one reference, or an empty ref if it
    /// is still referenced or out of range.
    FrameRef acquire_slot(std::uint32_t slot) noexcept;
    /// Slot pools only: true once nothing references frame `slot`.
    bool slot_free(std::uint32_t slot) const noexcept;

    const FrameDesc& desc() const noexcept { return desc_; }
    std::uint32_t size() const noexcept { return static_cast<std::uint32_t>(frames_.size()); }
    std::uint32_t free_count() const noexcept { return free_.load(std::memory_order_relaxed); }
    std::uint64_t exhausted() const noexcept { return exhausted_.load(std::memory_order_relaxed); }

  private:
    friend class FrameRef;
    void recycle(Frame* f) noexcept;

    FrameDesc desc_;
    bool slot_mode_ = false;
    std::unique_ptr<std::byte[]> storage_;
    std::vector<std::unique_ptr<Frame>> frames_;
    MpmcQueue<Frame*> free_list_;
    std::atomic<std::uint32_t> free_{0};
    std::atomic<std::uint64_t> exhausted_{0};
};

} // namespace playplay::core
