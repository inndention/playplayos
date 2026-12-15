// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The console's screen (DRM/KMS) and keyboard (evdev). Both are optional at
// run time: without them the console still runs and the web page works.
#pragma once

#include "playplay/core/frame.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace playplay::console {

class DrmDisplay {
  public:
    DrmDisplay() = default;
    ~DrmDisplay();
    DrmDisplay(const DrmDisplay&) = delete;
    DrmDisplay& operator=(const DrmDisplay&) = delete;

    /// Take the first connected screen. `want_w`/`want_h` pick a mode if the
    /// screen offers it; 0 = choose (1920x1080 if offered, else the largest
    /// 16:9 mode up to that, else the screen's preferred mode).
    bool open(std::uint32_t want_w, std::uint32_t want_h, std::string* error);
    bool ok() const noexcept { return fd_ >= 0; }
    /// Draw here, then present().
    core::Frame& canvas() noexcept { return canvas_; }
    void present() noexcept;
    std::string describe() const;

  private:
    int fd_ = -1;
    std::uint32_t conn_ = 0, crtc_ = 0, fb_ = 0, handle_ = 0, pitch_ = 0;
    std::uint64_t size_ = 0;
    std::uint8_t* map_ = nullptr;
    void* saved_crtc_ = nullptr; // drmModeCrtc*
    std::string card_, mode_name_;
    std::vector<std::byte> shadow_;
    core::Frame canvas_;
};

class Keyboard {
  public:
    ~Keyboard();
    /// Open every keyboard. Returns how many were found.
    int open();
    /// Keys pressed since the last call (Linux key codes).
    std::vector<int> pressed();

  private:
    std::vector<int> fds_;
};

} // namespace playplay::console
