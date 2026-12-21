// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The call-in bridge (docs/nhtv.md, phase 4). A phone system hands a call to
// the show over Asterisk's AudioSocket protocol: a TCP stream of small
// frames, each a type byte, a 16-bit big-endian length and the payload
// (signed 16-bit little-endian 8 kHz mono sound for 0x10, 20 ms a frame).
// FreeSWITCH and others can do the same through an AudioSocket module, and a
// test client is a dozen lines.
//
// The caller's voice goes onto the show's caller channel (in the program,
// left out of BUS_CALLER_MIXMINUS); BUS_CALLER_MIXMINUS goes back down the
// line, so the caller hears the show but not themself. A voice detector
// reads the caller's sound in 20 ms chunks; when the caller starts talking
// over a host's speech, the bridge cuts the host off (a 5 ms fade, and
// whatever was queued is dropped) and says so at once, so the console can
// hold the host's mouth at rest and switch their rig to listening. That is
// the barge-in, and the whole of it happens inside the chunk that confirmed
// the caller's voice.
//
// Each thing the caller says (from the detector's start to its end) can go
// to a transcriber on a thread of its own, so the sound never waits for it.
#pragma once

#include "playplay/edit/json.hpp"
#include "playplay/show/show_audio.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace playplay::show {

// ---- the voice detector ----

struct VadOptions {
    int rate = 8000;              ///< the sound it is given
    double min_db = -45;          ///< quieter than this is never a voice
    double above_floor_db = 12;   ///< and it has to be this far over the line's noise
    int onset_chunks = 2;         ///< voiced 20 ms chunks in a row to start (40 ms)
    int hangover_chunks = 15;     ///< quiet chunks in a row to end (300 ms)
};

enum class VadEvent : std::uint8_t { None, Start, End };

/// Reads sound 20 ms at a time and says when a voice starts and ends.
class Vad {
  public:
    virtual ~Vad() = default;
    /// One chunk (rate / 50 samples, mono, -1..1).
    virtual VadEvent push(const float* mono, std::size_t n) = 0;
    virtual bool speaking() const noexcept = 0;
    virtual double level_db() const noexcept = 0; ///< the last chunk's loudness
    virtual void reset() = 0;
};

/// The built-in detector: the chunk's loudness against a noise floor it
/// learns from the line, and how often the wave crosses zero (a voice
/// crosses far less often than hiss). The same sound always gives the same
/// answer. A neural detector (Silero through sherpa-onnx) can take its place
/// behind the same interface.
class EnergyVad : public Vad {
  public:
    explicit EnergyVad(VadOptions o = {}) : o_(o) {}
    VadEvent push(const float* mono, std::size_t n) override;
    bool speaking() const noexcept override { return speaking_; }
    double level_db() const noexcept override { return level_; }
    double floor_db() const noexcept { return floor_; }
    /// Whether the last chunk counted as voiced.
    bool voiced() const noexcept { return voiced_; }
    void reset() override;

  private:
    VadOptions o_;
    double level_ = -96, floor_ = -60;
    bool speaking_ = false, voiced_ = false;
    int run_ = 0, quiet_ = 0;
};

// ---- whole-ratio resampling (8 and 16 kHz <-> 48 kHz) ----

/// Changes the sample rate by a whole factor, up or down, through a
/// windowed-sinc low-pass. Keeps its history between calls, so a stream can
/// be fed in any sizes.
class Resampler {
  public:
    /// One rate must divide the other (8000 -> 48000, 48000 -> 16000, ...).
    Resampler(int in_rate, int out_rate);
    bool ok() const noexcept { return factor_ > 0; }
    void process(const float* in, std::size_t n, std::vector<float>& out);
    void reset();

  private:
    bool up_ = true;
    int factor_ = 0;
    std::vector<float> taps_;   ///< up: taps_[phase + k * factor]
    std::vector<float> hist_;   ///< the last inputs, newest last
    std::size_t width_ = 0;     ///< inputs each output looks at
    int phase_ = 0;             ///< down: inputs since the last output
};

// ---- the AudioSocket protocol ----

namespace audiosocket {

enum Kind : std::uint8_t { Hangup = 0x00, Uuid = 0x01, Dtmf = 0x03, Slin = 0x10, Error = 0xff };

struct Frame {
    std::uint8_t kind = 0;
    std::vector<std::uint8_t> payload;
};

std::vector<std::uint8_t> encode(std::uint8_t kind, const void* data, std::size_t n);
/// 8 kHz mono floats to one 0x10 frame (clipped to 16 bits).
std::vector<std::uint8_t> encode_slin(const float* mono, std::size_t n);
/// The 16-byte call id as 8-4-4-4-12 hex.
std::string uuid_text(const std::vector<std::uint8_t>& b);

/// Reads frames out of a byte stream that can arrive in any pieces.
class Decoder {
  public:
    void push(const std::uint8_t* data, std::size_t n);
    std::optional<Frame> next();
    /// A frame was longer than any AudioSocket frame should be; the stream
    /// can't be trusted after that.
    bool bad() const noexcept { return bad_; }

