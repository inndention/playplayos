// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The air link between the console and the standby engine, and the
// systemd notifications (to a made-up NOTIFY_SOCKET).
#include "check.hpp"
#include "playplay/core/airlink.hpp"

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <cstring>
#include <filesystem>
#include <string>

using namespace playplay::core;
namespace fs = std::filesystem;

namespace {

constexpr std::int64_t kMs = 1'000'000;

void heartbeats(const std::string& dir) {
    const std::string path = dir + "/air";
    AirLink console, standby;
    std::string err;
    CHECK(console.open(path, &err));
    CHECK(standby.open(path, &err));
    CHECK(fs::file_size(path) >= sizeof(AirPage));
    CHECK(!AirLink().open(dir + "/no-such-folder/air", &err));
    CHECK(!err.empty());

    const std::int64_t t = 1'000'000 * kMs;
    // Nobody has beaten yet.
    CHECK_EQ(standby.console_age(t), -1);
    CHECK(!console.standby_alive(t));
    CHECK(!console.hold_outputs(t));
    std::uint32_t w = 0, h = 0, n = 0, d = 0;
    CHECK(!standby.format(w, h, n, d));

    console.console_format(1920, 1080, 30000, 1001);
    CHECK(standby.format(w, h, n, d));
    CHECK(w == 1920 && h == 1080 && n == 30000 && d == 1001);

    console.console_beat(2, t);
    CHECK_EQ(standby.console_seq(), 1u);
    CHECK_EQ(standby.console_outputs(), 2u);
    CHECK_EQ(standby.console_age(t + 40 * kMs), 40 * kMs);

    // The standby engine beats, not sending: the console sends as usual.
    standby.standby_beat(false, t);
    CHECK(console.standby_alive(t + 100 * kMs));
    CHECK(!console.hold_outputs(t + 100 * kMs));
    // Sending: the console holds its outputs ...
    standby.standby_beat(true, t + 200 * kMs);
    CHECK(console.hold_outputs(t + 250 * kMs));
    // ... but not if the standby engine stopped beating with the flag up.
    CHECK(!console.hold_outputs(t + 200 * kMs + AirLink::kStandbyStaleNs + 1));
    CHECK(!console.standby_alive(t + 200 * kMs + AirLink::kStandbyStaleNs + 1));

    standby.count_takeover();
    standby.count_takeover();
    CHECK_EQ(console.standby_takeovers(), 2u);

    // A third mapping of the same page sees the same thing (another process
    // would too).
    AirLink again;
    CHECK(again.open(path, &err));
    CHECK_EQ(again.standby_takeovers(), 2u);
    CHECK_EQ(again.console_seq(), 1u);
}

void old_page_is_cleared(const std::string& dir) {
    const std::string path = dir + "/old";
    {
        FILE* f = std::fopen(path.c_str(), "wb");
        const std::string junk(sizeof(AirPage), '\x7f');
        std::fwrite(junk.data(), 1, junk.size(), f);
        std::fclose(f);
    }
    AirLink l;
    std::string err;
    CHECK(l.open(path, &err));
    CHECK_EQ(l.console_seq(), 0u);
    CHECK_EQ(l.standby_takeovers(), 0u);
}

void notify(const std::string& dir) {
    ::unsetenv("NOTIFY_SOCKET");
    CHECK(!systemd_notify("READY=1")); // not started by systemd: nothing sent

    const std::string sock_path = dir + "/notify";
    const int fd = ::socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    CHECK(fd >= 0);
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    std::strncpy(a.sun_path, sock_path.c_str(), sizeof a.sun_path - 1);
    CHECK(::bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0);
    ::setenv("NOTIFY_SOCKET", sock_path.c_str(), 1);
    CHECK(systemd_notify("WATCHDOG=1"));
    char buf[64] = {};
    const ssize_t n = ::recv(fd, buf, sizeof buf - 1, MSG_DONTWAIT);
    CHECK(n == 10);
    CHECK(std::string(buf) == "WATCHDOG=1");
    CHECK(!systemd_notify("")); // nothing to say
    ::setenv("NOTIFY_SOCKET", (dir + "/nobody-listens").c_str(), 1);
    CHECK(!systemd_notify("READY=1"));
    ::unsetenv("NOTIFY_SOCKET");
    ::close(fd);
}

} // namespace

int main() {
    char tmpl[] = "/tmp/pp-airlink-XXXXXX";
    const char* d = ::mkdtemp(tmpl);
    CHECK(d != nullptr);
    if (!d)
        CHECK_DONE();
    const std::string dir = d;
    heartbeats(dir);
    old_page_is_cleared(dir);
    notify(dir);
    std::error_code ec;
    fs::remove_all(dir, ec);
    CHECK_DONE();
}
