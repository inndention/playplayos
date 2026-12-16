// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The console's screen (DRM/KMS) and keyboard (evdev). Both are optional at
// run time: without them the console still runs and the web page works.
#pragma once

#include "playplay/console/desktop.hpp"
#include "playplay/console/io.hpp"
#include "playplay/core/frame.hpp"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace playplay::console {

/// The console's screen, and any other screens on the same card as
/// display outputs (each on its own display controller, in its own mode).
class DrmDisplay final : public DisplayHeads {
  public:
    DrmDisplay();
    ~DrmDisplay() override;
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
    /// Let another program (the Plasma desktop) have the screen: stop being
    /// its DRM master. present() does nothing until retake().
    void release() noexcept;
    /// Be the master again and show our picture in our mode.
    bool retake(std::string* error);
    bool shown() const noexcept { return fd_ >= 0 && !released_.load(); }

    // Display outputs (DisplayHeads), from the outputs' own threads.
    std::vector<std::string> spare() override;
    bool open_head(const std::string& name, std::string* error) override;
    bool show_head(const std::string& name, const core::Frame& picture) override;
    void close_head(const std::string& name) override;

  private:
    struct Head;
    void free_head(Head& h) noexcept;
    int fd_ = -1;
    std::atomic<bool> released_{false};
    std::mutex heads_m_;
    std::vector<std::unique_ptr<Head>> heads_;
    std::vector<unsigned char> mode_; // the drmModeModeInfo we set
    std::uint32_t conn_ = 0, crtc_ = 0, fb_ = 0, handle_ = 0, pitch_ = 0;
    std::uint64_t size_ = 0;
    std::uint8_t* map_ = nullptr;
    void* saved_crtc_ = nullptr; // drmModeCrtc*
    std::string card_, mode_name_;
    std::vector<std::byte> shadow_;
    core::Frame canvas_;
};

/// A list of the input devices present, to notice one plugged in or out.
std::string input_devices_signature();

class Keyboard {
  public:
    ~Keyboard();
    /// Open every keyboard. Returns how many were found.
    int open();
    /// Keys pressed (and held, repeating) since the last call.
    std::vector<KeyPress> read();
    /// Stop reading every keyboard (another program has the screen).
    void close_all();

  private:
    std::vector<int> fds_;
    bool lshift_ = false, rshift_ = false, lctrl_ = false, rctrl_ = false, lalt_ = false, ralt_ = false;
};

/// Every mouse, touchpad, tablet and touch screen, as one pointer on the
/// screen. Relative devices move it; absolute ones (a tablet, or a virtual
/// machine's pointer) place it, scaled to the screen.
class Pointer {
  public:
    ~Pointer();
    int open();
    struct Event {
        bool button = false; ///< false: the pointer moved
        bool down = false;
        std::int32_t x = 0, y = 0;
        bool secondary = false; ///< the right button (menus)
    };
    std::vector<Event> read(std::uint32_t screen_w, std::uint32_t screen_h);
    std::int32_t x = 0, y = 0;
    void close_all();

  private:
    struct Dev {
        int fd = -1;
        std::int32_t min_x = 0, max_x = 0, min_y = 0, max_y = 0;
        bool abs = false;
    };
    std::vector<Dev> devs_;
};

} // namespace playplay::console
