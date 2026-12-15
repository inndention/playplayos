// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Frames and the data that travels with them. Every frame carries its colour
// tags and field order so that mixing SD, HD and HDR sources converts
// correctly, and interlaced material stays interlaced end to end.
#pragma once

#include "playplay/core/rational_time.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace playplay::core {

enum class PixelFormat : std::uint8_t {
    NV12,    ///< 8-bit 4:2:0, the usual hardware decode output
    P010,    ///< 10-bit 4:2:0
    UYVY,    ///< 8-bit 4:2:2, SDI 8-bit
    V210,    ///< 10-bit 4:2:2 packed, SDI 10-bit
    RGBA16F, ///< half-float RGBA, the compositor's working format
    BGRA8,   ///< 8-bit premultiplied BGRA: graphics, browser pages, overlays
};

enum class ColourSpace : std::uint8_t { BT601, BT709, BT2020 };
enum class Transfer : std::uint8_t { SDR, HLG, PQ };
enum class FieldOrder : std::uint8_t { Progressive, TopFieldFirst, BottomFieldFirst };

/// Where a frame's pixels live. Phase 0 only has CPU memory; phase 1 adds GPU
/// memory shared as DMA-BUF handles so frames never cross the CPU on air.
enum class MemoryKind : std::uint8_t { Cpu, DmaBuf };

struct FrameDesc {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    PixelFormat format = PixelFormat::NV12;
    ColourSpace colour = ColourSpace::BT709;
    Transfer transfer = Transfer::SDR;
    FieldOrder fields = FieldOrder::Progressive;
    Rate rate = rates::ntsc_29_97;

    friend constexpr bool operator==(const FrameDesc&, const FrameDesc&) = default;
};

/// Bytes needed for one frame of `d` in CPU memory.
std::size_t frame_bytes(const FrameDesc& d) noexcept;

/// Ancillary data that rides on a frame through the graph, so a scale, switch
/// or encode never drops it. Fixed size: nothing here allocates.
struct Ancillary {
    Timecode timecode{};
    std::uint8_t afd = 0;                  ///< active format description code, 0 = none
    std::uint8_t cc_count = 0;             ///< valid triplets in `cc`
    std::array<std::uint8_t, 3 * 32> cc{}; ///< CEA-708 cc_data triplets (608 carried inside)
    std::uint16_t scte104_len = 0;
    std::array<std::uint8_t, 256> scte104{}; ///< raw SCTE-104 message for this frame, if any
};

/// A rectangle in pixels. An empty rectangle (w or h zero) means "all of it".
struct Rect {
    std::uint32_t x = 0, y = 0, w = 0, h = 0;
    constexpr bool empty() const noexcept { return w == 0 || h == 0; }
    friend constexpr bool operator==(const Rect&, const Rect&) = default;
};

/// Bytes per row of the first plane of a tightly packed frame of `d`.
std::uint32_t frame_stride(const FrameDesc& d) noexcept;

class FramePool;

/// One frame. Owned by a FramePool; nodes only ever see it through FrameRef.
struct Frame {
    FrameDesc desc{};
    MemoryKind memory = MemoryKind::Cpu;
    std::byte* data = nullptr; ///< CPU pixels (MemoryKind::Cpu)
    int dmabuf_fd = -1;        ///< GPU handle (MemoryKind::DmaBuf), phase 1
    std::int64_t index = 0;    ///< frame number on the house clock
    std::uint32_t stride = 0;  ///< bytes per row of the first plane
    Rect active{};             ///< graphics: the only area with any coverage; empty = all
    Ancillary anc{};

    // Pool bookkeeping. Not for nodes.
    std::atomic<std::uint32_t> refs{0};
    FramePool* owner = nullptr;
    std::uint32_t slot = 0;
};

/// A counted reference to a pooled frame. Copying a FrameRef shares the frame;
/// it never copies pixels. The last reference returns the frame to its pool.
class FrameRef {
  public:
    FrameRef() noexcept = default;
    explicit FrameRef(Frame* f) noexcept : f_(f) {}
    FrameRef(const FrameRef& o) noexcept : f_(o.f_) { retain(); }
    FrameRef(FrameRef&& o) noexcept : f_(o.f_) { o.f_ = nullptr; }
    FrameRef& operator=(const FrameRef& o) noexcept {
        if (this != &o) {
            release();
            f_ = o.f_;
            retain();
        }
        return *this;
    }
    FrameRef& operator=(FrameRef&& o) noexcept {
        if (this != &o) {
            release();
            f_ = o.f_;
            o.f_ = nullptr;
        }
        return *this;
    }
    ~FrameRef() { release(); }

    Frame* get() const noexcept { return f_; }
    Frame* operator->() const noexcept { return f_; }
    Frame& operator*() const noexcept { return *f_; }
    explicit operator bool() const noexcept { return f_ != nullptr; }
    void reset() noexcept {
        release();
        f_ = nullptr;
    }

  private:
    void retain() noexcept {
        if (f_)
            f_->refs.fetch_add(1, std::memory_order_relaxed);
    }
    void release() noexcept;
    Frame* f_ = nullptr;
};

} // namespace playplay::core
