// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Star Edit, the PlayPlay editor: the project, its timeline and the edits.
// Times are microseconds. A clip is `length` long on the timeline from
// `start`, and plays its media from source time `in` at `speed`.
#pragma once

#include "playplay/edit/json.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace playplay::edit {

using Us = std::int64_t;
inline constexpr Us kSecond = 1'000'000;

struct Format {
    int width = 1920;
    int height = 1080;
    int fps_num = 30000;
    int fps_den = 1001;
    int sample_rate = 48000;
    Us frame() const noexcept; ///< one frame, rounded down
    /// The start of the frame that holds `t`.
    Us to_frame(Us t) const noexcept;
    std::int64_t frame_number(Us t) const noexcept;
    Us frame_time(std::int64_t n) const noexcept;
};

/// The usual formats, by name: "1080p29.97", "1080p30", "720p29.97",
/// "vertical", "square", "4:3".
std::optional<Format> format_preset(std::string_view name);

enum class MediaKind { Video, Audio, Image };
const char* to_string(MediaKind k) noexcept;

struct Media {
    std::string id;
    std::string path;
    std::string name;
    MediaKind kind = MediaKind::Video;
    Us length = 0; ///< 0 for pictures (any length)
    json::Value extra;
};

enum class TrackKind { Video, Overlay, Voice, Music, Effects };
const char* to_string(TrackKind k) noexcept;
bool is_audio(TrackKind k) noexcept;

/// A keyframe on a clip, `at` from the clip's start on the timeline.
struct Key {
    Us at = 0;
    double value = 1;
    friend bool operator==(const Key&, const Key&) = default;
};
/// The value at `t` (linear between keys, flat before the first and after
/// the last, `def` with no keys).
double value_at(const std::vector<Key>& keys, Us t, double def = 1) noexcept;

enum class TransitionKind { Cut, Dissolve, Dip, Wipe, Stinger };
const char* to_string(TransitionKind k) noexcept;

/// How the clip comes in over the clip before it on the same track.
struct Transition {
    TransitionKind kind = TransitionKind::Cut;
    Us length = 0;
    std::string stinger; ///< media id, for Stinger
};

/// Something Star Edit draws itself: a title card, a lower third, a colour
/// card or a caption.
struct Card {
    std::string style = "title"; ///< title, lower-third, colour, caption
    std::string text;
    std::string sub;
    std::uint32_t colour = 0x101820;
};

struct Clip {
    std::uint64_t id = 0;
    std::string media; ///< empty for a card
    Us start = 0;
    Us in = 0;
    Us length = 0; ///< on the timeline
    double speed = 1;
    std::vector<Key> opacity;
    std::vector<Key> volume;
    Us fade_in = 0;
    Us fade_out = 0;
    Transition transition;
    std::optional<Card> card;
    std::string label;
    json::Value extra; ///< keys this version doesn't know, kept as they were

    Us end() const noexcept { return start + length; }
    Us out() const noexcept; ///< the source time where it ends
    /// The source time shown at timeline time `t`.
    Us source_at(Us t) const noexcept;
};

struct Track {
    std::string name;
    TrackKind kind = TrackKind::Video;
    bool mute = false;
    bool locked = false;
    std::vector<Clip> clips; ///< in timeline order, never overlapping
};

struct Marker {
    Us at = 0;
    std::string label;
};

struct Project {
    int version = 1;
    std::string title = "Untitled";
    Format format;
    std::vector<Media> media;
    std::vector<Track> tracks;
    std::vector<Marker> markers;
    Us in = -1; ///< -1 when not set
    Us out = -1;
    std::uint64_t next_id = 1;
    json::Value extra;

    /// V1, V2, CG, Voice, Music and FX.
    static Project blank(const Format& f = {});
    Us duration() const noexcept;
    const Media* find_media(std::string_view id) const noexcept;
    const Clip* find(std::uint64_t id, int* track = nullptr) const noexcept;
    Clip* find(std::uint64_t id, int* track = nullptr) noexcept;
    /// The clip on `track` that covers `t`, if any.
    const Clip* clip_at(int track, Us t) const noexcept;
    std::string add_media(Media m); ///< gives it an id when it has none
};

