// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The console in a window: how the Plasma desktop shows PlayPlay and Star
// Edit. The console keeps running on its own (it never becomes a Plasma
// app); a small viewer, playplay-view, shows its screen in a window and
// passes the window's mouse and keys back.
//
// They talk over a local socket (SOCK_SEQPACKET, so every message arrives
// whole) in the console's runtime folder, which only the playplay group can
// open. Nothing goes over the network.
//
//   console -> viewer   Hello (with a memfd), then Frame for each new picture
//   viewer  -> console  Release, Move, Button, Key, Open
//
// The picture never goes through the socket. The console makes a memfd with
// room for two screens and hands it over once; the viewer gives the same
// memory to the compositor as two wl_shm buffers. The console fills a buffer
// only after the viewer has released it, so a picture is never changed
// while the compositor reads it, and a viewer that isn't drawing (minimized,
// or on a screen nobody looks at) costs the console nothing.
//
// Pixels are B, G, R, X bytes (WL_SHM_FORMAT_XRGB8888), rows packed.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

namespace playplay::console::view {

inline constexpr std::uint32_t kMagic = 0x31565050; // "PPV1"
inline constexpr std::uint32_t kBuffers = 2;
/// Biggest screen the console offers (8K); anything larger is refused.
inline constexpr std::uint32_t kMaxSide = 8192;

enum class Msg : std::uint32_t {
    Hello = 1,   ///< console: the screen's size and the shared memory
    Frame = 2,   ///< console: buffer N holds a new picture
    Release = 3, ///< viewer: the compositor is done with buffer N
    Move = 4,    ///< viewer: pointer at x, y (console pixels)
    Button = 5,  ///< viewer: a mouse button (Linux BTN_ code) went down or up
    Key = 6,     ///< viewer: a key (Linux KEY_ code) was pressed
    Open = 7,    ///< viewer: open (or bring up) an app's window, by name
};

/// Key flags.
inline constexpr std::uint32_t kShift = 1, kCtrl = 2, kAlt = 4, kRepeat = 8;
/// Mouse buttons (linux/input-event-codes.h).
inline constexpr std::uint32_t kBtnLeft = 0x110, kBtnRight = 0x111, kBtnMiddle = 0x112;

struct Hello {
    std::uint32_t type = std::uint32_t(Msg::Hello);
    std::uint32_t magic = kMagic;
    std::uint32_t width = 0, height = 0;
    std::uint32_t stride = 0;  ///< width * 4
    std::uint32_t buffers = kBuffers;
    std::uint64_t bytes = 0;   ///< the memfd's size: stride * height * buffers
};
struct Frame {
    std::uint32_t type = std::uint32_t(Msg::Frame);
    std::uint32_t buffer = 0;
};
struct Release {
    std::uint32_t type = std::uint32_t(Msg::Release);
    std::uint32_t buffer = 0;
};
struct Move {
    std::uint32_t type = std::uint32_t(Msg::Move);
    std::int32_t x = 0, y = 0;
};
struct Button {
    std::uint32_t type = std::uint32_t(Msg::Button);
    std::uint32_t button = kBtnLeft;
    std::uint32_t down = 0;
};
struct Key {
    std::uint32_t type = std::uint32_t(Msg::Key);
    std::uint32_t code = 0;
    std::uint32_t flags = 0;
};
struct Open {
    std::uint32_t type = std::uint32_t(Msg::Open);
    char app[28] = {}; ///< "edit", "switcher", ...; NUL-padded
};

/// The message's type, if it is at least as long as a type and known.
std::optional<Msg> type_of(const void* data, std::size_t size) noexcept;

/// Copies a received message into T when its size and type match exactly.
template <class T>
bool decode(const void* data, std::size_t size, T& out) noexcept {
    if (size != sizeof(T))
        return false;
    std::memcpy(&out, data, sizeof(T));
    return out.type == T{}.type;
}

/// "/run/playplay-air/view.sock", or $PLAYPLAY_VIEW_SOCKET.
std::string default_socket();

/// The viewer's side of the socket, without any window: playplay-view and
/// the tests both use it.
class Client {
  public:
    Client() = default;
    ~Client();
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;

    /// Connects and waits (up to timeout_ms) for the console's Hello and its
    /// memory. False, with the reason, when there is no console or it sent
    /// something else.
    bool connect(const std::string& path, int timeout_ms, std::string* error = nullptr);
    void close();
    bool connected() const noexcept { return fd_ >= 0; }

    int fd() const noexcept { return fd_; }        ///< poll this for reading
    int memory_fd() const noexcept { return mem_; } ///< the shared screens
    const Hello& hello() const noexcept { return hello_; }
    /// Buffer i's first pixel (mapped read-only).
    const std::uint8_t* pixels(std::uint32_t i) const noexcept;

    /// Buffers the console has filled since the last call, in order. Sets
    /// *gone when the console closed the connection or sent nonsense.
    std::vector<std::uint32_t> read(bool* gone);

    bool release(std::uint32_t buffer);
    bool move(std::int32_t x, std::int32_t y);
    bool button(std::uint32_t code, bool down);
    bool key(std::uint32_t code, std::uint32_t flags);
    bool open(const std::string& app);

  private:
    bool send(const void* msg, std::size_t size);
    int fd_ = -1;
    int mem_ = -1;
    Hello hello_{};
    std::uint8_t* map_ = nullptr;
};

} // namespace playplay::console::view
