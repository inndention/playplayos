// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "check.hpp"
#include "playplay/core/frame_pool.hpp"
#include "playplay/core/mpmc_queue.hpp"

#include <atomic>
#include <thread>
#include <vector>

using namespace playplay::core;

static void pool_basics() {
    FrameDesc d{1920, 1080, PixelFormat::NV12};
    FramePool pool(d, 3);
    CHECK_EQ(pool.free_count(), 3u);
    {
        FrameRef a = pool.acquire();
        FrameRef b = pool.acquire();
        FrameRef c = pool.acquire();
        CHECK(a && b && c);
        CHECK(a->data != b->data);
        CHECK_EQ(reinterpret_cast<std::uintptr_t>(a->data) % 4096, 0u);
        CHECK_EQ(pool.free_count(), 0u);
        FrameRef none = pool.acquire(); // empty pool: no allocation, no wait
        CHECK(!none);
        CHECK_EQ(pool.exhausted(), 1u);

        FrameRef shared = a; // sharing a frame never copies it
        CHECK(shared.get() == a.get());
        CHECK_EQ(a->refs.load(), 2u);
        a.reset();
        CHECK_EQ(pool.free_count(), 0u); // still held by `shared`
    }
    CHECK_EQ(pool.free_count(), 3u);
}

static void frame_sizes() {
    CHECK_EQ(frame_bytes({720, 486, PixelFormat::UYVY}), 720u * 486u * 2u);
    CHECK_EQ(frame_bytes({1920, 1080, PixelFormat::V210}), 5120u * 1080u);
    CHECK_EQ(frame_bytes({1920, 1080, PixelFormat::NV12}), 1920u * 1080u * 3u / 2u);
}

static void queue_threads() {
    MpmcQueue<int> q(1024);
    constexpr int kPer = 200000;
    std::atomic<long long> sum{0};
    std::atomic<int> popped{0};
    std::vector<std::thread> ts;
    for (int p = 0; p < 2; ++p)
        ts.emplace_back([&] {
            for (int i = 1; i <= kPer; ++i)
                while (!q.try_push(i))
                    std::this_thread::yield();
        });
    for (int c = 0; c < 2; ++c)
        ts.emplace_back([&] {
            int v;
            while (popped.load() < 2 * kPer)
                if (q.try_pop(v)) {
                    sum += v;
                    ++popped;
                } else {
                    std::this_thread::yield();
                }
        });
    for (auto& t : ts)
        t.join();
    CHECK_EQ(sum.load(), 2LL * kPer * (kPer + 1) / 2);
}

int main() {
    pool_basics();
    frame_sizes();
    queue_threads();
    CHECK_DONE();
}
