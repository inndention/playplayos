// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/console/handover.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace playplay::console {

ScreenHandover::Step ScreenHandover::request(std::int64_t now_ms) {
    if (state_ != State::Owned)
        return Step::None;
    state_ = State::Handing;
    since_ = now_ms;
    return Step::Release;
}

ScreenHandover::Step ScreenHandover::tick(int vt, std::int64_t now_ms) {
    switch (state_) {
    case State::Owned:
        // Someone switched terminals (Ctrl+Alt+F2): let the other side have it.
        if (vt > 0 && vt != home_) {
            state_ = State::Away;
            return Step::Release;
        }
        return Step::None;
    case State::Handing:
        if (vt > 0 && vt != home_) {
            state_ = State::Away;
            return Step::None;
        }
        if (now_ms - since_ >= give_up_ms_) {
            state_ = State::Owned;
            gave_up_ = true;
            return Step::Retake;
        }
        return Step::None;
    case State::Away:
        if (vt == home_) {
            state_ = State::Owned;
            return Step::Retake;
        }
        return Step::None;
    }
    return Step::None;
}

int active_vt(const std::string& path) {
    std::FILE* f = std::fopen(path.c_str(), "re");
    if (!f)
        return 0;
    char buf[32] = {};
    const std::size_t n = std::fread(buf, 1, sizeof buf - 1, f);
    std::fclose(f);
    buf[n] = 0;
    if (std::strncmp(buf, "tty", 3) != 0)
        return 0;
    char* end = nullptr;
    const long v = std::strtol(buf + 3, &end, 10);
    if (end == buf + 3 || v <= 0 || v > 63)
        return 0;
    return int(v);
}

} // namespace playplay::console
