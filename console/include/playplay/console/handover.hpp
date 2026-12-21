// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Sharing the machine's screen with the Plasma desktop. The console keeps
// running the whole time (program, outputs, recording); only the screen,
// keyboard and mouse move. The console owns them while its own virtual
// terminal (tty1) is the active one, and lets go when another one is.
//
// Opening the desktop: the console lets go first (a DRM screen has one
// master, and the desktop can't start while the console holds it), then
// asks the system to start Plasma and switch to its terminal. Coming back:
// Ctrl+Alt+F1 in Plasma, or signing out of it, makes tty1 active again and
// the console takes the screen back.
#pragma once

#include <cstdint>
#include <string>

namespace playplay::console {

class ScreenHandover {
  public:
    enum class Step : std::uint8_t {
        None,
        Release, ///< drop the screen and close the keyboard and mouse
        Retake,  ///< take the screen back, redraw, reopen the inputs
    };
    /// `home_vt` is the console's terminal; `give_up_ms` is how long to wait
    /// for the desktop to show before taking the screen back.
    explicit ScreenHandover(int home_vt = 1, std::int64_t give_up_ms = 25'000)
        : home_(home_vt), give_up_ms_(give_up_ms) {}

    /// The operator asked for the desktop. Returns Release if the console
    /// had the screen (then ask the system to start the desktop).
    Step request(std::int64_t now_ms);
    /// Called a few times a second with the active terminal (0 = unknown).
    Step tick(int active_vt, std::int64_t now_ms);

    bool owned() const noexcept { return state_ == State::Owned; }
    bool waiting() const noexcept { return state_ == State::Handing; }
    /// Set once when a request timed out: the desktop never showed.
    bool take_gave_up() noexcept {
        const bool g = gave_up_;
        gave_up_ = false;
        return g;
    }

  private:
    enum class State : std::uint8_t { Owned, Handing, Away };
    State state_ = State::Owned;
    int home_;
    std::int64_t give_up_ms_, since_ = 0;
    bool gave_up_ = false;
};

/// The active virtual terminal from /sys/class/tty/tty0/active ("tty2" -> 2);
/// 0 when it can't be read. `path` is for tests.
int active_vt(const std::string& path = "/sys/class/tty/tty0/active");

} // namespace playplay::console
