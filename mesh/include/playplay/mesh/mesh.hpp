// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The mesh: how a PlayPlay OS box joins a station group's file mesh and
// fleet list.
//
// - The peer serves the box's shares over HTTP in the file mesh's wire
//   format (browse, download with ranges, walk, chunked upload, receive),
//   so the mesh's bridge and the other peers see it as one more node.
// - The agent announces the peer to the bridge, sends an index of the
//   shares when it changes, and checks in with the fleet hub.
// - The client pulls files straight from another peer, without going
//   through the bridge.
//
// Nothing here knows any station, host or token: they all come from the
// config file, which only root can read. Remote commands are never run: a
// broadcast box takes files, not shells.
#pragma once

#include "playplay/edit/json.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace playplay::mesh {

namespace json = playplay::json;

struct Share {
    std::string name;      ///< what other nodes see
    std::string path;      ///< absolute, on this box
    bool writable = false; ///< takes uploads and transfers
};

/// Another node, named in the config so it can be reached with no bridge.
struct Node {
    std::string name;
    std::string url; ///< http://host:port
};

/// A folder on another node kept copied into a folder here.
/// `sync = NAME | PEER | REMOTE_FOLDER | LOCAL_FOLDER [| every=SECONDS]
///        [| types=mp4,mov] [| changed=keep|replace]`
struct SyncRule {
    std::string name;
    std::string peer;   ///< http://host:port
    std::string remote; ///< folder on the peer, as it names it
    std::string local;  ///< folder on this box, inside a writable share
    int every_s = 300;
    std::vector<std::string> types; ///< lower-case extensions without the dot; empty = every file
    bool replace = false; ///< a file whose size changed there: replace (old copy to .trash) or keep
};

struct Config {
    std::string node_id;   ///< stable id; empty = made from the machine id
    std::string name;      ///< the node's name on the mesh; empty = the host name
    std::string listen = "0.0.0.0";
    int port = 8899;
    std::string bridge;    ///< the file mesh's bridge, http(s)://host:port; empty = none
    std::string hub;       ///< the fleet hub, http(s)://host:port; empty = no check-in
    std::string token;     ///< the mesh's shared token; never logged or shown
    std::vector<Share> shares;
    std::vector<Node> nodes; ///< `node = NAME:http://host:port` lines
    std::string dropbox;   ///< where uploads with no target go; empty = the first writable share
    std::string spool;     ///< unfinished uploads; empty = /var/lib/playplay/mesh/spool
    std::string state;     ///< where the service writes how it is doing; empty = none
    int announce_s = 5;    ///< how often the bridge hears from us
    int index_s = 300;     ///< at most this often, and only when something changed
    int checkin_s = 3600;
    std::size_t index_cap = 50000;
    std::string version;   ///< the OS version, for the check-in
    std::string role = "playplay-os";
    std::vector<SyncRule> syncs;
    bool beacon = true;    ///< say "here I am" on the local network
    int beacon_port = 8898;
};

/// One `sync = ...` value, read; null with a reason when it can't be.
std::optional<SyncRule> parse_sync(std::string_view value, std::string* error = nullptr);
/// The rule written back as a config value.
std::string sync_line(const SyncRule& r);

/// Reads the config. `key = value` lines, `#` comments, and one
/// `share = NAME:PATH[:rw]` line per share. A file that holds a token and
/// that anyone but its owner can read is refused.
std::optional<Config> load_config(const std::string& path, std::string* error = nullptr);
std::optional<Config> parse_config(std::string_view text, std::string* error = nullptr);
/// Problems that stop the peer starting, in words; empty when it can.
std::vector<std::string> validate(const Config& c);
/// The node id and name with the empty ones filled in.
Config resolved(Config c);

// --- paths -------------------------------------------------------------------------

/// Keeps every path inside a share. A path may be absolute (as browse
/// gives it out) or "SHARE/rest". Symbolic links that lead out of a share
/// are not followed out.
class Shares {
  public:
    explicit Shares(std::vector<Share> s);
    /// The real path, if it is inside a share (and a writable one when
    /// `write`). The path need not exist yet; its parent folder must.
    std::optional<std::string> resolve(std::string_view p, bool write = false) const;
    /// The share a real path is in, or null.
    const Share* share_of(const std::string& real) const;
    const std::vector<Share>& list() const noexcept { return s_; }

  private:
    std::vector<Share> s_;
    std::vector<std::string> roots_; ///< canonical roots, same order
};

/// A relative folder made safe: no "..", no drive letters, either slash.
std::string safe_rel(std::string_view rel);
/// "name (1).ext" for a taken name; empty for conflict "skip" when taken.
std::string free_name(const std::string& path, std::string_view conflict);

