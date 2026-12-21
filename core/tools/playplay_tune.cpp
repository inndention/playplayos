// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// playplay-tune: works out this machine's CPU plan at boot and applies it.
//
//   playplay-tune plan                 print the plan as JSON
//   playplay-tune apply [--dry-run]    apply it (root, from playplay-tune.service)
//
// Applying the plan:
//   - tells PlayPlay its air CPUs in /run/playplay/cpus.env
//   - keeps the system's own services, logins and PlayPlay's background
//     slice off the air CPUs (systemctl set-property --runtime, so nothing
//     is written to /etc and a reboot starts clean)
//   - moves interrupts and kernel work queues off the air CPUs, where the
//     kernel lets them move
// The air CPUs can be chosen by hand in /etc/playplay/cpus.conf ("air = 2-3").
// Nothing changes on a machine too small to set cores aside.
#include "playplay/core/tiers.hpp"

#include <dirent.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

extern char** environ;

namespace {

using namespace playplay::core;

struct Options {
    bool dry_run = false;
    std::string config = "/etc/playplay/cpus.conf";
    std::string run_dir = "/run/playplay";
    std::string sys = "/sys/devices/system/cpu";
    std::string proc = "/proc";
    std::string workqueue = "/sys/devices/virtual/workqueue/cpumask";
    std::string systemctl = "/usr/bin/systemctl";
    std::string air; ///< --air: instead of the config file
};

std::string trim(std::string s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
        s.pop_back();
    std::size_t i = 0;
    while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i])))
        ++i;
    return s.substr(i);
}

/// "air = 2-3" from the config file; comments start with #.
std::string config_air(const std::string& path) {
    std::ifstream in(path);
    std::string line;
    while (std::getline(in, line)) {
        line = trim(line.substr(0, line.find('#')));
        const std::size_t eq = line.find('=');
        if (eq != std::string::npos && trim(line.substr(0, eq)) == "air")
            return trim(line.substr(eq + 1));
    }
    return {};
}

bool write_file(const std::string& path, const std::string& text) {
    std::ofstream out(path, std::ios::trunc);
    out << text;
    out.flush();
    return bool(out);
}

int run(const std::vector<std::string>& args) {
    std::vector<char*> argv;
    for (const std::string& a : args)
        argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    pid_t pid = 0;
    if (::posix_spawn(&pid, argv[0], nullptr, nullptr, argv.data(), environ) != 0)
        return -1;
    int status = 0;
    if (::waitpid(pid, &status, 0) < 0)
        return -1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

int apply(const Options& o, const CpuPlan& plan) {
    int problems = 0;
    auto say = [&](const std::string& what) { std::printf("%s%s\n", o.dry_run ? "would " : "", what.c_str()); };

    // What PlayPlay reads at start.
    const std::string env = plan.air.empty()
                                ? "# " + plan.why + "\n"
                                : "# " + plan.why + "\nPLAYPLAY_AIR_CPUS=" + format_cpu_list(plan.air) + "\n";
    say("write " + o.run_dir + "/cpus.env");
    if (!o.dry_run) {
        ::mkdir(o.run_dir.c_str(), 0755);
        if (!write_file(o.run_dir + "/cpus.env", env)) {
            std::fprintf(stderr, "playplay-tune: can't write %s/cpus.env\n", o.run_dir.c_str());
            ++problems;
        }
    }
    if (plan.air.empty()) {
        std::printf("nothing set aside: %s\n", plan.why.c_str());
        return problems ? 1 : 0;
    }

    // Everything but PlayPlay's air slice runs on the shared CPUs.
    const std::string shared = format_cpu_list(plan.shared), all = format_cpu_list(plan.all);
    const std::pair<const char*, std::string> units[] = {
        {"system.slice", shared}, {"user.slice", shared},       {"init.scope", shared},
        {"playplay-bg.slice", shared}, {"playplay-air.slice", all},
    };
    for (const auto& [unit, cpus] : units) {
        say("set " + std::string(unit) + " AllowedCPUs=" + cpus);
        if (!o.dry_run && run({o.systemctl, "set-property", "--runtime", unit, "AllowedCPUs=" + cpus}) != 0) {
            std::fprintf(stderr, "playplay-tune: systemctl couldn't set %s\n", unit);
            ++problems;
        }
    }

    // Interrupts: new ones start on the shared CPUs, existing ones move where
    // the kernel allows (some, like per-CPU timers, never move).
    const std::string mask = format_cpu_mask(plan.shared);
    say("set new interrupts to CPUs " + shared);
    if (!o.dry_run && !write_file(o.proc + "/irq/default_smp_affinity", mask + "\n"))
        ++problems;
    int moved = 0, stayed = 0;
    if (DIR* d = ::opendir((o.proc + "/irq").c_str())) {
        while (dirent* e = ::readdir(d)) {
            const std::string name = e->d_name;
            if (name.empty() || !std::isdigit(static_cast<unsigned char>(name[0])))
                continue;
            if (o.dry_run || write_file(o.proc + "/irq/" + name + "/smp_affinity_list", shared + "\n"))
                ++moved;
            else
                ++stayed;
        }
        ::closedir(d);
    }
    say("move " + std::to_string(moved) + " interrupts to CPUs " + shared +
        (stayed ? " (" + std::to_string(stayed) + " can't move)" : ""));

    // Kernel work queues that may run anywhere.
    say("set kernel work queues to CPUs " + shared);
    if (!o.dry_run && !write_file(o.workqueue, mask + "\n"))
        std::fprintf(stderr, "playplay-tune: kernel work queues stay where they are\n");

    std::printf("air CPUs %s, everything else on %s\n", format_cpu_list(plan.air).c_str(), shared.c_str());
    return problems ? 1 : 0;
}

int usage() {
    std::fprintf(stderr, "usage: playplay-tune plan [--air LIST]\n"
                         "       playplay-tune apply [--dry-run] [--air LIST]\n"
                         "The air CPUs come from /etc/playplay/cpus.conf (\"air = 2-3\") or are chosen\n"
                         "from the machine's cores.\n");
    return 2;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2)
        return usage();
    const std::string cmd = argv[1];
    Options o;
    for (int i = 2; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&](std::string& v) {
            if (i + 1 >= argc)
                return false;
            v = argv[++i];
            return true;
        };
        if (a == "--dry-run")
            o.dry_run = true;
        else if ((a == "--config" && next(o.config)) || (a == "--run-dir" && next(o.run_dir)) ||
                 (a == "--sys" && next(o.sys)) || (a == "--proc" && next(o.proc)) ||
                 (a == "--workqueue" && next(o.workqueue)) || (a == "--systemctl" && next(o.systemctl)) ||
                 (a == "--air" && next(o.air)))
            continue;
        else
            return usage();
    }
    const std::string air = o.air.empty() ? config_air(o.config) : o.air;
    const CpuPlan plan = plan_cpus(read_topology(o.sys), air);
    if (cmd == "plan") {
        std::printf("%s\n", plan_json(plan).c_str());
        return 0;
    }
    if (cmd == "apply")
        return apply(o, plan);
    return usage();
}
