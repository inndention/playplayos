// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/core/frame.hpp"

#include "playplay/core/frame_pool.hpp"

namespace playplay::core {

std::size_t frame_bytes(const FrameDesc& d) noexcept {
    const std::size_t w = d.width;
    const std::size_t h = d.height;
    switch (d.format) {
    case PixelFormat::NV12:
        return w * h * 3 / 2;
    case PixelFormat::P010:
        return w * h * 3;
    case PixelFormat::UYVY:
        return w * h * 2;
    case PixelFormat::V210:
        return ((w + 47) / 48) * 128 * h; // 6 pixels per 16 bytes, rows padded to 48 pixels
    case PixelFormat::RGBA16F:
        return w * h * 8;
    case PixelFormat::BGRA8:
        return w * h * 4;
    }
    return 0;
}

std::uint32_t frame_stride(const FrameDesc& d) noexcept {
    const std::uint32_t w = d.width;
    switch (d.format) {
    case PixelFormat::NV12:
        return w;
    case PixelFormat::P010:
        return w * 2;
    case PixelFormat::UYVY:
        return w * 2;
    case PixelFormat::V210:
        return ((w + 47) / 48) * 128;
    case PixelFormat::RGBA16F:
        return w * 8;
    case PixelFormat::BGRA8:
        return w * 4;
    }
    return 0;
}

void FrameRef::release() noexcept {
    if (f_ && f_->refs.fetch_sub(1, std::memory_order_acq_rel) == 1)
        f_->owner->recycle(f_);
}

} // namespace playplay::core
