// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// playplay-tune against a made-up machine: a fake CPU topology, a fake
// /proc/irq, a fake work-queue mask and a stand-in systemctl that only
// records what it was asked to do. Nothing on the real machine changes.
#include "check.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

namespace fs = std::filesystem;

namespace {

std::string tune;
std::string root;

void put(const std::string& path, const std::string& text) {
    fs::create_directories(fs::path(path).parent_path());
    std::ofstream(path) << text;
}

std::string get(const std::string& path) {
    std::ifstream in(path);
    std::stringstream s;
    s << in.rdbuf();
    return s.str();
}

/// Runs playplay-tune with the fake machine's paths; returns its output.
std::string run(const std::string& args, int& status) {
    const std::string cmd = tune + " " + args + " --sys " + root + "/sys --proc " + root + "/proc --run-dir " +
                            root + "/run --workqueue " + root + "/wq --systemctl " + root + "/systemctl --config " +
                            root + "/cpus.conf 2>&1";
    std::string out;
    if (FILE* p = ::popen(cmd.c_str(), "r")) {
        char buf[512];
        while (std::fgets(buf, sizeof buf, p))
            out += buf;
        status = ::pclose(p);
    } else {
        status = -1;
    }
    return out;
}

void make_machine(int cpus) {
    fs::remove_all(root);
    put(root + "/sys/online", "0-" + std::to_string(cpus - 1) + "\n");
    for (int i = 0; i < cpus; ++i) {
        const std::string t = root + "/sys/cpu" + std::to_string(i) + "/topology/";
        put(t + "physical_package_id", "0\n");
        put(t + "core_id", std::to_string(i) + "\n");
    }
    put(root + "/proc/irq/default_smp_affinity", "f\n");
    for (const char* irq : {"0", "9", "24"})
        put(root + "/proc/irq/" + std::string(irq) + "/smp_affinity_list", "0-3\n");
    fs::create_directories(root + "/proc/irq/not-a-number"); // skipped
    put(root + "/wq", "f\n");
    put(root + "/systemctl", "#!/bin/sh\necho \"$@\" >> " + root + "/systemctl.log\n");
    ::chmod((root + "/systemctl").c_str(), 0755);
}

void plan() {
    make_machine(4);
    int status = 0;
    const std::string out = run("plan", status);
    CHECK_EQ(status, 0);
    CHECK(out.find("\"air\":\"2-3\"") != std::string::npos);
    CHECK(out.find("\"shared\":\"0-1\"") != std::string::npos);
}

void apply() {
    make_machine(4);
    int status = 0;
    const std::string out = run("apply", status);
    CHECK_EQ(status, 0);
    CHECK(get(root + "/run/cpus.env").find("PLAYPLAY_AIR_CPUS=2-3\n") != std::string::npos);
    const std::string log = get(root + "/systemctl.log");
    CHECK(log.find("set-property --runtime system.slice AllowedCPUs=0-1") != std::string::npos);
    CHECK(log.find("set-property --runtime user.slice AllowedCPUs=0-1") != std::string::npos);
    CHECK(log.find("set-property --runtime init.scope AllowedCPUs=0-1") != std::string::npos);
    CHECK(log.find("set-property --runtime playplay-bg.slice AllowedCPUs=0-1") != std::string::npos);
    CHECK(log.find("set-property --runtime playplay-air.slice AllowedCPUs=0-3") != std::string::npos);
    CHECK(get(root + "/proc/irq/default_smp_affinity") == std::string("3\n"));
    CHECK(get(root + "/proc/irq/9/smp_affinity_list") == std::string("0-1\n"));
    CHECK(get(root + "/proc/irq/24/smp_affinity_list") == std::string("0-1\n"));
    CHECK(get(root + "/wq") == std::string("3\n"));
    CHECK(out.find("move 3 interrupts") != std::string::npos);
    CHECK(out.find("air CPUs 2-3") != std::string::npos);
}

void dry_run() {
    make_machine(4);
    int status = 0;
    const std::string out = run("apply --dry-run", status);
    CHECK_EQ(status, 0);
    CHECK(out.find("would write") != std::string::npos);
    CHECK(!fs::exists(root + "/run/cpus.env"));
    CHECK(!fs::exists(root + "/systemctl.log"));
    CHECK(get(root + "/proc/irq/9/smp_affinity_list") == std::string("0-3\n"));
    CHECK(get(root + "/wq") == std::string("f\n"));
}

void config_file() {
    make_machine(8);
    put(root + "/cpus.conf", "# hand-picked\nair = 6-7 # last two\n");
    int status = 0;
    run("apply", status);
    CHECK_EQ(status, 0);
    CHECK(get(root + "/run/cpus.env").find("PLAYPLAY_AIR_CPUS=6-7\n") != std::string::npos);
    CHECK(get(root + "/systemctl.log").find("system.slice AllowedCPUs=0-5") != std::string::npos);
    CHECK(get(root + "/proc/irq/9/smp_affinity_list") == std::string("0-5\n"));
}

void small_machine() {
    // Two CPUs: nothing is set aside and nothing on the machine changes.
    make_machine(2);
    int status = 0;
    const std::string out = run("apply", status);
    CHECK_EQ(status, 0);
    CHECK(out.find("nothing set aside") != std::string::npos);
    CHECK(get(root + "/run/cpus.env").find("PLAYPLAY_AIR_CPUS") == std::string::npos);
    CHECK(!fs::exists(root + "/systemctl.log"));
    CHECK(get(root + "/proc/irq/9/smp_affinity_list") == std::string("0-3\n"));
}

void failing_systemctl() {
    make_machine(4);
    put(root + "/systemctl", "#!/bin/sh\nexit 1\n");
    ::chmod((root + "/systemctl").c_str(), 0755);
    int status = 0;
    const std::string out = run("apply", status);
    CHECK(status != 0);
    CHECK(out.find("systemctl couldn't set system.slice") != std::string::npos);
    // The rest still happens.
    CHECK(get(root + "/proc/irq/9/smp_affinity_list") == std::string("0-1\n"));
}

void bad_args() {
    make_machine(4);
    int status = 0;
    run("sideways", status);
    CHECK(status != 0);
    run("apply --nope", status);
    CHECK(status != 0);
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: test_tune PATH-TO-playplay-tune\n");
        return 2;
    }
    tune = argv[1];
    char tmpl[] = "/tmp/test_tune.XXXXXX";
    if (!::mkdtemp(tmpl))
        return 1;
    root = std::string(tmpl) + "/m";
    plan();
    apply();
    dry_run();
    config_file();
    small_machine();
    failing_systemctl();
    bad_args();
    fs::remove_all(tmpl);
    CHECK_DONE();
}
