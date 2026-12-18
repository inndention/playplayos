// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// One graphics channel on air: a thread that steps a graphic through in, on,
// out and off (and its repeats) and publishes a new picture to the layer
// only while something moves or changes.
#include "playplay/cg/cg.hpp"
#include "playplay/core/tiers.hpp"

#include <chrono>

namespace playplay::cg {

using Clock = std::chrono::steady_clock;

namespace {
double ms_since(Clock::time_point t, Clock::time_point now) {
    return std::chrono::duration<double, std::milli>(now - t).count();
}
} // namespace

struct Player::Impl {
    explicit Impl(gfx::GraphicLayer& l, double f, std::string font) : layer(l), fps(f), renderer(std::move(font)) {}
    gfx::GraphicLayer& layer;
    double fps;
    Renderer renderer; ///< used by the thread only

    mutable std::mutex m;
    std::condition_variable cv;
    bool stop = false;
    std::optional<Graphic> g;
    std::map<std::string, std::string> fields; ///< over the graphic's defaults
    Phase phase = Phase::Off;
    Clock::time_point phase_start{}, clock_start{}, gap_until{};
    bool gap = false; ///< off, waiting to go in again
    int repeats_left = 0;
    std::uint64_t frames = 0;
    bool dirty = true;
    bool fresh = false; ///< a new graphic: the renderer forgets its pictures

    void go(Phase p, Clock::time_point now) {
        phase = p;
        phase_start = now;
        dirty = true;
    }
    void start_in(Clock::time_point now) {
        if (phase == Phase::Off)
            clock_start = now;
        gap = false;
        go(Phase::In, now);
    }
};

Player::Player(gfx::GraphicLayer& layer, double fps, std::string font)
    : impl_(std::make_unique<Impl>(layer, fps > 0 ? fps : 30, std::move(font))) {
    thread_ = std::thread([this] { playplay::core::set_thread_tier(playplay::core::Tier::Air); run(); });
}

Player::~Player() {
    {
        std::lock_guard lk(impl_->m);
        impl_->stop = true;
    }
    impl_->cv.notify_all();
    if (thread_.joinable())
        thread_.join();
}

void Player::load(Graphic g) {
    {
        std::lock_guard lk(impl_->m);
        impl_->g = std::move(g);
        impl_->fields.clear();
        impl_->gap = false;
        impl_->repeats_left = 0;
        impl_->fresh = true;
        impl_->go(Phase::Off, Clock::now());
    }
    impl_->cv.notify_all();
}

void Player::set_field(const std::string& name, const std::string& value) {
    {
        std::lock_guard lk(impl_->m);
        impl_->fields[name] = value;
        impl_->dirty = true;
    }
    impl_->cv.notify_all();
}

void Player::take_in() {
    {
        std::lock_guard lk(impl_->m);
        auto& I = *impl_;
        if (!I.g || I.phase == Phase::In || I.phase == Phase::On)
            return;
        I.repeats_left = I.g->repeat.count;
        I.start_in(Clock::now());
    }
    impl_->cv.notify_all();
}

void Player::take_out() {
    {
        std::lock_guard lk(impl_->m);
        auto& I = *impl_;
        I.repeats_left = 0;
        I.gap = false;
        if (I.phase == Phase::In || I.phase == Phase::On)
            I.go(Phase::Out, Clock::now());
    }
    impl_->cv.notify_all();
}

void Player::toggle() {
    Phase p;
    bool gap;
    {
        std::lock_guard lk(impl_->m);
        p = impl_->phase;
        gap = impl_->gap;
    }
    if (p == Phase::In || p == Phase::On || gap)
        take_out();
    else
        take_in();
}

PlayerState Player::state() const {
    std::lock_guard lk(impl_->m);
    PlayerState s;
    if (impl_->g)
        s.graphic = impl_->g->name;
    s.phase = impl_->phase;
    s.repeats_left = impl_->repeats_left;
    s.frames = impl_->frames;
    return s;
}

std::optional<Graphic> Player::graphic() const {
    std::lock_guard lk(impl_->m);
    return impl_->g;
}

std::map<std::string, std::string> Player::fields() const {
    std::lock_guard lk(impl_->m);
    return impl_->fields;
}

void Player::run() {
    auto& I = *impl_;
    const auto period = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1.0 / I.fps));
    auto next = Clock::now();
    std::unique_lock lk(I.m);
    while (!I.stop) {
        const bool idle = !I.dirty && !I.gap && I.phase == Phase::Off;
        if (idle)
            I.cv.wait(lk, [&] { return I.stop || I.dirty || I.gap || I.phase != Phase::Off; });
        else
            I.cv.wait_until(lk, next, [&] { return I.stop; });
        if (I.stop)
            break;
        const auto now = Clock::now();
        next = std::max(next + period, now);
        if (!I.g)
            continue;
        const Graphic& g = *I.g;
        // Step the phase.
        double t = ms_since(I.phase_start, now);
        if (I.phase == Phase::In && t >= in_ms(g))
            I.go(Phase::On, now);
        else if (I.phase == Phase::On && g.hold_ms > 0 && t >= g.hold_ms)
            I.go(Phase::Out, now);
        else if (I.phase == Phase::Out && t >= out_ms(g)) {
            I.go(Phase::Off, now);
            if (I.repeats_left != 0) {
                if (I.repeats_left > 0)
                    --I.repeats_left;
                I.gap = true;
                I.gap_until = now + std::chrono::milliseconds(g.repeat.gap_ms);
            }
        } else if (I.phase == Phase::Off && I.gap && now >= I.gap_until)
            I.start_in(now);
        t = ms_since(I.phase_start, now);
        if (!I.dirty && !Renderer::moving(g, I.phase, t))
            continue;
        // Draw outside the lock so the console never waits on a frame.
        Graphic copy = g;
        auto fields = I.fields;
        const Phase phase = I.phase;
        const double clock = ms_since(I.clock_start, now);
        const bool fresh = I.fresh;
        I.fresh = false;
        I.dirty = false;
        lk.unlock();
        if (fresh)
            I.renderer.reset();
        bool shown = false;
        if (core::FrameRef f = I.layer.begin()) {
            if (phase != Phase::Off)
                I.renderer.draw(copy, fields, phase, t, clock, *f);
            I.layer.publish(std::move(f));
            shown = true;
        }
        lk.lock();
        if (shown)
            ++I.frames;
        else
            I.dirty = true; // every frame is busy: try again next tick
    }
}

} // namespace playplay::cg
