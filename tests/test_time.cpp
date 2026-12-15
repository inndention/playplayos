// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "check.hpp"
#include "playplay/core/rational_time.hpp"

#include <cstdint>
#include <initializer_list>

using namespace playplay::core;

static void audio_cadence() {
    // 48 kHz at 29.97: five frames hold exactly 8008 samples, as 1602,1601,1602,1601,1602.
    const std::int64_t expect[5] = {1601, 1602, 1601, 1602, 1602};
    std::int64_t sum = 0;
    for (int i = 0; i < 5; ++i) {
        CHECK_EQ(samples_in_frame(i, rates::ntsc_29_97, rates::audio_48k), expect[i]);
        sum += samples_in_frame(i, rates::ntsc_29_97, rates::audio_48k);
    }
    CHECK_EQ(sum, 8008);

    // Over a whole day the audio total matches the picture exactly: no drift.
    const std::int64_t day = frames_in_seconds(86400, rates::ntsc_29_97);
    CHECK_EQ(samples_before_frame(day, rates::ntsc_29_97, rates::audio_48k),
             day * 48048 / 30); // 48000 * 1001 / 30000 = 1601.6 per frame
    std::int64_t running = 0;
    for (std::int64_t i = 0; i < 100000; ++i)
        running += samples_in_frame(i, rates::ntsc_29_97, rates::audio_48k);
    CHECK_EQ(running, samples_before_frame(100000, rates::ntsc_29_97, rates::audio_48k));

    // Whole-number rates divide evenly.
    CHECK_EQ(samples_in_frame(7, rates::pal_25, rates::audio_48k), 1920);
    std::int64_t five = 0; // 59.94: five frames hold exactly 4004 samples
    for (int i = 0; i < 5; ++i)
        five += samples_in_frame(i, rates::ntsc_59_94, rates::audio_48k);
    CHECK_EQ(five, 4004);
}

static void frame_ns() {
    // Frame 30000 at 30000/1001 starts exactly 1001 seconds in.
    CHECK_EQ(frame_to_ns(30000, rates::ntsc_29_97), 1001LL * 1'000'000'000);
    for (std::int64_t i : {0LL, 1LL, 2LL, 29LL, 1799LL, 107892LL, 2589407LL}) {
        CHECK_EQ(ns_to_frame(frame_to_ns(i, rates::ntsc_29_97), rates::ntsc_29_97), i);
        CHECK_EQ(ns_to_frame(frame_to_ns(i + 1, rates::ntsc_29_97) - 1, rates::ntsc_29_97), i);
    }
    // A full day lands on a whole frame count with no rounding error.
    CHECK_EQ(frames_in_seconds(86400, rates::ntsc_29_97), 2589410);
    CHECK(frame_to_ns(2589410, rates::ntsc_29_97) <= 86400LL * 1'000'000'000);
    CHECK(frame_to_ns(2589411, rates::ntsc_29_97) > 86400LL * 1'000'000'000);
}

static void timecode() {
    const Rate r = rates::ntsc_29_97;
    // Drop-frame skips frame numbers ;00 and ;01 each minute except every tenth.
    CHECK(frame_to_timecode(1799, r, true) == (Timecode{0, 0, 59, 29, true}));
    CHECK(frame_to_timecode(1800, r, true) == (Timecode{0, 1, 0, 2, true}));
    CHECK(frame_to_timecode(17982, r, true) == (Timecode{0, 10, 0, 0, true}));
    // A schedule that runs to 24:00:00;00 drop-frame is exactly this many frames.
    CHECK_EQ(timecode_to_frame(Timecode{24, 0, 0, 0, true}, r), 2589408);
    // Every frame of a day round-trips through drop-frame timecode.
    for (std::int64_t i = 0; i <= 2589408; ++i) {
        if (timecode_to_frame(frame_to_timecode(i, r, true), r) != i) {
            CHECK(false);
            break;
        }
    }
    // 59.94 drop-frame drops four numbers a minute.
    CHECK(frame_to_timecode(3600, rates::ntsc_59_94, true) == (Timecode{0, 1, 0, 4, true}));
    // Non-drop at 25 fps.
    CHECK(frame_to_timecode(25 * 3661 + 7, rates::pal_25, false) == (Timecode{1, 1, 1, 7, false}));
    // Drop-frame is refused where it doesn't exist.
    CHECK(!frame_to_timecode(10, rates::pal_25, true).drop);
}

int main() {
    audio_cadence();
    frame_ns();
    timecode();
    CHECK_DONE();
}
