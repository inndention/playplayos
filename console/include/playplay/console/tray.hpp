// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// What the taskbar tray shows: the clock, and how busy the CPU, the GPU,
// memory and the disks are. Reading is cheap (a few small files in /proc and
// /sys), so the desktop samples once a second on the console thread.
#pragma once
#include <cstdint>
#include <ctime>
#include <optional>
#include <string>
#include <string_view>

namespace playplay::console {

/// The first "cpu" line of /proc/stat: time spent idle (idle + iowait) and
/// in total, in clock ticks.
struct CpuTimes {
    std::uint64_t idle = 0, total = 0;
};
std::optional<CpuTimes> parse_cpu_times(std::string_view proc_stat);
/// Percent busy between two readings (0 to 100), or -1 if they make no sense.
int busy_pct(const CpuTimes& before, const CpuTimes& after) noexcept;

/// The busiest GPU that says how busy it is (amdgpu and others that give
/// device/gpu_busy_percent under `drm_root`), 0 to 100; -1 when none does.
int gpu_busy_pct(const std::string& drm_root = "/sys/class/drm");

/// Memory in use (MemTotal less MemAvailable) from /proc/meminfo text, 0 to
/// 100; -1 if it can't tell.
int mem_used_pct(std::string_view meminfo);

/// How full the file system holding `path` is, 0 to 100; -1 if unknown.
/// Counts the space reserved for root as used, as df does.
int disk_used_pct(const std::string& path);

/// The tray clock: "14:05:09", "14:05", "2:05:09 PM" or "2:05 PM".
std::string clock_text(const std::tm& t, bool h24, bool seconds);
/// "Wed Dec 16".
std::string date_text(const std::tm& t);

/// Samples the CPU, GPU and memory; call sample() about once a second.
class LoadMeter {
  public:
    void sample();
    int cpu() const noexcept { return cpu_; }
    int gpu() const noexcept { return gpu_; }
    int mem() const noexcept { return mem_; }

  private:
    std::optional<CpuTimes> last_;
    int cpu_ = -1, gpu_ = -1, mem_ = -1;
};

} // namespace playplay::console
