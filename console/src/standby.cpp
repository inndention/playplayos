// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/console/standby.hpp"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace playplay::console {

namespace {

constexpr std::int64_t kMs = 1'000'000;
/// A console beat younger than this counts as steady.
constexpr std::int64_t kFreshNs = 250 * kMs;

std::string trim(const std::string& s) {
    const auto a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos)
        return {};
    const auto b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

} // namespace

StandbyBrain::StandbyBrain(StandbyOptions o, std::int64_t start_ns) : o_(o), start_ns_(start_ns) {
    o_.take_ms = std::clamp(o_.take_ms, 200, 60'000);
    o_.give_ms = std::clamp(o_.give_ms, 100, 60'000);
}

bool StandbyBrain::step(std::int64_t console_age_ns, std::uint64_t console_seq, bool targets, std::int64_t now_ns) {
    const bool was = sending_;
    if (!sending_) {
        // Gone: never beat since this program started watching, or stale.
        const std::int64_t gone = console_age_ns < 0 ? now_ns - start_ns_ : console_age_ns;
        if (!targets) {
            state_ = "watching (no network outputs are on)";
        } else if (gone >= std::int64_t(o_.take_ms) * kMs) {
            sending_ = true;
            ++takeovers_;
            fresh_since_ = -1;
            seen_seq_ = console_seq;
            state_ = console_age_ns < 0 ? "sending filler: the console hasn't started"
                                        : "sending filler: the console stopped " +
                                              std::to_string(console_age_ns / kMs) + " ms ago";
        } else {
            state_ = "watching";
        }
    } else if (!targets) {
        sending_ = false;
        state_ = "stopped sending: no network outputs are on";
    } else {
        // Back when it beats steadily (fresh, and counting up) for give_ms.
        if (console_age_ns < 0 || console_age_ns >= kFreshNs) {
            fresh_since_ = -1;
        } else if (fresh_since_ < 0) {
            fresh_since_ = now_ns;
            seen_seq_ = console_seq;
        } else if (now_ns - fresh_since_ >= std::int64_t(o_.give_ms) * kMs && console_seq != seen_seq_) {
            sending_ = false;
            state_ = "gave the outputs back to the console";
        }
    }
    if (sending_ != was)
        changed_ = true;
    return sending_;
}

bool StandbyBrain::take_changed() noexcept {
    const bool c = changed_;
    changed_ = false;
    return c;
}

std::vector<StandbyTarget> standby_targets(const std::string& io_conf) {
    std::vector<StandbyTarget> out;
    std::ifstream f(io_conf);
    std::string line;
    while (std::getline(f, line)) {
        const std::string t = trim(line);
        const auto eq = t.find('=');
        if (t.empty() || t[0] == '#' || eq == std::string::npos || trim(t.substr(0, eq)) != "output")
            continue;
        // output = NAME | KIND | TARGET | KBPS | on/off
        std::vector<std::string> p;
        std::istringstream in(t.substr(eq + 1));
        std::string part;
        while (std::getline(in, part, '|'))
            p.push_back(trim(part));
        if (p.size() != 5 || p[0].empty() || p[1] != "udp" || p[4] != "on" || p[2].empty())
            continue;
        out.push_back({p[0], p[2], std::clamp(std::atoi(p[3].c_str()), 500, 50'000)});
    }
    return out;
}

} // namespace playplay::console
