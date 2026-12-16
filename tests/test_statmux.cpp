// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The statmux allocator on its own, fed made-up pictures: shares follow
// complexity and weight, floors and ceilings hold, the pool is never
// overrun (not even while rates change), rises are slew limited, small
// changes are held back, scene cuts are answered at once, and a full mux
// squeezes the pool.
#include "check.hpp"
#include "playplay/atsc/psip.hpp"
#include "playplay/atsc/statmux.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <string>

using namespace playplay;
using atsc::Statmux;
using atsc::StatmuxChannel;
using atsc::StatmuxConfig;

namespace {

/// One GOP of 15 (I B B P B B ...) for channel `ch`, with P pictures of
/// `p_bytes` at quantiser `q` (I three times as big, B half).
void gop(Statmux& sm, std::size_t ch, std::uint32_t p_bytes, double q) {
    static const char kOrder[] = "IBBPBBPBBPBBPBB";
    for (int k = 0; k < 15; ++k) {
        const char t = kOrder[k];
        const std::uint32_t b = t == 'I' ? p_bytes * 3 : t == 'B' ? p_bytes / 2 : p_bytes;
        sm.picture(ch, t, b, q);
    }
}

int pool_of(const Statmux& sm) { return sm.pool_now_kbps(); }

/// Steps once and checks what must always hold.
bool step_checked(Statmux& sm, double dt) {
    std::vector<int> before;
    for (const auto& r : sm.rates())
        before.push_back(r.bitrate_kbps);
    const bool changed = sm.step(dt);
    long long both = 0, now = 0;
    for (std::size_t i = 0; i < sm.rates().size(); ++i) {
        const auto& c = sm.config().channels[i];
        const auto& r = sm.rates()[i];
        both += std::max(before[i], r.bitrate_kbps);
        now += r.bitrate_kbps;
        if (c.fixed_kbps > 0) {
            CHECK_EQ(r.bitrate_kbps, c.fixed_kbps);
            continue;
        }
        CHECK(r.bitrate_kbps >= c.min_kbps);
        CHECK(r.bitrate_kbps <= c.max_kbps);
        CHECK(r.vbv_maxrate_kbps >= r.bitrate_kbps);
        CHECK(r.vbv_maxrate_kbps <= c.max_kbps);
        // Slew limit on rises.
        CHECK(r.bitrate_kbps - before[i] <= static_cast<int>(std::ceil(dt * sm.config().slew_kbps_per_s)));
    }
    // Break before make: old and new together never exceed the pool (unless
    // the pool itself just shrank, when only falls are allowed).
    long long old_sum = 0;
    for (int b : before)
        old_sum += b;
    if (old_sum <= pool_of(sm))
        CHECK(both <= pool_of(sm));
    else
        CHECK(now <= old_sum);
    return changed;
}

StatmuxConfig three(int pool) {
    StatmuxConfig cfg;
    cfg.pool_kbps = pool;
    cfg.channels = {{"News", 1500, 12000, 1.0, 0}, {"Sports", 1500, 12000, 1.0, 0}, {"Movies", 1500, 12000, 1.0, 0}};
    return cfg;
}

} // namespace

