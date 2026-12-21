// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The Spot Lab window's state: the spot being made, the saved spots in its
// folder, and stage runs, which happen on their own thread on a copy of the
// job so the desktop never waits on the voice engine or a model. The desktop
// draws it; this file holds what the buttons do.
#pragma once

#include "playplay/gfx/image.hpp"
#include "playplay/spot/spot.hpp"

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace playplay::console::detail {

namespace sp = playplay::spot;

class SpotLab {
  public:
    /// `root` holds one folder per spot; empty = ~/PlayPlay/Spots.
    explicit SpotLab(std::string root = {}, std::string key_file = {});

    const std::string& root() const noexcept { return root_; }
    const sp::Job& job() const noexcept { return job_; }
    std::string status = "Type a name and a headline, then Make it";

    /// Changes the brief (not while a run is going). A new name moves the
    /// spot to its own folder; the old one stays as it was.
    bool edit_brief(const sp::Brief& b);
    /// Fills a brief from the form's texts. Points are split at ";".
    static sp::Brief from_form(sp::Brief b, const std::string& name, const std::string& headline,
                               const std::string& points, const std::string& action, const std::string& contact);
    static std::string points_text(const sp::Brief& b);

    void new_spot();
    bool open(const std::string& name); ///< a folder name under root()
    /// The saved spots, by folder name, newest first.
    std::vector<std::string> saved() const;
    /// Opens the saved spot after the current one (wraps around).
    void open_next();

    /// Starts a stage, or every stage up to Finish when `s` is empty.
    void run(std::optional<sp::Stage> s = std::nullopt);
    bool busy() const;
    /// Takes in a finished run. Call once a frame. True when the job changed.
    bool poll();
    /// For tests: waits for the running stage to finish.
    void wait();

    void approve();
    void ask_changes();
    /// Puts the approved spot into `sc`'s library. False (status says why)
    /// when it isn't approved.
    bool air(sched::Schedule& sc);

    /// Scene `i`'s picture, loaded once and again when the file changes.
    /// Empty when there is none yet.
    gfx::Image& thumb(int i);

  private:
    struct Run;
    std::string root_;
    std::string key_file_;
    sp::Job job_;
    std::shared_ptr<Run> run_;
    struct Thumb {
        bool missing = true;
        std::int64_t stamp = 0;
        bool loaded = false;
        gfx::Image img;
    };
    std::map<std::string, Thumb> thumbs_;
    void say_state();
};

} // namespace playplay::console::detail
