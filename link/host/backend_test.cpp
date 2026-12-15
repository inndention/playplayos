// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// A stand-in "browser" that needs no web engine: a moving picture and a
// 1 kHz tone at -20 dBFS, paced to the house rate. Used by the tests, and on
// a machine where the web engine is not installed, so an input shows that
// the link works even when the page cannot load.
#include "host.hpp"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <ctime>
#include <vector>

namespace playplay::browser_host {

int run_test_backend(link::Sender& tx, Control& ctl, const Options& o) {
    const std::uint32_t w = tx.width(), h = tx.height(), stride = tx.stride();
    const core::Rate rate = tx.rate();
    std::uint32_t hue = 0;
    for (char c : o.url)
        hue = hue * 31 + static_cast<unsigned char>(c);
    std::vector<float> tone;
    double phase = 0.0;
    std::int64_t audio_sent = 0;
    tx.set_status(1, "test picture: " + o.url);

    const std::int64_t t0 = link::now_ns();
    for (std::int64_t n = 0;; ++n) {
        std::string line;
        if (!ctl.poll(line) || tx.stop_requested())
            return 0;
        if (!line.empty()) {
            if (line.rfind("load ", 0) == 0) {
                hue = 0;
                for (char c : line.substr(5))
                    hue = hue * 31 + static_cast<unsigned char>(c);
                tx.set_status(1, "test picture: " + line.substr(5));
            } else if (line == "reload") {
                tx.set_status(1, "test picture: reloaded");
            }
        }
        if (o.seconds > 0 && link::now_ns() - t0 > std::int64_t(o.seconds) * 1'000'000'000)
            return 0;

        if (std::uint8_t* px = tx.begin_picture()) {
            // A coloured background (from the page address), a white box
            // moving across, and the picture number in the first pixel row.
            // Premultiplied: a transparent background carries no colour.
            const std::uint8_t r = o.transparent ? 0 : static_cast<std::uint8_t>(hue),
                               g = o.transparent ? 0 : static_cast<std::uint8_t>(hue >> 8),
                               b = o.transparent ? 0 : static_cast<std::uint8_t>(hue >> 16);
            for (std::uint32_t y = 0; y < h; ++y) {
                std::uint8_t* row = px + std::size_t(y) * stride;
                for (std::uint32_t x = 0; x < w; ++x) {
                    row[x * 4] = b;
                    row[x * 4 + 1] = g;
                    row[x * 4 + 2] = r;
                    row[x * 4 + 3] = o.transparent ? 0 : 255;
                }
            }
            const std::uint32_t bw = std::max<std::uint32_t>(2, w / 8);
            const std::uint32_t bx = static_cast<std::uint32_t>(n * 8 % std::max<std::uint32_t>(1, w - bw));
            for (std::uint32_t y = h / 3; y < h * 2 / 3; ++y)
                std::memset(px + std::size_t(y) * stride + std::size_t(bx) * 4, 255, std::size_t(bw) * 4);
            std::memcpy(px, &n, sizeof n);
            tx.end_picture();
        }
        // Sound up to the end of this picture.
        const std::int64_t want = core::samples_before_frame(n + 1, rate, core::rates::audio_48k) - audio_sent;
        if (want > 0) {
            const std::uint32_t ch = tx.audio_channels();
            tone.resize(std::size_t(want) * ch);
            for (std::int64_t i = 0; i < want; ++i) {
                const float s = static_cast<float>(0.1 * std::sin(phase));
                phase += 2.0 * M_PI * 1000.0 / 48000.0;
                if (phase > 2.0 * M_PI)
                    phase -= 2.0 * M_PI;
                for (std::uint32_t c = 0; c < ch; ++c)
                    tone[std::size_t(i) * ch + c] = s;
            }
            audio_sent += tx.push_audio(tone.data(), static_cast<std::uint32_t>(want));
        }
        // Sleep to the next picture's time on an absolute clock, so it never drifts.
        const std::int64_t due = t0 + core::frame_to_ns(n + 1, rate);
        timespec ts{static_cast<time_t>(due / 1'000'000'000), static_cast<long>(due % 1'000'000'000)};
        while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr) == EINTR) {
        }
    }
}

} // namespace playplay::browser_host
