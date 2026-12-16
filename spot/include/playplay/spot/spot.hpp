// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The spot generator: from a short brief (who, what, the points to make, the
// call to action and a length) to a finished spot. It writes the script
// (by rule, or through Star Edit's model harness), speaks it, composes a
// music bed, draws a picture for each scene, and puts it all together as a
// Star Edit project plus a mixed sound track. An approved spot can then be
// added to the schedule's library so the hour recipes can air it.
//
// The work is split into stages (material, script, voice, music, look,
// finish, review, airing). Each stage remembers what its inputs looked like
// when it ran, so a change to the brief marks only the stages it touches as
// stale. Everything a job makes lives in its own folder.
#pragma once

#include "playplay/edit/ai.hpp"
#include "playplay/edit/json.hpp"
#include "playplay/edit/project.hpp"
#include "playplay/sched/sched.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace playplay::spot {

// --- the brief ---------------------------------------------------------------------

struct Limits {
    static constexpr std::array<int, 4> presets{6, 15, 30, 60};
    static constexpr int min_seconds = 5;
    static constexpr int max_seconds = 120;
    static constexpr int max_scenes = 12;
    static constexpr double min_scene = 0.8;
    static constexpr double speed_min = 0.5;
    static constexpr double speed_max = 1.6;
    static constexpr double level_min_db = -40;
    static constexpr double level_max_db = -6;
    static constexpr std::size_t max_points = 10;
    static constexpr std::size_t max_text = 400; ///< characters in one field
};

/// What kind of spot: an advert, a station promo, a public service
/// announcement or a plain announcement.
inline constexpr std::array<std::string_view, 4> kKinds{"ad", "promo", "psa", "announcement"};
inline constexpr std::array<std::string_view, 12> kMoods{"calm",   "warm",   "bright",    "news",
                                                         "urgent", "sports", "upbeat",    "solemn",
                                                         "cinematic", "steady", "quirky", "night"};
inline constexpr std::array<std::string_view, 4> kAspects{"16:9", "9:16", "1:1", "4:5"};
inline constexpr std::array<std::string_view, 3> kLayouts{"standard", "center", "lower"};
inline constexpr std::array<std::string_view, 4> kDucks{"off", "light", "normal", "strong"};

/// Where Settings puts the Kokoro voice files: model.onnx, voices.bin,
/// tokens.txt, espeak-ng-data/ and, for Kokoro 1.0, lexicon-*.txt.
inline constexpr std::string_view kKokoroDir = "/var/lib/playplay/models/kokoro";

struct Voice {
    std::string engine = "auto"; ///< auto, kokoro, piper, espeak, none
    std::string name;            ///< espeak voice ("en-us"), or the Kokoro speaker number; empty = default
    std::string model;           ///< piper: the .onnx voice; kokoro: its folder (empty = kKokoroDir)
    double speed = 1.0;
};

struct Music {
    std::string source = "composed"; ///< none, composed, file
    std::string file;                ///< a 16-bit PCM WAV, for source = file
    double level_db = -18;           ///< the bed with nobody speaking
    std::string duck = "normal";     ///< how far the bed dips under the voice
};

struct Look {
    std::string layout = "standard";
    std::uint32_t colour_a = 0x0B2545; ///< background, top
    std::uint32_t colour_b = 0x13315C; ///< background, bottom
    std::uint32_t accent = 0xF2A541;
    std::string photo;                 ///< a PNG behind every scene; empty = the gradient
    bool dip = false;                  ///< dip to black between scenes (else cut)
    std::string font;                  ///< empty = the system's default font
};

struct Brief {
    std::string kind = "ad";
    std::string name;      ///< the business, show or cause
    std::string headline;  ///< the one line that sums it up
    std::vector<std::string> points;
    std::string action;    ///< call to action; empty = one that suits the kind
    std::string contact;   ///< a phone number, web address or place, shown and spoken
    int seconds = 30;
    std::string aspect = "16:9";
    std::string mood = "warm";
    std::string writer = "rules"; ///< rules or model
    std::string route = "sonnet"; ///< harness route for the model writer
    std::uint32_t seed = 1;       ///< the music's variation
    Voice voice;
    Music music;
    Look look;
};

