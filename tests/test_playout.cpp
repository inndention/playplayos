// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The rundown: items follow each other on the millisecond, take, skip,
// hold and resume, and every item that leaves air writes one as-run line.
#include "check.hpp"
#include "playplay/sched/playout.hpp"

#include <string>

using namespace playplay::sched;

namespace {

RunItem item(const char* id, Ms len, bool manual = false) {
    RunItem r;
    r.id = id;
    r.title = std::string("Title ") + id;
    r.category = "music";
    r.length = len;
    r.manual = manual;
    return r;
}

void follows_on_the_millisecond() {
    Rundown r;
    r.load_schedule({item("a", 10'000), item("b", 5'000), item("c", 3'000)});
    CHECK(r.state() == RunState::Stopped);
    CHECK(r.take(1'000));
    CHECK(r.state() == RunState::Playing);
    CHECK_EQ(r.position(4'000), 3'000);
    CHECK_EQ(r.remaining(4'000), 7'000);
    const auto due = r.due(4'000);
    CHECK_EQ(due.size(), 2u);
    CHECK_EQ(due[0], 11'000);
    CHECK_EQ(due[1], 16'000);
    CHECK(!r.tick(10'999));
    // A late tick still starts each item when the one before it ended.
    CHECK(r.tick(17'500));
    CHECK(r.current() && r.current()->id == "c");
    CHECK_EQ(r.started(), 16'000);
    CHECK_EQ(r.position(17'500), 1'500);
    const auto log = r.take_asrun();
    CHECK_EQ(log.size(), 2u);
    CHECK(log[0].id == "a" && log[0].how == "played" && log[0].played == 10'000);
    CHECK(log[1].id == "b" && log[1].start == 11'000 && log[1].played == 5'000);
    // The last one ends and the channel stops.
    CHECK(r.tick(19'000));
    CHECK(r.state() == RunState::Stopped);
    CHECK(r.current() == nullptr);
    CHECK_EQ(r.take_asrun().size(), 1u);
}

void take_skip_hold_resume() {
    Rundown r;
    r.load_schedule({item("a", 10'000), item("b", 10'000), item("c", 10'000), item("d", 10'000)});
    r.take(0);
    const auto s0 = r.serial();
    CHECK(r.hold(4'000));
    CHECK(r.serial() != s0);
    CHECK(r.state() == RunState::Held);
    CHECK_EQ(r.position(9'000), 4'000); // the clock stops while held
    CHECK(!r.tick(60'000));             // and nothing advances
    CHECK(r.resume(60'000));
    CHECK_EQ(r.position(61'000), 5'000);
    CHECK(r.take(62'000)); // b now, a cut short
    CHECK(r.current()->id == "b");
    CHECK(r.skip_next(62'000)); // c dropped
    CHECK(r.skip(63'000));      // b ends, d starts
    CHECK(r.current()->id == "d");
    r.stop(64'000);
    CHECK(r.state() == RunState::Stopped);
    const auto log = r.take_asrun();
    CHECK_EQ(log.size(), 3u);
    CHECK(log[0].how == "taken" && log[0].played == 6'000);
    CHECK(log[1].how == "skipped" && log[1].played == 1'000);
    CHECK(log[2].how == "stopped" && log[2].id == "d");
}

void hand_added_items_stay() {
    Rundown r;
    r.load_schedule({item("a", 1'000), item("b", 1'000)});
    CHECK(r.insert_next(item("live", 30'000, true)));
    CHECK(!r.append(item("zero", 0)));
    r.load_schedule({item("x", 1'000)});
    CHECK_EQ(r.upcoming().size(), 2u);
    CHECK(r.upcoming()[0].id == "live" && r.upcoming()[1].id == "x");
    CHECK(r.append(item("y", 2'000)));
    CHECK(r.move(2, 0));
    CHECK(r.upcoming()[0].id == "y");
    CHECK(!r.move(5, 0));
    CHECK(r.remove(0));
    CHECK(!r.remove(9));
    CHECK_EQ(r.queued(), 31'000);
}

void from_a_planned_hour() {
    Schedule s = demo_schedule();
    Rotation rot;
    const Date d{2026, 12, 16};
    const auto hours = plan_days(s, rot, d, 1);
    CHECK(!hours.empty());
    const Hour& h = hours.at(10);
    CHECK(!h.items.empty());
    const std::int64_t at = station_seconds(d, 10) * 1000;
    const auto all = run_items(h, at, at);
    CHECK_EQ(all.size(), h.items.size());
    CHECK_EQ(all.front().planned, at);
    CHECK_EQ(all.front().in, 0);
    // Joining mid-item trims the first one so it still ends on its mark.
    const Item& first = h.items.front();
    const auto later = run_items(h, at, at + first.length / 2);
    CHECK_EQ(later.size(), h.items.size());
    CHECK_EQ(later.front().in, first.length / 2);
    CHECK_EQ(later.front().planned + later.front().in + later.front().length, at + first.length);
}

void writes_as_run_csv() {
    AsRun a;
    a.start = 1'781'611'200'250; // 2026-06-16 12:00:00.250 UTC
    a.played = 12'345;
    a.id = "m1";
    a.title = "Hello, \"world\"";
    a.category = "music";
    a.how = "played";
    CHECK(asrun_csv(a) == "2026-06-16T12:00:00.250Z,12.345,m1,\"Hello, \"\"world\"\"\",music,played,schedule");
}

void joins_another_channel() {
    Rundown r;
    r.load_schedule({item("a", 10'000)});
    r.take(0);
    // Join "m" as if it started at 2 s; "a" leaves air as replaced.
    const auto s0 = r.serial();
    CHECK(r.join(item("m", 20'000), 2'000, 5'000));
    CHECK(r.serial() != s0);
    CHECK(r.current() && r.current()->id == "m");
    CHECK(r.state() == RunState::Playing);
    CHECK_EQ(r.position(5'000), 3'000);
    const auto log = r.take_asrun();
    CHECK_EQ(log.size(), 1u);
    CHECK(log[0].id == "a" && log[0].how == "replaced" && log[0].played == 5'000);
    // An item that would already have ended is not joined.
    CHECK(!r.join(item("x", 1'000), 0, 5'000));
    CHECK(r.current()->id == "m");
    CHECK(!r.join(item("z", 0), 5'000, 5'000));
    // The list to come is replaced whole; items with no length are left out.
    r.set_upcoming({item("b", 4'000), item("nolen", 0), item("c", 6'000)});
    CHECK_EQ(r.upcoming().size(), 2u);
    CHECK(r.upcoming()[1].id == "c");
    CHECK(r.tick(22'000));
    CHECK(r.current()->id == "b" && r.started() == 22'000);
    // Joining while held plays again from the joined point.
    CHECK(r.hold(23'000));
    CHECK(r.join(item("b", 4'000), 22'500, 24'000));
    CHECK(r.state() == RunState::Playing);
    CHECK_EQ(r.position(24'000), 1'500);
}

} // namespace

int main() {
    joins_another_channel();
    follows_on_the_millisecond();
    take_skip_hold_resume();
    hand_added_items_stay();
    from_a_planned_hour();
    writes_as_run_csv();
    CHECK_DONE();
}
