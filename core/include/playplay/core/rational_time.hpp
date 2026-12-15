// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Frame-exact time. Time on the air path is a frame count at an exact rational
// rate (for example 30000/1001), never rounded seconds, so a 24-hour schedule
// lands on the right frame.
#pragma once

#include <cstdint>
#include <numeric>

namespace playplay::core {

/// A rate in frames (or samples) per second, kept as an exact fraction.
struct Rate {
    std::int64_t num = 0; ///< numerator, e.g. 30000
    std::int64_t den = 1; ///< denominator, e.g. 1001

    constexpr bool valid() const noexcept { return num > 0 && den > 0; }
    friend constexpr bool operator==(const Rate&, const Rate&) = default;
};

namespace rates {
inline constexpr Rate ntsc_29_97{30000, 1001};
inline constexpr Rate ntsc_59_94{60000, 1001};
inline constexpr Rate ntsc_23_976{24000, 1001};
inline constexpr Rate pal_25{25, 1};
inline constexpr Rate p30{30, 1};
inline constexpr Rate p50{50, 1};
inline constexpr Rate p60{60, 1};
inline constexpr Rate audio_48k{48000, 1};
} // namespace rates

/// The first whole nanosecond (from the start of a timeline) at which frame
/// `index` is on screen, so ns_to_frame(frame_to_ns(i)) == i for every frame.
/// Exact for any index reachable in 100 years at 120 fps.
constexpr std::int64_t frame_to_ns(std::int64_t index, Rate rate) noexcept {
    // ceil(index * den * 1e9 / num), split to stay inside 64 bits.
    const std::int64_t whole = index / rate.num;
    const std::int64_t rem = index % rate.num;
    return whole * rate.den * 1'000'000'000 +
           (rem * rate.den * 1'000'000'000 + rate.num - 1) / rate.num;
}

/// The frame that is on screen at `ns` nanoseconds (floor).
constexpr std::int64_t ns_to_frame(std::int64_t ns, Rate rate) noexcept {
    const std::int64_t per = rate.den * 1'000'000'000; // ns per `num` frames
    const std::int64_t whole = ns / per;
    const std::int64_t rem = ns % per;
    return whole * rate.num + (rem * rate.num) / per;
}

/// Number of whole frames in `seconds` of wall-clock time (floor).
constexpr std::int64_t frames_in_seconds(std::int64_t seconds, Rate rate) noexcept {
    return (seconds * rate.num) / rate.den;
}

/// Samples of audio at `audio` rate that belong to video frame `index` at `video` rate.
/// At 48 kHz and 30000/1001 this gives the 1601,1602,1601,1602,1602 cadence (8008 samples
/// every five frames), and the
/// running total never drifts from the picture.
constexpr std::int64_t samples_before_frame(std::int64_t index, Rate video, Rate audio) noexcept {
    // floor(index * audio.num * video.den / (audio.den * video.num)), split to avoid overflow
    const std::int64_t n = audio.num * video.den;
    const std::int64_t d = audio.den * video.num;
    const std::int64_t g = std::gcd(n, d);
    const std::int64_t rn = n / g;
    const std::int64_t rd = d / g;
    return (index / rd) * rn + ((index % rd) * rn) / rd;
}

constexpr std::int64_t samples_in_frame(std::int64_t index, Rate video, Rate audio) noexcept {
    return samples_before_frame(index + 1, video, audio) - samples_before_frame(index, video, audio);
}

/// SMPTE timecode. `drop` marks drop-frame counting (29.97 and 59.94 only).
struct Timecode {
    int hours = 0, minutes = 0, seconds = 0, frames = 0;
    bool drop = false;
    friend constexpr bool operator==(const Timecode&, const Timecode&) = default;
};

/// Frame count to timecode. Drop-frame is used for 30000/1001 and 60000/1001 when `drop` is true.
Timecode frame_to_timecode(std::int64_t index, Rate rate, bool drop);
/// Timecode back to a frame count. Inverse of frame_to_timecode for valid timecodes.
std::int64_t timecode_to_frame(const Timecode& tc, Rate rate);

} // namespace playplay::core
