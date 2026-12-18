// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The console's own settings and the files that hold secrets. Everything
// lives in the state folder (the service's /var/lib/playplay, or
// ~/.config/playplay when run by hand). Files that hold a key or a token are
// written whole, mode 600, and only read back when nobody else can read
// them; their values are never logged.
#pragma once

#include <string>

namespace playplay::console {

/// The state folder: $STATE_DIRECTORY, else $XDG_CONFIG_HOME/playplay, else
/// ~/.config/playplay. Made (mode 700) if missing.
std::string state_dir();

/// Writes `text` to `path` through a temporary file, mode 600, then renames
/// it into place. False (and why) when that fails.
bool write_private(const std::string& path, const std::string& text, std::string* error = nullptr);
/// Reads a file only if it is a regular file this user owns and nobody else
/// can read. Empty when it isn't.
std::string read_private(const std::string& path);

/// Sets `key = value` in a `key = value` file, keeping its other lines and
/// comments; an empty value takes the line out. The file is written mode 600.
bool set_conf_value(const std::string& path, const std::string& key, const std::string& value,
                    std::string* error = nullptr);
/// Adds a `key = value` line for a key that may appear many times (a mesh
/// node, a sync rule), unless the same line is already there.
bool add_conf_line(const std::string& path, const std::string& key, const std::string& value,
                   std::string* error = nullptr);
/// The value of `key` in such a file ("" when absent). Reads private files only
/// when `secret` is set.
std::string conf_value(const std::string& path, const std::string& key, bool secret = false);

/// The API token: read from `path`, or made (32 random bytes, hex) and saved
/// there the first time. Empty if neither works.
std::string api_token(const std::string& path, bool make_new = false);
/// Compares two secrets in time that doesn't depend on where they differ.
bool same_secret(const std::string& a, const std::string& b) noexcept;
/// The last four characters behind dots ("••••1a2b"), or "not set".
std::string masked(const std::string& secret);

struct ConsoleSettings {
    bool clock_24h = true;
    bool clock_seconds = true;
    bool clock_date = true;
    /// The assistant may run on-air and remove actions without asking.
    bool ai_on_air = false;
    bool ai_remove = false;
    std::string ai_route = "sonnet";
    /// Where the control page and the API listen (read at start-up).
    std::string api_listen = "127.0.0.1:8080";
    /// Remote desktop in a browser (needs its password set).
    bool remote = false;
    std::string remote_listen = "0.0.0.0:8091";
    int remote_fps = 15;
    /// Other PlayPlay boxes may link to this one (see links.hpp).
    bool link_server = false;
    std::string link_listen = "0.0.0.0:8092";
    /// Alerts: warn when the CPU stays above this, or a disk has less free.
    int cpu_alert_pct = 90;
    int disk_alert_pct = 92;
    /// Self-healing: filler goes to air when program has no signal, is
    /// black or is frozen for this many seconds (0 = don't watch for it),
    /// and comes off after program is clean for heal_recover_s.
    bool heal = true;
    int heal_nosignal_s = 2;
    int heal_black_s = 8;
    int heal_freeze_s = 0;
    int heal_recover_s = 3;
    std::string heal_text = "We'll be right back";
    /// The aircheck: a rolling recording of program, kept aircheck_keep_h
    /// hours, held under aircheck_max_gb and keeping aircheck_min_free_gb
    /// free on its disk.
    bool aircheck = true;
    int aircheck_keep_h = 24;
    int aircheck_segment_s = 60;
    double aircheck_max_gb = 50;
    double aircheck_min_free_gb = 2;
    int aircheck_kbps = 4000;
    /// Windows file sharing (Samba): the media folder as \\box\Media.
    /// Off until turned on in Settings with a password set.
    bool share = false;
    /// On Air follows the schedule by itself (a schedule file has to be set).
    bool playout_follow = true;
    /// The linked box whose channel this one mirrors (playout.mirror); empty: none.
    std::string playout_mirror;
    /// How renders resize pictures (one of edit::render::scalers()).
    std::string render_scaler = "bicubic";
    /// The frame rate renders go out at (empty: as the timeline or file is)
    /// and how they change it (one of edit::render::retimers()).
    std::string render_rate;
    std::string render_retime = "motion";
    /// The Whisper model file captions use; empty picks the best installed.
    std::string whisper_model;

    static ConsoleSettings load(const std::string& path);
    bool save(const std::string& path, std::string* error = nullptr) const;
};

/// A Whisper model file's name as settings keep it: ggml-base.en.bin and
/// the like (no folders).
bool whisper_file_ok(const std::string& name);

/// A password stored as PBKDF2-HMAC-SHA256 ("pbkdf2-sha256$ROUNDS$SALT$HASH",
/// hex). check_password() compares in constant time.
std::string hash_password(const std::string& password);
bool check_password(const std::string& password, const std::string& stored);
/// SHA-256 of `data`, hex.
std::string sha256_hex(const std::string& data);
/// HMAC-SHA256 of `msg` under `key`, hex.
std::string hmac_sha256_hex(const std::string& key, const std::string& msg);
/// `bytes` random bytes from the kernel, hex (empty if it can't).
std::string random_hex(std::size_t bytes);

} // namespace playplay::console
