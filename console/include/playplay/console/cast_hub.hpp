// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Casting program to screens on the network, for the console: finds smart
// TVs (DLNA) and Chromecasts, encodes program to H.264 only while someone
// watches, serves it over HTTP and tells the chosen screen to play it.
#pragma once

#include "playplay/console/console.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace playplay::cast {
struct Screen;
}

namespace playplay::console {

class CastHub {
  public:
    struct Options {
        bool network = true;         ///< look for screens and serve the stream
        std::uint16_t port = 8090;   ///< the stream's web server
        int bitrate_kbps = 4000;
        std::string stream_host;     ///< address screens fetch from; empty = worked out per screen
        int listen_ms = 2500;        ///< how long each search waits for answers
        int start_timeout_s = 12;    ///< give up when the stream has not started by then
    };
    CastHub() : CastHub(Options{}) {}
    explicit CastHub(Options o);
    ~CastHub();
    CastHub(const CastHub&) = delete;
    CastHub& operator=(const CastHub&) = delete;

    /// Handles the cast commands; false for any other command.
    bool apply(const Command& c);
    /// Program, once a frame (engine thread). Copies it only while a screen
    /// is being cast to or someone fetched the stream lately.
    void offer(const FrameRef& program) noexcept;
    /// Fills the cast part of the operator's state.
    void fill(State& st) const;
    /// A screen added by hand (or for pictures and tests).
    void add_screen(const cast::Screen& s);
    /// True while program is being encoded.
    bool streaming() const noexcept;
    bool encoder() const noexcept;     ///< false when this build has no H.264 encoder
    std::uint16_t port() const noexcept;

    struct Impl;

  private:
    std::unique_ptr<Impl> impl_;
};

} // namespace playplay::console
