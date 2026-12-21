// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The aircheck: a rolling recording of what went to air. The program is
// written as MPEG-TS in pieces of about a minute, each starting at a key
// picture (the PAT in front of it), so every piece plays on its own. Pieces
// older than the keep time are deleted, oldest first, and so are the oldest
// pieces when the folder grows past its size cap or the disk runs short.
//
// Only files this ring made are ever deleted: names of the exact form
// aircheck-YYYYMMDDTHHMMSSZ.ts (UTC), regular files, in its own folder.
//
// save() joins the pieces that cover a stretch of time into one file, for
// a complaint, a sponsor or the log. It works in whole pieces, so a saved
// clip can start up to a piece early and end up to a piece late.
#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace playplay::console {

struct AircheckConfig {
    bool on = true;
    int keep_h = 24;           ///< hours kept (1 to 2160, 90 days)
    int segment_s = 60;        ///< seconds in a piece (10 to 600)
    double max_gb = 50;        ///< the folder's cap, in GB (0.1 to 100000)
    double min_free_gb = 2;    ///< the disk keeps at least this free (0 to 1000)
    int kbps = 4000;           ///< H.264 rate when no output has set one (500 to 50000)
};

struct AircheckPiece {
    std::string path;
    std::int64_t start = 0; ///< Unix seconds, from its name
    std::int64_t end = 0;   ///< Unix seconds: when it was last written
    std::uint64_t bytes = 0;
    bool open = false;      ///< being written now
};

/// A piece's name for a start time, and the start time from a name (false
/// if the name isn't one of ours).
std::string aircheck_name(std::int64_t start);
bool aircheck_parse(const std::string& name, std::int64_t* start);

class AircheckRing {
  public:
    explicit AircheckRing(std::string dir);
    ~AircheckRing();
    AircheckRing(const AircheckRing&) = delete;
    AircheckRing& operator=(const AircheckRing&) = delete;

    void configure(int segment_s, int keep_h, std::uint64_t max_bytes, std::uint64_t min_free_bytes);

    /// TS bytes, whole 188-byte packets, in order. A new piece starts at the
    /// first PAT once the open one is `segment_s` old. False if the disk
    /// refused (the reason in *error); the ring then starts a new piece at
    /// the next PAT.
    bool write(std::span<const std::uint8_t> ts, std::int64_t now, std::string* error = nullptr);
    /// Finishes the open piece (recording stopped).
    void close();

    /// Deletes what is past the keep time, over the cap, or needed to keep
    /// the disk's free space. Returns how many pieces went, and in
    /// *for_space how many of those went for size or free space.
    std::size_t prune(std::int64_t now, std::size_t* for_space = nullptr);

    /// Every piece in the folder, oldest first.
    std::vector<AircheckPiece> pieces() const;

    /// Joins the pieces that overlap [from, to) into `dest` (which must not
    /// exist yet). False with a reason when nothing covers that time.
    bool save(std::int64_t from, std::int64_t to, const std::string& dest, std::string* error) const;
    /// The same from a list taken earlier (so the copy needn't hold a lock).
    static bool join(const std::vector<AircheckPiece>& all, std::int64_t from, std::int64_t to,
                     const std::string& dest, std::string* error);

    const std::string& dir() const noexcept { return dir_; }

    /// Free bytes on the folder's disk (0 if it can't be read).
    std::uint64_t disk_free() const;

  private:
    bool open_piece(std::int64_t now, std::string* error);

    std::string dir_;
    int segment_s_ = 60, keep_h_ = 24;
    std::uint64_t max_bytes_ = 0, min_free_ = 0;
    int fd_ = -1;
    std::string open_path_;
    std::int64_t open_start_ = 0;
    bool started_ = false; ///< the open piece has its first PAT
};

} // namespace playplay::console
