// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/atsc/statmux.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <stdexcept>

namespace playplay::atsc {

int statmux_pool_kbps(std::uint64_t mux_rate_bps, int audio_kbps_total, int table_kbps, double safety) {
    // Every stream pays 4 header bytes in each 188-byte packet; audio also
    // pays its PES headers and part-filled packets (about 3 % at 384 kb/s).
    const double mux_kbps = double(mux_rate_bps) / 1000.0;
    const double payload = (mux_kbps - double(std::max(table_kbps, 0))) * 184.0 / 188.0;
    const double video = (payload - double(std::max(audio_kbps_total, 0)) * 1.03) * safety;
    return video > 0 ? static_cast<int>(std::floor(video)) : 0;
}

std::string Statmux::check(const StatmuxConfig& cfg) {
    if (cfg.channels.empty())
        return "a statmux needs at least one channel";
    if (cfg.pool_kbps <= 0)
        return "the video pool is empty";
    long long floors = 0;
    for (const auto& c : cfg.channels) {
        const std::string who = c.name.empty() ? std::string("a channel") : c.name;
        if (c.fixed_kbps < 0)
            return who + " has a negative fixed rate";
        if (c.fixed_kbps > 0) {
            floors += c.fixed_kbps;
            continue;
        }
        if (c.min_kbps <= 0 || c.max_kbps < c.min_kbps)
            return who + " needs a floor above 0 and a ceiling at or above the floor";
        if (!(c.weight > 0) || c.weight > 100)
            return who + "'s weight must be above 0 and at most 100";
        floors += c.min_kbps;
    }
    if (floors > cfg.pool_kbps)
        return "the floors and fixed rates add up to " + std::to_string(floors) + " kb/s, more than the " +
               std::to_string(cfg.pool_kbps) + " kb/s pool";
    if (!(cfg.hysteresis >= 0 && cfg.hysteresis < 0.5))
        return "hysteresis must be between 0 and 0.5";
    if (cfg.slew_kbps_per_s <= 0)
        return "the slew limit must be above 0";
    if (!(cfg.maxrate_headroom >= 1.0 && cfg.maxrate_headroom <= 2.0))
        return "maxrate headroom must be between 1 and 2";
    if (!(cfg.smoothing > 0 && cfg.smoothing <= 1))
        return "smoothing must be above 0 and at most 1";
    if (!(cfg.scene_cut_ratio > 1) || !(cfg.scene_cut_boost >= 1) || cfg.scene_cut_steps < 0)
        return "scene cut settings are out of range";
    if (!(cfg.picture_rate >= 1 && cfg.picture_rate <= 120))
        return "the picture rate must be between 1 and 120";
    if (!(cfg.best_qscale >= 0.5 && cfg.best_qscale <= 31))
        return "the best quantiser step must be between 0.5 and 31";
    if (!(cfg.min_slack >= 0 && cfg.min_slack < 0.2))
        return "min slack must be between 0 and 0.2";
    if (!(cfg.squeeze_floor > 0.5 && cfg.squeeze_floor <= 1))
        return "the squeeze floor must be above 0.5 and at most 1";
    return {};
}

Statmux::Statmux(StatmuxConfig cfg) : cfg_(std::move(cfg)) {
    if (const std::string why = check(cfg_); !why.empty())
        throw std::invalid_argument(why);
    const std::size_t n = cfg_.channels.size();
    tracks_.resize(n);
    stats_.resize(n);
    rates_.resize(n);
    for (std::size_t i = 0; i < n; ++i) {
        const auto& c = cfg_.channels[i];
        const int r = c.fixed_kbps > 0 ? c.fixed_kbps : c.min_kbps;
        rates_[i].bitrate_kbps = r;
        rates_[i].vbv_maxrate_kbps =
            c.fixed_kbps > 0 ? r : std::min(c.max_kbps, static_cast<int>(std::lround(r * cfg_.maxrate_headroom)));
        stats_[i].rate_kbps = r;
        stats_[i].target_kbps = r;
    }
}

void Statmux::picture(std::size_t ch, char type, std::uint32_t bytes, double qscale) {
    if (ch >= tracks_.size() || bytes == 0)
        return;
    Track& t = tracks_[ch];
    StatmuxChannelStats& s = stats_[ch];
    TypeAverage* avg = nullptr;
    double* frac = nullptr;
    switch (type) {
    case 'I': avg = &t.i; frac = &t.frac_i; break;
    case 'B': avg = &t.b; frac = &t.frac_b; break;
    default: avg = &t.p; frac = &t.frac_p; break;
    }
    const double complexity = double(bytes) * 8.0 * std::max(qscale, 0.5);
    const double a = cfg_.smoothing;
    const double q = std::max(qscale, 0.5);
    if (!avg->seen) {
        avg->complexity = complexity;
        avg->qscale = q;
        avg->seen = true;
    } else if (complexity > cfg_.scene_cut_ratio * avg->complexity && q >= 0.75 * avg->qscale &&
               q >= cfg_.best_qscale) {
        // A scene cut: answer at once rather than wait for the average. (A
        // jump that only comes from the encoder lowering its quantiser, or
        // spending spare bits at its finest step, is not new pictures.)
        avg->complexity = 0.5 * avg->complexity + 0.5 * complexity;
        avg->qscale = 0.5 * avg->qscale + 0.5 * q;
        s.boost_left = cfg_.scene_cut_steps;
        ++s.scene_cuts;
    } else {
        avg->complexity += a * (complexity - avg->complexity);
        avg->qscale += a * (q - avg->qscale);
    }
    if (!t.any) {
        *frac = 1.0;
        t.any = true;
    } else {
        t.frac_i *= 1.0 - a;
        t.frac_p *= 1.0 - a;
        t.frac_b *= 1.0 - a;
        *frac += a;
    }
    ++s.pictures;
}

void Statmux::mux_report(std::uint64_t packets, std::uint64_t null_packets, std::uint64_t late_packets) {
    rep_packets_ += packets;
    rep_null_ += null_packets;
    rep_late_ += late_packets;
}

double Statmux::channel_demand(std::size_t ch) const {
    const Track& t = tracks_[ch];
    if (!t.any)
        return 0;
    // Average complexity per picture, mixing the picture types in the
    // proportion the encoder has been sending them. A type not seen yet
    // borrows the nearest one that has been.
    const double fallback = t.p.seen ? t.p.complexity : t.i.seen ? t.i.complexity : t.b.complexity;
    const double ci = t.i.seen ? t.i.complexity : fallback;
    const double cp = t.p.seen ? t.p.complexity : fallback;
    const double cb = t.b.seen ? t.b.complexity : fallback;
    const double fsum = t.frac_i + t.frac_p + t.frac_b;
    double d = fsum > 0 ? (t.frac_i * ci + t.frac_p * cp + t.frac_b * cb) / fsum : fallback;
    if (stats_[ch].boost_left > 0)
        d *= cfg_.scene_cut_boost;
    return d;
}

int Statmux::useful_kbps(std::size_t ch) const {
    const auto& c = cfg_.channels[ch];
    // Complexity is bits at a quantiser step of 1, so the bits at the best
    // useful step are complexity / best_qscale.
    const double kbps = channel_demand(ch) * cfg_.picture_rate / cfg_.best_qscale / 1000.0 * 1.15;
    const double capped = std::clamp(kbps, double(c.min_kbps), double(c.max_kbps));
    return static_cast<int>(std::ceil(capped));
}

int Statmux::pool_now_kbps() const noexcept {
    long long floors = 0;
    for (const auto& c : cfg_.channels)
        floors += c.fixed_kbps > 0 ? c.fixed_kbps : c.min_kbps;
    const long long squeezed = std::llround(double(cfg_.pool_kbps) * squeeze_);
    return static_cast<int>(std::max(squeezed, floors));
}

int Statmux::total_kbps() const noexcept {
    long long sum = 0;
    for (const auto& r : rates_)
        sum += r.bitrate_kbps;
    return static_cast<int>(sum);
}

std::vector<int> Statmux::water_fill(int pool) const {
    const std::size_t n = cfg_.channels.size();
    std::vector<int> out(n, 0);
    std::vector<double> want(n, 0);
    std::vector<bool> active(n, false);
    std::vector<int> top(n, 0);
    long long rem = pool;
    bool any_demand = false;
    for (std::size_t i = 0; i < n; ++i) {
        const auto& c = cfg_.channels[i];
        if (c.fixed_kbps > 0) {
            out[i] = c.fixed_kbps;
            rem -= c.fixed_kbps;
            continue;
        }
        top[i] = c.max_kbps;
        if (!tracks_[i].any) {
            // Nothing from this encoder yet: hold it at its floor.
            out[i] = c.min_kbps;
            rem -= c.min_kbps;
            continue;
        }
        want[i] = c.weight * channel_demand(i);
        top[i] = useful_kbps(i);
        any_demand = any_demand || want[i] > 0;
        active[i] = true;
    }
    if (!any_demand)
        for (std::size_t i = 0; i < n; ++i)
            if (active[i])
                want[i] = cfg_.channels[i].weight;

    // Water fill: find the level L where every channel gets L x its demand,
    // held between its floor and its ceiling, and the total is the pool.
    // The total only grows with L, so halving the search range finds it.
    auto fill_at = [&](double level) {
        double sum = 0;
        for (std::size_t i = 0; i < n; ++i)
            if (active[i])
                sum += std::clamp(level * want[i], double(cfg_.channels[i].min_kbps), double(top[i]));
        return sum;
    };
    double hi = 0;
    bool any_active = false;
    for (std::size_t i = 0; i < n; ++i)
        if (active[i] && want[i] > 0) {
            hi = std::max(hi, double(top[i]) / want[i]);
            any_active = true;
        }
    if (any_active) {
        double level = hi;
        if (fill_at(hi) > double(rem)) {
            double lo = 0;
            for (int k = 0; k < 100; ++k) {
                const double mid = 0.5 * (lo + hi);
                if (fill_at(mid) > double(rem))
                    hi = mid;
                else
                    lo = mid;
            }
            level = lo;
        }
        for (std::size_t i = 0; i < n; ++i)
            if (active[i])
                out[i] = static_cast<int>(std::floor(
                    std::clamp(level * want[i], double(cfg_.channels[i].min_kbps), double(top[i]))));
    }
    return out;
}

bool Statmux::step(double elapsed_s) {
    // Squeeze or relax the pool from what the multiplexer saw.
    if (rep_packets_ > 0) {
        const double slack = double(rep_null_) / double(rep_packets_);
        if (rep_late_ > 0 || slack < cfg_.min_slack)
            squeeze_ = std::max(cfg_.squeeze_floor, squeeze_ * 0.95);
        else if (slack > 3 * cfg_.min_slack)
            squeeze_ = std::min(1.0, squeeze_ + 0.01);
    }
    rep_packets_ = rep_null_ = rep_late_ = 0;

    const int pool = pool_now_kbps();
    const std::vector<int> target = water_fill(pool);
    const std::size_t n = cfg_.channels.size();
    std::vector<int> prev(n), next(n);
    long long prev_sum = 0;
    for (std::size_t i = 0; i < n; ++i) {
        prev[i] = next[i] = rates_[i].bitrate_kbps;
        prev_sum += prev[i];
    }
    const bool over = prev_sum > pool;

    // Break: rates come down now; the room they free is only used on the
    // next decision, once the encoders have actually slowed.
    for (std::size_t i = 0; i < n; ++i) {
        if (cfg_.channels[i].fixed_kbps > 0)
            continue;
        const int t = target[i];
        if (t < prev[i] && (over || prev[i] - t > cfg_.hysteresis * prev[i] || prev[i] > cfg_.channels[i].max_kbps))
            next[i] = t;
    }

    // Make: rises share whatever room there already was, slew limited.
    const long long budget = std::max<long long>(0, pool - prev_sum);
    const double slew = std::max(0.0, elapsed_s) * cfg_.slew_kbps_per_s;
    std::vector<double> rise(n, 0);
    double rise_sum = 0;
    for (std::size_t i = 0; i < n; ++i) {
        if (cfg_.channels[i].fixed_kbps > 0)
            continue;
        const int t = target[i];
        if (t > prev[i] && t - prev[i] > cfg_.hysteresis * prev[i]) {
            rise[i] = std::min(double(t - prev[i]), slew);
            rise_sum += rise[i];
        }
    }
    const double scale = rise_sum > double(budget) && rise_sum > 0 ? double(budget) / rise_sum : 1.0;
    for (std::size_t i = 0; i < n; ++i)
        if (rise[i] > 0)
            next[i] = prev[i] + static_cast<int>(std::floor(rise[i] * scale));

    bool changed = false;
    for (std::size_t i = 0; i < n; ++i) {
        const auto& c = cfg_.channels[i];
        StatmuxRate r;
        r.bitrate_kbps = next[i];
        r.vbv_maxrate_kbps =
            c.fixed_kbps > 0 ? next[i]
                             : std::max(next[i], std::min(c.max_kbps,
                                                          static_cast<int>(std::lround(next[i] * cfg_.maxrate_headroom))));
        changed = changed || r.bitrate_kbps != rates_[i].bitrate_kbps || r.vbv_maxrate_kbps != rates_[i].vbv_maxrate_kbps;
        rates_[i] = r;
        StatmuxChannelStats& s = stats_[i];
        s.demand = channel_demand(i);
        s.target_kbps = target[i];
        s.useful_kbps = c.fixed_kbps > 0 ? c.fixed_kbps : tracks_[i].any ? useful_kbps(i) : c.max_kbps;
        s.rate_kbps = next[i];
        s.share = pool > 0 ? double(next[i]) / double(pool) : 0;
        if (s.boost_left > 0)
            --s.boost_left;
    }
    return changed;
}

std::string Statmux::describe() const {
    std::string out;
    char line[256];
    std::snprintf(line, sizeof line, "pool %d kb/s (squeeze %.0f %%), in use %d kb/s\n", pool_now_kbps(),
                  (1.0 - squeeze_) * 100.0, total_kbps());
    out += line;
    for (std::size_t i = 0; i < cfg_.channels.size(); ++i) {
        const auto& c = cfg_.channels[i];
        const auto& s = stats_[i];
        const std::string name = c.name.empty() ? "channel " + std::to_string(i + 1) : c.name;
        if (c.fixed_kbps > 0)
            std::snprintf(line, sizeof line, "%s: fixed %d kb/s\n", name.c_str(), c.fixed_kbps);
        else
            std::snprintf(line, sizeof line, "%s: %d kb/s (wants %d, max %d), %llu pictures, %llu scene cuts\n",
                          name.c_str(), s.rate_kbps, s.target_kbps, rates_[i].vbv_maxrate_kbps,
                          static_cast<unsigned long long>(s.pictures), static_cast<unsigned long long>(s.scene_cuts));
        out += line;
    }
    return out;
}

} // namespace playplay::atsc
