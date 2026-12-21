// SPDX-License-Identifier: GPL-3.0-or-later
// SubRip (.srt) captions: what Whisper writes, read back for the timeline.
#pragma once

#include "playplay/edit/project.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace playplay::edit {

/// One caption: shown from `start` to `end`, source time.
struct Cue {
    Us start = 0;
    Us end = 0;
    std::string text; ///< one line; the file's line breaks become spaces
};

/// The cues in a .srt, in time order. Blocks it can't read are skipped;
/// simple markup such as <i> and {\an8} is dropped.
std::vector<Cue> parse_srt(std::string_view text);

} // namespace playplay::edit
