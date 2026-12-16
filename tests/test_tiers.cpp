// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The CPU plan for machines of every size, and thread tiers on this one.
#include "check.hpp"
#include "playplay/core/tiers.hpp"

#include <pthread.h>
#include <sched.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

using namespace playplay::core;

namespace {

/// A machine of `cores` physical cores with `threads` CPUs each, numbered the
/// way Linux usually does: first hyperthreads 0..cores-1, then their siblings.
std::vector<Cpu> machine(std::uint32_t cores, std::uint32_t threads = 1) {
    std::vector<Cpu> m;
    for (std::uint32_t t = 0; t < threads; ++t)
        for (std::uint32_t c = 0; c < cores; ++c)
            m.push_back({t * cores + c, 0, c});
    return m;
}

std::string list(const std::vector<std::uint32_t>& v) { return format_cpu_list(v); }

std::vector<std::uint32_t> my_cpus() {
    cpu_set_t set;
    CPU_ZERO(&set);
    std::vector<std::uint32_t> out;
    if (::pthread_getaffinity_np(::pthread_self(), sizeof set, &set) == 0)
        for (std::uint32_t i = 0; i < CPU_SETSIZE; ++i)
            if (CPU_ISSET(i, &set))
                out.push_back(i);
    return out;
}

void lists() {
    CHECK(list(parse_cpu_list("0-3,8,10-11\n")) == "0-3,8,10-11");
    CHECK(list(parse_cpu_list("5,1,2,3")) == "1-3,5");
    CHECK(parse_cpu_list("").empty());
    CHECK(parse_cpu_list("3-1").empty());
    CHECK(parse_cpu_list("a").empty());
    CHECK(parse_cpu_list("1,x").empty());
    CHECK(parse_cpu_list("0-99999").empty());
    CHECK(format_cpu_list({}).empty());
    CHECK(format_cpu_mask({0, 1}) == "3");
    CHECK(format_cpu_mask({0, 4, 5}) == "31");
    CHECK(format_cpu_mask({}) == "0");
    CHECK(format_cpu_mask({0, 32}) == "1,00000001");
    CHECK(format_cpu_mask({35, 1}) == "8,00000002");
}

void plans() {
    // Too small to set anything aside.
    for (std::uint32_t n : {1u, 2u}) {
        const CpuPlan p = plan_cpus(machine(n, 2));
        CHECK(p.air.empty());
        CHECK(p.shared == p.all && p.all.size() == n * 2);
        CHECK(p.why.rfind(std::to_string(n), 0) == 0 && p.why.find("too few") != std::string::npos);
    }
    // Three cores: one for air, never the first.
    CpuPlan p = plan_cpus(machine(3));
    CHECK(list(p.air) == "2" && list(p.shared) == "0-1" && list(p.housekeeping) == "0");
    CHECK(p.why == "1 of 3 cores for the air path");
    // Four cores, the pilot VM's shape doubled: two for air.
    p = plan_cpus(machine(4));
    CHECK(list(p.air) == "2-3" && list(p.shared) == "0-1" && list(p.housekeeping) == "0");
    CHECK(p.physical_cores == 4);
    // Eight cores with hyperthreads: both threads of a core go together.
    p = plan_cpus(machine(8, 2));
    CHECK(list(p.air) == "6-7,14-15");
    CHECK(list(p.housekeeping) == "0,8");
    CHECK(list(p.shared) == "0-5,8-13");
    // Hyperthread siblings numbered side by side.
    std::vector<Cpu> paired;
    for (std::uint32_t i = 0; i < 8; ++i)
        paired.push_back({i, 0, i / 2});
    p = plan_cpus(paired);
    CHECK(p.physical_cores == 4 && list(p.air) == "4-7" && list(p.housekeeping) == "0-1");
    // Big boxes: a quarter, two cores for housekeeping, at most eight on air.
    p = plan_cpus(machine(16));
    CHECK(list(p.air) == "12-15" && list(p.housekeeping) == "0-1");
    p = plan_cpus(machine(64));
    CHECK(p.air.size() == 8 && list(p.air) == "56-63");
    // Two sockets: core ids repeat per package.
    std::vector<Cpu> two;
    for (std::uint32_t pk = 0; pk < 2; ++pk)
        for (std::uint32_t c = 0; c < 4; ++c)
            two.push_back({pk * 4 + c, pk, c});
    p = plan_cpus(two);
    CHECK(p.physical_cores == 8 && list(p.air) == "6-7");

    // The machine's own setting wins when it fits.
    p = plan_cpus(machine(8), "1,3");
    CHECK(list(p.air) == "1,3" && list(p.shared) == "0,2,4-7" && list(p.housekeeping) == "0");
    CHECK(p.why.find("machine's settings") != std::string::npos);
    p = plan_cpus(machine(4), "0");
    CHECK(list(p.air) == "0" && list(p.housekeeping) == "1");
    // ... and is ignored when it doesn't.
    p = plan_cpus(machine(4), "2-9");
    CHECK(list(p.air) == "2-3" && p.why.find("don't fit") != std::string::npos);
    p = plan_cpus(machine(4), "0-3");
    CHECK(list(p.air) == "2-3");
    p = plan_cpus(machine(4), "junk");
    CHECK(list(p.air) == "2-3");

    // Nothing readable.
    p = plan_cpus({});
    CHECK(p.all.empty() && p.air.empty() && p.why.find("could not") != std::string::npos);

    const std::string j = plan_json(plan_cpus(machine(4)));
    CHECK(j.find("\"air\":\"2-3\"") != std::string::npos && j.find("\"physical_cores\":4") != std::string::npos);
}

void topology() {
    char dir[] = "/tmp/pp-tiers-XXXXXX";
    CHECK(::mkdtemp(dir) != nullptr);
    const std::string root = dir;
    auto put = [](const std::string& path, const std::string& text) {
        std::ofstream(path) << text << "\n";
    };
    put(root + "/online", "0-3");
    for (int i = 0; i < 4; ++i) {
        const std::string t = root + "/cpu" + std::to_string(i) + "/topology";
        ::mkdir((root + "/cpu" + std::to_string(i)).c_str(), 0700);
        ::mkdir(t.c_str(), 0700);
        put(t + "/physical_package_id", "0");
        put(t + "/core_id", std::to_string(i % 2)); // two cores, two threads each
    }
    const auto topo = read_topology(root);
    CHECK(topo.size() == 4);
    const CpuPlan p = plan_cpus(topo);
    CHECK(p.physical_cores == 2 && p.air.empty());
    CHECK(read_topology(root + "/missing").empty());
    std::filesystem::remove_all(root);

    // This machine reads, where /sys shows its CPUs (an image build's
    // sandbox may not).
    if (std::ifstream("/sys/devices/system/cpu/online").good())
        CHECK(!read_topology().empty());
    else
        std::printf("skip: this sandbox shows no CPUs in /sys\n");
}

void threads() {
    // Only the CPUs this process may use: on a box where playplay-tune has
    // set CPUs aside, system services (this test among them) run on the rest.
    std::vector<Cpu> topo;
    {
        const auto mine = my_cpus();
        for (const Cpu& c : read_topology())
            if (std::find(mine.begin(), mine.end(), c.id) != mine.end())
                topo.push_back(c);
    }
    if (topo.size() < 2) {
        std::printf("skip: one CPU here, thread pinning not checked\n");
        return;
    }
    // A plan with one CPU set aside, whatever this machine is.
    const auto all = shared_plan(topo).all;
    const std::string last = std::to_string(all.back());
    const CpuPlan plan = plan_cpus(topo, last);
    CHECK(list(plan.air) == last);

    std::thread([&] {
        const TierResult air = set_thread_tier(Tier::Air, plan);
        const auto here = my_cpus();
        if (air.pinned)
            CHECK(list(here) == last);
        if (!air.realtime)
            CHECK(air.note.find("real-time") != std::string::npos);
        // A thread started from the air thread: ordinary, and off the air CPU
        // once it says its tier.
        std::thread([&] {
            CHECK(::sched_getscheduler(0) != SCHED_FIFO);
            const TierResult w = set_thread_tier(Tier::Work, plan);
            CHECK(w.pinned);
            CHECK(list(my_cpus()) == list(plan.shared));
            CHECK(::sched_getscheduler(0) == SCHED_BATCH);
            CHECK(w.nice >= 10);
            const TierResult b = set_thread_tier(Tier::Background, plan);
            CHECK(b.pinned && ::sched_getscheduler(0) == SCHED_IDLE);
        }).join();
    }).join();

    std::thread([&] {
        const TierResult u = set_thread_tier(Tier::Ui, plan);
        CHECK(u.pinned && list(my_cpus()) == list(plan.shared));
        CHECK(::sched_getscheduler(0) == SCHED_OTHER);
    }).join();

    CHECK(std::string(tier_name(Tier::Background)) == "background");
    // This process: no PLAYPLAY_AIR_CPUS, nothing set aside.
    CHECK(process_plan().air.empty() && !process_plan().all.empty());
}

} // namespace

int main() {
    ::unsetenv("PLAYPLAY_AIR_CPUS");
    lists();
    plans();
    topology();
    threads();
    CHECK_DONE();
}
