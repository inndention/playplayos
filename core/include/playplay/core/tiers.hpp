// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// CPU plan and thread tiers: the air path gets whole cores to itself, and
// everything else (the system, the operator's windows, renders, file moves)
// shares the rest in a fixed order of importance.
//
// The plan is worked out per machine at boot by playplay-tune, which fences
// the system's own services off the air cores and hands the air cores to
// PlayPlay in PLAYPLAY_AIR_CPUS. Inside PlayPlay, each thread says which tier
// it belongs to as it starts:
//
//   Air         the frame clock, program out, the encoder and CG playout:
//               the air cores, real-time priority when the box allows it
//   Ui          windows, web pages, casting, device scans: shared cores
//   Work        renders, Star Edit and Spot Lab jobs: shared cores, batch
//   Background  file moves, mesh sync, cleaning up: shared cores, idle only
//
// A thread on the air tier never hands its priority to a thread it starts
// (the kernel resets it), and every other tier moves its thread off the air
// cores, so a render started from the engine can never take air time.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace playplay::core {

/// A CPU list as Linux writes it ("0-3,8,10-11").
std::vector<std::uint32_t> parse_cpu_list(const std::string& s);
std::string format_cpu_list(const std::vector<std::uint32_t>& cpus);
/// A CPU mask as /proc/irq and the workqueue files take it ("f", "ff,ffffffff").
std::string format_cpu_mask(const std::vector<std::uint32_t>& cpus);

/// One online CPU and the physical core it belongs to.
struct Cpu {
    std::uint32_t id = 0;
    std::uint32_t package = 0;
    std::uint32_t core = 0;
};

/// The machine's online CPUs, read from `sys` (normally
/// /sys/devices/system/cpu). Empty when it can't be read.
std::vector<Cpu> read_topology(const std::string& sys = "/sys/devices/system/cpu");

/// Which CPUs do what. `air` empty means nothing is set aside: every tier
/// shares every CPU and only priorities differ.
struct CpuPlan {
    std::vector<std::uint32_t> all;          ///< every online CPU
    std::vector<std::uint32_t> housekeeping; ///< interrupts and the system's own work
    std::vector<std::uint32_t> air;          ///< PlayPlay's air path only
    std::vector<std::uint32_t> shared;       ///< everything that is not air
    std::uint32_t physical_cores = 0;
    std::string why; ///< one line on how the plan was chosen
};

/// The plan for a machine. Whole physical cores go to the air path (both
/// hyperthreads of a core, so nothing else runs beside it), never the first
/// core, which keeps the system's interrupts:
///   1-2 cores: nothing set aside;  3: one core;  4-7: two;
///   8 and up: a quarter, at most eight.
/// `air_override` ("2-3", from /etc/playplay/cpus.conf) is used instead when
/// it names online CPUs and leaves at least one for everything else.
CpuPlan plan_cpus(const std::vector<Cpu>& topology, const std::string& air_override = {});

/// No CPUs set aside: every tier shares every CPU.
CpuPlan shared_plan(const std::vector<Cpu>& topology);

/// The plan as JSON, for the health window and `pp`.
std::string plan_json(const CpuPlan& plan);

enum class Tier { Air, Ui, Work, Background };
const char* tier_name(Tier t) noexcept;

/// This process's plan: PLAYPLAY_AIR_CPUS from playplay-tune when set (and
/// still online), else nothing set aside. Read once.
const CpuPlan& process_plan();

/// What setting a thread's tier did.
struct TierResult {
    bool pinned = false;   ///< the thread's CPUs were set
    bool realtime = false; ///< Air only: running SCHED_FIFO
    int nice = 0;
    std::string note; ///< why something was skipped (no air cores, no rights)
};

/// Put the calling thread on its tier with `plan` (normally process_plan()).
/// Never fails: what the box doesn't allow is left out and said in `note`.
TierResult set_thread_tier(Tier t, const CpuPlan& plan);
inline TierResult set_thread_tier(Tier t) { return set_thread_tier(t, process_plan()); }

/// The real-time priority air threads ask for (SCHED_FIFO): below the RT
/// kernel's interrupt threads at 50, so devices are still served, and above
/// every ordinary thread.
inline constexpr int kAirPriority = 45;

} // namespace playplay::core
