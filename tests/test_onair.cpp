// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The playout channel: following the schedule starts the channel on the
// planned item, items added by hand go in front, as-run lines land in the
// day's file, stopping turns following off, and the player puts pictures
// from a file into the PLAYOUT source.
#include "check.hpp"
#include "playplay/console/io.hpp"
#include "playplay/console/playout.hpp"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>
#include <unistd.h>

using namespace playplay;
using namespace playplay::console;

namespace {

std::filesystem::path temp_dir() {
    auto d = std::filesystem::temp_directory_path() / ("pp-onair-" + std::to_string(::getpid()));
    std::filesystem::remove_all(d);
    std::filesystem::create_directories(d);
    return d;
}

void follows_the_schedule() {
    const auto dir = temp_dir();
    std::int64_t clock = 0;
    PlayoutConfig cfg;
    cfg.asrun_dir = (dir / "asrun").string();
    cfg.clock = [&] { return clock; };
    Playout po(cfg);
    const sched::Schedule s = sched::demo_schedule();
    // 10:05 local on a Wednesday.
    const LocalHour base = local_hour(std::int64_t(1'781'611'200) * 1000);
    clock = base.start + 5 * 60'000;
    po.set_schedule(s);
    po.step();
    CHECK(po.view().state == sched::RunState::Stopped); // following is off
    po.set_follow(true);
    po.step();
    PlayoutView v = po.view();
    CHECK(v.state == sched::RunState::Playing);
    CHECK(v.current.has_value());
    CHECK(!v.next.empty());
    // The item on air is the one the week plan has at 10:05.
    {
        const LocalHour h = local_hour(clock);
        const sched::Date monday = sched::civil_from_days(sched::days_from_civil(h.date) - sched::weekday(h.date));
        sched::Rotation rot;
        const auto week = sched::plan_days(s, rot, monday, 7);
        const sched::Hour& hr = week.at(std::size_t(sched::weekday(h.date)) * 24 + std::size_t(h.hour));
        const auto items = sched::run_items(hr, h.start, clock);
        CHECK(!items.empty());
        if (v.current && !items.empty()) {
            CHECK(v.current->id == items.front().id);
            CHECK_EQ(v.remaining, items.front().length);
        }
    }
    // Added by hand: plays next, ahead of the schedule.
    sched::Asset live;
    live.id = "live-1";
    live.title = "Live hit";
    live.category = "program";
    live.length = 60'000;
    CHECK(po.add(live, true));
    v = po.view();
    CHECK(!v.next.empty() && v.next.front().id == "live-1" && v.next.front().manual);
    CHECK(po.take());
    v = po.view();
    CHECK(v.current && v.current->id == "live-1");
    // An hour later: every item that ended is in the as-run file.
    clock += 3'600'000;
    po.step();
    v = po.view();
    CHECK(v.state == sched::RunState::Playing);
    CHECK(v.recent.size() >= 3);
    CHECK(v.recent.size() <= 20);
    std::size_t lines = 0;
    for (const auto& f : std::filesystem::directory_iterator(dir / "asrun")) {
        std::ifstream in(f.path());
        std::string line;
        std::getline(in, line);
        CHECK(line == sched::kAsRunHeader);
        while (std::getline(in, line))
            ++lines;
    }
    CHECK(lines >= 3);
    // Hold stops the clock; resume picks up.
    CHECK(po.hold());
    const auto pos = po.view().position;
    clock += 30'000;
    po.step();
    CHECK_EQ(po.view().position, pos);
    CHECK(po.resume());
    // Stop: the channel stays off (following is turned off with it).
    po.halt();
    po.step();
    v = po.view();
    CHECK(v.state == sched::RunState::Stopped);
    CHECK(!v.follow);
    std::filesystem::remove_all(dir);
}

void plays_a_file() {
    if (std::system("command -v ffmpeg >/dev/null 2>&1") != 0) {
        std::puts("skip: no ffmpeg");
        return;
    }
    const auto dir = temp_dir();
    const std::string file = (dir / "clip.mkv").string();
    const std::string make = "ffmpeg -nostdin -hide_banner -loglevel error -f lavfi -i testsrc=size=160x90:rate=25 "
                             "-t 3 -c:v ffv1 -y '" + file + "'";
    if (std::system(make.c_str()) != 0) {
        std::puts("skip: ffmpeg couldn't make a test clip");
        std::filesystem::remove_all(dir);
        return;
    }
    core::FrameDesc video{128, 72, core::PixelFormat::UYVY};
    video.rate = core::rates::ntsc_29_97;
    CameraSource src("playout", video);
    PlayoutConfig cfg;
    Playout po(cfg);
    po.start(&src, video);
    sched::Asset a;
    a.id = "clip";
    a.title = "Test clip";
    a.category = "program";
    a.length = 3'000;
    a.file = file;
    CHECK(po.add(a, false));
    CHECK(po.take());
    std::uint64_t frames = 0;
    for (int i = 0; i < 60 && frames < 10; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        frames = po.view().frames;
    }
    CHECK(frames >= 10);
    CHECK(po.view().player == "playing");
    // A missing file still runs its length, on a plate.
    sched::Asset gone = a;
    gone.id = "gone";
    gone.file = (dir / "nothing-here.mkv").string();
    CHECK(po.add(gone, true));
    CHECK(po.take());
    // (Closing the playing clip can take a moment on a busy box.)
    for (int i = 0; i < 100 && po.view().player != "the file isn't on this box yet"; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK(po.view().player == "the file isn't on this box yet");
    CHECK(!po.view().current->ready);
    po.stop();
    std::filesystem::remove_all(dir);
}

} // namespace

int main() {
    follows_the_schedule();
    plays_a_file();
    CHECK_DONE();
}
