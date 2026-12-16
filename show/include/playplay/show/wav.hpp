// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// WAV files for the show's audio: reading clips (PCM 16, 24 or 32-bit, or
// 32-bit float) and writing 24-bit stems as Broadcast WAV, with the bext
// chunk's time reference (samples since midnight) so every stem of a show
// lines up on the same sample in an editor.
#pragma once

#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

namespace playplay::show {

/// A clip in memory: interleaved float samples, -1 to 1.
struct WavClip {
    int rate = 0;
    int channels = 0;
    std::vector<float> samples; ///< frames * channels
    std::size_t frames() const noexcept { return channels ? samples.size() / std::size_t(channels) : 0; }
};

/// Reads a whole WAV file; nullopt with `error` set when it can't.
std::optional<WavClip> read_wav(const std::string& path, std::string* error = nullptr);

/// Writes a 24-bit PCM Broadcast WAV. The header is brought up to date
/// every `flush_frames` frames and on close, so a file cut off by a crash
/// still opens with all but its last moments.
class WavWriter {
  public:
    WavWriter() = default;
    ~WavWriter();
    WavWriter(const WavWriter&) = delete;
    WavWriter& operator=(const WavWriter&) = delete;

    /// `time_ref` is the first sample's count since midnight; `origin` and
    /// `description` go in the bext chunk (cut to its fields' sizes).
    bool open(const std::string& path, int rate, int channels, std::uint64_t time_ref, const std::string& description,
              std::string* error = nullptr);
    /// Interleaved float frames, clipped to -1..1 and rounded to 24 bits.
    bool write(const float* frames, std::size_t n);
    bool close();
    bool is_open() const noexcept { return f_ != nullptr; }
    std::uint64_t frames() const noexcept { return frames_; }
    const std::string& path() const noexcept { return path_; }

    static constexpr std::size_t flush_frames = 48000 * 5;

  private:
    bool patch_header();
    std::FILE* f_ = nullptr;
    std::string path_;
    int channels_ = 0;
    std::uint64_t frames_ = 0, since_flush_ = 0;
    long data_size_at_ = 0, riff_size_at_ = 0;
    std::vector<unsigned char> buf_;
};

} // namespace playplay::show
