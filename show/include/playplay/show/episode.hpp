// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Episodes of No Humans TV (docs/nhtv.md): a script of beats (lines, pauses,
// camera shots, graphics) turned into the ISO stems, the program mix and a
// scene the compositor renders. Frame-locked like every batch render: the
// timeline comes from the lines' lengths, never the wall clock.
#pragma once
#include "playplay/edit/json.hpp"
#include "playplay/show/scene.hpp"
#include "playplay/show/wav.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace playplay::show {

/// One voice in the cast.
struct CastMember {
    std::string id;           ///< "gary"; also the stem's name (gary_iso.wav)
    std::string name;         ///< "Gary", for lower thirds and the transcript
    std::string rig;          ///< the scene's rig this voice drives; empty = heard, not seen
    std::string camera;       ///< the shot that goes with them (auto cuts)
    int kokoro = 0;           ///< the Kokoro speaker number
    std::string espeak = "en-us";
    double speed = 1.0;
    double pan = 0;           ///< -1 left to 1 right in the program mix
    double gain_db = 0;
    bool phone = false;       ///< sounds like a phone line (8 kHz)
    std::string bus = "program"; ///< program, or talkback (kept off the program mix)
};

struct Episode {
    std::string id;           ///< "2026-12-16_42c_ep01"
    std::string title;
    std::string base_scene;   ///< the set, rigs and look (a path, relative to the episode)
    std::string monitor_stem; ///< the stem the set's monitor shows, if it shows a meter
    double head = 1.0, tail = 2.0, gap = 0.35; ///< seconds: before the first line, after the last, between lines
    bool auto_cut = true;     ///< cut to each speaker's camera as they start
    std::string monitor_camera; ///< the shot for whoever is on the set's monitor (auto cuts)
    std::map<std::string, CastMember> cast;
    std::map<std::string, CameraCue> cameras; ///< shots by name (their frames don't matter)
    json::Value beats = json::Value::array();
};

std::optional<Episode> episode_from_json(const json::Value& v, std::string* error = nullptr);
std::optional<Episode> load_episode(const std::string& path, std::string* error = nullptr);

/// Speaks one line: any rate that divides into or out of 48 kHz, any number
/// of channels. Null (with `error`) when it can't.
using SpeakFn = std::function<std::optional<WavClip>(const CastMember& who, const std::string& text, std::string* error)>;

struct ProducedLine {
    std::string who, text;
    double start = 0, end = 0; ///< seconds on the timeline
    bool cut_off = false;      ///< someone talked over the end of it
};

struct ProducedEvent {
    std::uint64_t frame = 0;
    std::string type, who;
    json::Value data = json::Value::object();
};

struct Production {
    Scene scene;
    std::map<std::string, std::vector<float>> stems; ///< 48 kHz mono, by cast id, all as long as the show
    std::vector<float> program;                      ///< 48 kHz stereo, interleaved (BUS_TX_MAIN)
    std::vector<ProducedLine> lines;
    std::vector<ProducedEvent> events;
    double seconds = 0;
};

/// Speaks every line and lays the episode out on `base`.
std::optional<Production> produce(const Episode& ep, const Scene& base, const SpeakFn& speak,
                                  std::string* error = nullptr);

/// Writes stems/<id>_iso.wav, bus_tx_main.wav, scene.json, lines.json and
/// events.jsonl into `dir` (made if needed; files there already are an error).
bool write_production(const Production& p, const std::string& dir, std::string* error = nullptr);

} // namespace playplay::show
