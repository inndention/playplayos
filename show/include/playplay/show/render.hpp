// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Batch renders of a show (docs/nhtv.md): frame-locked, never the wall
// clock. Frames go to FFmpeg as raw pictures (with a WAV under them) or to a
// folder of PNGs, and every render gives a hash of all its frames, so two
// renders of the same scene and stems can be checked for a match.
#pragma once

#include "playplay/show/scene.hpp"
#include "playplay/show/wav.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace playplay::show {

using Stems = std::map<std::string, std::shared_ptr<const WavClip>>;

/// Reads the stems a scene's rigs and monitor name from `dir`: "<stem>_iso.wav"
/// (the recorder's names) or "<stem>.wav". Names it can't find go in `missing`.
Stems load_stems(const Scene& scene, const std::string& dir, std::vector<std::string>* missing = nullptr);

struct RenderOptions {
    std::uint64_t start = 0; ///< the first frame
    std::uint64_t count = 0; ///< 0 = to the scene's end
    /// A video file FFmpeg writes (it must not exist yet), a folder ending in
    /// "/" for numbered PNGs, or empty for no output (a hash only).
    std::string out;
    std::string audio;  ///< a WAV to put under the picture (from the start frame)
    std::string ffmpeg; ///< empty: ffmpeg on PATH
    /// Called after each frame; return false to stop.
    std::function<bool(std::uint64_t done, std::uint64_t total)> progress;
};

struct RenderResult {
    bool ok = false;
    std::uint64_t frames = 0;
    std::uint64_t hash = 0; ///< every frame's pixels, in order
    double seconds = 0;     ///< how long it took
    std::string error;
};

RenderResult render(const Scene& scene, const Stems& stems, const RenderOptions& opts);

/// Writes made-up voices to try a scene with: gary_iso.wav and vixen_iso.wav
/// taking turns, radio_iso.wav under them, and bus_tx_main.wav with all three
/// mixed. The same every time. Files that exist already are left alone.
bool write_demo_stems(const std::string& dir, double seconds, std::string* error = nullptr);

} // namespace playplay::show
