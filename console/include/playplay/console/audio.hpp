// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Sound inputs and outputs: which sound card carries program sound (and a
// second one for a monitor), and microphones or line inputs that follow the
// picture: an input set to follow a switcher input is heard while that input
// is on program, or always, or not at all. Sound runs at 48 kHz, 16-bit
// stereo; ffmpeg reads and writes the cards (ALSA), so nothing here needs
// the ALSA headers, and tests stand commands in for the cards.
#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace playplay::console {

/// An input's sound is heard always, never, or while a switcher input
/// (0 for input:1) is on program.
inline constexpr int kFollowAlways = -1;
inline constexpr int kFollowOff = -2;
inline constexpr int kFollowNone = -3; ///< not a follow name

/// The loopback sound card (snd-aloop, id PlayPlay). Sound played into its
/// first device comes out of its second, so other programs on the box hear
/// program sound as a microphone, and what they play into the other side
/// can be a PlayPlay input.
inline constexpr const char* kVirtualMicOut = "hw:PlayPlay,0,0"; ///< programs record it as hw:PlayPlay,1,0
inline constexpr const char* kAppSoundIn = "hw:PlayPlay,1,1";    ///< programs play into hw:PlayPlay,0,1
/// The loopback card is there (in /proc/asound by its id).
bool virtual_sound_ready(const std::string& asound_root = "/proc/asound");
int audio_follow_code(std::string_view s) noexcept;

/// An ALSA device name a person could type: default, hw:1,0,
/// plughw:CARD=USB,DEV=0, dmix:1 ... (letters, digits and : , = _ - .).
bool audio_device_ok(std::string_view s) noexcept;

/// The name to open a playback card by when two programs share it (the
/// mixer and the playout): hw:1,0 and plughw:1,0 become dmix:1,0; anything
/// else is left as it is (default already mixes on most boxes).
std::string audio_shared_pcm(const std::string& dev);
/// The loudest sample of interleaved 16-bit sound, 0 to 1.
float peak_s16(const std::int16_t* s, std::size_t n) noexcept;
/// acc += in * gain (gain in 1/65536ths: 65536 = as it is).
void mix_s16(std::int32_t* acc, const std::int16_t* in, std::size_t n, std::int32_t gain_q16) noexcept;
/// acc clipped into 16 bits.
void clip_s16(const std::int32_t* acc, std::int16_t* out, std::size_t n) noexcept;
/// Decibels to the 1/65536ths mix_s16 takes.
std::int32_t gain_q16(int db) noexcept;

/// A sound device the box has, from /proc/asound.
struct SoundDevice {
    std::string device; ///< hw:CARD,DEV
    std::string label;  ///< what the card and device call themselves
    bool playback = false, capture = false;
};
/// The box's sound devices (`root` is /proc/asound, or a test folder).
std::vector<SoundDevice> sound_devices(const std::string& root = "/proc/asound");

struct AudioInConfig {
    std::string device;              ///< a capture device: hw:1,0
    std::string follow = "always";   ///< always, off, or input:N
    int gain_db = 0;                 ///< -60 to +20
};

struct AudioInInfo {
    AudioInConfig cfg;
    std::string state; ///< "off", "listening", "failed: why"
    float peak = 0;    ///< the last tenth of a second, 0 to 1
    bool heard = false; ///< in program sound now
};

struct AudioStatus {
    std::string program_out, monitor_out;
    std::string virtual_out; ///< the virtual microphone other programs record from, or "off"
    std::string state; ///< "idle" (no inputs), "playing", "failed: why"
    float peak = 0;    ///< program sound, the last tenth of a second
    std::vector<AudioInInfo> inputs;
};

class AudioHub {
  public:
    struct Options {
        std::string conf;            ///< audio.conf; empty = nothing is saved
        std::string ffmpeg = "ffmpeg";
        /// Stand-ins for the cards (tests). "{dev}" becomes the device;
        /// empty = ffmpeg with ALSA.
        std::vector<std::string> capture_cmd, play_cmd;
        int block_ms = 10;
    };
    explicit AudioHub(Options o);
    ~AudioHub();
    AudioHub(const AudioHub&) = delete;
    AudioHub& operator=(const AudioHub&) = delete;

    void start();
    void stop();

    AudioStatus status() const;
    /// Where program sound goes ("program"), the monitor ("monitor") or the
    /// virtual microphone ("virtual", normally kVirtualMicOut): a playback
    /// device, or "off".
    bool set_out(const std::string& role, const std::string& device, std::string* error = nullptr);
    bool add_input(AudioInConfig c, std::string* error = nullptr);
    bool remove_input(const std::string& device);
    bool set_follow(const std::string& device, const std::string& follow, std::string* error = nullptr);
    bool set_gain(const std::string& device, int db, std::string* error = nullptr);
    /// The console thread: the switcher input now on program.
    void on_air(int program_index) noexcept { program_.store(program_index); }
    /// Where the playout's own sound goes: "alsa:DEVICE" or "off".
    std::string playout_target() const;

    struct Impl;

  private:
    std::unique_ptr<Impl> impl_;
    std::atomic<int> program_{0};
};

} // namespace playplay::console