  private:
    std::vector<std::uint8_t> buf_;
    std::size_t head_ = 0;
    bool bad_ = false;
};

constexpr std::size_t kMaxPayload = 8192;

} // namespace audiosocket

// ---- the bridge ----

struct CallBridgeOptions {
    /// host:port to listen on. Port 0 picks a free one (port() says which).
    std::string listen = "127.0.0.1:0";
    /// Addresses besides the box itself that may hand over calls. Nobody
    /// else can put a voice on the air.
    std::vector<std::string> allow;
    std::string caller_channel = "caller";
    /// The channels a caller can cut off, in the order they are checked.
    std::vector<std::string> host_channels = {"gary", "vixen"};
    bool barge_in = true;
    std::uint32_t fade_ms = 5;
    /// A caller at or above this loudness surprises the host; quieter, the
    /// host is annoyed at being cut off.
    double surprised_db = -12;
    VadOptions vad;
    double max_utterance_seconds = 30;
};

struct BargeIn {
    std::string line;       ///< the call's id
    std::string host;       ///< the channel that was cut off
    std::string state;      ///< the host rig's new state: listening_annoyed or listening_surprised
    double latency_ms = 0;  ///< from the first voiced chunk's arrival to the cut
    std::uint64_t clip_at = 0, clip_length = 0; ///< where the host's clip was cut
    double caller_db = 0;
};

struct CallBridgeHooks {
    /// For the station ledger: CALLER_CONNECTED, CALLER_BUSY, CALLER_REFUSED,
    /// CALLER_DTMF, BARGE_IN, CALLER_UTTERANCE, CALLER_HANGUP (the caller hung up) or
    /// CALL_ENDED (the operator or the bridge ended it).
    std::function<void(const std::string& type, const json::Value& data)> event;
    /// Called on the line's thread the moment a barge-in happens.
    std::function<void(const BargeIn&)> barge_in;
    /// 16 kHz mono speech to text. Runs on the bridge's own worker thread.
    std::function<std::string(const std::vector<float>& pcm16k)> transcribe;
};

class CallBridge {
  public:
    CallBridge(ShowAudio& audio, CallBridgeOptions o, CallBridgeHooks h = {});
    ~CallBridge();
    CallBridge(const CallBridge&) = delete;
    CallBridge& operator=(const CallBridge&) = delete;

    bool start(std::string* error = nullptr);
    void stop();
    bool running() const noexcept { return running_.load(); }
    int port() const noexcept { return port_; }

    /// Hangs up the call on the air.
    bool hangup(std::string* error = nullptr);
    void set_barge_in(bool on) noexcept { barge_in_.store(on); }
    bool barge_in() const noexcept { return barge_in_.load(); }

    /// The line, the detector, the counts and the last barge-in.
    json::Value status() const;
    /// Things the callers said since the last call (line, seconds, text),
    /// oldest first: what the director reads.
    std::vector<json::Value> take_utterances();

  private:
    struct Line;
    void accept_loop();
    void line_loop(std::shared_ptr<Line> l);
    void on_audio(Line& l, const std::int16_t* pcm, std::size_t n, std::chrono::steady_clock::time_point at);
    void worker_loop();
    void emit(const std::string& type, const json::Value& data);

    ShowAudio& audio_;
    CallBridgeOptions o_;
    CallBridgeHooks h_;
    int listen_fd_ = -1;
    int port_ = 0;
    int tap_id_ = 0;
    std::atomic<bool> running_{false}, quit_{false}, barge_in_{true};
    std::thread accept_thread_, worker_;

    mutable std::mutex m_;
    std::shared_ptr<Line> line_;          ///< the call on the air
    std::vector<std::shared_ptr<Line>> lines_; ///< calls whose threads haven't been joined
    std::deque<float> out_8k_;           ///< the mix-minus waiting to go down the line
    std::unique_ptr<Resampler> down_;    ///< 48 kHz mix-minus to 8 kHz
    std::uint64_t calls_ = 0, busy_ = 0, refused_ = 0, barge_ins_ = 0, frames_in_ = 0, frames_out_ = 0;
    std::optional<BargeIn> last_barge_;

    std::condition_variable work_cv_;
    std::deque<std::pair<std::string, std::vector<float>>> work_; // line, 16 kHz speech
    std::deque<json::Value> said_;
};

} // namespace playplay::show
