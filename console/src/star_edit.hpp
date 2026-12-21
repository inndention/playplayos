// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The Star Edit window's state: the project being cut, the playhead and
// transport, the picked clip, and questions to the model harness, which run
// on their own thread so the desktop never waits on the network. The
// desktop draws it; this file holds what the keys and buttons do.
#pragma once

#include "playplay/edit/ai.hpp"
#include "playplay/edit/project.hpp"

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace playplay::console::detail {

namespace ed = playplay::edit;

class StarEdit {
  public:
    explicit StarEdit(std::string project_path = {}, std::string key_file = {});

    ed::Editor editor;
    std::string path;   ///< where Save writes; empty until saved or opened
    std::string status = "New project";
    ed::Us playhead = 0;
    double rate = 0;    ///< 0 stopped; 1, 2, 4, 8 forward; negative back
    std::uint64_t selected = 0;
    int track = 0;      ///< the track new media and S go to
    bool snap = true;
    std::size_t picked_media = 0;
    ed::Us view_start = 0;
    ed::Us per_px = 50'000; ///< timeline zoom: microseconds a pixel
    bool fitted = false;

    // Keys a Linux key code; true if it meant something here.
    bool key(int code, bool shift, bool ctrl);

    /// Moves the playhead while playing. Call once a frame.
    void tick(std::int64_t now_ns);
    void seek(ed::Us t);
    void play(double r);

    // Edits on the picked clip or the playhead. Each says what happened in
    // `status`.
    void split();
    void razor();
    void remove(bool ripple);
    void trim_to_playhead(bool start);
    void nudge(int frames);
    void toggle_marker();
    void mark_in();
    void mark_out();
    void add_card(bool lower_third, const std::string& text);
    void add_picked_media();
    void undo();
    void redo();
    void set_transition(ed::TransitionKind k);
    void toggle_fade(bool in);
    void change_speed(bool faster);
    void toggle_mute(int t);
    void toggle_lock(int t);
    void move_clip(std::uint64_t id, int to_track, ed::Us at);

    /// Opens a project (.starproj or project.json) or adds media from a path.
    void open_path(const std::string& p);
    bool save(const std::string& to = {});
    void fit(std::uint32_t width_px);
    void zoom(bool in);

    // The model harness. ask() returns at once; the answer shows up in
    // answer() when the thread is done.
    void ask(const std::string& question);
    bool asking() const;
    std::string answer() const;
    /// Which models have keys, for the window (read again on each question).
    const std::string& harness_state() const noexcept { return ready_; }
    void refresh_harness();

    // PlayPlay Studio clips (rendered by anim/studio.py). scene_change()
    // saves the project, then changes the clip's shot and re-renders it on
    // its own thread; scene_poll(), called once a frame, opens the project
    // again when that is done, keeping the playhead and the picked clip.
    std::optional<ed::SceneLink> picked_scene() const;
    void scene_change(const std::vector<std::string>& change);
    bool scene_busy() const;
    void scene_poll();

    /// The clip under the playhead on the highest video track (what the
    /// preview shows), or null.
    const ed::Clip* shown(int* on_track = nullptr) const;

  private:
    struct Job;
    std::shared_ptr<Job> job_;
    std::string key_file_;
    std::string ready_;
    std::int64_t last_ns_ = 0;
    ed::Us frame() const { return editor.project().format.frame(); }
};

} // namespace playplay::console::detail
