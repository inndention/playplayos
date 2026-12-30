// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Star Edit's scene tools in the console: scene.look, scene.audio,
// scene.render, scene.jobs, review.open and review.import. The engine
// (anim/pp_scene.py) runs only where Python, numpy and ffmpeg are there; the
// argument checks and review notes into markers run everywhere.
#include "check.hpp"
#include "playplay/console/desktop.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <string>

using namespace playplay;
using namespace playplay::console;

namespace {

bool has(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }

json::Value obj(const std::string& text) {
    auto v = json::parse(text);
    return v ? *v : json::Value::object();
}

} // namespace

int main(int argc, char** argv) {
    if (argc > 1) // the source tree's anim folder, from ctest
        ::setenv("PLAYPLAY_ANIM", argv[1], 1);
    char tmpl[] = "/tmp/pp-scene-XXXXXX";
    const std::string dir = ::mkdtemp(tmpl);
    ::mkdir((dir + "/state").c_str(), 0755);
    DesktopConfig dc;
    dc.web = false;
    dc.state_dir = dir + "/state";
    dc.ai_key_file = dir + "/no-keys";
    dc.files_home = dir;
    dc.media_folder = dir + "/media";
    Desktop dk(dc);
    Actions& a = dk.actions();
    for (const char* n : {"scene.look", "scene.audio", "scene.render", "scene.jobs", "review.open", "review.import"})
        CHECK(a.has(n));

    // Arguments are checked before anything runs.
    CHECK(!a.call("scene.look", obj("{}"), "test").ok);
    CHECK(!a.call("scene.look", obj(R"({"path":"/no/such.mp4"})"), "test").ok);
    CHECK(!a.call("scene.look", obj(R"({"path":"/etc/hostname","mood":"grumpy"})"), "test").ok);
    CHECK(!a.call("scene.look", obj(R"({"path":"/etc/hostname","style":"oil"})"), "test").ok);
    CHECK(!a.call("scene.look", obj(R"({"path":"/etc/hostname","intensity":5})"), "test").ok);
    CHECK(!a.call("scene.look", obj(R"({"media":"nothing"})"), "test").ok);
    CHECK(!a.call("scene.audio", obj(R"({"path":"/etc/hostname"})"), "test").ok); // nothing to do
    CHECK(!a.call("scene.audio", obj(R"({"path":"/etc/hostname","room":"bathroom"})"), "test").ok);
    CHECK(!a.call("scene.audio", obj(R"({"path":"/etc/hostname","widen":3})"), "test").ok);
    CHECK(!a.call("scene.audio", obj(R"({"path":"/etc/hostname","room":"hall","distance":-1})"), "test").ok);
    CHECK(!a.call("scene.render", obj(R"({"shots":"/no/such.json"})"), "test").ok);
    CHECK(!a.call("review.open", obj(R"({"port":80})"), "test").ok);
    CHECK(a.call("scene.jobs", obj("{}"), "test").value.size() == 0);

    // Review notes into markers: open notes only, each once, and a marker already at that time stays.
    {
        std::ofstream(dir + "/news.mp4.review.json")
            << R"({"format":"playplay-review/1","fps":25,"notes":[)"
               R"({"id":"a","t":1.0,"cat":"timing","text":"cut two frames earlier","done":false},)"
               R"({"id":"b","t":2.5,"t2":3.0,"cat":"look","text":"too dark\nhere","done":false},)"
               R"({"id":"c","t":4.0,"cat":"audio","text":"already fixed","done":true}]})";
        CHECK(!a.call("review.import", obj(R"({"notes":"/etc/hostname"})"), "test").ok);
        CHECK(!a.call("review.import", obj(R"({"notes":"/no/such.json"})"), "test").ok);
        const auto r = a.call("review.import", obj(R"({"notes":")" + dir + R"(/news.mp4","offset_us":1000000})"), "test");
        CHECK(r.ok && r.value["added"].as_int() == 2);
        const auto again =
            a.call("review.import", obj(R"({"notes":")" + dir + R"(/news.mp4.review.json","offset_us":1000000})"), "test");
        CHECK(again.ok && again.value["added"].as_int() == 0 && again.value["already_there"].as_int() == 2);
        const auto all = a.call("review.import", obj(R"({"notes":")" + dir + R"(/news.mp4","done":true})"), "test");
        CHECK(all.ok && all.value["added"].as_int() == 3); // at 0 offset: new times
        const json::Value st = a.call("edit.status", obj("{}"), "test").value;
        const std::string s = json::dump(st);
        CHECK(has(s, "[note timing] cut two frames earlier"));
        CHECK(has(s, "[note look] too dark here"));
        // The operator's own marker stays where it is; a note at that moment goes a microsecond later.
        CHECK(a.call("edit.seek", obj(R"({"us":6000000})"), "test").ok);
        CHECK(a.call("edit.do", obj(R"({"what":"marker"})"), "test").ok);
        std::int64_t mine = -1;
        const json::Value before = a.call("edit.status", obj("{}"), "test").value;
        for (const auto& m : before["markers"].items())
            if (m["label"].str().empty())
                mine = m["at_us"].as_int();
        CHECK(mine >= 0); // the playhead stays inside the (empty) timeline
        std::ofstream(dir + "/clash.review.json")
            << R"({"format":"playplay-review/1","notes":[{"id":"d","t":)" << std::setprecision(12) << double(mine) / 1e6
            << R"(,"cat":"content","text":"same moment","done":false}]})";
        CHECK(a.call("review.import", obj(R"({"notes":")" + dir + R"(/clash.review.json"})"), "test").ok);
        bool kept = false, moved = false;
        const json::Value after = a.call("edit.status", obj("{}"), "test").value;
        for (const auto& m : after["markers"].items()) {
            kept |= m["at_us"].as_int() == mine && m["label"].str().empty();
            moved |= m["at_us"].as_int() == mine + 1 && has(m["label"].str(), "same moment");
        }
        CHECK(kept && moved);
    }

    // The engine itself, where it can run.
    const bool tools = std::system("python3 -c 'import numpy' >/dev/null 2>&1 && ffmpeg -version >/dev/null 2>&1") == 0;
    if (tools && argc > 1) {
        const std::string clip = dir + "/clip.mp4";
        CHECK(std::system(("ffmpeg -nostdin -loglevel error -f lavfi -i testsrc=s=160x90:r=10:d=1 -f lavfi -i "
                           "sine=d=1 -c:v libx264 -pix_fmt yuv420p -c:a aac -shortest '" + clip + "'").c_str()) == 0);
        const auto au = a.call("scene.audio", obj(R"({"path":")" + clip + R"(","room":"hall","widen":1.3})"), "test");
        CHECK(au.ok);
        dk.scene_wait();
        const json::Value jobs = a.call("scene.jobs", obj("{}"), "test").value;
        CHECK(jobs.size() == 1);
        if (jobs.size() == 1) {
            const auto& j = jobs.items()[0];
            CHECK(j["state"].str() == "done");
            CHECK(has(j["out"].str(), "/media/Renders/clip hall wide.wav"));
            CHECK(::access(j["out"].str().c_str(), R_OK) == 0);
        }
        bool alerted = false;
        for (const auto& al : dk.alerts())
            alerted |= has(al.text, "Scene audio finished");
        CHECK(alerted);
    }

    std::filesystem::remove_all(dir);
    if (playplay::check::failures)
        std::fprintf(stderr, "%d failures\n", playplay::check::failures);
    return playplay::check::failures ? 1 : 0;
}