// --- edits -------------------------------------------------------------------------

struct Cue; // srt.hpp

/// How a new or moved clip meets the clips already there.
enum class Place {
    Overwrite, ///< covers what is under it
    Insert,    ///< pushes later clips on that track to the right
};

/// The project plus the edits, with unlimited undo (one snapshot per edit).
/// Every edit returns false (and changes nothing) when it can't be done:
/// a locked track, a clip that isn't there, or a trim past the media.
class Editor {
  public:
    explicit Editor(Project p = Project::blank());
    const Project& project() const noexcept { return p_; }
    /// Replaces the project (open, new); clears undo.
    void reset(Project p);

    /// Puts a clip on a track. The clip's id is set and returned (0 on failure).
    std::uint64_t add(int track, Clip c, Place how = Place::Overwrite);
    /// Adds media to the project's list (one undo step); returns its id.
    std::string import(Media m);
    /// A clip of media `id` from its start, `length` long (0 = all of it, or
    /// five seconds for a picture).
    std::uint64_t add_media(int track, const std::string& media_id, Us at, Us length = 0,
                            Place how = Place::Overwrite);
    std::uint64_t add_card(int track, Card c, Us at, Us length, Place how = Place::Overwrite);
    /// Puts captions on the Captions track (made when the project has none),
    /// each cue moved by `offset` and snapped to frames; one undo step. Returns
    /// how many went on (0, and nothing changes, when none could).
    int add_captions(const std::vector<Cue>& cues, Us offset);

    bool move(std::uint64_t id, int track, Us at, Place how = Place::Overwrite);
    /// Moves the clip's start by `delta` (the end stays). Ripple moves the
    /// later clips on the track by the change in length.
    bool trim_start(std::uint64_t id, Us delta, bool ripple = false);
    /// Moves the clip's end by `delta`.
    bool trim_end(std::uint64_t id, Us delta, bool ripple = false);
    /// Moves the cut between this clip and the one right after it.
    bool roll(std::uint64_t id, Us delta);
    /// Shows a later (or earlier) part of the source in the same place.
    bool slip(std::uint64_t id, Us delta);
    /// Cuts the clip in two at `t`; returns the id of the second part.
    std::uint64_t split(std::uint64_t id, Us t);
    /// Cuts every unlocked track at `t`; returns how many clips were cut.
    int razor(Us t);
    bool remove(std::uint64_t id, bool ripple = false);
    bool set_speed(std::uint64_t id, double speed);
    bool set_transition(std::uint64_t id, Transition t);
    bool set_fades(std::uint64_t id, Us in, Us out);
    bool set_key(std::uint64_t id, bool volume, Key k);
    bool set_card(std::uint64_t id, Card c);
    bool set_track(int track, bool mute, bool locked);
    void add_marker(Us at, std::string label = {});
    bool remove_marker(Us at);
    void set_in_out(Us in, Us out);
    void set_title(std::string t);
    void set_format(const Format& f);

    /// The nearest clip edge, marker or `extra` within `range`, or `t`.
    /// `skip` (a clip id) doesn't count.
    Us snap(Us t, Us range, std::uint64_t skip = 0, Us extra = -1) const;

    bool can_undo() const noexcept { return !undo_.empty(); }
    bool can_redo() const noexcept { return !redo_.empty(); }
    bool undo();
    bool redo();
    bool dirty() const noexcept { return dirty_; }
    void saved() noexcept { dirty_ = false; }

  private:
    bool commit(Project q); ///< keeps the old project for undo
    bool writable(int track) const noexcept;
    Project p_;
    std::vector<Project> undo_, redo_;
    bool dirty_ = false;
};

// --- files -------------------------------------------------------------------------

json::Value to_json(const Project& p);
std::optional<Project> from_json(const json::Value& v, std::string* error = nullptr);

/// A .starproj file is a ZIP with project.json (and optionally poster.jpg
/// and media/). Saving writes `path`.new and renames it over `path`.
bool save_project(const Project& p, const std::string& path, std::string* error = nullptr);
std::optional<Project> load_project(const std::string& path, std::string* error = nullptr);

std::string timecode(Us t, const Format& f); ///< HH:MM:SS:FF (non-drop)

} // namespace playplay::edit
