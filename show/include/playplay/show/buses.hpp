// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The show's audio buses (docs/nhtv.md). Four stereo buses at 48 kHz:
//
//   BUS_TX_MAIN            the program mix that goes out
//   BUS_CALLER_MIXMINUS    the program minus the callers' own voices, sent
//                          back down the phone so a caller doesn't hear an
//                          echo of themself
//   BUS_TALKBACK_IFB       the closed crew intercom; never in the program
//   BUS_RADIO_DOWNTHEDIAL  the radio show's own bus, with a cross-bleed
//                          into BUS_TX_MAIN that can be faded up and down
//
// Every channel feeds one bus. Gains move in straight lines over a set
// number of samples, worked out from sample counts alone, so the same
// commands on the same input give the same output to the last bit.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace playplay::show {

constexpr int kRate = 48000;
constexpr int kBusChannels = 2; ///< every bus and channel is stereo

enum class Bus : std::uint8_t { TxMain, CallerMixMinus, TalkbackIfb, RadioDownTheDial };
constexpr int kBusCount = 4;

const char* bus_name(Bus b) noexcept;
/// "BUS_TX_MAIN", "tx_main" or a short name ("tx", "mixminus", "ifb",
/// "talkback", "radio"), any case.
std::optional<Bus> bus_from_name(std::string_view s);

/// dB to a linear gain; at or below -96 dB is silence.
float db_to_gain(double db) noexcept;
double gain_to_db(float g) noexcept;

/// A gain that moves in a straight line to a target over a number of
/// samples. Each value is worked out from the step count, not added up, so
/// it never drifts.
class Ramp {
  public:
    explicit Ramp(float v = 0.0f) noexcept : from_(v), to_(v) {}
    void set(float target, std::uint32_t samples) noexcept;
    /// The gain for the next sample, then moves one sample on.
    float next() noexcept;
    float value() const noexcept;
    float target() const noexcept { return to_; }
    bool moving() const noexcept { return at_ < len_; }

  private:
    float from_, to_;
    std::uint32_t at_ = 0, len_ = 0;
};

struct BusChannel {
    std::string name;
    Bus bus = Bus::TxMain;
    bool caller = false; ///< left out of BUS_CALLER_MIXMINUS
    Ramp gain{1.0f};
    float peak = 0.0f; ///< since the last read, after its gain
};

struct BusMeter {
    float peak = 0.0f;       ///< largest sample since the last read
    std::uint64_t overs = 0; ///< samples past full scale since the last read
};

/// Mixes the channels into the four buses, a block at a time.
class BusMatrix {
  public:
    /// Returns the channel's number.
    int add_channel(std::string name, Bus bus, bool caller = false);
    int find(std::string_view name) const;
    std::size_t channels() const noexcept { return ch_.size(); }
    const BusChannel& channel(int i) const { return ch_.at(std::size_t(i)); }

    void set_gain(int ch, float gain, std::uint32_t ramp_samples);
    /// How much of BUS_RADIO_DOWNTHEDIAL goes into BUS_TX_MAIN.
    void set_bleed(float gain, std::uint32_t ramp_samples) { bleed_.set(gain, ramp_samples); }
    const Ramp& bleed() const noexcept { return bleed_; }

    /// `in[i]` is channel i's interleaved stereo input for `frames` frames
    /// (null for silence). The buses hold the result until the next mix.
    void mix(const std::vector<const float*>& in, std::size_t frames);
    const float* bus(Bus b) const noexcept { return out_[std::size_t(b)].data(); }
    std::size_t frames() const noexcept { return frames_; }

    /// Reads the meters and starts them again.
    BusMeter take_meter(Bus b) noexcept;
    float take_channel_peak(int ch) noexcept;

  private:
    std::vector<BusChannel> ch_;
    Ramp bleed_{0.0f};
    std::array<std::vector<float>, kBusCount> out_;
    std::array<BusMeter, kBusCount> meter_{};
    std::vector<float> callers_; // the callers' part of the program, taken out of the mix-minus
    std::size_t frames_ = 0;
};

} // namespace playplay::show
