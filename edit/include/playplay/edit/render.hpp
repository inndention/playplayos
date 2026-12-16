// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Rendering: a Star Edit timeline, or a single file, to a finished file.
// The work is done by ffmpeg (and, when asked, a VapourSynth script through
// vspipe); this part only plans it: which programs to run with which
// arguments, how long the result is, and how to read ffmpeg's progress.
// Planning runs nothing, so it is quick and the tests can check it.
#pragma once

#include "playplay/edit/project.hpp"

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace playplay::edit::render {

/// What a render makes: the codecs, the container and any size change.
struct Preset {
    std::string name;  ///< "h264", "mpeg2-air", ...
    std::string label; ///< what the window shows
    std::string ext;   ///< ".mp4"
    std::vector<std::string> video; ///< ffmpeg output options for the picture (empty: no picture)
    std::vector<std::string> audio; ///< and for the sound (empty: no sound)
    std::vector<std::string> mux;   ///< container options
    int height = 0;                 ///< scale to this height (0: the project's)
};

const std::vector<Preset>& presets();
const Preset* find_preset(const std::string& name);

/// One program to run, and (for a VapourSynth script) the one feeding it.
struct Plan {
    std::vector<std::string> feed; ///< runs first; its output is ffmpeg's input "-" (empty: none)
    std::vector<std::string> argv; ///< ffmpeg
    Us duration = 0;               ///< how long the result runs, for progress
    std::vector<std::string> warnings; ///< what the render can't do exactly as the timeline says
    std::string error;                 ///< set when there is nothing to run
    bool ok() const noexcept { return error.empty() && !argv.empty(); }
};

/// What the planner needs from outside.
struct Tools {
    std::string ffmpeg = "ffmpeg";
    std::string vspipe = "vspipe";
    /// Whether a file has sound (an ffprobe in the console; tests fake it).
    std::function<bool(const std::string& path)> has_audio;
    /// A title card drawn to a picture the size of the frame, with its
    /// background (PNG with alpha); "" when it can't be.
    std::function<std::string(const Card& card, const Format& f)> card_picture;
};

/// The timeline (or its marked in-to-out part) to `out`.
Plan plan_timeline(const Project& p, const Preset& preset, const std::string& out, const Tools& tools);

/// One file to `out` with a preset; with `vpy`, through that VapourSynth
/// script first (it gets the file as the variable `src`; the sound comes
/// from the file as it is). `length` is the file's length, for progress.
Plan plan_file(const std::string& in, Us length, const Preset& preset, const std::string& out, const Tools& tools,
               const std::string& vpy = {});

/// A line of ffmpeg's -progress output: the time reached, or nullopt.
/// `ended` is set on "progress=end".
std::optional<Us> progress_line(const std::string& line, bool& ended);

/// Seconds as ffmpeg likes them: "12.345".
std::string seconds(Us t);

/// A volume (or any value) curve as an ffmpeg expression in t, seconds from
/// the clip's start: the same straight lines between keys as value_at().
std::string curve_expr(const std::vector<Key>& keys, double scale = 1);

} // namespace playplay::edit::render
