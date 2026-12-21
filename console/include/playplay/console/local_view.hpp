// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The console's side of the console-in-a-window socket (view_proto.hpp):
// it lets playplay-view windows on the Plasma desktop show the console's
// screen and drive it. Everything runs on the console's own loop without
// waiting: one poll with no timeout per call, and a viewer that falls
// behind is simply not sent new pictures until it catches up.
#pragma once

#include "playplay/console/desktop.hpp"
#include "playplay/console/view_proto.hpp"
#include "playplay/core/frame.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace playplay::console {

/// Something a viewer window did, in the console's screen pixels.
struct ViewInput {
    enum class Kind : std::uint8_t { Move, Button, Key, Open };
    Kind kind = Kind::Move;
    std::int32_t x = 0, y = 0;
    std::uint32_t button = view::kBtnLeft;
    bool down = false;
    KeyPress key;
    std::string app; ///< Open: the app's name, as for --open
};

class LocalView {
  public:
    /// Viewers at once; more are turned away.
    static constexpr std::size_t kMaxViewers = 4;

    explicit LocalView(std::string socket_path, int fps = 30);
    ~LocalView();
    LocalView(const LocalView&) = delete;
    LocalView& operator=(const LocalView&) = delete;

    /// Listens on the socket (replacing a stale one), readable and writable
    /// by the owner and the group only.
    bool start(std::string* error = nullptr);
    void stop();
    bool running() const noexcept;
    const std::string& path() const noexcept;

    /// Takes new viewers and their input. Call once per loop.
    void poll();
    /// Viewers connected now.
    std::size_t viewers() const noexcept;
    /// True when a viewer has a free buffer and the next picture is due.
    bool frame_due(std::int64_t now_ns) const noexcept;
    /// Copies the screen (B, G, R, X) into each ready viewer's free buffer
    /// and tells it. A viewer whose memory is another size gets a new
    /// connection's worth: it is closed and reconnects.
    void offer(const core::Frame& screen, std::int64_t now_ns);
    /// Mouse, keys and open requests since the last call.
    std::vector<ViewInput> take_input();

  private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};

} // namespace playplay::console
