// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Scheduling: calendar math, the length ladder, rotation and separation, a
// whole planned week of the demo schedule (every hour full to within a few
// seconds and never past :00), the program guide, the grid tools and the
// text form round trip.
#include "check.hpp"
#include "playplay/sched/sched.hpp"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>

using namespace playplay::sched;

namespace {

constexpr Ms kMin = 60'000;

void dates() {
    CHECK_EQ(days_from_civil({1970, 1, 1}), 0);
    CHECK(civil_from_days(days_from_civil({2026, 12, 15})) == (Date{2026, 12, 15}));
    CHECK_EQ(weekday({2026, 12, 15}), 1); // a Tuesday
    CHECK_EQ(weekday({2026, 12, 21}), 0); // a Monday
    CHECK_EQ(weekday({2000, 2, 29}), 1);
    CHECK(parse_date("2026-12-15").has_value());
    CHECK(!parse_date("2026-02-29").has_value());
    CHECK(!parse_date("2026-13-01").has_value());
    CHECK(!parse_date("2026-1-01").has_value());
    CHECK(to_string({2026, 3, 7}) == "2026-03-07");
    CHECK(clock_text(28 * kMin + 30'000) == "28:30");
    CHECK(clock_text(kHourMs + 62'000) == "1:01:02");
}

void ladder() {
    Library lib;
    lib.add({"a", "A", "show", "", 4 * kMin});
    lib.add({"b", "B", "show", "", 5 * kMin});
    lib.add({"c", "C", "show", "", 6 * kMin});
    lib.add({"d", "D", "show", "", 20 * kMin});
    Recipe r{"r", "R", 0, {{PartKind::Category, "show", 1, 10 * kMin}}, 1, ""};
    Rotation rot;
    // No file is on the mark, so two make a chain that adds up to it.
    Hour h = plan_hour(r, lib, rot, {2026, 12, 15}, 9, station_seconds({2026, 12, 15}, 9));
    CHECK_EQ(h.items.size(), 2u);
    if (h.items.size() == 2) {
        CHECK(h.items[0].asset->id == "a");
        CHECK(h.items[1].asset->id == "b");
        CHECK_EQ(h.items[1].start, 4 * kMin);
    }
    // A file on the mark wins over a chain.
    lib.add({"e", "E", "show", "", 9 * kMin + 40'000});
    Rotation fresh;
    h = plan_hour(r, lib, fresh, {2026, 12, 15}, 9, station_seconds({2026, 12, 15}, 9));
    CHECK_EQ(h.items.size(), 1u);
    if (!h.items.empty())
        CHECK(h.items[0].asset->id == "e");
    // No fill category: the rest of the hour is a gap, and a warning says so.
    CHECK_EQ(h.gap, kHourMs - (9 * kMin + 40'000));
    CHECK(!h.warnings.empty());
}

void rotation_and_separation() {
    Library lib;
    for (int i = 0; i < 6; ++i)
        lib.add({"s" + std::to_string(i), "S", "song", "", 3 * kMin});
    Recipe r{"r", "R", 0, {{PartKind::Category, "song", 1, 0}}, 3, ""};
    Rotation rot;
    const Date d{2026, 12, 15};
    Hour a = plan_hour(r, lib, rot, d, 0, station_seconds(d, 0));
    Hour b = plan_hour(r, lib, rot, d, 1, station_seconds(d, 1));
    std::set<std::string> first, second;
    for (auto& it : a.items)
        first.insert(it.asset->id);
    for (auto& it : b.items)
        second.insert(it.asset->id);
    CHECK_EQ(first.size(), 3u);
    CHECK_EQ(second.size(), 3u);
    for (auto& id : second) // the next hour plays the other three
        CHECK(!first.count(id));
    // With every song aired, the oldest comes back first.
    Hour c = plan_hour(r, lib, rot, d, 4, station_seconds(d, 4));
    CHECK(!c.items.empty() && c.items[0].asset->id == a.items[0].asset->id);
}

void demo_week() {
    const Schedule s = demo_schedule();
    Rotation rot;
    const Date monday{2026, 12, 21};
    const auto hours = plan_days(s, rot, monday, 7);
    CHECK_EQ(hours.size(), 168u);
    std::map<std::string, int> plays;
    for (const auto& h : hours) {
        CHECK(!h.recipe.empty());
        CHECK(h.filled + h.gap == kHourMs);
        CHECK(h.gap < 15'000); // the shortest filler is 15 seconds
        Ms pos = 0;
        std::set<std::string> seen;
        for (const auto& it : h.items) {
            CHECK_EQ(it.start, pos);
            CHECK(it.asset != nullptr);
            pos += it.length;
            const auto& cat = it.asset->category;
            if (cat == "music" || cat == "program" || cat == "psa") {
                CHECK(!seen.count(it.asset->id)); // nothing twice in one hour
                seen.insert(it.asset->id);
            }
            ++plays[it.asset->id];
        }
        CHECK(pos <= kHourMs);
        if (h.recipe == "half-hours") {
            int programs = 0;
            for (const auto& it : h.items)
                programs += it.asset->category == "program";
            CHECK_EQ(programs, 2);
        }
        if (h.recipe == "feature") {
            int features = 0;
            for (const auto& it : h.items)
                features += it.asset->category == "feature";
            CHECK_EQ(features, 1);
        }
        if (h.recipe == "gospel")
            for (const auto& it : h.items)
                CHECK(it.asset->category != "music" || it.asset->folder == "music/gospel");
    }
    for (const auto& a : s.library.assets())
        if (a.category == "music" || a.category == "program")
            CHECK(plays[a.id] > 0); // the rotation reaches the whole pool
    // Programs share the air evenly: no program plays more than twice as
    // often as another.
    int lo = 1 << 30, hi = 0;
    for (const auto& a : s.library.assets())
        if (a.category == "program") {
            lo = std::min(lo, plays[a.id]);
            hi = std::max(hi, plays[a.id]);
        }
    CHECK(hi <= 2 * lo);
}

void guide_and_grid() {
    Schedule s = demo_schedule();
    const Date monday{2026, 12, 21};
    const auto g = guide(s, monday, 1);
    bool feature = false;
    for (const auto& e : g)
        if (e.title == "Feature Presentation") {
            feature = true;
            CHECK_EQ(e.start, station_seconds(monday, 20));
            CHECK_EQ(e.seconds, 7200u); // two hours become one entry
        }
    CHECK(feature);
    std::int64_t end = station_seconds(monday, 0);
    for (const auto& e : g) { // the day is covered without gaps
        CHECK_EQ(e.start, end);
        end = e.start + e.seconds;
    }
    CHECK_EQ(end, station_seconds(monday, 24));

    s.grid.copy_day(6, 0);
    CHECK(s.grid.recipe_at(monday, 8) == "gospel");
    s.grid.copy_hour(0, 8, 1, 3);
    CHECK(s.grid.recipe_at({2026, 12, 22}, 3) == "gospel");
    s.grid.week[2][5].clear();
    s.grid.autofill("music");
    CHECK(s.grid.recipe_at({2026, 12, 23}, 5) == "music");
    std::array<std::string, 24> christmas;
    christmas.fill("feature");
    s.grid.dated[{2026, 12, 25}] = christmas;
    CHECK(s.grid.recipe_at({2026, 12, 25}, 3) == "feature");
    CHECK(s.grid.recipe_at({2026, 12, 18}, 3) == "music");
    s.grid.week[0][0] = "missing";
    Rotation rot;
    const auto hours = plan_days(s, rot, monday, 1);
    CHECK(!hours[0].warnings.empty() && hours[0].items.empty());
}

void text_form() {
    Schedule s = demo_schedule();
    std::array<std::string, 24> day;
    day.fill("music");
    day[0] = "";
    s.grid.dated[{2026, 12, 25}] = day;
    const std::string text = save_text(s);
    LoadError err;
    const auto back = load_text(text, &err);
    CHECK(back.has_value());
    if (back)
        CHECK(save_text(*back) == text);
    CHECK(!load_text("asset\tx\t0\tc\tf\tTitle\n", &err).has_value());
    CHECK_EQ(err.line, 1);
    CHECK(!load_text("# ok\n\npart\tnone\tcategory\tx\t1\t0\n", &err).has_value());
    CHECK_EQ(err.line, 3);
    CHECK(!load_text("dated\t2026-02-30" + std::string(24 * 2, '\t').substr(0, 24) + "\n", &err).has_value());
    CHECK(!load_text("bogus\n", &err).has_value());
    Library lib;
    CHECK(!lib.add({"bad\tid", "T", "c", "f", 1000}));
    CHECK(!lib.add({"x", "T", "c", "f", 0}));
}

// The No Humans TV rotation in the show pack plans a clean week: every
// scheduled hour is full with no warnings, and every pilot airs every night.
void nhtv_rotation() {
    const char* src = std::getenv("PLAYPLAY_SOURCE_DIR");
    if (!src)
        return;
    std::ifstream f(std::string(src) + "/show/schedule/no-humans-tv.txt");
    std::stringstream text;
    text << f.rdbuf();
    LoadError err;
    const auto s = load_text(text.str(), &err);
    CHECK(s.has_value());
    if (!s) {
        std::fprintf(stderr, "no-humans-tv.txt line %d: %s\n", err.line, err.reason.c_str());
        return;
    }
    // The spin-offs are shows the staff pitch inside the series: Easter eggs.
    // One closes the 10 PM hour; the 11 PM hour is all eggs.
    std::set<std::string> eggs;
    for (const auto& a : s->library.assets())
        if (a.category == "nhtv-egg")
            eggs.insert(a.id);
    CHECK_EQ(eggs.size(), std::size_t(10));
    Rotation rot;
    const auto hours = plan_days(*s, rot, {2026, 12, 21}, 7);
    int scheduled = 0;
    std::set<std::string> eggs_aired;
    for (const auto& h : hours) {
        if (h.recipe.empty())
            continue;
        ++scheduled;
        CHECK(h.hour == 22 || h.hour == 23);
        for (const auto& w : h.warnings)
            std::fprintf(stderr, "%s %02d: %s\n", to_string(h.date).c_str(), h.hour, w.c_str());
        CHECK(h.warnings.empty());
        CHECK(h.gap <= 30'000);
        Ms ids = 0;
        bool series = false, after_dark = false;
        int night_eggs = 0;
        for (const auto& i : h.items) {
            if (std::getenv("NHTV_PRINT"))
                std::fprintf(stderr, "%s %s %lld\n", to_string(h.date).c_str(), i.asset->id.c_str(), (long long)i.length);
            series |= i.asset->category == "nhtv-series";
            after_dark |= i.asset->category == "nhtv-after-dark";
            if (eggs.count(i.asset->id)) {
                ++night_eggs;
                eggs_aired.insert(i.asset->id);
            }
            if (i.asset->folder == "nhtv/ids")
                ids += i.length;
        }
        if (h.hour == 22) {
            CHECK(series);     // the series opens the night
            CHECK(after_dark); // then the station's own late show
            CHECK(night_eggs >= 1);
        } else {
            CHECK(!series && !after_dark);
            CHECK(night_eggs >= 3);
        }
        CHECK(ids <= 300'000); // IDs only close the end of the hour
    }
    CHECK_EQ(scheduled, 14);
    CHECK_EQ(eggs_aired.size(), eggs.size()); // the eggs change nightly; a week shows all of them
}

} // namespace

int main() {
    dates();
    ladder();
    rotation_and_separation();
    demo_week();
    guide_and_grid();
    text_form();
    nhtv_rotation();
    CHECK_DONE();
}
