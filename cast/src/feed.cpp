// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/cast/feed.hpp"
#include "playplay/core/tiers.hpp"
#include "playplay/encode/h264.hpp"

#include "playplay/core/frame_pool.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>

namespace playplay::cast {

ProgramFeed::ProgramFeed(LiveStream& s, const core::FrameDesc& desc, int bitrate_kbps)
    : s_(s), desc_(desc), q_(4) {
    encode::H264Config c;
    c.input = desc;
    c.bitrate_kbps = bitrate_kbps;
    // A key picture about every 2 seconds: that is how long a screen waits to join.
    keyint_ = std::max<std::int64_t>(1, (2 * desc.rate.num + desc.rate.den - 1) / desc.rate.den);
    c.keyint_frames = static_cast<int>(keyint_);
    enc_ = encode::H264Encoder::open(c, &error_);
    // Copies of program wait here, so the engine's own pool is never held up.
    if (enc_)
        pool_ = std::make_unique<core::FramePool>(desc, 6);
    if (enc_)
        th_ = std::thread([this] { playplay::core::set_thread_tier(playplay::core::Tier::Ui); run(); });
}

ProgramFeed::~ProgramFeed() {
    stop_ = true;
    if (th_.joinable())
        th_.join();
    core::FrameRef f;
    while (q_.try_pop(f))
        f = {};
}

void ProgramFeed::offer(const core::FrameRef& f) noexcept {
    if (!enc_ || !f || f->desc.width != desc_.width || f->desc.height != desc_.height ||
        f->desc.format != desc_.format || f->memory != core::MemoryKind::Cpu || !f->data)
        return;
    core::FrameRef copy = pool_->acquire();
    if (!copy) {
        ++dropped; // the encoder is behind; skip this picture
        return;
    }
    const std::size_t row = std::min<std::size_t>(f->stride, copy->stride);
    for (std::uint32_t y = 0; y < desc_.height; ++y)
        std::memcpy(copy->data + std::size_t(y) * copy->stride, f->data + std::size_t(y) * f->stride, row);
    // Number the pictures ourselves: program frames do not all carry the
    // house clock, and the encoder needs times that always go up.
    copy->index = next_index_++;
    if (!q_.try_push(std::move(copy)))
        ++dropped;
}

void ProgramFeed::run() noexcept {
    auto last = std::chrono::steady_clock::now();
    bool idle = true;
    while (!stop_) {
        core::FrameRef f;
        if (!q_.try_pop(f)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            if (!idle && std::chrono::steady_clock::now() - last > std::chrono::seconds(2))
                idle = true; // the cast stopped; start clean next time
            continue;
        }
        if (idle) {
            s_.reset();
            enc_->force_key();
            next_key_ = f->index + keyint_;
            idle = false;
        } else if (f->index >= next_key_) {
            // Key pictures go by picture number, not by how many were encoded,
            // so pictures skipped while the encoder was behind don't stretch a
            // segment past 2 seconds.
            enc_->force_key();
            next_key_ = f->index + keyint_;
        }
        last = std::chrono::steady_clock::now();
        encode::AccessUnit au;
        if (enc_->encode(*f, au)) {
            const std::int64_t pts90k = au.pts * 90000 * desc_.rate.den / desc_.rate.num + 90000;
            s_.push(au.bytes, pts90k, au.key);
            ++encoded;
        }
    }
}

} // namespace playplay::cast
