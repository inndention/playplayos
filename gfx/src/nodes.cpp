// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/gfx/nodes.hpp"

#include "playplay/core/counters.hpp"
#include "playplay/gfx/pixels.hpp"

#include <algorithm>

namespace playplay::gfx {
namespace {
void count_pass() noexcept {
    core::counters().composite_passes.fetch_add(1, std::memory_order_relaxed);
}
void count_drop() noexcept {
    core::counters().frames_dropped.fetch_add(1, std::memory_order_relaxed);
}
} // namespace

BarsSource::BarsSource(std::string name, FramePool& pool) : Node(std::move(name), 0) {
    bars_ = pool.acquire();
    if (bars_)
        draw_bars_uyvy(*bars_);
}

void BarsSource::process(const Tick&, const FrameRef*, std::size_t, FrameRef& out) noexcept {
    out = bars_;
}

DownstreamKeyer::DownstreamKeyer(std::string name, FramePool& video_pool)
    : Node(std::move(name), 2), pool_(video_pool) {}

void DownstreamKeyer::process(const Tick& t, const FrameRef* in, std::size_t, FrameRef& out) noexcept {
    Command c;
    while (queue_.try_pop(c)) {
        switch (c.op) {
        case 1:
            target_ = level_now_ = 256;
            step_ = 0;
            break;
        case 2:
            target_ = level_now_ = 0;
            step_ = 0;
            break;
        case 3:
        case 4:
            target_ = c.op == 3 ? 256 : 0;
            step_ = c.frames ? std::max<std::int32_t>(1, 256 / static_cast<std::int32_t>(c.frames)) : 256;
            break;
        default:
            break;
        }
    }
    if (level_now_ < target_)
        level_now_ = std::min(target_, level_now_ + step_);
    else if (level_now_ > target_)
        level_now_ = std::max(target_, level_now_ - step_);
    level_.store(level_now_, std::memory_order_relaxed);

    const FrameRef& video = in[0];
    const FrameRef& key = in[1];
    if (!video || !key || level_now_ == 0 || key->desc.format != core::PixelFormat::BGRA8) {
        out = video; // pass through: no copy
        return;
    }
    FrameRef f = pool_.acquire();
    if (!f) {
        count_drop();
        out = video; // never black the program for want of a buffer
        return;
    }
    const auto opacity = static_cast<std::uint8_t>(std::min(255, level_now_ * 255 / 256));
    key_bgra_over_uyvy(*video, *key, opacity, *f);
    f->index = video->index;
    f->anc = video->anc;
    (void)t;
    count_pass();
    out = std::move(f);
}

Mixer::Mixer(std::string name, FramePool& pool) : Node(std::move(name), 2), pool_(pool) {}

void Mixer::process(const Tick&, const FrameRef* in, std::size_t, FrameRef& out) noexcept {
    std::uint32_t pgm = program_.load(std::memory_order_relaxed);
    Command c;
    while (queue_.try_pop(c)) {
        if (busy_.load(std::memory_order_relaxed)) {
            // A take during a transition finishes it at once.
            pgm ^= 1u;
            busy_.store(false, std::memory_order_relaxed);
        }
        if (c.kind == Transition::Cut || c.frames == 0) {
            pgm ^= 1u;
        } else {
            running_ = c;
            elapsed_ = 0;
            busy_.store(true, std::memory_order_relaxed);
        }
    }
    program_.store(pgm, std::memory_order_relaxed);

    if (!busy_.load(std::memory_order_relaxed)) {
        out = in[pgm];
        return;
    }
    ++elapsed_;
    const FrameRef& from = in[pgm];
    const FrameRef& to = in[pgm ^ 1u];
    if (elapsed_ >= running_.frames) {
        program_.store(pgm ^ 1u, std::memory_order_relaxed);
        busy_.store(false, std::memory_order_relaxed);
        out = to;
        return;
    }
    if (!from || !to || !(from->desc == to->desc)) {
        out = elapsed_ * 2 < running_.frames ? from : to; // can't mix: cut at the midpoint
        return;
    }
    FrameRef f = pool_.acquire();
    if (!f) {
        count_drop();
        out = elapsed_ * 2 < running_.frames ? from : to;
        return;
    }
    if (running_.kind == Transition::Dissolve)
        dissolve_uyvy(*from, *to, elapsed_ * 256 / running_.frames, *f);
    else
        wipe_uyvy(*from, *to, elapsed_ * 65536 / running_.frames, running_.softness, *f);
    f->index = to->index;
    f->anc = to->anc;
    count_pass();
    out = std::move(f);
}

void BgraToVideo::process(const Tick&, const FrameRef* in, std::size_t, FrameRef& out) noexcept {
    if (!in[0]) {
        out.reset();
        return;
    }
    // A repeated source frame (a still page) converts once and repeats.
    if (in[0].get() == last_in_.get() && last_out_) {
        out = last_out_;
        return;
    }
    FrameRef f = pool_.acquire();
    if (!f) {
        count_drop();
        out = last_out_;
        return;
    }
    bgra_to_uyvy(*in[0], *f);
    f->index = in[0]->index;
    f->anc = in[0]->anc;
    count_pass();
    last_in_ = in[0];
    last_out_ = f;
    out = std::move(f);
}

} // namespace playplay::gfx
