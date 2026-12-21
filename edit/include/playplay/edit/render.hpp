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
    std::string vfilter;            ///< added to the end of the picture's filters, e.g. setfield=tff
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
    /// How pictures are resized: one of scalers().
    std::string scaler = "bicubic";
    /// The frame rate the result goes out at (one of render_rates(), or n/d);
    /// empty keeps the timeline's or the file's own rate.
    std::string rate;
    /// How the rate changes: one of retimers().
    std::string retime = "motion";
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

/// Speech in `in` written out as SubRip captions (`out`, a .srt) by FFmpeg's
/// whisper filter with the whisper.cpp model file `model`. An English-only
/// model (".en") is told the language; any other works it out.
Plan plan_captions(const std::string& in, Us length, const std::string& model, const std::string& out,
                   const Tools& tools);

/// The ways a picture can be resized: bicubic (the default), bilinear
/// (quickest), lanczos and spline (sharpest), and zscale (zimg's spline36,
/// with careful colour handling).
const std::vector<std::string>& scalers();
bool known_scaler(const std::string& name);

/// The filter that resizes to `w` x `h` (ffmpeg expressions, -2 keeps the
/// shape) with `scaler`. `extra` is more scale options ("force_original_
/// aspect_ratio=decrease"); zscale can't take those, so it falls back to
/// scale's spline there.
std::string scale_filter(const std::string& w, const std::string& h, const std::string& scaler,
                         const std::string& extra = {});

/// The frame rates a render can be changed to, by name: 23.976, 24, 25,
/// 29.97, 30, 50, 59.94, 60, 120. Any n/d from 1 to 240 frames a second also
/// works.
const std::vector<std::string>& render_rates();
/// Whether `rate` is a named rate or an n/d in range.
bool known_render_rate(const std::string& rate);
/// The ways a render's rate changes: motion (new frames drawn from estimated
/// motion: smooth, slow to render), blend (neighbouring frames mixed by
/// time) and repeat (frames dropped or repeated, the quickest).
const std::vector<std::string>& retimers();
bool known_retimer(const std::string& name);
/// The filter that changes the rate to `rate` the `retime` way; empty when
/// `rate` is empty or unknown.
std::string retime_filter(const std::string& rate, const std::string& retime);

/// A value (a path, some words) escaped to sit in a filter's option inside
/// a filtergraph: both of FFmpeg's escaping levels.
std::string filter_value(std::string_view v);

/// A line of ffmpeg's -progress output: the time reached, or nullopt.
/// `ended` is set on "progress=end".
std::optional<Us> progress_line(const std::string& line, bool& ended);

/// Seconds as ffmpeg likes them: "12.345".
std::string seconds(Us t);

/// A volume (or any value) curve as an ffmpeg expression in t, seconds from
/// the clip's start: the same straight lines between keys as value_at().
std::string curve_expr(const std::vector<Key>& keys, double scale = 1);

} // namespace playplay::edit::render
