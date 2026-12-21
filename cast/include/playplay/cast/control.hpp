// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Telling a screen to play the program stream, and to stop:
//
//  - DLNA/UPnP TVs: SOAP SetAVTransportURI + Play on the AVTransport service,
//    pointing the TV at /program.ts;
//  - Chromecast: the Cast v2 protocol (length-prefixed protobuf messages over
//    TLS on port 8009). PlayPlay starts Google's Default Media Receiver on
//    the screen and loads /program.m3u8 as a live stream.
//
// The Caster runs all of this on its own thread: a screen that is slow to
// answer never holds up the console.
#pragma once

#include "playplay/cast/discover.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <vector>

namespace playplay::cast {

/// The address of this machine as `remote` would see it (for stream URLs).
std::string local_address_for(const std::string& remote);
std::string xml_escape(std::string_view s);

// --- DLNA -------------------------------------------------------------------

/// The SOAP body of an AVTransport action (exposed for tests).
std::string soap_body(std::string_view action, std::string_view args_xml);
bool dlna_play(const Screen& s, const std::string& url, const std::string& title, std::string* error);
bool dlna_stop(const Screen& s, std::string* error);

// --- Cast v2 ----------------------------------------------------------------

namespace castv2 {

constexpr const char* kConnection = "urn:x-cast:com.google.cast.tp.connection";
constexpr const char* kHeartbeat = "urn:x-cast:com.google.cast.tp.heartbeat";
constexpr const char* kReceiver = "urn:x-cast:com.google.cast.receiver";
constexpr const char* kMedia = "urn:x-cast:com.google.cast.media";
constexpr const char* kDefaultMediaReceiver = "CC1AD845";

struct Message {
    std::string ns, source = "sender-0", destination = "receiver-0", payload;
};
/// One framed message: 4-byte big-endian length, then the CastMessage protobuf.
std::vector<std::uint8_t> encode(const Message& m);
/// Decodes the protobuf part (without the length prefix).
bool decode(std::span<const std::uint8_t> body, Message& out);
/// The string value of "key" in a flat JSON text, from `from` on; empty if absent.
std::string json_string(std::string_view json, std::string_view key, std::size_t from = 0);

/// A byte stream to the screen: TLS in real life, a socket pair in tests.
class Transport {
  public:
    virtual ~Transport() = default;
    virtual bool write(const void* data, std::size_t n) = 0;
    /// Bytes read, 0 on timeout, -1 once closed.
    virtual int read(void* data, std::size_t n, int timeout_ms) = 0;
};
std::unique_ptr<Transport> plain_transport(int fd); ///< takes the fd
/// TLS to a Cast device. Cast devices carry certificates from Google's own
/// device authority, not a public one, so the certificate is not checked
/// (every Cast sender does the same); nothing secret is sent over it.
std::unique_ptr<Transport> tls_connect(const std::string& host, std::uint16_t port, std::string* error);
bool tls_available() noexcept;

/// One cast to one Chromecast: launch the receiver, load the stream, keep the
/// connection alive with heartbeats, stop it again.
class Session {
  public:
    explicit Session(std::unique_ptr<Transport> t);
    ~Session();
    /// Launches the Default Media Receiver and loads `url`. Blocks until the
    /// screen says it is playing (or refuses), at most `timeout_ms`.
    bool start(const std::string& url, const std::string& content_type, const std::string& title,
               std::string* error, int timeout_ms = 20000);
    /// Stops the receiver app on the screen and closes the connection.
    void stop();
    /// False once the screen closed the connection or went to another app.
    bool alive() const noexcept { return alive_; }
    std::string status() const;

  private:
    bool send(const Message& m);
    bool receive(Message& m, int timeout_ms);
    void handle(const Message& m);
    void loop();
    std::unique_ptr<Transport> t_;
    std::mutex wm_;
    mutable std::mutex sm_;
    std::vector<std::uint8_t> in_;
    std::string transport_id_, session_id_, player_state_;
    int request_ = 1;
    std::atomic<bool> alive_{false}, stop_{false};
    std::thread th_;
};

} // namespace castv2

// --- the caster -----------------------------------------------------------------

/// One row of the Cast window.
struct ScreenStatus {
    Screen screen;
    std::string state; ///< "", "connecting", "playing", "stopped" or "failed: why"
    bool casting = false;
};

class Caster {
  public:
    struct Options {
        std::uint16_t stream_port = 8090;
        std::string title = "PlayPlay program";
        /// How a Chromecast is reached (tests swap in a plain socket).
        std::function<std::unique_ptr<castv2::Transport>(const Screen&, std::string*)> cast_connect;
        /// The address screens fetch the stream from; empty = worked out per screen.
        std::string stream_host;
    };
    Caster(Discovery& d, Options o);
    ~Caster();
    void cast(const std::string& screen_id);
    void stop(const std::string& screen_id);
    void stop_all();
    std::vector<ScreenStatus> statuses() const;
    /// True while any screen is playing or being connected (the encoder runs).
    bool active() const;

  private:
    void run();
    void do_cast(const Screen& s);
    void do_stop(const std::string& id);
    void set(const std::string& id, std::string state, bool casting);
    Discovery& d_;
    Options o_;
    mutable std::mutex m_;
    std::condition_variable cv_;
    std::deque<std::pair<bool, std::string>> jobs_; ///< (start?, id)
    std::map<std::string, std::pair<std::string, bool>> state_;
    std::map<std::string, Screen> casting_;
    std::map<std::string, std::unique_ptr<castv2::Session>> sessions_;
    std::atomic<bool> stop_{false};
    std::thread th_;
};

} // namespace playplay::cast