json::Value to_json(const Brief& b);
Brief brief_from_json(const json::Value& v);
/// Problems that stop the spot being made, in words; empty when it can be.
std::vector<std::string> validate(const Brief& b);
/// The call to action used when the brief gives none.
std::string default_action(std::string_view kind);

// --- the script --------------------------------------------------------------------

struct Scene {
    std::string headline;  ///< big text on screen
    std::string sub;       ///< small text under it
    std::string narration; ///< what the voice says (as written)
    friend bool operator==(const Scene&, const Scene&) = default;
};

struct Script {
    std::vector<Scene> scenes;
    std::vector<std::string> notes; ///< what the writer left out, or why it fell back
    std::string written_by;         ///< "rules", or the model that answered
};

json::Value to_json(const Script& s);
Script script_from_json(const json::Value& v);

/// About how many words fit in `seconds` at the voice's speed.
int word_budget(double seconds, double speed = 1.0);
int count_words(std::string_view s);

/// Writes the script by rule: an opening, one scene per point that fits, and
/// a close with the call to action and the contact.
Script write_script(const Brief& b);

/// Asks a model through the harness, and falls back to the rules (with a
/// note) when no model answers or the answer isn't a usable script.
Script write_script(const Brief& b, const edit::ai::Harness& h);
/// The request the model writer sends.
edit::ai::Request script_request(const Brief& b);
/// Reads a model's answer: a JSON object {"scenes":[{headline,sub,narration}]},
/// on its own or inside other text. Nothing when it isn't one.
std::optional<Script> script_from_reply(std::string_view reply);

/// Rewrites text the way an announcer reads it: money, times, phone numbers,
/// percentages, ordinals, years, web addresses, street and state
/// abbreviations. Text that is already spoken form passes through unchanged.
std::string speakable(std::string_view text);
std::string number_words(std::int64_t n);

/// How long each scene runs. With `voice` lengths (seconds, one per scene;
/// 0 for a silent scene) every scene is at least as long as its voice plus a
/// breath; the rest of the time goes by word count. The sum is `total`.
std::vector<double> scene_times(const Script& s, double total, const std::vector<double>& voice = {});

// --- sound -------------------------------------------------------------------------

/// 16-bit PCM, interleaved.
struct Audio {
    int rate = 48000;
    int channels = 2;
    std::vector<std::int16_t> samples;
    double seconds() const noexcept {
        return channels > 0 && rate > 0 ? double(samples.size()) / channels / rate : 0;
    }
};

std::string wav_bytes(const Audio& a);
bool save_wav(const std::string& path, const Audio& a, std::string* error = nullptr);
/// Reads a 16-bit PCM WAV (any rate, mono or stereo).
std::optional<Audio> parse_wav(std::string_view bytes, std::string* error = nullptr);
std::optional<Audio> load_wav(const std::string& path, std::string* error = nullptr);
/// To `rate` and stereo, by linear interpolation.
Audio convert(const Audio& a, int rate = 48000, int channels = 2);

/// A music bed `seconds` long for the mood: chords, bass, a broken-chord
/// line and drums where the mood has them, ending on a held chord. The same
/// mood, length and seed always give the same samples.
Audio compose(std::string_view mood, double seconds, std::uint32_t seed = 1, int rate = 48000);
/// The mood's tempo, in beats a minute (for the console's display).
int mood_tempo(std::string_view mood, std::uint32_t seed = 1);

struct Spoken {
    bool ok = false;
    std::string engine;   ///< the engine that spoke it
    Audio audio;          ///< 48 kHz stereo
    std::string error;
};

/// Speaks `text` (already speakable()) with the brief's voice settings. Text
/// goes to piper and espeak-ng on their standard input. sherpa-onnx (Kokoro)
/// only takes it as its one argument, so it goes there after "--", where it
/// can't be read as an option. "auto" uses piper when a model is given, then
/// Kokoro when its voice files are in place, then espeak-ng.
Spoken speak(const std::string& text, const Voice& v,
             const edit::ai::Runner& run = edit::ai::run_command);

/// The sherpa-onnx command line that speaks `text` with the Kokoro voice
/// files in `dir` into `wav`, or empty when `dir` lacks a file it needs.
std::vector<std::string> kokoro_argv(const std::string& dir, const Voice& v, const std::string& text,
                                     const std::string& wav);

