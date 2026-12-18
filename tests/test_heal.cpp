// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Self-healing: the healer's filler on dead air, the standby engine's
// decisions, and (with --standby PATH) the standby engine program sending
// filler over UDP on loopback while a made-up console is down.
#include "check.hpp"
#include "loopback.hpp"
#include "playplay/console/heal.hpp"
#include "playplay/console/standby.hpp"
#include "playplay/core/airlink.hpp"
#include "playplay/gfx/pixels.hpp"

#include <netinet/in.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

using namespace playplay;
using namespace playplay::console;
namespace fs = std::filesystem;

namespace {

constexpr std::int64_t kFrameMs = 33; // close enough to 29.97 for timing

core::FrameDesc desc() {
    core::FrameDesc d{320, 180, core::PixelFormat::UYVY};
    return d;
}

/// Program pictures: black, a still colour, or one that changes each frame.
struct Pictures {
    core::FramePool pool{desc(), 4};
    core::FrameRef make(std::uint8_t y) {
        core::FrameRef f = pool.acquire();
        gfx::fill_uyvy(*f, gfx::YCbCr{y, 128, 128});
        return f;
    }
};

/// Runs the healer for `ms` on the same picture and source; returns whether
/// filler was on air at the end.
bool run(Healer& h, std::int64_t& now, std::int64_t ms, const core::FrameRef& pic, std::string_view src,
         bool signal = true, std::uint32_t index = 3) {
    const core::FrameRef* last = nullptr;
    for (std::int64_t t = 0; t < ms; t += kFrameMs, now += kFrameMs)
        last = &h.pass(pic, {index, src, signal}, now);
    return last && last->get() != pic.get();
}

/// A picture that moves: a new shade every frame.
bool run_moving(Healer& h, Pictures& p, std::int64_t& now, std::int64_t ms, std::string_view src,
                std::uint32_t index = 3) {
    bool filler = false;
    std::uint8_t y = 100;
    for (std::int64_t t = 0; t < ms; t += kFrameMs, now += kFrameMs) {
        const core::FrameRef pic = p.make(y);
        y = static_cast<std::uint8_t>(y == 180 ? 100 : y + 1);
        filler = h.pass(pic, {index, src, true}, now).get() != pic.get();
    }
    return filler;
}

bool has(const std::vector<HealEvent>& ev, bool filler, const std::string& part) {
    for (const auto& e : ev)
        if (e.filler == filler && e.text.find(part) != std::string::npos)
            return true;
    return false;
}

void black_goes_to_filler_and_back() {
    Pictures p;
    HealConfig c;
    c.black_s = 2;
    c.recover_s = 1;
    Healer h(desc(), c);
    std::int64_t now = 1000;
    const core::FrameRef black = p.make(16);
    CHECK(!run(h, now, 1500, black, "CAM 1"));
    CHECK(h.status(now).fault == HealFault::Black); // being timed
    CHECK(h.status(now).summary.find("watching CAM 1: black") != std::string::npos);
    CHECK(run(h, now, 700, black, "CAM 1")); // past 2 s
    CHECK(h.filler_on());
    auto ev = h.take_events();
    CHECK(has(ev, true, "CAM 1 went black for 2 s: filler is on air"));
    CHECK(h.status(now).summary.find("filler on air") != std::string::npos);
    CHECK_EQ(h.status(now).takes, 1u);
    // The filler slate is a real picture, not black.
    const core::FrameRef& f = h.filler();
    CHECK(f && f->desc.width == 320 && f->desc.format == core::PixelFormat::UYVY);
    // Program comes back: filler stays up until it's clean for 1 s.
    CHECK(run_moving(h, p, now, 600, "CAM 1"));
    CHECK(!run_moving(h, p, now, 600, "CAM 1"));
    ev = h.take_events();
    CHECK(has(ev, false, "CAM 1 is back"));
    CHECK(h.take_events().empty());
}

void no_signal() {
    Pictures p;
    HealConfig c; // 2 s by default
    Healer h(desc(), c);
    std::int64_t now = 0;
    const core::FrameRef none;
    CHECK(!run(h, now, 1800, none, "NDI 1", false));
    CHECK(run(h, now, 400, none, "NDI 1", false));
    CHECK(has(h.take_events(), true, "NDI 1 lost its signal for 2 s"));
    // A picture with "no signal" from the router's slate counts the same.
    CHECK(h.status(now).fault == HealFault::NoSignal);
    CHECK(!run_moving(h, p, now, 3200, "NDI 1"));
}

void deliberate_sources_are_left_alone() {
    Pictures p;
    HealConfig c;
    c.black_s = 1;
    c.freeze_s = 1;
    Healer h(desc(), c);
    std::int64_t now = 0;
    CHECK(!run(h, now, 5000, p.make(16), "BLACK", true, 1));
    CHECK(!run(h, now, 5000, p.make(120), "BARS", true, 0));
    CHECK(h.take_events().empty());
    // Filler up on a camera, then the operator cuts to BARS: down at once.
    CHECK(run(h, now, 1200, p.make(16), "CAM 2", true, 4));
    CHECK(!run(h, now, kFrameMs, p.make(120), "BARS", true, 0));
    const auto ev = h.take_events();
    CHECK(has(ev, false, "BARS was put on program"));
}

void frozen() {
    Pictures p;
    HealConfig c;
    c.freeze_s = 3;
    c.recover_s = 1;
    Healer h(desc(), c);
    std::int64_t now = 0;
    const core::FrameRef still = p.make(120);
    CHECK(!run(h, now, 2800, still, "CAM 1"));
    CHECK(run(h, now, 400, still, "CAM 1"));
    CHECK(has(h.take_events(), true, "CAM 1 froze for 3 s"));
    CHECK(!run_moving(h, p, now, 1500, "CAM 1"));
    // Freezes aren't watched by default: a still can sit on air.
    Healer d(desc(), HealConfig{});
    now = 0;
    CHECK(!run(d, now, 20000, still, "CAM 1"));
}

void by_hand_and_settings() {
    Pictures p;
    Healer h(desc(), HealConfig{});
    std::int64_t now = 0;
    const core::FrameRef pic = p.make(120);
    CHECK(!run(h, now, 100, pic, "CAM 1"));
    h.force(true, now);
    CHECK(run_moving(h, p, now, 5000, "CAM 1")); // stays up while forced
    CHECK(h.status(now).forced);
    CHECK(has(h.take_events(), true, "by hand"));
    h.force(false, now);
    CHECK(!run(h, now, 100, pic, "CAM 1"));
    CHECK(has(h.take_events(), false, "taken down by hand"));

    // Turned off: nothing is healed, and filler that was up comes down.
    HealConfig c;
    c.black_s = 1;
    h.configure(c);
    CHECK(run(h, now, 1200, p.make(16), "CAM 1"));
    c.on = false;
    h.configure(c);
    CHECK(!run(h, now, 3000, p.make(16), "CAM 1"));
    CHECK(has(h.take_events(), false, "turned off"));
    CHECK(h.status(now).summary == "off");

    // Limits are kept in range; new text draws a new slate.
    c.on = true;
    c.recover_s = 0;
    c.black_s = 100000;
    c.text = "Back soon";
    h.configure(c);
    CHECK_EQ(h.config().recover_s, 1);
    CHECK_EQ(h.config().black_s, 600);
    CHECK(h.filler());
    CHECK(deliberate_source("COLOUR") && !deliberate_source("CAM 1"));
    CHECK(std::string(heal_fault_name(HealFault::Frozen)) == "frozen");
}

void standby_decisions() {
    constexpr std::int64_t ms = 1'000'000;
    StandbyOptions o;
    o.take_ms = 1000;
    o.give_ms = 300;
    StandbyBrain b(o, 0);
    // The console beats: watch.
    CHECK(!b.step(10 * ms, 1, true, 100 * ms));
    CHECK(b.state() == "watching");
    // No outputs to cover: watch, whatever the console does.
    CHECK(!b.step(5000 * ms, 1, false, 5000 * ms));
    CHECK(b.state().find("no network outputs") != std::string::npos);
    // Gone past take_ms: send.
    CHECK(!b.step(900 * ms, 1, true, 6000 * ms));
    CHECK(b.step(1100 * ms, 1, true, 6200 * ms));
    CHECK(b.take_changed());
    CHECK(!b.take_changed());
    CHECK_EQ(b.takeovers(), 1u);
    CHECK(b.state().find("the console stopped 1100 ms ago") != std::string::npos);
    // It beats again: keep sending until it has been steady for give_ms.
    CHECK(b.step(20 * ms, 2, true, 7000 * ms));
    CHECK(b.step(20 * ms, 9, true, 7200 * ms));
    CHECK(b.step(900 * ms, 9, true, 7250 * ms)); // a stumble starts the count again
    CHECK(b.step(10 * ms, 10, true, 7300 * ms));
    CHECK(b.step(10 * ms, 12, true, 7500 * ms));
    CHECK(!b.step(10 * ms, 20, true, 7650 * ms));
    CHECK(b.take_changed());
    CHECK(b.state() == "gave the outputs back to the console");
    // A console that never started is covered too (after take_ms from start).
    StandbyBrain fresh(o, 0);
    CHECK(!fresh.step(-1, 0, true, 500 * ms));
    CHECK(fresh.step(-1, 0, true, 1000 * ms));
    CHECK(fresh.state().find("hasn't started") != std::string::npos);
    // Outputs switched off while sending: stop.
    CHECK(!fresh.step(-1, 0, false, 1100 * ms));
}

void targets_from_io_conf(const std::string& dir) {
    const std::string conf = dir + "/io.conf";
    std::ofstream(conf) << "# made up\n"
                           "camera.1 = auto\n"
                           "output = Air | udp | 192.0.2.10:5000 | 8000 | on\n"
                           "output = Spare | udp | 192.0.2.11:5000 | 8000 | off\n"
                           "output = Disk | file | rec | 6000 | on\n"
                           "output = Link | ndi | PGM | 6000 | on\n"
                           "output = Low | udp | 198.51.100.7:1234 | 10 | on\n"
                           "output = broken | udp\n";
    const auto t = standby_targets(conf);
    CHECK_EQ(t.size(), 2u);
    if (t.size() == 2) {
        CHECK(t[0].name == "Air" && t[0].target == "192.0.2.10:5000");
        CHECK_EQ(t[0].kbps, 8000);
        CHECK_EQ(t[1].kbps, 500); // kept in range
    }
    CHECK(standby_targets(dir + "/none.conf").empty());
}

#ifdef PLAYPLAY_CAST_HAVE_ENCODER
/// The program, end to end: it takes over a console that isn't there, sends
/// TS over UDP to loopback, and gives the outputs back when a made-up
/// console beats again.
void standby_program(const std::string& exe, const std::string& dir) {
    const int rx = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    CHECK(::bind(rx, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0);
    socklen_t al = sizeof a;
    ::getsockname(rx, reinterpret_cast<sockaddr*>(&a), &al);
    const int port = ntohs(a.sin_port);
    const timeval tv{0, 200'000};
    ::setsockopt(rx, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);

    const std::string state = dir + "/state";
    fs::create_directories(state);
    // 127.0.0.1, written out from its parts.
    const std::string lo = std::to_string(127) + "." + std::to_string(0) + "." + std::to_string(0) + "." +
                           std::to_string(1);
    std::ofstream(state + "/io.conf") << "output = Air | udp | " << lo << ":" << port << " | 2000 | on\n";
    const std::string link_path = dir + "/air";
    core::AirLink console;
    std::string err;
    CHECK(console.open(link_path, &err));
    console.console_format(320, 180, 30, 1);

    const pid_t pid = ::fork();
    if (pid == 0) {
        ::execl(exe.c_str(), exe.c_str(), "--air-link", link_path.c_str(), "--state", state.c_str(), "--take-ms",
                "300", "--give-ms", "300", "--once-take", "--for-ms", "20000", static_cast<char*>(nullptr));
        std::_Exit(127);
    }
    CHECK(pid > 0);

    // The console never beats: filler should arrive as TS within a few seconds.
    bool got = false, held = false;
    std::uint8_t buf[2048];
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(8);
    while (std::chrono::steady_clock::now() < until && !(got && held)) {
        const ssize_t n = ::recv(rx, buf, sizeof buf, 0);
        if (n >= 188 && buf[0] == 0x47 && n % 188 == 0)
            got = true;
        held = held || console.hold_outputs(core::monotonic_ns());
    }
    CHECK(got);
    CHECK(held);
    CHECK(console.standby_takeovers() >= 1);

    // The console comes back: beat steadily; the standby engine lets go and
    // (--once-take) exits.
    bool released = false;
    int status = -1;
    const auto until2 = std::chrono::steady_clock::now() + std::chrono::seconds(8);
    while (std::chrono::steady_clock::now() < until2) {
        console.console_beat(1, core::monotonic_ns());
        if (!console.hold_outputs(core::monotonic_ns()))
            released = true;
        if (::waitpid(pid, &status, WNOHANG) == pid)
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds(33));
    }
    CHECK(released);
    if (status == -1) {
        ::kill(pid, SIGTERM);
        ::waitpid(pid, &status, 0);
        const bool stopped_by_itself = false; // it didn't stop after giving the outputs back
        CHECK(stopped_by_itself);
    } else {
        CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    }
    // And nothing more is sent.
    while (::recv(rx, buf, sizeof buf, 0) > 0) {
    }
    CHECK(::recv(rx, buf, sizeof buf, 0) < 0);
    ::close(rx);
}
#endif

} // namespace

int main(int argc, char** argv) {
    char tmpl[] = "/tmp/pp-heal-XXXXXX";
    const char* d = ::mkdtemp(tmpl);
    CHECK(d != nullptr);
    if (!d)
        CHECK_DONE();
    const std::string dir = d;
    if (argc == 3 && std::string(argv[1]) == "--standby") {
#ifdef PLAYPLAY_CAST_HAVE_ENCODER
        if (playplay::check::loopback_ok())
            standby_program(argv[2], dir);
        else
            std::puts("skip: loopback is down here, so the standby engine's outputs were not checked");
#else
        std::puts("skipped: this build has no H.264 encoder");
#endif
    } else {
        black_goes_to_filler_and_back();
        no_signal();
        deliberate_sources_are_left_alone();
        frozen();
        by_hand_and_settings();
        standby_decisions();
        targets_from_io_conf(dir);
    }
    std::error_code ec;
    fs::remove_all(dir, ec);
    CHECK_DONE();
}
