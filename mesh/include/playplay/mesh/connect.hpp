// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Making the mesh easy to join, and keeping media in step across it.
//
// - Beacon: every PlayPlay box says "here I am" on the local network (a
//   small UDP broadcast every few seconds with its name, id and port, never
//   the token or any address it knows of). Another box listening sees it
//   in a Nearby list and can add it as a node in one click.
// - Join code: one string that carries a mesh's bridge, hub and token, so a
//   new box joins by pasting it into Settings instead of three fields. It
//   is as secret as the token itself.
// - Sync: folders on another node kept copied into a folder here, on a
//   timer. New files are copied in, and a file that changed is either left
//   alone (reported) or replaced with the old copy moved to the share's
//   .trash folder. A sync never deletes anything.
#pragma once

#include "playplay/mesh/mesh.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace playplay::mesh {

// --- beacon ------------------------------------------------------------------------

inline constexpr int kBeaconPort = 8898;

/// What one box says about itself.
struct Beacon {
    std::string id;      ///< stable node id
    std::string name;    ///< its name on the mesh
    int port = 8899;     ///< its mesh peer port
    std::string version; ///< OS version
    bool on_mesh = false; ///< it has a mesh token (it can give a join code)
};

/// The packet for a beacon, and reading one back (null for anything that
/// isn't a PlayPlay beacon). Packets are small JSON, at most 512 bytes.
std::string beacon_packet(const Beacon& b);
std::optional<Beacon> parse_beacon(std::string_view packet);

/// A box seen on the network.
struct Nearby {
    Beacon beacon;
    std::string address;  ///< where the packet came from
    std::int64_t seen_ms = 0;
    std::string url() const { return "http://" + address + ":" + std::to_string(beacon.port); }
};

/// Sends the beacon as a broadcast. False when the network refuses it.
bool send_beacon(const Beacon& b, int port = kBeaconPort, const std::string& to = "255.255.255.255",
                 std::string* error = nullptr);

/// Listens for beacons for `ms` milliseconds (or until `stop`) and gives
/// back each box once, newest packet wins, leaving out `skip_id` (this box).
/// Several listeners can share the port.
std::vector<Nearby> listen_beacons(int ms, const std::string& skip_id = {}, int port = kBeaconPort,
                                   const std::atomic<bool>* stop = nullptr, std::string* error = nullptr);

// --- join code ---------------------------------------------------------------------

struct JoinCode {
    std::string bridge, hub, token;
};
/// "PPMESH1-" and the bridge, hub and token, base64url. Empty if there is
/// no token to give.
std::string make_join_code(const JoinCode& j);
/// Reads a code back. Null, with a reason, if it isn't one or doesn't hold a
/// usable token and addresses.
std::optional<JoinCode> read_join_code(std::string_view code, std::string* error = nullptr);

std::string base64url(std::string_view bytes);
std::optional<std::string> unbase64url(std::string_view text);

// --- sync --------------------------------------------------------------------------

/// What one sync rule did on its last pass.
struct SyncResult {
    std::size_t seen = 0, copied = 0, same = 0, changed = 0, replaced = 0, failed = 0, filtered = 0;
    std::uint64_t bytes = 0;
    bool truncated = false; ///< the other node's listing was cut short
    std::string error;      ///< why the pass couldn't run at all
    std::vector<std::string> copied_files; ///< local paths, at most 50
};

/// Runs one pass of `rule`: lists the remote folder, and copies in every
/// file that is new here (and, with changed = replace, every file whose
/// size differs, moving the old copy to the share's .trash first). The
/// local folder must be in a writable share; it is made if missing.
/// `stop` ends the pass between files.
SyncResult sync_once(const SyncRule& rule, const std::string& token, const Shares& shares,
                     const std::atomic<bool>* stop = nullptr);

/// A remote folder's files (the peer's walk answer).
std::optional<json::Value> walk(const std::string& peer, const std::string& token, const std::string& path,
                                std::string* error = nullptr);

} // namespace playplay::mesh
