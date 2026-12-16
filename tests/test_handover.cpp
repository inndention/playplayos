// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Sharing the screen with the Plasma desktop: the console lets go before the
// desktop starts, takes the screen back when its terminal is active again,
// gives up if the desktop never shows, and reads the active terminal.
#include "check.hpp"
#include "playplay/console/handover.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>

using namespace playplay::console;
using Step = ScreenHandover::Step;

namespace {

void opens_and_comes_back() {
    ScreenHandover h(1, 10'000);
    CHECK(h.owned());
    CHECK(h.tick(1, 0) == Step::None);
    CHECK(h.request(100) == Step::Release); // let go before Plasma starts
    CHECK(h.waiting());
    CHECK(h.request(150) == Step::None);    // a second click changes nothing
    CHECK(h.tick(1, 2'000) == Step::None);  // still on tty1 while Plasma starts
    CHECK(h.tick(2, 3'000) == Step::None);  // Plasma has it
    CHECK(!h.owned() && !h.waiting());
    CHECK(h.tick(2, 60'000) == Step::None); // as long as it likes
    CHECK(h.tick(1, 61'000) == Step::Retake); // Ctrl+Alt+F1 or signing out
    CHECK(h.owned());
    CHECK(!h.take_gave_up());
}

void gives_up_when_the_desktop_never_shows() {
    ScreenHandover h(1, 10'000);
    CHECK(h.request(0) == Step::Release);
    CHECK(h.tick(1, 9'999) == Step::None);
    CHECK(h.tick(1, 10'000) == Step::Retake);
    CHECK(h.owned());
    CHECK(h.take_gave_up());
    CHECK(!h.take_gave_up()); // said once
    // Unknown terminal (no /sys here): it still gives up in time.
    CHECK(h.request(20'000) == Step::Release);
    CHECK(h.tick(0, 25'000) == Step::None);
    CHECK(h.tick(0, 30'000) == Step::Retake);
}

void lets_go_when_someone_switches() {
    ScreenHandover h(1);
    CHECK(h.tick(0, 0) == Step::None);      // unknown: keep the screen
    CHECK(h.tick(3, 10) == Step::Release);  // Ctrl+Alt+F3 from the console
    CHECK(h.tick(3, 20) == Step::None);
    CHECK(h.tick(1, 30) == Step::Retake);
}

void reads_the_terminal() {
    const auto dir = std::filesystem::temp_directory_path() / "pp-handover-test";
    std::filesystem::create_directories(dir);
    auto write = [&](const char* text) {
        std::ofstream(dir / "active") << text;
        return active_vt((dir / "active").string());
    };
    CHECK_EQ(write("tty1\n"), 1);
    CHECK_EQ(write("tty12"), 12);
    CHECK_EQ(write("ttyS0\n"), 0);
    CHECK_EQ(write("tty"), 0);
    CHECK_EQ(write("tty99\n"), 0);
    CHECK_EQ(write("pts/1"), 0);
    CHECK_EQ(active_vt((dir / "missing").string()), 0);
    std::filesystem::remove_all(dir);
}

} // namespace

int main() {
    opens_and_comes_back();
    gives_up_when_the_desktop_never_shows();
    lets_go_when_someone_switches();
    reads_the_terminal();
    CHECK_DONE();
}
