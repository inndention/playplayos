// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Bounded lock-free multi-producer multi-consumer queue (Dmitry Vyukov's
// algorithm). Storage is allocated once at construction; push and pop never
// lock and never allocate, so they are safe on the air path.
#pragma once

#include <atomic>
#include <cstddef>
#include <memory>
#include <new>
#include <utility>

namespace playplay::core {

template <typename T> class MpmcQueue {
  public:
    /// `capacity` is rounded up to a power of two.
    explicit MpmcQueue(std::size_t capacity) {
        std::size_t cap = 2;
        while (cap < capacity)
            cap <<= 1;
        mask_ = cap - 1;
        cells_ = std::make_unique<Cell[]>(cap);
        for (std::size_t i = 0; i < cap; ++i)
            cells_[i].seq.store(i, std::memory_order_relaxed);
    }

    MpmcQueue(const MpmcQueue&) = delete;
    MpmcQueue& operator=(const MpmcQueue&) = delete;

    std::size_t capacity() const noexcept { return mask_ + 1; }

    bool try_push(T value) noexcept {
        std::size_t pos = enqueue_.load(std::memory_order_relaxed);
        for (;;) {
            Cell& c = cells_[pos & mask_];
            const std::size_t seq = c.seq.load(std::memory_order_acquire);
            const auto diff = static_cast<std::ptrdiff_t>(seq) - static_cast<std::ptrdiff_t>(pos);
            if (diff == 0) {
                if (enqueue_.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed)) {
                    c.value = std::move(value);
                    c.seq.store(pos + 1, std::memory_order_release);
                    return true;
                }
            } else if (diff < 0) {
                return false; // full
            } else {
                pos = enqueue_.load(std::memory_order_relaxed);
            }
        }
    }

    bool try_pop(T& out) noexcept {
        std::size_t pos = dequeue_.load(std::memory_order_relaxed);
        for (;;) {
            Cell& c = cells_[pos & mask_];
            const std::size_t seq = c.seq.load(std::memory_order_acquire);
            const auto diff =
                static_cast<std::ptrdiff_t>(seq) - static_cast<std::ptrdiff_t>(pos + 1);
            if (diff == 0) {
                if (dequeue_.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed)) {
                    out = std::move(c.value);
                    c.seq.store(pos + mask_ + 1, std::memory_order_release);
                    return true;
                }
            } else if (diff < 0) {
                return false; // empty
            } else {
                pos = dequeue_.load(std::memory_order_relaxed);
            }
        }
    }

  private:
    struct Cell {
        std::atomic<std::size_t> seq{0};
        T value{};
    };
    static constexpr std::size_t kLine = 64;
    std::unique_ptr<Cell[]> cells_;
    std::size_t mask_ = 0;
    alignas(kLine) std::atomic<std::size_t> enqueue_{0};
    alignas(kLine) std::atomic<std::size_t> dequeue_{0};
};

} // namespace playplay::core
