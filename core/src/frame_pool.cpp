// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/core/frame_pool.hpp"

#include <cassert>
#include <cstdint>
#include <cstring>

namespace playplay::core {
namespace {
constexpr std::size_t kPage = 4096;
std::size_t round_up(std::size_t v, std::size_t a) { return (v + a - 1) / a * a; }
} // namespace

FramePool::FramePool(const FrameDesc& desc, std::uint32_t count)
    : desc_(desc), free_list_(count) {
    const std::size_t stride = round_up(frame_bytes(desc), kPage);
    // One block for every frame, page aligned, and touched now so the first
    // use on air never takes a page fault.
    storage_ = std::make_unique<std::byte[]>(stride * count + kPage);
    auto base = reinterpret_cast<std::uintptr_t>(storage_.get());
    auto* aligned = reinterpret_cast<std::byte*>(round_up(base, kPage));
    std::memset(aligned, 0, stride * count);

    frames_.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        auto f = std::make_unique<Frame>();
        f->desc = desc;
        f->memory = MemoryKind::Cpu;
        f->data = aligned + stride * i;
        f->stride = frame_stride(desc);
        f->owner = this;
        f->slot = i;
        free_list_.try_push(f.get());
        frames_.push_back(std::move(f));
    }
    free_.store(count, std::memory_order_relaxed);
}

FramePool::FramePool(const FrameDesc& desc, std::byte* const* buffers, std::uint32_t count,
                     std::uint32_t stride)
    : desc_(desc), slot_mode_(true), free_list_(count) {
    frames_.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        auto f = std::make_unique<Frame>();
        f->desc = desc;
        f->memory = MemoryKind::Cpu;
        f->data = buffers[i];
        f->stride = stride;
        f->owner = this;
        f->slot = i;
        frames_.push_back(std::move(f));
    }
    free_.store(count, std::memory_order_relaxed);
}

FrameRef FramePool::acquire_slot(std::uint32_t slot) noexcept {
    if (!slot_mode_ || slot >= frames_.size())
        return {};
    Frame* f = frames_[slot].get();
    std::uint32_t expected = 0;
    if (!f->refs.compare_exchange_strong(expected, 1, std::memory_order_acquire))
        return {};
    free_.fetch_sub(1, std::memory_order_relaxed);
    f->index = 0;
    f->active = Rect{};
    f->anc = Ancillary{};
    return FrameRef(f);
}

bool FramePool::slot_free(std::uint32_t slot) const noexcept {
    return slot < frames_.size() && frames_[slot]->refs.load(std::memory_order_acquire) == 0;
}

FramePool::~FramePool() {
    // A frame still referenced here is a bug in the caller: its FrameRef would
    // outlive the memory it points at.
    assert(free_.load() == frames_.size() && "FramePool destroyed while frames are in use");
}

FrameRef FramePool::acquire() noexcept {
    if (slot_mode_)
        return {};
    Frame* f = nullptr;
    if (!free_list_.try_pop(f)) {
        exhausted_.fetch_add(1, std::memory_order_relaxed);
        return {};
    }
    free_.fetch_sub(1, std::memory_order_relaxed);
    f->refs.store(1, std::memory_order_relaxed);
    f->index = 0;
    f->active = Rect{};
    f->anc = Ancillary{};
    return FrameRef(f);
}

void FramePool::recycle(Frame* f) noexcept {
    if (!slot_mode_)
        free_list_.try_push(f); // cannot fail: capacity >= frame count
    free_.fetch_add(1, std::memory_order_relaxed);
}

} // namespace playplay::core
