// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// How long the CPU picture passes take at 1080 lines: a lower-third key, a
// crawl key, a full-frame dissolve and wipe, and a browser page converted to
// video. These are the CPU fallback; the GPU path replaces them in phase 1.
// Prints JSON, one median per pass, in microseconds.
#include "playplay/gfx/image.hpp"
#include "playplay/gfx/layer.hpp"
#include "playplay/gfx/pixels.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <functional>
#include <vector>

using namespace playplay;
using namespace playplay::gfx;

namespace {
double median_us(int runs, const std::function<void()>& fn) {
    std::vector<double> t;
    for (int i = 0; i < runs; ++i) {
        const auto a = std::chrono::steady_clock::now();
        fn();
        const auto b = std::chrono::steady_clock::now();
        t.push_back(std::chrono::duration<double, std::micro>(b - a).count());
    }
    std::sort(t.begin(), t.end());
    return t[t.size() / 2];
}
} // namespace

int main(int argc, char** argv) {
    const int runs = argc > 1 ? std::atoi(argv[1]) : 200;
    const core::FrameDesc video{1920, 1080, core::PixelFormat::UYVY};
    const core::FrameDesc bgra{1920, 1080, core::PixelFormat::BGRA8};
    core::FramePool vp(video, 4), kp(bgra, 2);
    core::FrameRef a = vp.acquire(), b = vp.acquire(), d = vp.acquire(), k = kp.acquire();
    draw_bars_uyvy(*a);
    fill_uyvy(*b, to_ycbcr709(20, 40, 90));
    clear_bgra(*k);
    fill_rect_bgra(*k, {160, 810, 1200, 120}, {12, 28, 72, 235});
    k->active = coverage_bgra(*k);

    const double lower_third = median_us(runs, [&] { key_bgra_over_uyvy(*a, *k, 255, *d); });
    clear_bgra(*k);
    fill_rect_bgra(*k, {0, 1000, 1920, 60}, {0, 0, 80, 230});
    k->active = coverage_bgra(*k);
    const double crawl = median_us(runs, [&] { key_bgra_over_uyvy(*a, *k, 255, *d); });
    const double dissolve = median_us(runs, [&] { dissolve_uyvy(*a, *b, 100, *d); });
    const double wipe = median_us(runs, [&] { wipe_uyvy(*a, *b, 30000, 32, *d); });
    fill_rect_bgra(*k, {0, 0, 1920, 1080}, {90, 90, 90, 255});
    const double page = median_us(runs, [&] { bgra_to_uyvy(*k, *d); });
    std::printf("{\n  \"bench\": \"gfx_1080\",\n  \"lower_third_key_us\": %.0f,\n  \"crawl_key_us\": %.0f,\n"
                "  \"dissolve_us\": %.0f,\n  \"wipe_us\": %.0f,\n  \"page_to_video_us\": %.0f\n}\n",
                lower_third, crawl, dissolve, wipe, page);
    return 0;
}