// --- the index ---------------------------------------------------------------------

struct Entry {
    std::string path;
    bool dir = false;
    std::uint64_t size = 0;
    std::int64_t mtime_ms = 0;
};
/// Every file and folder in the shares, up to `cap`, folders before what is
/// in them. Hidden files are left out; links are not followed.
std::vector<Entry> scan(const Shares& s, std::size_t cap, bool* truncated = nullptr);
/// Changes when anything in the listing changes.
std::string fingerprint(const std::vector<Entry>& e);

// --- what we send ------------------------------------------------------------------

json::Value register_body(const Config& c, const Shares& s);
json::Value index_body(const std::string& agent_id, const std::vector<Entry>& e);
/// The fleet check-in: who this box is, its role and how it is doing.
json::Value checkin_body(const Config& c, const Shares& s);

// --- the peer ----------------------------------------------------------------------

struct PeerStats {
    std::atomic<std::uint64_t> requests{0}, refused{0}, bytes_out{0}, bytes_in{0};
};

class Peer {
  public:
    explicit Peer(Config c);
    ~Peer();
    Peer(const Peer&) = delete;
    Peer& operator=(const Peer&) = delete;

    /// Binds and starts answering. False (and why) when it can't.
    bool start(std::string* error = nullptr);
    void stop();
    int port() const noexcept { return port_; } ///< the bound port, after start
    const PeerStats& stats() const noexcept { return stats_; }
    /// Called with the real path after a file arrives (upload or transfer).
    void on_arrival(std::function<void(const std::string&)> f) { arrived_ = std::move(f); }

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    int port_ = 0;
    PeerStats stats_;
    std::function<void(const std::string&)> arrived_;
};

// --- the agent ---------------------------------------------------------------------

/// Sends a request and returns the answer (the real one is edit::http).
struct Call {
    std::string method, url, body;
    std::vector<std::pair<std::string, std::string>> headers;
};
struct Answer {
    int status = 0;
    std::string body, error;
};
using Sender = std::function<Answer(const Call&)>;
Answer send_http(const Call& c);

/// What the agent did last, for the console and the status command.
struct AgentState {
    std::string agent_id;      ///< what the bridge calls us
    bool bridge_ok = false, hub_ok = false;
    std::string bridge_error, hub_error;
    std::size_t indexed = 0;
    std::int64_t last_index = 0, last_checkin = 0; ///< seconds since the epoch
};

class Agent {
  public:
    Agent(Config c, Sender s = send_http);
    /// Does whatever is due at `now` (seconds). Call every second or so.
    void tick(std::int64_t now);
    const AgentState& state() const noexcept { return st_; }

  private:
    void announce();
    void index(std::int64_t now);
    void checkin(std::int64_t now);
    Config c_;
    Shares shares_;
    Sender send_;
    AgentState st_;
    std::int64_t next_announce_ = 0, next_index_ = 0, next_checkin_ = 0;
    std::string last_print_;
};

// --- the client --------------------------------------------------------------------

/// Another peer's folder listing (its `browse` answer).
std::optional<json::Value> browse(const std::string& peer, const std::string& token, const std::string& path,
                                  std::string* error = nullptr);
/// A peer's disks or shares (its `drives` answer).
std::optional<json::Value> drives(const std::string& peer, const std::string& token, std::string* error = nullptr);
/// The bridge's node list.
std::optional<json::Value> nodes(const std::string& bridge, const std::string& token, std::string* error = nullptr);

/// Copies a file from a peer straight to `local` (through a .part file, so
/// a half copy never looks finished). Picks up where an earlier .part left
/// off. `progress` gets bytes so far and the total (0 if unknown); it can
/// return false to stop.
bool pull(const std::string& peer, const std::string& token, const std::string& remote, const std::string& local,
          const std::function<bool(std::uint64_t, std::uint64_t)>& progress = {}, std::string* error = nullptr);

/// Sends a local file into a folder on a peer (its transfer-receive), as
/// `name` there. `conflict` is rename, overwrite or skip. Gives back the
/// path the peer saved it at ("" when it skipped it).
std::optional<std::string> push(const std::string& peer, const std::string& token, const std::string& local,
                                const std::string& remote_dir, const std::string& conflict = "rename",
                                const std::function<bool(std::uint64_t, std::uint64_t)>& progress = {},
                                std::string* error = nullptr);

/// Percent-encoding for a query value.
std::string url_encode(std::string_view s);
std::string url_decode(std::string_view s);

} // namespace playplay::mesh
