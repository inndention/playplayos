// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Browser windows as inputs. Any web page (a web console, a news page, an
// HTML graphics package, a dashboard) can be assigned to any input. Each
// browser input runs its own browser process, drawn offscreen at the input's
// size; the page reaches the engine through a frame link, frame-synced to the
// house clock, with its sound. A page with a transparent background keys
// straight onto program through a downstream keyer; an opaque page can be
// shown full screen through BgraToVideo.
//
// The browser is a separate process on purpose: a page that hangs, leaks or
// crashes takes down its own process only. The engine keeps the last good
// picture on the input and restarts the browser.
#pragma once

#include "playplay/link/link.hpp"

#include <sys/types.h>

#include <memory>
#include <string>
#include <vector>

namespace playplay::link {

/// The graph node for a browser input (or any other frame-link sender).
/// Output is a premultiplied BGRA8 picture; sound for each tick is in audio().
class LinkSource final : public core::Node {
  public:
    LinkSource(std::string name, Receiver& rx);
    void process(const core::Tick& t, const core::FrameRef*, std::size_t, core::FrameRef& out) noexcept override;

    /// This tick's sound: audio_frames() sample frames, interleaved.
    const float* audio() const noexcept { return audio_.data(); }
    std::uint32_t audio_frames() const noexcept { return audio_frames_; }

  private:
    Receiver& rx_;
    std::vector<float> audio_; // sized at construction for the longest tick
    std::uint32_t audio_frames_ = 0;
};

struct BrowserConfig {
    std::string url = "about:blank";
    Format format{};
    bool transparent = true;   ///< transparent page background (for keying)
    std::string backend = "wpe"; ///< "wpe", or "test" for a built-in moving test picture
    std::string host_path;     ///< the browser host program; empty = the installed one
    std::string user_agent;    ///< empty = the engine's default
};

/// Runs and watches one browser process for one input. Control thread only.
class BrowserInput {
  public:
    explicit BrowserInput(BrowserConfig cfg);
    ~BrowserInput();
    BrowserInput(const BrowserInput&) = delete;
    BrowserInput& operator=(const BrowserInput&) = delete;

    bool start(std::string* error = nullptr);
    void stop();
    /// Call now and then (every few hundred milliseconds). Restarts a browser
    /// that exited or stopped drawing, with growing back-off.
    void poll();

    /// Load another page in the running browser.
    bool navigate(const std::string& url);
    bool reload();

    Receiver& receiver() noexcept { return *rx_; }
    bool running() const noexcept { return pid_ > 0; }
    std::uint32_t restarts() const noexcept { return restarts_; }
    const BrowserConfig& config() const noexcept { return cfg_; }

    /// Where the installed browser host program lives.
    static std::string default_host_path();

  private:
    bool spawn(std::string* error);
    bool send_line(const std::string& line);
    void reap(bool force);

    BrowserConfig cfg_;
    std::unique_ptr<Receiver> rx_;
    pid_t pid_ = -1;
    int ctrl_ = -1; // our end of the control socket
    std::uint32_t restarts_ = 0;
    std::int64_t started_ns_ = 0, next_try_ns_ = 0, backoff_ns_ = 0;
};

} // namespace playplay::link
