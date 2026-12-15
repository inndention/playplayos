// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/core/rational_time.hpp"

namespace playplay::core {
namespace {

struct DropInfo {
    std::int64_t nominal; // whole frames per timecode second (30 for 29.97)
    std::int64_t drop;    // frame numbers dropped each minute (2 for 29.97, 4 for 59.94)
};

DropInfo drop_info(Rate rate, bool drop) {
    const std::int64_t nominal = (rate.num + rate.den - 1) / rate.den;
    const bool can_drop = rate.den == 1001 && (nominal == 30 || nominal == 60);
    return {nominal, (drop && can_drop) ? nominal / 15 : 0};
}

} // namespace

Timecode frame_to_timecode(std::int64_t index, Rate rate, bool drop) {
    const DropInfo d = drop_info(rate, drop);
    std::int64_t n = index;
    if (d.drop > 0) {
        const std::int64_t per_10min = 600 * d.nominal - 9 * d.drop;
        const std::int64_t per_min = 60 * d.nominal - d.drop;
        const std::int64_t tens = n / per_10min;
        const std::int64_t rem = n % per_10min;
        n += 9 * d.drop * tens;
        if (rem > d.drop)
            n += d.drop * ((rem - d.drop) / per_min);
    }
    Timecode tc;
    tc.drop = d.drop > 0;
    tc.frames = static_cast<int>(n % d.nominal);
    tc.seconds = static_cast<int>((n / d.nominal) % 60);
    tc.minutes = static_cast<int>((n / (d.nominal * 60)) % 60);
    tc.hours = static_cast<int>(n / (d.nominal * 3600));
    return tc;
}

std::int64_t timecode_to_frame(const Timecode& tc, Rate rate) {
    const DropInfo d = drop_info(rate, tc.drop);
    const std::int64_t total_minutes = 60 * static_cast<std::int64_t>(tc.hours) + tc.minutes;
    return d.nominal * (3600 * static_cast<std::int64_t>(tc.hours) + 60 * tc.minutes + tc.seconds) +
           tc.frames - d.drop * (total_minutes - total_minutes / 10);
}

} // namespace playplay::core
