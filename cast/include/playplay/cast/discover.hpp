// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Finding screens on the local network:
//
//  - smart TVs and other DLNA/UPnP media renderers answer an SSDP search
//    (UDP multicast 239.255.255.250:1900) with the address of a device
//    description, which names the TV and its AVTransport control address;
//  - Chromecasts and TVs with Chromecast built in answer an mDNS query for
//    _googlecast._tcp.local (UDP multicast 224.0.0.251:5353).
//
// Discovery only listens and asks; it never changes anything on a screen.
#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace playplay::cast {

enum class ScreenKind : std::uint8_t { Dlna, Chromecast };
const char* kind_name(ScreenKind k) noexcept;

struct Screen {
    ScreenKind kind = ScreenKind::Dlna;
    std::string id;          ///< UPnP UDN or Chromecast id: stable across scans
    std::string name;        ///< what the screen calls itself ("Lobby TV")
    std::string model;
    std::string address;     ///< IPv4 address
    std::uint16_t port = 0;  ///< description port (DLNA) or Cast port (8009)
    std::string control_url; ///< DLNA: absolute AVTransport control URL
};

// --- parsers (exposed for tests) ----------------------------------------

struct SsdpReply {
    std::string location, usn, st, server;
};
/// Parses an SSDP search response or NOTIFY. Header names are case-blind.
bool parse_ssdp(std::string_view text, SsdpReply& out);

/// Parses a UPnP device description fetched from `location`. Fills name,
/// model, id and an absolute AVTransport control URL; false if the device
/// has no AVTransport (it cannot play a stream).
bool parse_device_description(std::string_view xml, std::string_view location, Screen& out);

/// Splits http://host[:port]/path. False for anything else.
bool split_url(std::string_view url, std::string& host, std::uint16_t& port, std::string& path);
/// Resolves a possibly relative URL against a base http URL.
std::string join_url(std::string_view base, std::string_view ref);

struct MdnsService {
    std::string instance; ///< full instance name
    std::string host;     ///< SRV target
    std::string address;  ///< from an A record, else the packet's sender
    std::uint16_t port = 0;
    std::map<std::string, std::string> txt;
};
/// A one-shot mDNS question (PTR) for `service`, asking for a unicast reply.
std::vector<std::uint8_t> mdns_query(std::string_view service = "_googlecast._tcp.local");
/// Pulls the instances of `service` out of an mDNS response.
std::vector<MdnsService> parse_mdns(std::span<const std::uint8_t> packet, std::string_view sender,
                                    std::string_view service = "_googlecast._tcp.local");
/// Turns a _googlecast instance into a Screen (name from TXT fn, id from id).
Screen screen_from_mdns(const MdnsService& s);

// --- HTTP client ----------------------------------------------------------

struct HttpResult {
    int status = 0;
    std::string headers, body;
};
bool http_request(const std::string& host, std::uint16_t port, const std::string& method,
                  const std::string& path, const std::string& extra_headers, const std::string& body,
                  HttpResult& out, int timeout_ms = 4000, std::string* error = nullptr);

// --- the scanner ------------------------------------------------------------

class Discovery {
  public:
    struct Options {
        std::string ssdp_addr = "239.255.255.250";
        std::uint16_t ssdp_port = 1900;
        std::string mdns_addr = "224.0.0.251";
        std::uint16_t mdns_port = 5353;
        int listen_ms = 2500;   ///< how long each scan waits for answers
        int every_s = 30;       ///< scan again this often
        int forget_after = 3;   ///< drop a screen missing from this many scans
    };
    Discovery() : Discovery(Options{}) {}
    explicit Discovery(Options o) : opt_(std::move(o)) {}
    ~Discovery();
    void start();
    void stop();
    /// Scan again now (the "Search again" button).
    void scan_now();
    std::vector<Screen> screens() const;
    bool scanning() const noexcept { return scanning_; }
    std::uint64_t scans() const noexcept { return scans_; }
    /// Adds or refreshes a screen by hand (tests, or a screen the operator typed in).
    void add(const Screen& s);

  private:
    void run();
    void scan_once();
    Options opt_;
    mutable std::mutex m_;
    std::condition_variable cv_;
    bool wake_ = false;
    std::atomic<bool> stop_{false}, scanning_{false};
    std::atomic<std::uint64_t> scans_{0};
    struct Seen {
        Screen s;
        std::uint64_t last_scan = 0;
        bool manual = false;
    };
    std::map<std::string, Seen> seen_;
    std::map<std::string, Screen> described_; ///< location -> its screen (empty id: not a player)
    std::thread th_;
};

} // namespace playplay::cast
