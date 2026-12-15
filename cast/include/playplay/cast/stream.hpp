// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The program as a live network stream, served over HTTP from the box:
//
//   /program.ts     one endless MPEG transport stream (smart TVs, DLNA)
//   /program.m3u8   HLS playlist of short TS segments (Chromecast, browsers)
//   /seg/N.ts       the segments
//
// The encoder thread pushes access units; any number of HTTP clients read.
#pragma once

#include "playplay/cast/ts.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <vector>

namespace playplay::cast {

class LiveStream {
  public:
    /// Segments close at the first key picture after `target_seconds`; the
    /// playlist lists the last `keep` of them.
    explicit LiveStream(double target_seconds = 2.0, std::size_t keep = 6);

    /// One coded picture (encoder thread). `pts90k` on the 90 kHz clock.
    void push(std::span<const std::uint8_t> au, std::int64_t pts90k, bool key);

    /// The HLS playlist, or empty while there is no whole segment yet.
    std::string playlist() const;
    /// Segment `seq` as TS bytes; false if it is gone or not yet closed.
    bool segment(std::uint64_t seq, std::string& out) const;

    /// An endless-stream reader. It is handed bytes from the next key picture.
    int open_reader();
    /// Waits up to `timeout_ms` for bytes; false once the reader is closed.
    bool read(int id, std::vector<std::uint8_t>& out, int timeout_ms);
    void close_reader(int id);
    std::size_t readers() const;

    /// Pictures pushed so far, and whether anyone fetched anything lately.
    /// True once a whole segment is ready, so a screen asked to play finds one.
    bool ready() const;
    std::uint64_t pictures() const noexcept { return pictures_; }
    bool watched(std::chrono::seconds within = std::chrono::seconds(20)) const;
    void touch() const;
    /// Drops everything (the encoder restarted).
    void reset();

  private:
    struct Segment {
        std::uint64_t seq = 0;
        double seconds = 0;
        std::string bytes;
    };
    struct Reader {
        bool started = false, closed = false;
        std::vector<std::uint8_t> pending;
    };
    mutable std::mutex m_;
    std::condition_variable cv_;
    TsMuxer mux_;
    std::vector<std::uint8_t> packets_;
    double target_;
    std::size_t keep_;
    std::deque<Segment> done_;
    Segment open_;
    bool open_started_ = false;
    std::int64_t open_pts_ = 0, last_pts_ = 0;
    std::uint64_t next_seq_ = 0;
    std::map<int, Reader> readers_;
    int next_reader_ = 1;
    std::atomic<std::uint64_t> pictures_{0};
    mutable std::atomic<std::int64_t> touched_ms_{0};
};

/// Serves a LiveStream over HTTP on its own threads.
class StreamServer {
  public:
    explicit StreamServer(LiveStream& s) : s_(s) {}
    ~StreamServer();
    /// Listens on `port` on every address (screens on the network fetch from
    /// here). Port 0 picks a free one; port() says which.
    bool start(std::uint16_t port, std::string* error = nullptr);
    void stop();
    std::uint16_t port() const noexcept { return port_; }

  private:
    void accept_loop();
    void serve(int fd);
    LiveStream& s_;
    int fd_ = -1;
    std::uint16_t port_ = 0;
    std::atomic<bool> stop_{false};
    std::thread th_;
    std::mutex cm_;
    std::list<std::thread> conns_;
    std::atomic<int> active_{0};
};

} // namespace playplay::cast
