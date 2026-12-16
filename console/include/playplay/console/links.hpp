// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Linked boxes: one PlayPlay box using another's actions over the station's
// network, so one box can watch, run or take over another's channel, build
// multiviewers from other boxes' programs, and copy or follow playlists.
//
// Linking is done once, in Settings, on both boxes. The box being linked to
// shows a pairing code (16 letters and digits, about 80 bits) for two
// minutes; the operator types it on the other box with that box's address.
// Both sides prove they know the code without sending it, and both work out
// the same 256-bit secret from it and two random numbers. Three wrong tries
// spend the code. After that the code is worthless and every call is signed:
// HMAC-SHA256 over the method, path, time, a one-time number and the body,
// answered with a signed reply. A call more than a minute off this box's
// clock, or a one-time number seen before, is refused. Calls are not
// encrypted (they are plain HTTP on the station's network), so no action
// ever carries a secret; signing stops anyone else making or changing them.
//
// What a linked box may do here is this box's choice, per box:
//   Watch - actions that only look (Risk::Read)
//   Run   - those, and changes that aren't on air (Risk::Change)
//   Air   - those, and changes to what goes out (Risk::OnAir)
// Nothing over a link can trash, overwrite or forget (Risk::Remove), use
// plumbing for the operator, or change the links themselves. A new link
// starts at Watch. Links, levels and forgetting a box are only in Settings.
//
// The server is its own small web server on its own port, off until the
// operator turns it on, and it answers only addresses on the local network.
#pragma once

#include "playplay/console/actions.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace playplay::console {

enum class LinkLevel : std::uint8_t { Watch, Run, Air };
const char* to_string(LinkLevel l) noexcept;
bool parse_link_level(const std::string& s, LinkLevel& out) noexcept;
/// What a linked box at `level` may call here.
bool link_allows(LinkLevel level, Risk risk) noexcept;

/// A box that may call this one.
struct LinkPeer {
    std::string name;
    LinkLevel level = LinkLevel::Watch;
    std::string secret; ///< 64 hex digits
};

/// A box this one can call.
struct LinkTarget {
    std::string name;
    std::string address; ///< "192.0.2.10:8092"
    std::string secret;
};

/// A box name a link will take: 1 to 40 letters, digits, spaces, dots,
/// dashes or underscores.
bool link_name_ok(const std::string& name) noexcept;
/// "a.b.c.d:port" (port 1 to 65535).
bool link_address_ok(const std::string& address) noexcept;

/// The links this box keeps, in one owner-only file. Safe from any thread.
class LinkBook {
  public:
    explicit LinkBook(std::string path);
    const std::string& path() const noexcept { return path_; }
    /// Reads the file (a file others can read is refused, and a missing one
    /// is an empty book).
    bool load(std::string* error = nullptr);
    bool save(std::string* error = nullptr) const;

    std::vector<LinkPeer> peers() const;
    std::vector<LinkTarget> targets() const;
    bool find_peer(const std::string& name, LinkPeer& out) const;
    bool find_target(const std::string& name, LinkTarget& out) const;
    /// Adds or replaces (by name). Each saves the file.
    bool put_peer(const LinkPeer& p, std::string* error = nullptr);
    bool put_target(const LinkTarget& t, std::string* error = nullptr);
    bool set_level(const std::string& peer, LinkLevel level, std::string* error = nullptr);
    bool forget_peer(const std::string& name, std::string* error = nullptr);
    bool forget_target(const std::string& name, std::string* error = nullptr);

  private:
    bool save_locked(std::string* error) const;
    std::string path_;
    mutable std::mutex m_;
    std::vector<LinkPeer> peers_;
    std::vector<LinkTarget> targets_;
};

/// A fresh pairing code, "ABCD-EFGH-JKLM-NPQR" (no 0, 1, I or O).
std::string make_pair_code();
/// The code as typed, upper-cased with spaces and dashes taken out; "" if it
/// isn't 16 characters of the code's alphabet.
std::string normal_pair_code(const std::string& typed);

/// The signature on a call and on its reply.
std::string link_call_sig(const std::string& secret, const std::string& method, const std::string& path,
                          const std::string& time, const std::string& nonce, const std::string& body);
std::string link_reply_sig(const std::string& secret, const std::string& nonce, const std::string& body);

