// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/core/counters.hpp"

#include <cstring>

namespace playplay::core {

Counters& counters() noexcept {
    static Counters c;
    return c;
}

void copy_frame_pixels(const Frame& src, Frame& dst) noexcept {
    if (src.data && dst.data && src.desc == dst.desc)
        std::memcpy(dst.data, src.data, frame_bytes(src.desc));
    counters().cpu_frame_copies.fetch_add(1, std::memory_order_relaxed);
}

} // namespace playplay::core
