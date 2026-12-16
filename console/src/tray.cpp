// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/console/tray.hpp"

#include <sys/statvfs.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace playplay::console {

namespace {

std::string read_small(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return {};
    std::string out(4096, '\0');
    in.read(out.data(), std::streamsize(out.size()));
    out.resize(std::size_t(in.gcount()));
    return out;
}

} // namespace

std::optional<CpuTimes> parse_cpu_times(std::string_view proc_stat) {
    // "cpu  user nice system idle iowait irq softirq steal guest guest_nice"
    if (proc_stat.substr(0, 4) != "cpu ")
        return std::nullopt;
    const auto eol = proc_stat.find('\n');
    std::istringstream in(std::string(proc_stat.substr(4, eol == std::string_view::npos ? std::string_view::npos : eol - 4)));
    std::uint64_t v[10] = {};
    int n = 0;
    while (n < 10 && in >> v[n])
        ++n;
    if (n < 4)
        return std::nullopt;
    CpuTimes t;
    // guest and guest_nice are already counted in user and nice.
    for (int i = 0; i < std::min(n, 8); ++i)
        t.total += v[i];
    t.idle = v[3] + (n > 4 ? v[4] : 0);
    return t;
}

int busy_pct(const CpuTimes& before, const CpuTimes& after) noexcept {
    if (after.total <= before.total || after.idle < before.idle)
        return -1;
    const std::uint64_t dt = after.total - before.total;
    const std::uint64_t di = after.idle - before.idle;
    if (di > dt)
        return -1;
    return int((dt - di) * 100 / dt);
}

int gpu_busy_pct(const std::string& drm_root) {
    int best = -1;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(drm_root, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        // card0, card1 ... (not the card0-HDMI-A-1 connectors)
        if (name.rfind("card", 0) != 0 || name.find('-') != std::string::npos)
            continue;
        const std::string t = read_small(it->path().string() + "/device/gpu_busy_percent");
        int v = -1;
        if (!t.empty() && std::sscanf(t.c_str(), "%d", &v) == 1 && v >= 0 && v <= 100)
            best = std::max(best, v);
    }
    return best;
}

int mem_used_pct(std::string_view meminfo) {
    std::istringstream in{std::string(meminfo)};
    std::string key, unit;
    long long kb = 0, total = -1, avail = -1;
    std::string line;
    while (std::getline(in, line)) {
        std::istringstream l(line);
        if (!(l >> key >> kb))
            continue;
        if (key == "MemTotal:")
            total = kb;
        else if (key == "MemAvailable:")
            avail = kb;
    }
    if (total <= 0 || avail < 0 || avail > total)
        return -1;
    return int((total - avail) * 100 / total);
}

int disk_used_pct(const std::string& path) {
    struct statvfs sv{};
    if (path.empty() || statvfs(path.c_str(), &sv) != 0 || sv.f_blocks == 0)
        return -1;
    const unsigned long long used = sv.f_blocks - sv.f_bfree;
    const unsigned long long usable = used + sv.f_bavail;
    if (usable == 0)
        return -1;
    return int((used * 100 + usable - 1) / usable);
}

std::string clock_text(const std::tm& t, bool h24, bool seconds) {
    char out[32];
    if (h24) {
        if (seconds)
            std::snprintf(out, sizeof out, "%02d:%02d:%02d", t.tm_hour, t.tm_min, t.tm_sec);
        else
            std::snprintf(out, sizeof out, "%02d:%02d", t.tm_hour, t.tm_min);
    } else {
        const int h = t.tm_hour % 12 == 0 ? 12 : t.tm_hour % 12;
        const char* ap = t.tm_hour < 12 ? "AM" : "PM";
        if (seconds)
            std::snprintf(out, sizeof out, "%d:%02d:%02d %s", h, t.tm_min, t.tm_sec, ap);
        else
            std::snprintf(out, sizeof out, "%d:%02d %s", h, t.tm_min, ap);
    }
    return out;
}

std::string date_text(const std::tm& t) {
    static const char* const days[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    static const char* const months[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                         "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    char out[32];
    std::snprintf(out, sizeof out, "%s %s %d", days[(t.tm_wday % 7 + 7) % 7], months[(t.tm_mon % 12 + 12) % 12],
                  t.tm_mday);
    return out;
}

void LoadMeter::sample() {
    if (auto now = parse_cpu_times(read_small("/proc/stat"))) {
        if (last_)
            cpu_ = busy_pct(*last_, *now);
        last_ = now;
    }
    gpu_ = gpu_busy_pct();
    mem_ = mem_used_pct(read_small("/proc/meminfo"));
}

} // namespace playplay::console
