// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The schedule-aware media cache, with made-up master files in a temporary
// folder that the cache is told to treat as a network share.
#include "check.hpp"
#include "playplay/sched/cache.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <set>
#include <utime.h>
#include <sstream>
#include <thread>

using namespace playplay::sched;
namespace fs = std::filesystem;

namespace {

std::string root;

void put(const std::string& path, std::size_t bytes, char fill) {
    fs::create_directories(fs::path(path).parent_path());
    std::ofstream(path, std::ios::binary) << std::string(bytes, fill);
}

std::string get(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    std::stringstream s;
    s << in.rdbuf();
    return s.str();
}

CacheOptions options(const std::string& name) {
    CacheOptions o;
    o.dir = root + "/" + name + "/cache";
    o.keep_free = 0;
    o.retry_s = 3600;
    o.copy_from = {root + "/share"};
    return o;
}

void run_all(MediaCache& c) {
    for (int i = 0; i < 50 && c.step(true); ++i) {
    }
}

void what_airs_soon() {
    Schedule s = demo_schedule();
    for (const auto& a : std::vector<Asset>(s.library.assets()))
        s.library.set_file(a.id, "/media/" + a.id + ".mp4");
    const Date monday{2026, 12, 14};
    Rotation rot;
    const auto plan = plan_days(s, rot, monday, 2);
    const std::int64_t now = station_seconds(monday, 10) + 600; // 10:10
    const auto soon = upcoming(plan, now, 2 * 3600);
    CHECK(!soon.empty());
    std::set<std::string> ids;
    for (std::size_t i = 0; i < soon.size(); ++i) {
        CHECK(ids.insert(soon[i].id).second); // each asset once
        CHECK(soon[i].air_at < now + 2 * 3600);
        CHECK(soon[i].file == "/media/" + soon[i].id + ".mp4");
        if (i)
            CHECK(soon[i - 1].air_at <= soon[i].air_at);
    }
    // Whatever is on air at 10:10 is in the list, from before 10:10.
    CHECK(soon.front().air_at <= now);
    CHECK(upcoming(plan, now, 0).size() <= 1);
    // Past the end of the plan: nothing.
    CHECK(upcoming(plan, station_seconds({2026, 12, 20}, 0), 3600).empty());
}

void copies_from_a_share() {
    put(root + "/share/a.mp4", 300000, 'a');
    put(root + "/local/b.mp4", 1000, 'b');
    MediaCache c(options("one"));
    c.want({{"a", "Promo A", root + "/share/a.mp4", 100},
            {"b", "Promo B", root + "/local/b.mp4", 200},
            {"c", "Promo C", "", 300},
            {"d", "Promo D", root + "/share/gone.mp4", 400}});
    CacheReport r = c.report(0);
    CHECK_EQ(r.waiting, 4); // nothing looked at yet
    CHECK(r.alerts.empty()); // and nothing to warn about until it has been
    run_all(c);
    r = c.report(0);
    CHECK_EQ(r.ready, 2);
    CHECK_EQ(r.missing, 2);
    CHECK(r.summary() == "2 ready, 2 missing");
    const auto a = c.play_path("a");
    CHECK(a && a->rfind(root + "/one/cache/", 0) == 0 && a->size() > 4 && a->substr(a->size() - 4) == ".mp4");
    CHECK(a && get(*a) == std::string(300000, 'a'));
    CHECK(!fs::exists(*a + ".part"));
    CHECK(c.play_path("b") == root + "/local/b.mp4"); // a local disk plays in place
    CHECK(!c.play_path("c"));
    CHECK(r.entries[2].note.find("no file") != std::string::npos);
    CHECK(r.entries[3].note.find("isn't where") != std::string::npos);
    CHECK_EQ(r.used, 300000u);
    // D airs within half an hour and its file is gone: an alert. C has no
    // file in the library at all, so nothing would play it from one: no alert.
    CHECK_EQ(r.alerts.size(), 1u);
    CHECK(!r.alerts.empty() &&
          r.alerts[0] == "Promo D airs at 00:06 and can't air: its file isn't where the library says");
    CHECK(c.report(400).alerts.size() == 1 && c.report(400).alerts[0].find("on air now") != std::string::npos);
    CHECK(c.report(-3600).alerts.empty()); // an hour early: no alert yet

    // The master changed: copied again, the old copy plays meanwhile.
    put(root + "/share/a.mp4", 300100, 'A');
    ::utime((root + "/share/a.mp4").c_str(), nullptr);
    c.want({{"a", "Promo A", root + "/share/a.mp4", 100}});
    CHECK(c.step(true));
    CHECK(get(*c.play_path("a")).size() == 300100);
    CHECK(c.report(0).ready == 1);
}

void room_and_manifest() {
    for (char x : {'p', 'q', 'r'})
        put(root + "/share/" + std::string(1, x) + ".mov", 100000, x);
    CacheOptions o = options("two");
    o.quota = 250000; // two copies
    {
        MediaCache c(o);
        c.want({{"p", "P", root + "/share/p.mov", 100}, {"q", "Q", root + "/share/q.mov", 200}});
        run_all(c);
        CHECK_EQ(c.report(0).ready, 2);
        put(o.dir + "/notes.txt", 10, 'n'); // not ours: never removed
        // R airs next; P aired longest ago and goes to make room.
        c.want({{"r", "R", root + "/share/r.mov", 300}});
        run_all(c);
        CHECK_EQ(c.report(0).ready, 1);
        CHECK(!c.play_path("p"));
        CHECK(c.play_path("q"));
        CHECK(c.play_path("r"));
        CHECK(fs::exists(o.dir + "/notes.txt"));
        CHECK(fs::exists(root + "/share/p.mov")); // the master is never touched
        CHECK_EQ(c.make_room(1'000'000), 1);       // Q isn't wanted; R is
        CHECK(!c.play_path("q") && c.play_path("r"));
    }
    // A new cache on the same folder knows its copies.
    MediaCache again(o);
    CHECK(again.play_path("r"));
    again.want({{"r", "R", root + "/share/r.mov", 300}});
    run_all(again);
    CHECK_EQ(again.report(0).ready, 1);
    // Too big for the cache at all.
    put(root + "/share/huge.mov", 300000, 'h');
    again.want({{"h", "Huge", root + "/share/huge.mov", 400}});
    run_all(again);
    const CacheReport r = again.report(0);
    CHECK_EQ(r.failed, 1);
    CHECK(r.entries[0].note.find("no room") != std::string::npos);
}

void mesh_files() {
    {
        MediaCache c(options("three"));
        c.want({{"m", "Mesh", "mesh://studio/Media/m.mp4", 10}});
        run_all(c);
        const CacheReport r = c.report(0);
        CHECK_EQ(r.failed, 1);
        CHECK(r.alerts.size() == 1 && r.alerts.back().find("couldn't be copied") != std::string::npos);
    }
    std::string asked;
    MediaCache c(options("four"), [&](const std::string& file, const std::string& dest,
                                      const MediaCache::Progress& progress, std::string*) {
        asked = file;
        std::ofstream(dest) << "mesh bytes";
        progress(10, 10);
        return true;
    });
    c.want({{"m", "Mesh", "mesh://studio/Media/m.mp4", 10}});
    run_all(c);
    CHECK(asked == "mesh://studio/Media/m.mp4");
    CHECK(c.play_path("m") && get(*c.play_path("m")) == "mesh bytes");
    CHECK(c.report(0).alerts.empty());
}

void worker_and_speed_cap() {
    put(root + "/share/slow.mp4", 300000, 's');
    CacheOptions o = options("five");
    o.rate = 1'000'000; // 1 MB/s: 0.3 s for this file
    MediaCache c(o);
    c.want({{"s", "Slow", root + "/share/slow.mp4", 100}});
    const auto t0 = std::chrono::steady_clock::now();
    c.start();
    for (int i = 0; i < 100 && !c.play_path("s"); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    const auto ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    c.stop();
    CHECK(c.play_path("s"));
    CHECK(ms >= 250);
}

void stopping_mid_copy() {
    put(root + "/share/long.mp4", 2'000'000, 'l');
    CacheOptions o = options("six");
    o.rate = 500'000; // 4 s for the whole file
    MediaCache c(o);
    c.want({{"l", "Long", root + "/share/long.mp4", 100}});
    c.start();
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    const auto t0 = std::chrono::steady_clock::now();
    c.stop(); // doesn't wait for the copy to finish
    CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(2));
    CHECK(!c.play_path("l"));
    bool part = false;
    for (const auto& e : fs::directory_iterator(o.dir))
        part = part || e.path().extension() == ".part";
    CHECK(!part); // the half copy is gone
    const CacheReport r = c.report(0);
    CHECK(r.entries.size() == 1 && r.entries[0].state == CacheState::Waiting);
}

void schedule_files() {
    Schedule s = demo_schedule();
    const std::string id = s.library.assets().front().id;
    CHECK(s.library.set_file(id, "mesh://studio/Media/id one.mp4"));
    CHECK(!s.library.set_file(id, "bad\tpath"));
    CHECK(!s.library.set_file("no such asset", "/x.mp4"));
    const std::string text = save_text(s);
    CHECK(text.find("file\t" + id + "\tmesh://studio/Media/id one.mp4\n") != std::string::npos);
    LoadError err;
    const auto back = load_text(text, &err);
    CHECK(back && back->library.find(id)->file == "mesh://studio/Media/id one.mp4");
    CHECK(!load_text("file\tnobody\t/x.mp4\n", &err));
    CHECK(err.reason.find("asset named above") != std::string::npos);
}

} // namespace

int main() {
    char tmpl[] = "/tmp/test_cache.XXXXXX";
    if (!::mkdtemp(tmpl))
        return 1;
    root = tmpl;
    what_airs_soon();
    copies_from_a_share();
    room_and_manifest();
    mesh_files();
    worker_and_speed_cap();
    stopping_mid_copy();
    schedule_files();
    fs::remove_all(root);
    CHECK_DONE();
}
