// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/show/buses.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>

namespace playplay::show {

namespace {

constexpr std::array<const char*, kBusCount> kNames{"BUS_TX_MAIN", "BUS_CALLER_MIXMINUS", "BUS_TALKBACK_IFB",
                                                    "BUS_RADIO_DOWNTHEDIAL"};

std::string lower(std::string_view s) {
    std::string o(s);
    for (char& c : o)
        c = char(std::tolower(static_cast<unsigned char>(c)));
    return o;
}

} // namespace

const char* bus_name(Bus b) noexcept { return kNames[std::size_t(b)]; }

std::optional<Bus> bus_from_name(std::string_view s) {
    std::string n = lower(s);
    if (n.rfind("bus_", 0) == 0)
        n = n.substr(4);
    for (int i = 0; i < kBusCount; ++i)
        if (n == lower(kNames[std::size_t(i)]).substr(4))
            return Bus(i);
    if (n == "tx" || n == "main" || n == "program")
        return Bus::TxMain;
    if (n == "mixminus" || n == "mix_minus" || n == "caller_mixminus")
        return Bus::CallerMixMinus;
    if (n == "ifb" || n == "talkback")
        return Bus::TalkbackIfb;
    if (n == "radio" || n == "downthedial")
        return Bus::RadioDownTheDial;
    return std::nullopt;
}

float db_to_gain(double db) noexcept { return db <= -96.0 ? 0.0f : float(std::pow(10.0, db / 20.0)); }
double gain_to_db(float g) noexcept { return g <= 0.0f ? -96.0 : std::max(-96.0, 20.0 * std::log10(double(g))); }

void Ramp::set(float target, std::uint32_t samples) noexcept {
    from_ = value();
    to_ = target;
    at_ = 0;
    len_ = samples;
}

float Ramp::value() const noexcept {
    if (at_ >= len_)
        return to_;
    return from_ + (to_ - from_) * float(double(at_) / double(len_));
}

float Ramp::next() noexcept {
    const float v = value();
    if (at_ < len_)
        ++at_;
    return v;
}

int BusMatrix::add_channel(std::string name, Bus bus, bool caller) {
    BusChannel c;
    c.name = std::move(name);
    c.bus = bus;
    c.caller = caller;
    ch_.push_back(std::move(c));
    return int(ch_.size()) - 1;
}

int BusMatrix::find(std::string_view name) const {
    const std::string n = lower(name);
    for (std::size_t i = 0; i < ch_.size(); ++i)
        if (lower(ch_[i].name) == n)
            return int(i);
    return -1;
}

void BusMatrix::set_gain(int ch, float gain, std::uint32_t ramp_samples) {
    ch_.at(std::size_t(ch)).gain.set(gain, ramp_samples);
}

void BusMatrix::mix(const std::vector<const float*>& in, std::size_t frames) {
    const std::size_t n = frames * kBusChannels;
    frames_ = frames;
    for (auto& b : out_)
        b.assign(n, 0.0f);
    callers_.assign(n, 0.0f);
    for (std::size_t c = 0; c < ch_.size(); ++c) {
        BusChannel& ch = ch_[c];
        const float* src = c < in.size() ? in[c] : nullptr;
        // A caller on the program bus is added in last, so the mix-minus is
        // exactly the program without them, to the bit.
        float* dst = ch.caller && ch.bus == Bus::TxMain ? callers_.data() : out_[std::size_t(ch.bus)].data();
        for (std::size_t f = 0; f < frames; ++f) {
            const float g = ch.gain.next();
            if (!src)
                continue;
            for (int k = 0; k < kBusChannels; ++k) {
                const float v = src[f * kBusChannels + std::size_t(k)] * g;
                dst[f * kBusChannels + std::size_t(k)] += v;
                ch.peak = std::max(ch.peak, std::fabs(v));
            }
        }
    }
    // The radio bleed, then the mix-minus: the program without the callers.
    float* tx = out_[std::size_t(Bus::TxMain)].data();
    const float* radio = out_[std::size_t(Bus::RadioDownTheDial)].data();
    float* mm = out_[std::size_t(Bus::CallerMixMinus)].data();
    for (std::size_t f = 0; f < frames; ++f) {
        const float g = bleed_.next();
        for (int k = 0; k < kBusChannels; ++k) {
            const std::size_t i = f * kBusChannels + std::size_t(k);
            const float base = tx[i] + radio[i] * g;
            mm[i] = base;
            tx[i] = base + callers_[i];
        }
    }
    for (int b = 0; b < kBusCount; ++b) {
        BusMeter& m = meter_[std::size_t(b)];
        for (float v : out_[std::size_t(b)]) {
            const float a = std::fabs(v);
            m.peak = std::max(m.peak, a);
            if (a > 1.0f)
                ++m.overs;
        }
    }
}

BusMeter BusMatrix::take_meter(Bus b) noexcept {
    BusMeter m = meter_[std::size_t(b)];
    meter_[std::size_t(b)] = {};
    return m;
}

float BusMatrix::take_channel_peak(int ch) noexcept {
    float& p = ch_.at(std::size_t(ch)).peak;
    const float v = p;
    p = 0.0f;
    return v;
}

} // namespace playplay::show