/// The bed at its level, dipped under the voice, with the voice on top.
/// `voice` holds one clip per scene, starting at `starts`.
Audio mix(const Audio& bed, const std::vector<Audio>& voice, const std::vector<double>& starts,
          double level_db, std::string_view duck, double total);
double duck_db(std::string_view duck) noexcept;

// --- pictures ----------------------------------------------------------------------

/// Width and height for the aspect, at 1080 lines on the short side.
std::pair<int, int> frame_size(std::string_view aspect);

/// Draws one scene as a PNG. Returns false (and why) when it can't.
bool draw_scene(const std::string& path, const Scene& s, const Brief& b, int index, int count,
                std::string* error = nullptr);

// --- the job -----------------------------------------------------------------------

enum class Stage { Material, Script, Voice, Music, Look, Finish, Review, Airing };
inline constexpr int kStageCount = 8;
const char* to_string(Stage s) noexcept;
const char* stage_label(Stage s) noexcept;

enum class State { Blocked, Ready, Done, Stale, Failed, Waiting, Void };
const char* to_string(State s) noexcept;

struct StageInfo {
    State state = State::Blocked;
    std::string note; ///< why it is blocked, what failed, or what it made
};

/// One spot being made, kept in its own folder: job.json, the scene
/// pictures, the voice clips, music.wav, mix.wav and spot.starproj.
class Job {
  public:
    explicit Job(std::string folder, Brief b = {});
    static std::optional<Job> open(const std::string& folder, std::string* error = nullptr);
    bool save(std::string* error = nullptr) const;

    const std::string& folder() const noexcept { return folder_; }
    const Brief& brief() const noexcept { return brief_; }
    void set_brief(Brief b) { brief_ = std::move(b); }
    const Script& script() const noexcept { return script_; }
    /// Replaces the script by hand; the stages after it go stale.
    void set_script(Script s);

    StageInfo info(Stage s) const;
    /// Runs one stage. False (with the stage's note saying why) when it is
    /// blocked or fails. `h` is the harness for the model writer.
    bool run(Stage s, const edit::ai::Harness* h = nullptr,
             const edit::ai::Runner& run = edit::ai::run_command);
    /// Runs every stage that isn't done, up to and including Finish.
    bool run_all(const edit::ai::Harness* h = nullptr,
                 const edit::ai::Runner& run = edit::ai::run_command);

    /// Review: approve the finished spot, or ask for changes.
    bool approve(std::string by);
    void ask_changes(std::string note);
    /// Airing: adds the approved spot to a schedule file (the format
    /// playplay::sched::save_text writes), in the brief's kind as category
    /// and "spots" as folder. Creates the file when it isn't there.
    bool air(const std::string& schedule_path, std::string* error = nullptr);
    /// The same, into a schedule already in memory (the console's), which
    /// the caller then saves.
    bool air(sched::Schedule& sc, std::string* error = nullptr);
    /// The schedule entry the spot airs as.
    sched::Asset asset() const;

    std::string project_path() const;
    std::string mix_path() const;
    std::string scene_path(int i) const;
    std::string voice_path(int i) const;
    std::string music_path() const;
    const std::vector<double>& times() const noexcept { return times_; }
    double voice_seconds(int i) const;
    /// The spot's id in the schedule: "spot-" and the name, made safe.
    std::string asset_id() const;

  private:
    std::string fp(Stage s) const; ///< what the stage's inputs look like now
    std::string script_fp() const;
    bool fail(Stage s, std::string why);

    std::string folder_;
    Brief brief_;
    Script script_;
    std::array<std::string, kStageCount> done_{}; ///< the input print when it last ran
    std::array<std::string, kStageCount> failed_{};
    std::vector<double> voice_len_; ///< seconds per scene, after the voice stage
    std::string voice_engine_;
    std::vector<double> times_;     ///< scene lengths, after finish
    std::string approved_by_;
    std::string changes_;
};

std::string slug(std::string_view s);
std::string fingerprint(std::string_view s); ///< 16 hex digits (FNV-1a 64)

} // namespace playplay::spot