int main() {
    // The pool for three channels with 384 kb/s AC-3 each.
    const int pool = atsc::statmux_pool_kbps(atsc::kAtscMuxRate, 3 * 384);
    std::printf("video pool for 3 x 384 kb/s audio: %d kb/s\n", pool);
    CHECK(pool > 16500 && pool < 17500);
    CHECK_EQ(atsc::statmux_pool_kbps(1000, 0), 0);

    // Configurations that can't work are refused with a reason.
    {
        StatmuxConfig bad = three(4000);
        CHECK(Statmux::check(bad).find("floors") != std::string::npos);
        bad = three(pool);
        bad.channels[1].weight = 0;
        CHECK(Statmux::check(bad).find("Sports") != std::string::npos);
        bad = three(pool);
        bad.channels[2].max_kbps = 1000;
        CHECK(!Statmux::check(bad).empty());
        CHECK(!Statmux::check(StatmuxConfig{}).empty());
        CHECK(Statmux::check(three(pool)).empty());
        bool threw = false;
        try {
            Statmux s(three(10));
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        CHECK(threw);
    }

    // Before any pictures every channel sits at its floor.
    {
        Statmux sm(three(pool));
        CHECK_EQ(sm.total_kbps(), 4500);
        step_checked(sm, 0.5);
        CHECK_EQ(sm.total_kbps(), 4500);
    }

    // Shares follow complexity: sports is four times as hard as news,
    // movies twice. After settling the rates are in that order and the pool
    // is nearly all used.
    {
        Statmux sm(three(pool));
        for (int s = 0; s < 40; ++s) {
            gop(sm, 0, 4000, 24.0);
            gop(sm, 1, 16000, 24.0);
            gop(sm, 2, 8000, 24.0);
            step_checked(sm, 0.5);
        }
        const int news = sm.rates()[0].bitrate_kbps, sports = sm.rates()[1].bitrate_kbps,
                  movies = sm.rates()[2].bitrate_kbps;
        std::printf("%s", sm.describe().c_str());
        CHECK(sports > movies && movies > news);
        CHECK(std::abs(double(sports) / double(news) - 4.0) < 0.5);
        CHECK(std::abs(double(movies) / double(news) - 2.0) < 0.3);
        CHECK(sm.total_kbps() <= pool);
        CHECK(sm.total_kbps() > pool * 95 / 100);

        // Nothing changes: the next decision changes nothing.
        gop(sm, 0, 4000, 24.0);
        gop(sm, 1, 16000, 24.0);
        gop(sm, 2, 8000, 24.0);
        CHECK(!step_checked(sm, 0.5));
        // A 1 % wobble is held back by hysteresis.
        gop(sm, 0, 4040, 24.0);
        gop(sm, 1, 16000, 24.0);
        gop(sm, 2, 8000, 24.0);
        CHECK(!step_checked(sm, 0.5));

        // A scene cut on news (a P picture ten times its usual) is answered
        // on the very next decision with a boost.
        const int before = sm.stats(0).target_kbps;
        sm.picture(0, 'P', 40000, 24.0);
        CHECK_EQ(sm.stats(0).scene_cuts, 1u);
        CHECK(sm.stats(0).boost_left > 0);
        step_checked(sm, 0.5);
        CHECK(sm.stats(0).target_kbps > before * 14 / 10);
        CHECK(sm.rates()[0].bitrate_kbps > news);
    }

    // Weight: equal pictures, weight 2 gets about twice the bits.
    {
        StatmuxConfig cfg = three(pool);
        cfg.channels[0].weight = 2.0;
        Statmux sm(cfg);
        for (int s = 0; s < 40; ++s) {
            for (std::size_t c = 0; c < 3; ++c)
                gop(sm, c, 9000, 20.0);
            step_checked(sm, 0.5);
        }
        const double r = double(sm.rates()[0].bitrate_kbps) / double(sm.rates()[1].bitrate_kbps);
        CHECK(std::abs(r - 2.0) < 0.2);
    }

    // Ceiling and fixed rate: a channel that wants everything stops at its
    // ceiling and the rest goes to the others; the fixed one never moves.
    {
        StatmuxConfig cfg = three(pool);
        cfg.channels[1].max_kbps = 7000;
        cfg.channels.push_back({"Weather", 0, 0, 1.0, 1200});
        Statmux sm(cfg);
        for (int s = 0; s < 40; ++s) {
            gop(sm, 0, 3000, 24.0);
            gop(sm, 1, 90000, 48.0);
            gop(sm, 2, 3000, 24.0);
            gop(sm, 3, 90000, 48.0); // a fixed channel's pictures change nothing
            step_checked(sm, 0.5);
        }
        std::printf("ceiling: %s", sm.describe().c_str());
        CHECK_EQ(sm.rates()[1].bitrate_kbps, 7000);
        CHECK_EQ(sm.rates()[3].bitrate_kbps, 1200);
        CHECK_EQ(sm.rates()[3].vbv_maxrate_kbps, 1200);
        const int left = pool - 7000 - 1200;
        CHECK(sm.rates()[0].bitrate_kbps + sm.rates()[2].bitrate_kbps > left * 95 / 100);
        CHECK(std::abs(sm.rates()[0].bitrate_kbps - sm.rates()[2].bitrate_kbps) < 100);
    }

    // No channel is given more than it can use: a channel whose pictures
    // already come out at the finest step stops at what they need, and the
    // bits nobody can use stay spare.
    {
        StatmuxConfig cfg = three(pool);
        cfg.channels[1].max_kbps = 6000;
        cfg.channels[2].max_kbps = 6000;
        Statmux sm(cfg);
        for (int s = 0; s < 40; ++s) {
            gop(sm, 0, 20000, 1.0);
            gop(sm, 1, 30000, 30.0);
            gop(sm, 2, 30000, 30.0);
            step_checked(sm, 0.5);
        }
        std::printf("useful: %s", sm.describe().c_str());
        const int useful = sm.stats(0).useful_kbps;
        CHECK(useful > 1500 && useful < 3000);
        CHECK(sm.rates()[0].bitrate_kbps <= useful * 105 / 100); // within the hysteresis
        CHECK(sm.rates()[0].bitrate_kbps > useful * 9 / 10);
        CHECK_EQ(sm.rates()[1].bitrate_kbps, 6000);
        CHECK(sm.total_kbps() < pool - 2000);
        // Bits at the finest step are refinement, never a scene cut.
        sm.picture(0, 'P', 60000, 1.0);
        CHECK_EQ(sm.stats(0).scene_cuts, 0u);
    }

    // A floor wins over a small share.
    {
        StatmuxConfig cfg = three(pool);
        cfg.channels[0].min_kbps = 3000;
        Statmux sm(cfg);
        for (int s = 0; s < 40; ++s) {
            gop(sm, 0, 200, 2.0);
            gop(sm, 1, 20000, 32.0);
            gop(sm, 2, 20000, 32.0);
            step_checked(sm, 0.5);
        }
        CHECK_EQ(sm.rates()[0].bitrate_kbps, 3000);
    }

    // Squeeze: a mux with no spare room shrinks the pool and every rate
    // follows it down; room again lets it grow back slowly.
    {
        Statmux sm(three(pool));
        for (int s = 0; s < 30; ++s) {
            for (std::size_t c = 0; c < 3; ++c)
                gop(sm, c, 12000, 24.0);
            step_checked(sm, 0.5);
        }
        const int full = sm.total_kbps();
        for (int s = 0; s < 6; ++s) {
            sm.mux_report(5000, 3, s == 0 ? 2 : 0);
            for (std::size_t c = 0; c < 3; ++c)
                gop(sm, c, 12000, 24.0);
            step_checked(sm, 0.5);
        }
        std::printf("squeezed: %s", sm.describe().c_str());
        CHECK(sm.squeeze() < 0.8 + 0.1);
        CHECK(sm.pool_now_kbps() < pool);
        CHECK(sm.total_kbps() <= sm.pool_now_kbps());
        CHECK(sm.total_kbps() < full);
        for (int s = 0; s < 4; ++s) {
            sm.mux_report(5000, 400, 0);
            step_checked(sm, 0.5);
        }
        CHECK(sm.squeeze() > 0.85);
        const double sq = sm.squeeze();
        sm.mux_report(5000, 400, 0);
        step_checked(sm, 0.5);
        CHECK(sm.squeeze() <= sq + 0.0101); // grows back a little at a time
        for (int s = 0; s < 40; ++s) {
            sm.mux_report(5000, 400, 0);
            step_checked(sm, 0.5);
        }
        CHECK(sm.squeeze() == 1.0);
        CHECK(sm.pool_now_kbps() == pool);
    }

    // A sudden swing (news goes calm, sports gets hard) moves bits across
    // without ever overrunning, falls first and rises after.
    {
        Statmux sm(three(pool));
        for (int s = 0; s < 30; ++s) {
            gop(sm, 0, 16000, 24.0);
            gop(sm, 1, 4000, 24.0);
            gop(sm, 2, 8000, 24.0);
            step_checked(sm, 0.5);
        }
        const int news_hi = sm.rates()[0].bitrate_kbps;
        const int sports_lo = sm.rates()[1].bitrate_kbps;
        gop(sm, 0, 4000, 24.0);
        gop(sm, 1, 16000, 24.0);
        gop(sm, 2, 8000, 24.0);
        step_checked(sm, 0.5);
        // The first decision after the swing can lower news but sports must
        // wait for the room to be free.
        for (int s = 0; s < 40; ++s) {
            gop(sm, 0, 4000, 24.0);
            gop(sm, 1, 16000, 24.0);
            gop(sm, 2, 8000, 24.0);
            step_checked(sm, 0.5);
        }
        CHECK(sm.rates()[0].bitrate_kbps < news_hi);
        CHECK(sm.rates()[1].bitrate_kbps > sports_lo);
        CHECK(sm.rates()[1].bitrate_kbps > sm.rates()[0].bitrate_kbps * 3);
    }
    CHECK_DONE();
}
