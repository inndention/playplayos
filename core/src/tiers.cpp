// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/core/tiers.hpp"

#include <pthread.h>
#include <sched.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

namespace playplay::core {

namespace {

std::string read_line(const std::string& path) {
    std::ifstream in(path);
    std::string s;
    std::getline(in, s);
    return s;
}

bool read_uint(const std::string& path, std::uint32_t& out) {
    const std::string s = read_line(path);
    if (s.empty())
        return false;
    char* end = nullptr;
    const unsigned long v = std::strtoul(s.c_str(), &end, 10);
    if (end == s.c_str())
        return false;
    out = std::uint32_t(v);
    return true;
}

std::vector<std::uint32_t> minus(const std::vector<std::uint32_t>& a, const std::vector<std::uint32_t>& b) {
    std::vector<std::uint32_t> out;
    for (std::uint32_t x : a)
        if (std::find(b.begin(), b.end(), x) == b.end())
            out.push_back(x);
    return out;
}

/// Physical cores in order of their first CPU, each with its CPUs.
std::vector<std::vector<std::uint32_t>> physical_cores(const std::vector<Cpu>& topo) {
    std::vector<Cpu> sorted = topo;
    std::sort(sorted.begin(), sorted.end(), [](const Cpu& a, const Cpu& b) { return a.id < b.id; });
    std::map<std::pair<std::uint32_t, std::uint32_t>, std::size_t> index;
    std::vector<std::vector<std::uint32_t>> cores;
    for (const Cpu& c : sorted) {
        const auto key = std::make_pair(c.package, c.core);
        auto it = index.find(key);
        if (it == index.end()) {
            index[key] = cores.size();
            cores.push_back({c.id});
        } else {
            cores[it->second].push_back(c.id);
        }
    }
    return cores;
}

pid_t this_tid() { return pid_t(::syscall(SYS_gettid)); }

bool set_affinity(const std::vector<std::uint32_t>& cpus) {
    if (cpus.empty())
        return false;
    cpu_set_t set;
    CPU_ZERO(&set);
    for (std::uint32_t c : cpus)
        if (c < CPU_SETSIZE)
            CPU_SET(c, &set);
    return ::pthread_setaffinity_np(::pthread_self(), sizeof set, &set) == 0;
}

} // namespace

std::vector<std::uint32_t> parse_cpu_list(const std::string& s) {
    std::set<std::uint32_t> out;
    std::stringstream ss(s);
    std::string part;
    while (std::getline(ss, part, ',')) {
        part.erase(std::remove_if(part.begin(), part.end(), [](char ch) { return ch == ' ' || ch == '\n'; }),
                   part.end());
        if (part.empty())
            continue;
        const std::size_t dash = part.find('-');
        char* end = nullptr;
        const unsigned long a = std::strtoul(part.c_str(), &end, 10);
        if (end == part.c_str() || (dash == std::string::npos && *end))
            return {};
        unsigned long b = a;
        if (dash != std::string::npos) {
            const char* bs = part.c_str() + dash + 1;
            b = std::strtoul(bs, &end, 10);
            if (end == bs || *end || b < a)
                return {};
        }
        if (b >= 4096)
            return {};
        for (unsigned long i = a; i <= b; ++i)
            out.insert(std::uint32_t(i));
    }
    return {out.begin(), out.end()};
}

std::string format_cpu_list(const std::vector<std::uint32_t>& cpus) {
    std::vector<std::uint32_t> v = cpus;
    std::sort(v.begin(), v.end());
    v.erase(std::unique(v.begin(), v.end()), v.end());
    std::string out;
    for (std::size_t i = 0; i < v.size();) {
        std::size_t j = i;
        while (j + 1 < v.size() && v[j + 1] == v[j] + 1)
            ++j;
        if (!out.empty())
            out += ',';
        out += std::to_string(v[i]);
        if (j > i)
            out += '-' + std::to_string(v[j]);
        i = j + 1;
    }
    return out;
}

std::string format_cpu_mask(const std::vector<std::uint32_t>& cpus) {
    std::uint32_t top = 0;
    for (std::uint32_t c : cpus)
        top = std::max(top, c);
    std::vector<std::uint32_t> words(cpus.empty() ? 1 : top / 32 + 1, 0);
    for (std::uint32_t c : cpus)
        words[c / 32] |= 1u << (c % 32);
    std::string out;
    char b[16];
    for (std::size_t i = words.size(); i-- > 0;) {
        if (out.empty())
            std::snprintf(b, sizeof b, "%x", words[i]);
        else
            std::snprintf(b, sizeof b, ",%08x", words[i]);
        out += b;
    }
    return out;
}

std::vector<Cpu> read_topology(const std::string& sys) {
    std::vector<Cpu> out;
    for (std::uint32_t id : parse_cpu_list(read_line(sys + "/online"))) {
        Cpu c;
        c.id = id;
        const std::string t = sys + "/cpu" + std::to_string(id) + "/topology/";
        if (!read_uint(t + "physical_package_id", c.package))
            c.package = 0;
        if (!read_uint(t + "core_id", c.core))
            c.core = id; // no topology: every CPU its own core
        out.push_back(c);
    }
    return out;
}

CpuPlan shared_plan(const std::vector<Cpu>& topology) {
    CpuPlan p;
    for (const Cpu& c : topology)
        p.all.push_back(c.id);
    std::sort(p.all.begin(), p.all.end());
    p.shared = p.all;
    p.housekeeping = p.all;
    p.physical_cores = std::uint32_t(physical_cores(topology).size());
    p.why = "no CPUs set aside";
    return p;
}

CpuPlan plan_cpus(const std::vector<Cpu>& topology, const std::string& air_override) {
    CpuPlan p = shared_plan(topology);
    if (p.all.empty()) {
        p.why = "the CPU list could not be read";
        return p;
    }
    const auto cores = physical_cores(topology);
    const std::uint32_t n = p.physical_cores;
    p.why.clear();

    if (!air_override.empty()) {
        const auto want = parse_cpu_list(air_override);
        const auto unknown = minus(want, p.all);
        if (!want.empty() && unknown.empty() && want.size() < p.all.size()) {
            p.air = want;
            p.shared = minus(p.all, p.air);
            p.housekeeping.clear();
            for (const auto& core : cores) // the first core with nothing on air
                if (minus(core, p.air).size() == core.size()) {
                    p.housekeeping = core;
                    break;
                }
            if (p.housekeeping.empty())
                p.housekeeping = {p.shared.front()};
            p.why = "air CPUs " + format_cpu_list(p.air) + " from the machine's settings";
            return p;
        }
        p.why = "the air CPUs \"" + air_override + "\" in the machine's settings don't fit this box; ";
    }

    std::uint32_t take = 0;
    if (n == 3)
        take = 1;
    else if (n >= 4 && n < 8)
        take = 2;
    else if (n >= 8)
        take = std::min<std::uint32_t>(8, n / 4);
    if (take == 0) {
        p.why += std::to_string(n) + (n == 1 ? " core" : " cores") + ", too few to set any aside";
        return p;
    }
    p.housekeeping = cores.front();
    if (n >= 12)
        p.housekeeping.insert(p.housekeeping.end(), cores[1].begin(), cores[1].end());
    for (std::size_t i = cores.size() - take; i < cores.size(); ++i)
        p.air.insert(p.air.end(), cores[i].begin(), cores[i].end());
    std::sort(p.air.begin(), p.air.end());
    std::sort(p.housekeeping.begin(), p.housekeeping.end());
    p.shared = minus(p.all, p.air);
    p.why += std::to_string(take) + " of " + std::to_string(n) + " cores for the air path";
    return p;
}

std::string plan_json(const CpuPlan& p) {
    auto esc = [](const std::string& s) {
        std::string o;
        for (char ch : s) {
            if (ch == '"' || ch == '\\')
                o += '\\';
            if (static_cast<unsigned char>(ch) >= 0x20)
                o += ch;
        }
        return o;
    };
    return "{\"cpus\":\"" + format_cpu_list(p.all) + "\",\"physical_cores\":" + std::to_string(p.physical_cores) +
           ",\"air\":\"" + format_cpu_list(p.air) + "\",\"shared\":\"" + format_cpu_list(p.shared) +
           "\",\"housekeeping\":\"" + format_cpu_list(p.housekeeping) + "\",\"why\":\"" + esc(p.why) + "\"}";
}

const char* tier_name(Tier t) noexcept {
    switch (t) {
    case Tier::Air: return "air";
    case Tier::Ui: return "ui";
    case Tier::Work: return "work";
    case Tier::Background: return "background";
    }
    return "?";
}

const CpuPlan& process_plan() {
    static const CpuPlan plan = [] {
        const auto topo = read_topology();
        const char* air = std::getenv("PLAYPLAY_AIR_CPUS");
        if (air && *air) {
            CpuPlan p = plan_cpus(topo, air);
            if (!p.air.empty() && format_cpu_list(p.air) == format_cpu_list(parse_cpu_list(air)))
                return p;
        }
        return shared_plan(topo);
    }();
    return plan;
}

TierResult set_thread_tier(Tier t, const CpuPlan& plan) {
    TierResult r;
    const pid_t tid = this_tid();
    if (t == Tier::Air) {
        if (plan.air.empty())
            r.note = "no CPUs set aside for the air path";
        else
            r.pinned = set_affinity(plan.air);
        sched_param sp{};
        sp.sched_priority = kAirPriority;
        // SCHED_RESET_ON_FORK: threads this one starts begin as ordinary ones.
        if (::sched_setscheduler(0, SCHED_FIFO | SCHED_RESET_ON_FORK, &sp) == 0) {
            r.realtime = true;
        } else {
            if (!r.note.empty())
                r.note += "; ";
            r.note += "no real-time rights (" + std::string(std::strerror(errno)) + ")";
            if (::setpriority(PRIO_PROCESS, id_t(tid), -10) != 0)
                r.note += "; nice -10 refused too";
        }
        r.nice = ::getpriority(PRIO_PROCESS, id_t(tid));
        return r;
    }
    // Off the air cores, whatever this thread was started from.
    r.pinned = set_affinity(plan.shared.empty() ? plan.all : plan.shared);
    sched_param sp{};
    int policy = SCHED_OTHER, nice = 0;
    if (t == Tier::Work) {
        policy = SCHED_BATCH;
        nice = 10;
    } else if (t == Tier::Background) {
        policy = SCHED_IDLE;
        nice = 19;
    }
    if (::sched_setscheduler(0, policy, &sp) != 0)
        r.note = std::string("scheduler unchanged (") + std::strerror(errno) + ")";
    if (::setpriority(PRIO_PROCESS, id_t(tid), nice) != 0 && r.note.empty())
        r.note = "priority unchanged (" + std::string(std::strerror(errno)) + ")";
    r.nice = ::getpriority(PRIO_PROCESS, id_t(tid));
    return r;
}

} // namespace playplay::core
