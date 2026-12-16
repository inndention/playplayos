// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The show's audio engine (docs/nhtv.md): players for each channel, the bus
// matrix, and the ISO stem recorder.
//
// Two clocks. In a batch render the engine moves only when step() is called,
// by whole samples worked out from the frame number (frame * 48000 / fps),
// so a render never looks at the wall clock and comes out the same every
// time. Live, a thread steps it in 10 ms blocks against the system's steady
// clock and counts an xrun whenever it falls more than a block behind.
//
// The recorder writes one 24-bit Broadcast WAV per channel (the channel's
// own sound before its fader: <name>_iso.wav) and, if asked, one per bus,
// into <archive>/<date>/stems/. Every stem of a take starts on the same
// sample and carries the same time reference, so they line up in an editor.
#pragma once

#include "playplay/show/buses.hpp"
#include "playplay/show/wav.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace playplay::show {

struct StemFile {
    std::string name; ///< the channel or bus it records
    std::string path;
    std::uint64_t frames = 0;
};

struct PlayerState {
    std::string file;       ///< what it was given, for the status
    bool playing = false;
    bool loop = false;
    std::uint64_t at = 0;   ///< frames into the clip
    std::uint64_t length = 0;
};

class ShowAudio {
  public:
    /// The show's channels: gary and vixen (hosts, program), caller (program,
    /// left out of the mix-minus), talkback (crew intercom) and radio (the
    /// radio show's bus).
    ShowAudio();
    ~ShowAudio();
    ShowAudio(const ShowAudio&) = delete;
    ShowAudio& operator=(const ShowAudio&) = delete;

    /// Everything below takes this lock itself; hold it to read several
    /// things that have to agree (as the status does).
    std::mutex& lock() const noexcept { return m_; }

    std::vector<std::string> channel_names() const;
    /// Starts a clip on a channel from its first sample at the next step.
    /// Clips must be 48 kHz; mono plays on both sides, more than two
    /// channels plays the first two.
    bool play(const std::string& channel, std::shared_ptr<const WavClip> clip, const std::string& label, bool loop,
              std::string* error = nullptr);
    bool play_file(const std::string& channel, const std::string& path, bool loop, std::string* error = nullptr);
    bool stop(const std::string& channel, std::string* error = nullptr);
    /// Stops a channel's clip with a fade over `fade_samples` (0 = at once)
    /// and drops whatever live sound is waiting on it: what a barge-in does
    /// to a host's speech. Returns false if nothing was playing.
    bool flush(const std::string& channel, std::uint32_t fade_samples, std::string* error = nullptr);
    /// Live sound for a channel (mono, 48 kHz), played from the next step on
    /// top of any clip: a caller's voice. At most two seconds wait; older
    /// samples are dropped and counted.
    bool feed(const std::string& channel, const float* mono, std::size_t frames, std::string* error = nullptr);
    std::uint64_t feed_dropped() const;
    bool set_gain_db(const std::string& channel, double db, std::uint32_t ramp_ms, std::string* error = nullptr);
    void set_bleed_db(double db, std::uint32_t ramp_ms);
    double bleed_db() const;
    double gain_db(const std::string& channel) const;
    PlayerState player(const std::string& channel) const;

    /// Starts a take. `date` is the folder (YYYY-MM-DD); `time_ref` is the
    /// first sample's count since midnight. A later take the same day gets
    /// _take2, _take3 and so on, never over an earlier one.
    bool start_recording(const std::string& archive, const std::string& date, std::uint64_t time_ref, bool buses,
                         std::string* error = nullptr);
    bool stop_recording(std::string* error = nullptr);
    bool recording() const;
    std::vector<StemFile> stems() const;
    /// Set when a write failed and the take stopped.
    std::string record_error() const;

    /// Moves the show on by `frames` samples (batch, or the live thread).
    void step(std::size_t frames);
    /// Samples played since the engine started.
    std::uint64_t position() const;
    /// The sample where video frame `frame_index` starts: frame * 48000 * den / num.
    static std::uint64_t samples_at_frame(std::uint64_t frame_index, int fps_num, int fps_den) noexcept;
    /// Steps to the sample where `frame_index` starts (batch renders).
    void step_to_frame(std::uint64_t frame_index, int fps_num, int fps_den);

    /// Called after each block with the buses' samples, under the lock: where
    /// live output (PipeWire) gets its audio.
    using Tap = std::function<void(const BusMatrix&)>;
    void set_tap(Tap t);
    /// More taps beside the main one (the call-in bridge's mix-minus).
    int add_tap(Tap t);
    void remove_tap(int id);

    bool start_live(std::string* error = nullptr);
    void stop_live();
    bool live() const noexcept { return live_.load(); }
    std::uint64_t xruns() const noexcept { return xruns_.load(); }

    /// Bus meters since the last call (peak, overs).
    std::vector<BusMeter> take_meters();

    static constexpr std::size_t kLiveBlock = kRate / 100; ///< 10 ms

  private:
    struct Player {
        std::shared_ptr<const WavClip> clip;
        std::string label;
        bool playing = false, loop = false;
        std::uint64_t at = 0;
        std::uint32_t fade_left = 0, fade_len = 0; ///< a fade out, then it stops
    };
    int find(const std::string& channel, std::string* error) const;
    void step_locked(std::size_t frames);
    void close_stems_locked();
    void live_loop();

    mutable std::mutex m_;
    BusMatrix mx_;
    std::vector<Player> players_;
    std::vector<std::vector<float>> in_;
    std::vector<std::unique_ptr<WavWriter>> iso_, bus_rec_;
    std::vector<StemFile> stems_;
    std::string record_error_;
    std::uint64_t pos_ = 0;
    Tap tap_;
    std::vector<std::pair<int, Tap>> taps_;
    int next_tap_ = 1;
    std::vector<std::vector<float>> live_in_; ///< per channel, mono, waiting to play
    std::vector<std::size_t> live_head_;
    std::uint64_t live_dropped_ = 0;
    std::atomic<bool> live_{false}, quit_{false};
    std::atomic<std::uint64_t> xruns_{0};
    std::thread thread_;
};

} // namespace playplay::show
