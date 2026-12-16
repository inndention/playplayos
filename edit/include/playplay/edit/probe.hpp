// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// How long a media file runs, read from its own headers: MP4, MOV and M4A
// (the movie header), WAV (the byte rate and the data size), and MPEG
// transport streams (the first and last clock reference). Nothing is
// decoded, so it is quick even on long files over the network.
#pragma once

#include <cstdint>
#include <string>

namespace playplay::edit {

struct Probe {
    std::int64_t length_ms = 0; ///< 0 when it couldn't be told
    std::string container;      ///< "mp4", "wav", "ts", or "" when unknown
};

/// Reads the headers of the file at `path`.
Probe probe_media(const std::string& path);

/// What kind of file a name looks like: "folder" is never returned here;
/// "video", "audio", "image", "text", "project" or "other".
std::string media_kind(const std::string& name);

} // namespace playplay::edit