/// The serving side.
class LinkServer {
  public:
    struct Options {
        std::string listen = "0.0.0.0:8092";
        bool lan_only = true;
        /// Milliseconds since the epoch (tests set their own).
        std::function<std::int64_t()> clock;
    };
    LinkServer(LinkBook& book, Actions& actions, std::string self_name, Options opt);
    ~LinkServer();
    LinkServer(const LinkServer&) = delete;
    LinkServer& operator=(const LinkServer&) = delete;

    bool start(std::string* error = nullptr);
    void stop();
    bool running() const noexcept;
    const Options& options() const noexcept { return opt_; }
    void set_name(std::string name);

    /// Opens pairing for two minutes and returns the code to show.
    std::string open_pairing();
    void close_pairing();
    /// The code while it's open ("" otherwise) and when it closes.
    std::string pairing_code() const;
    std::int64_t pairing_until_ms() const;

    /// One request in, one response out (exposed for tests). `ipv4` is the
    /// caller's address in host order.
    std::string handle(const std::string& request, std::uint32_t ipv4);

    /// New links, refused calls and spent codes, for the tray's alerts.
    struct Note {
        std::string level, text;
    };
    std::vector<Note> take_notes();

  private:
    struct Impl;
    std::unique_ptr<Impl> d_;
    LinkBook& book_;
    Actions& actions_;
    Options opt_;
};

/// The calling side. `send` carries one raw HTTP request to an address and
/// brings back the raw response; the default opens a TCP connection.
using LinkSend =
    std::function<bool(const std::string& address, const std::string& request, std::string& response, std::string& error)>;

class LinkClient {
  public:
    LinkClient(LinkBook& book, std::string self_name, LinkSend send = {},
               std::function<std::int64_t()> clock = {});
    void set_name(std::string name);
    /// Pairs with the box at `address` using the code it shows. On success
    /// the box is in the book and `name` is what it calls itself.
    bool pair(const std::string& address, const std::string& code, std::string& name, std::string& error);
    /// Runs `action` on a linked box. `read_only` asks the other box to
    /// refuse anything but looking, whatever level it gave this box.
    ActionResult call(const std::string& box, const std::string& action, const json::Value& args,
                      bool read_only = false);
    /// The other box's name and whether it's pairing (unsigned).
    bool info(const std::string& address, json::Value& out, std::string& error);

  private:
    bool exchange(const std::string& address, const std::string& method, const std::string& path,
                  const std::string& body, const std::vector<std::pair<std::string, std::string>>& headers, int& code,
                  std::string& out_body, std::string& out_head, std::string& error);
    LinkBook& book_;
    std::string self_;
    mutable std::mutex m_;
    LinkSend send_;
    std::function<std::int64_t()> clock_;
};

/// Link calls and pairing on a worker thread of their own, so the console's
/// loop (the frame clock) never waits for another box. Results are picked up
/// with take_done() and kept a while for status().
class LinkJobs {
  public:
    explicit LinkJobs(LinkClient& client);
    ~LinkJobs(); ///< waits for the call in flight (at most its timeouts)
    LinkJobs(const LinkJobs&) = delete;
    LinkJobs& operator=(const LinkJobs&) = delete;

    /// Queues a call; 0 when the queue is full.
    std::uint64_t call(const std::string& box, const std::string& action, const json::Value& args, bool read_only);
    /// Queues pairing with the box at `address`; 0 when the queue is full.
    std::uint64_t pair(const std::string& address, const std::string& code);

    struct Done {
        std::uint64_t id = 0;
        std::string kind; ///< "call" or "pair"
        std::string box;  ///< for a pairing: the other box's name once linked
        std::string action;
        ActionResult result;
        /// Wall-clock epoch ms when the call was sent and its answer came,
        /// so a caller can line clocks up with the other box.
        std::int64_t sent_ms = 0, answered_ms = 0;
    };
    /// Jobs finished since the last call.
    std::vector<Done> take_done();
    /// {"job", "state": "waiting"|"running"|"done"|"unknown", and for a
    /// finished job "ok", "result" or "error"}.
    json::Value status(std::uint64_t id) const;
    /// Blocks until the queue is empty and nothing is running (tests).
    void drain();

  private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};

/// The plain TCP sender LinkClient uses by default (10-second timeouts).
bool link_send_tcp(const std::string& address, const std::string& request, std::string& response,
                   std::string& error);

} // namespace playplay::console
