// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Remote desktop in a browser: the console's own screen, live, on any
// computer on the station's network, with its mouse and keyboard.
//
// It is its own small web server on its own port, off until the operator
// turns it on in Settings and sets a password. Signing in checks the password
// against a PBKDF2 hash in a private file; a wrong password five times locks
// that address out for five minutes. A signed-in browser gets a session
// cookie (HttpOnly, SameSite=Strict, 12 hours) and a WebSocket that carries
// the picture one way and the mouse and keys the other. Only addresses on the
// local network are served. Changing or clearing the password signs every
// browser out at once.
//
// The picture goes as JPEG frames (libavcodec's encoder) because a browser
// can draw those on a page served over plain http; WebCodecs and H.264 need
// https. Without libavcodec the frames go as BMP, smaller and slower.
#pragma once

#include "playplay/console/desktop.hpp"
#include "playplay/core/frame.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace playplay::console {

/// Something a browser did, in the console's screen pixels.
struct RemoteInput {
    enum class Kind : std::uint8_t { Move, Button, Key };
    Kind kind = Kind::Move;
    std::int32_t x = 0, y = 0;
    bool down = false;
    bool secondary = false; ///< the right button (menus)
    KeyPress key;
};

struct RemoteConfig {
    std::string listen = "0.0.0.0:8091";
    /// The password hash ("pbkdf2-sha256$..."), 0600. No file: nobody can
    /// sign in.
    std::string password_file;
    /// Serve only private network addresses (10/8, 172.16/12, 192.168/16,
    /// 169.254/16 and this box itself).
    bool lan_only = true;
    int fps = 15;
    /// Wider screens are scaled down to this before they are sent.
    std::uint32_t max_width = 1920;
};

class RemoteDesktop {
  public:
    explicit RemoteDesktop(RemoteConfig cfg);
    ~RemoteDesktop();
    RemoteDesktop(const RemoteDesktop&) = delete;
    RemoteDesktop& operator=(const RemoteDesktop&) = delete;

    bool start(std::string* error = nullptr);
    void stop();
    bool running() const noexcept;
    const RemoteConfig& config() const noexcept;
    void set_fps(int fps) noexcept;

    /// Browsers watching now.
    int viewers() const noexcept;
    /// True when someone is watching and the next frame is due.
    bool frame_due(std::int64_t now_ns) const noexcept;
    /// The screen as it is now: copied, then encoded on the server's own
    /// thread (the console loop never waits for the encoder).
    void offer(const core::Frame& screen, std::int64_t now_ns);
    /// The mouse moves, clicks and keys browsers sent since the last call.
    std::vector<RemoteInput> take_input();
    /// Sign-ins, sign-outs and lock-outs, for the tray's alerts.
    struct Note {
        std::string level, text;
    };
    std::vector<Note> take_notes();
    /// Ends every session (the next page load asks for the password).
    void sign_out_all();

    /// "http://192.0.2.10:8091/" for each address this box has on a network.
    std::vector<std::string> addresses() const;

    /// The Sec-WebSocket-Accept value for a key (RFC 6455).
    static std::string websocket_accept(const std::string& key);
    /// True for a private or link-local IPv4 address or loopback (host order).
    static bool lan_address(std::uint32_t ipv4) noexcept;

  private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};

} // namespace playplay::console
