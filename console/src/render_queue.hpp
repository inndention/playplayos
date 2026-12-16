// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The render queue: Star Edit timelines and single files rendered to
// finished files, one at a time, on a thread of their own. The planning is
// in playplay::edit::render; this runs it. ffmpeg (and vspipe, for a
// VapourSynth script) are found on the PATH when a job starts, so neither
// is needed to build or to run the console.
//
// A render writes to a hidden ".rendering-..." file next to where it will
// end up and only takes its real name when ffmpeg finishes well, so a
// half-made file never looks finished, and it never takes the name of a
// file that is already there. Each job's ffmpeg messages go to a log file.
#pragma once

#include "playplay/edit/project.hpp"
#include "playplay/edit/render.hpp"

#include <condition_variable>
#include <cstdint>
#include <list>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace playplay::console::detail {

struct RenderJob {
    enum class State { Queued, Running, Done, Failed, Cancelled };
    std::uint64_t id = 0;
    std::string name;   ///< what the operator sees, and the output's name
    std::string preset;
    std::string source; ///< "timeline", or the file's path
    std::string script; ///< the VapourSynth script's path, if any
    std::string out;    ///< the finished file, once there is one
    std::string log;    ///< ffmpeg's messages
    State state = State::Queued;
    double progress = 0; ///< 0 to 1
    std::string note;
    std::vector<std::string> warnings;
    std::int64_t added_ms = 0, started_ms = 0, ended_ms = 0;
};

const char* to_string(RenderJob::State s) noexcept;

class RenderQueue {
  public:
    /// `log_dir`: where each job's log goes (made when needed).
    explicit RenderQueue(std::string log_dir);
    ~RenderQueue();
    RenderQueue(const RenderQueue&) = delete;
    RenderQueue& operator=(const RenderQueue&) = delete;

    /// Queues the project as it is now (later edits don't change the job).
    /// Returns the job's id, or 0 with `error` set.
    std::uint64_t add_timeline(const edit::Project& p, const std::string& preset, const std::string& out_dir,
                               const std::string& name, std::string* error);
    /// Queues one file; `script` is a VapourSynth script to run it through.
    std::uint64_t add_file(const std::string& path, const std::string& preset, const std::string& out_dir,
                           const std::string& script, std::string* error);

    /// Queues captions for one file: its speech to a .srt beside the other
    /// renders, by Whisper with the model file `model`.
    std::uint64_t add_captions(const std::string& path, const std::string& model, const std::string& out_dir,
                               std::string* error);
    /// How later jobs resize pictures (one of edit::render::scalers()).
    void set_scaler(const std::string& name);
    /// The frame rate later jobs go out at (empty: as it comes) and how it
    /// changes (one of edit::render::retimers()).
    void set_retime(const std::string& rate, const std::string& retime);
    std::vector<RenderJob> jobs() const;
    std::optional<RenderJob> job(std::uint64_t id) const;
    /// Stops a queued or running job (its half-made file is removed).
    bool cancel(std::uint64_t id);
    /// Takes finished, failed and cancelled jobs off the list (their files stay).
    int clear();
    /// Waits until nothing is queued or running (tests and snapshots).
    void wait();
    /// Jobs that ended since the last call, for the tray's alerts.
    std::vector<RenderJob> take_ended();

    /// Whether the programs are there now.
    static bool have_ffmpeg();
    static bool have_vspipe();

  private:
    struct Item {
        RenderJob job;
        std::optional<edit::Project> project;
        std::string out_dir;
        std::string model;   ///< captions: the Whisper model file
        std::string scaler;  ///< as set when the job was queued
        std::string rate, retime;
        bool cancel = false;
        int pid = 0, feed_pid = 0;
    };
    void worker();
    void run(Item& it);

    std::string log_dir_;
    mutable std::mutex mu_;
    std::condition_variable cv_;
    std::condition_variable idle_;
    std::list<Item> items_; ///< oldest first (a list: a running job stays put while others go)
    std::vector<RenderJob> ended_;
    std::uint64_t next_ = 1;
    std::string scaler_ = "bicubic";
    std::string rate_, retime_ = "motion";
    bool busy_ = false;
    bool stop_ = false;
    std::thread thread_;
};

/// A file name made safe: no slashes, no leading dots, no control characters.
std::string safe_name(const std::string& s);
/// `dir/name ext`, or `dir/name (2) ext` and so on when that is taken.
std::string free_name(const std::string& dir, const std::string& name, const std::string& ext);
/// Draws a Star Edit card (title, lower third, colour card or caption) the
/// size of the frame, transparent where the card isn't, to a PNG. False if
/// it can't be written.
bool draw_card_png(const edit::Card& c, const edit::Format& f, const std::string& path);

} // namespace playplay::console::detail
