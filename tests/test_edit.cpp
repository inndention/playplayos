// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Star Edit's core: JSON, ZIP, frame maths, every timeline edit with undo
// and redo, and a project saved and opened again.
#include "check.hpp"

#define CHECK_STR(a, b)                                                                            \
    do {                                                                                           \
        if (!(std::string(a) == std::string(b))) {                                                 \
            std::fprintf(stderr, "%s:%d: CHECK_STR failed: \"%s\" vs \"%s\"\n", __FILE__, __LINE__, \
                         std::string(a).c_str(), std::string(b).c_str());                          \
            ++playplay::check::failures;                                                           \
        }                                                                                          \
    } while (0)
#include "playplay/edit/json.hpp"
#include "playplay/edit/probe.hpp"
#include "playplay/edit/project.hpp"
#include "playplay/edit/srt.hpp"
#include "playplay/edit/zip.hpp"

#include <cstdio>
#include <fstream>
#include <vector>
#include <cstdlib>
#include <string>
#include <unistd.h>

using namespace playplay::edit;
namespace json = playplay::json;

namespace {

constexpr Us S = kSecond;

void json_basics() {
    auto v = json::parse(R"( {"a": [1, 2.5, -3e2, true, null], "b": {"c": "x\"y\\z\u00e9\ud83d\ude00"}, "a2": 0} )");
    CHECK(v.has_value());
    CHECK_EQ((*v)["a"].size(), std::size_t(5));
    CHECK_EQ((*v)["a"].items()[1].as_number(), 2.5);
    CHECK_EQ((*v)["a"].items()[2].as_int(), -300);
    CHECK((*v)["a"].items()[4].is_null());
    CHECK_STR((*v)["b"]["c"].as_string(), std::string("x\"y\\z\xC3\xA9\xF0\x9F\x98\x80"));
    CHECK((*v)["missing"]["deeper"].is_null());
    // keys keep their order, and dump → parse gives the same value
    std::string once = json::dump(*v);
    CHECK_STR(once.substr(0, 6), std::string("{\"a\":["));
    auto again = json::parse(json::dump(*v, 2));
    CHECK(again.has_value() && *again == *v);
    // bad texts
    json::ParseError e;
    CHECK(!json::parse("{\"a\":1,}", &e));
    CHECK(!json::parse("[1 2]"));
    CHECK(!json::parse("01"));
    CHECK(!json::parse("\"\\ud800\""));
    CHECK(!json::parse("{} x"));
    CHECK(!json::parse(std::string(300, '[') + std::string(300, ']')));
    CHECK(json::parse(std::string(200, '[') + std::string(200, ']')).has_value());
    CHECK_STR(json::quote("a\nb\x01"), std::string("\"a\\nb\\u0001\""));
    CHECK_STR(json::dump(json::Value(std::int64_t(3'000'000'000))), std::string("3000000000"));
}

void zip_round_trip() {
    std::string big(100000, 'a');
    for (std::size_t i = 0; i < big.size(); i += 7) big[i] = char('a' + i % 26);
    std::string bytes = zip::write({{"project.json", "{}"}, {"media/big.txt", big}, {"empty", ""}});
    auto back = zip::read(bytes);
    CHECK(back.has_value());
    CHECK_EQ(back->size(), std::size_t(3));
    CHECK_STR((*back)[1].name, std::string("media/big.txt"));
    CHECK((*back)[1].data == big);
    CHECK(bytes.size() < big.size() / 2); // deflated
    std::string broken = bytes;
    broken[broken.size() / 3] ^= 0x55; // inside the packed data
    std::string why;
    CHECK(!zip::read(broken, &why));
    CHECK(!why.empty());
    CHECK(!zip::read("not a zip"));
}

void frames() {
    Format f; // 29.97
    CHECK_EQ(f.frame(), Us(33366));
    CHECK_EQ(f.frame_number(0), 0);
    CHECK_EQ(f.frame_number(f.frame_time(1799)), 1799);
    CHECK_EQ(f.frame_number(f.frame_time(1799) - 1), 1798);
    CHECK_EQ(f.frame_time(30000), 1001 * S);
    CHECK_STR(timecode(1001 * S, f), std::string("00:16:40:00"));
    CHECK_STR(timecode(f.frame_time(31), f), std::string("00:00:01:01"));
    CHECK(format_preset("vertical").has_value() && format_preset("vertical")->height == 1920);
    CHECK(!format_preset("nonsense"));
    CHECK_EQ(value_at({}, 5), 1.0);
    std::vector<Key> keys{{0, 0}, {10, 1}, {20, 0.5}};
    CHECK_EQ(value_at(keys, -5), 0.0);
    CHECK_EQ(value_at(keys, 5), 0.5);
    CHECK_EQ(value_at(keys, 15), 0.75);
    CHECK_EQ(value_at(keys, 99), 0.5);
}

Project sample() {
    Project p = Project::blank();
    p.add_media({"a", "/media/a.mp4", "", MediaKind::Video, 60 * S, {}});
    p.add_media({"b", "/media/b.mp4", "", MediaKind::Video, 20 * S, {}});
    p.add_media({"song", "/media/song.wav", "", MediaKind::Audio, 180 * S, {}});
    p.add_media({"logo", "/media/logo.png", "", MediaKind::Image, 0, {}});
    return p;
}

std::vector<Us> starts(const Editor& e, int track) {
    std::vector<Us> s;
    for (const auto& c : e.project().tracks[std::size_t(track)].clips) s.push_back(c.start);
    return s;
}

void placing() {
    Editor e(sample());
    CHECK_STR(e.project().media[0].name, std::string("a.mp4"));
    auto a = e.add_media(0, "a", 0, 10 * S);
    auto b = e.add_media(0, "b", 10 * S);
    CHECK(a && b);
    CHECK_EQ(e.project().duration(), 30 * S);
    // wrong tracks
    CHECK(!e.add_media(4, "logo", 0));         // a picture on the music track
    CHECK(!e.add_media(0, "song", 0));         // music on V1
    CHECK(e.add_media(4, "song", 0, 30 * S)); // music on Music
    CHECK(!e.add_media(0, "a", 0, 61 * S));    // longer than the media
    CHECK(!e.add_media(0, "nope", 0));
    // overwrite in the middle of b cuts it in two
    auto l = e.add_media(0, "logo", 15 * S, 2 * S);
    CHECK(l);
    CHECK((starts(e, 0) == std::vector<Us>{0, 10 * S, 15 * S, 17 * S}));
    const Track& v1 = e.project().tracks[0];
    CHECK_EQ(v1.clips[3].in, 7 * S); // b's source continues where it was
    CHECK_EQ(v1.clips[3].length, 13 * S);
    CHECK(v1.clips[3].id != b);
    CHECK_EQ(e.project().duration(), 30 * S);
    // insert pushes the rest right
    auto c = e.add_card(0, {"title", "Hello", "", 0x223344}, 10 * S, 3 * S, Place::Insert);
    CHECK(c);
    CHECK((starts(e, 0) == std::vector<Us>{0, 10 * S, 13 * S, 18 * S, 20 * S}));
    CHECK_EQ(e.project().duration(), 33 * S);
    CHECK(!e.add_card(3, {"title", "x", "", 0}, 0, S)); // a card on the voice track
    // undo all the way and back
    int undos = 0;
    while (e.undo()) ++undos;
    CHECK_EQ(undos, 5);
    CHECK(e.project().tracks[0].clips.empty());
    while (e.redo()) {}
    CHECK_EQ(e.project().duration(), 33 * S);
    CHECK(e.dirty());
}

void trims() {
    Editor e(sample());
    auto a = e.add_media(0, "a", 0, 10 * S);
    auto b = e.add_media(0, "b", 10 * S, 10 * S);
    // plain trims can't run into the neighbour or past the media
    CHECK(!e.trim_end(a, S));
    CHECK(!e.trim_start(a, -S));        // source starts at 0
    CHECK(e.trim_start(b, 2 * S));      // b now 12-20, source 2-10
    CHECK_EQ(e.project().find(b)->start, 12 * S);
    CHECK_EQ(e.project().find(b)->in, 2 * S);
    CHECK(e.trim_end(a, S));           // a 0-11 into the gap
    CHECK(!e.trim_end(a, 2 * S));
    CHECK(!e.trim_end(a, -11 * S));    // no clip shorter than a frame
    // ripple trims move what follows
    CHECK(e.trim_end(a, -3 * S, true)); // a 0-8, b 9-17
    CHECK_EQ(e.project().find(b)->start, 9 * S);
    CHECK(e.trim_start(b, S, true));    // b keeps its place, loses a second, nothing after it
    CHECK_EQ(e.project().find(b)->start, 9 * S);
    CHECK_EQ(e.project().find(b)->in, 3 * S);
    CHECK_EQ(e.project().find(b)->length, 7 * S);
    // roll the cut: close the gap first
    CHECK(e.move(b, 0, 8 * S));
    CHECK(e.roll(a, 2 * S));
    CHECK_EQ(e.project().find(a)->length, 10 * S);
    CHECK_EQ(e.project().find(b)->start, 10 * S);
    CHECK_EQ(e.project().find(b)->in, 5 * S);
    CHECK(!e.roll(a, 6 * S)); // b would be shorter than a frame... or past its media
    CHECK(!e.roll(b, S));     // nothing after b
    // slip shows another part of the source in the same place
    CHECK(e.slip(b, -2 * S));
    CHECK_EQ(e.project().find(b)->in, 3 * S);
    CHECK_EQ(e.project().find(b)->start, 10 * S);
    CHECK(!e.slip(b, 20 * S));
    // locked tracks refuse everything
    CHECK(e.set_track(0, false, true));
    CHECK(!e.trim_end(b, -S));
    CHECK(!e.remove(a));
    CHECK(!e.add_media(0, "a", 30 * S));
    CHECK(e.set_track(0, false, false));
}

void cuts_and_deletes() {
    Editor e(sample());
    auto a = e.add_media(0, "a", 0, 10 * S);
    auto g = e.add_card(2, {"lower-third", "Name", "Title", 0}, 2 * S, 6 * S);
    CHECK(e.set_key(a, false, {0, 0}));
    CHECK(e.set_key(a, false, {10 * S, 1}));
    CHECK(e.set_fades(a, S, S));
    auto r = e.split(a, 4 * S);
    CHECK(r);
    const Clip* left = e.project().find(a);
    const Clip* right = e.project().find(r);
    CHECK_EQ(left->length, 4 * S);
    CHECK_EQ(right->in, 4 * S);
    CHECK_EQ(left->fade_out, Us(0));
    CHECK_EQ(right->fade_in, Us(0));
    CHECK_EQ(left->fade_in, S);
    // the opacity ramp carries on across the cut
    CHECK_EQ(value_at(left->opacity, 4 * S), 0.4);
    CHECK_EQ(value_at(right->opacity, 0), 0.4);
    CHECK_EQ(value_at(right->opacity, 6 * S), 1.0);
    CHECK(!e.split(a, 0));
    CHECK(!e.split(a, 4 * S));
    // razor cuts every track at once
    CHECK_EQ(e.razor(6 * S), 2);
    CHECK_EQ(e.project().tracks[0].clips.size(), std::size_t(3));
    CHECK_EQ(e.project().tracks[2].clips.size(), std::size_t(2));
    CHECK_STR(e.project().tracks[2].clips[1].card->text, std::string("Name"));
    // ripple delete closes the gap, lift leaves it
    CHECK(e.remove(r, true));
    CHECK((starts(e, 0) == std::vector<Us>{0, 4 * S}));
    CHECK_EQ(e.project().duration(), 8 * S);
    CHECK(e.remove(g));
    CHECK_EQ(e.project().tracks[2].clips.size(), std::size_t(1));
    // markers, snapping and in/out
    e.add_marker(5 * S, "B-roll");
    e.add_marker(S, "Open");
    CHECK_STR(e.project().markers.front().label, std::string("Open"));
    CHECK_EQ(e.snap(5 * S + 100'000, 200'000), 5 * S);
    CHECK_EQ(e.snap(4 * S + 50'000, 200'000), 4 * S);
    CHECK_EQ(e.snap(9 * S, 200'000), 9 * S);
    CHECK_EQ(e.snap(9 * S, 200'000, 0, 9 * S + 1000), 9 * S + 1000);
    CHECK(e.remove_marker(S));
    CHECK(!e.remove_marker(S));
    e.set_in_out(6 * S, 2 * S);
    CHECK_EQ(e.project().in, 2 * S);
    CHECK_EQ(e.project().out, 6 * S);
}

void speed_and_transitions() {
    Editor e(sample());
    auto a = e.add_media(0, "a", 0, 10 * S);
    auto b = e.add_media(0, "b", 20 * S, 10 * S);
    CHECK(e.set_speed(a, 2));
    CHECK_EQ(e.project().find(a)->length, 5 * S);
    CHECK_EQ(e.project().find(a)->out(), 10 * S);
    CHECK(e.set_speed(a, 0.5)); // back to 20 s, filling the gap exactly
    CHECK_EQ(e.project().find(a)->length, 20 * S);
    CHECK(!e.set_speed(a, 0.25)); // would run into b
    CHECK(!e.set_speed(a, 0));
    CHECK(e.set_transition(b, {TransitionKind::Dissolve, S, {}}));
    CHECK(!e.set_transition(b, {TransitionKind::Stinger, S, "nope"}));
    CHECK(!e.set_transition(b, {TransitionKind::Dip, 11 * S, {}}));
    CHECK_EQ(e.project().find(b)->transition.kind, TransitionKind::Dissolve);
}

void files() {
    Editor e(sample());
    e.set_title("Morning promo");
    auto a = e.add_media(0, "a", 0, 10 * S);
    e.add_card(2, {"title", "Good \"morning\"", "Line two", 0x0A1B2C}, S, 3 * S);
    e.add_media(4, "song", 0, 30 * S);
    e.set_key(a, true, {2 * S, 0.5});
    e.set_transition(a, {TransitionKind::Dip, 500'000, {}});
    e.add_marker(3 * S, "Logo");
    Project p = e.project();
    p.extra["futureKey"] = json::Value(42);
    p.tracks[0].clips[0].extra["look"] = "warm";

    char dir[] = "/tmp/test_edit_XXXXXX";
    CHECK(mkdtemp(dir) != nullptr);
    std::string path = std::string(dir) + "/promo.starproj";
    std::string why;
    CHECK(save_project(p, path, &why));
    auto back = load_project(path, &why);
    CHECK(back.has_value());
    if (back) {
        CHECK(json::dump(to_json(*back)) == json::dump(to_json(p)));
        CHECK_STR(back->title, std::string("Morning promo"));
        CHECK_EQ((*back).extra["futureKey"].as_int(), 42);
        CHECK_STR(back->tracks[0].clips[0].extra["look"].as_string(), std::string("warm"));
        CHECK_EQ(back->tracks[2].clips[0].card->colour, 0x0A1B2Cu);
        CHECK_EQ(back->next_id, p.next_id);
        CHECK(!scene_link(back->tracks[0].clips[0]).has_value());
    }
    // A clip PlayPlay Studio rendered keeps its scene link through a save,
    // and its scene tools become studio.py commands.
    {
        Project q = p;
        json::Value sc = json::Value::object();
        sc["studio"] = "/w/show.ppstudio";
        sc["shot"] = "s9";
        sc["name"] = "Valley";
        sc["state"] = 12;
        sc["key"] = "abc";
        q.tracks[0].clips[0].extra["scene"] = sc;
        std::string spath = std::string(dir) + "/scene.starproj";
        CHECK(save_project(q, spath, &why));
        auto sb = load_project(spath, &why);
        CHECK(sb.has_value());
        if (sb) {
            auto l = scene_link(sb->tracks[0].clips[0]);
            CHECK(l.has_value());
            if (l) {
                CHECK_STR(l->shot, std::string("s9"));
                CHECK_STR(l->state, std::string("12"));
                auto cmds = scene_commands(*l, spath, {"regrade", "warmer"}, "/a");
                CHECK_EQ(cmds.size(), std::size_t(2));
                if (cmds.size() == 2) {
                    CHECK_STR(cmds[0][1], std::string("/a/studio.py"));
                    CHECK_STR(cmds[0][2] + " " + cmds[0][4] + " " + cmds[0][5], std::string("mod s9 regrade"));
                    CHECK_STR(cmds[1][2], std::string("rerender"));
                    CHECK_STR(cmds[1].back(), spath);
                }
                auto undo = scene_commands(*l, spath, {"undo"}, "/a");
                CHECK(undo.size() == 2 && undo[0][2] == "undo" && undo[1][2] == "render");
            }
        }
        CHECK(!scene_tools().empty());
        std::remove(spath.c_str());
    }
    // a bare project.json opens too
    std::string bare = std::string(dir) + "/project.json";
    if (FILE* f = std::fopen(bare.c_str(), "w")) {
        std::string t = json::dump(to_json(p));
        std::fwrite(t.data(), 1, t.size(), f);
        std::fclose(f);
    }
    CHECK(load_project(bare).has_value());
    // damaged projects are refused with a reason
    json::Value bad = to_json(p);
    bad["tracks"].items()[0]["clips"].items()[0]["media"] = "gone";
    CHECK(!from_json(bad, &why));
    CHECK(why.find("missing media") != std::string::npos);
    json::Value newer = to_json(p);
    newer["version"] = 2;
    CHECK(!from_json(newer, &why));
    CHECK(!load_project(std::string(dir) + "/none.starproj", &why));
    std::remove(path.c_str());
    std::remove(bare.c_str());
    rmdir(dir);
}

// Lengths from file headers, without decoding anything.
void captions() {
    using namespace playplay::edit;
    const std::string srt = "\xEF\xBB\xBF" "1\r\n00:00:01,000 --> 00:00:02,500\r\n<i>Good morning</i>\r\nand welcome\r\n\r\n"
                            "2\n00:00:04.2 --> 00:00:05,000 X1:10\n{\\an8}Weather next\n\n"
                            "3\n00:00:09,000 --> 00:00:08,000\nbackwards\n\n"
                            "4\nnot a time\nnothing\n\n"
                            "5\n00:00:07,000 --> 00:00:07,500\n\n";
    const auto cues = parse_srt(srt);
    CHECK_EQ(cues.size(), 2u);
    if (cues.size() == 2) {
        CHECK_EQ(cues[0].start, kSecond);
        CHECK_EQ(cues[0].end, 2'500'000);
        CHECK(cues[0].text == "Good morning and welcome");
        CHECK_EQ(cues[1].start, 4'200'000);
        CHECK(cues[1].text == "Weather next");
    }
    CHECK(parse_srt("").empty());
    CHECK(parse_srt("00:00:01,000 --> 00:61:00,000\nx\n").empty());

    Editor ed;
    const std::size_t tracks = ed.project().tracks.size();
    CHECK_EQ(ed.add_captions(cues, 10 * kSecond), 2);
    CHECK_EQ(ed.project().tracks.size(), tracks + 1);
    const Track& t = ed.project().tracks.back();
    CHECK(t.name == "Captions");
    CHECK_EQ(t.clips.size(), 2u);
    if (t.clips.size() == 2) {
        CHECK_EQ(t.clips[0].start, ed.project().format.to_frame(11 * kSecond));
        CHECK(t.clips[0].card && t.clips[0].card->style == "caption");
        CHECK(t.clips[1].card->text == "Weather next");
    }
    // A second batch goes on the same track; one undo takes it back.
    CHECK_EQ(ed.add_captions({{0, kSecond, "Hello"}}, 0), 1);
    CHECK_EQ(ed.project().tracks.size(), tracks + 1);
    CHECK_EQ(ed.project().tracks.back().clips.size(), 3u);
    CHECK(ed.undo());
    CHECK_EQ(ed.project().tracks.back().clips.size(), 2u);
    // Nothing usable: no change, no undo step.
    CHECK(ed.undo());
    CHECK_EQ(ed.project().tracks.size(), tracks);
    CHECK_EQ(ed.add_captions({{0, kSecond, ""}}, -5 * kSecond), 0);
    CHECK_EQ(ed.project().tracks.size(), tracks);
}

void probing() {
    char dir[] = "/tmp/pp-probe-XXXXXX";
    CHECK(mkdtemp(dir) != nullptr);
    const std::string d = dir;
    auto put = [](const std::string& path, const std::vector<unsigned char>& b) {
        std::ofstream f(path, std::ios::binary);
        f.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
    };
    auto be32 = [](std::vector<unsigned char>& b, std::uint32_t v) {
        for (int s = 24; s >= 0; s -= 8)
            b.push_back(static_cast<unsigned char>(v >> s));
    };
    auto le32 = [](std::vector<unsigned char>& b, std::uint32_t v) {
        for (int s = 0; s <= 24; s += 8)
            b.push_back(static_cast<unsigned char>(v >> s));
    };
    auto tag = [](std::vector<unsigned char>& b, const char* t) { b.insert(b.end(), t, t + 4); };

    // MP4: ftyp, mdat, then moov holding mvhd (timescale 600, 18000 = 30 s).
    std::vector<unsigned char> mp4;
    be32(mp4, 16); tag(mp4, "ftyp"); tag(mp4, "isom"); be32(mp4, 0);
    be32(mp4, 16); tag(mp4, "mdat"); be32(mp4, 0); be32(mp4, 0);
    be32(mp4, 8 + 8 + 20); tag(mp4, "moov");
    be32(mp4, 8 + 20); tag(mp4, "mvhd");
    be32(mp4, 0); be32(mp4, 0); be32(mp4, 0); be32(mp4, 600); be32(mp4, 18000);
    put(d + "/clip.mp4", mp4);
    auto p = probe_media(d + "/clip.mp4");
    CHECK(p.container == "mp4");
    CHECK_EQ(p.length_ms, 30000);

    // WAV: 48 kHz 16-bit stereo, 2.5 s of silence.
    std::vector<unsigned char> wav;
    const std::uint32_t data = 48000 * 4 * 5 / 2;
    tag(wav, "RIFF"); le32(wav, 36 + data); tag(wav, "WAVE");
    tag(wav, "fmt "); le32(wav, 16);
    wav.push_back(1); wav.push_back(0); wav.push_back(2); wav.push_back(0);
    le32(wav, 48000); le32(wav, 48000 * 4); wav.push_back(4); wav.push_back(0); wav.push_back(16); wav.push_back(0);
    tag(wav, "data"); le32(wav, data);
    wav.resize(wav.size() + data, 0);
    put(d + "/voice.wav", wav);
    p = probe_media(d + "/voice.wav");
    CHECK(p.container == "wav");
    CHECK_EQ(p.length_ms, 2500);

    // Transport stream: PCR on PID 0x100, 4 s apart.
    std::vector<unsigned char> ts;
    auto packet = [&](bool pcr, std::uint64_t base) {
        std::vector<unsigned char> t(188, 0xff);
        t[0] = 0x47; t[1] = 0x01; t[2] = 0x00;
        if (pcr) {
            t[3] = 0x30; t[4] = 7; t[5] = 0x10;
            t[6] = static_cast<unsigned char>(base >> 25); t[7] = static_cast<unsigned char>(base >> 17);
            t[8] = static_cast<unsigned char>(base >> 9); t[9] = static_cast<unsigned char>(base >> 1);
            t[10] = static_cast<unsigned char>((base & 1) << 7); t[11] = 0;
        } else {
            t[3] = 0x10;
        }
        ts.insert(ts.end(), t.begin(), t.end());
    };
    packet(true, 90000);
    for (int i = 0; i < 50; ++i)
        packet(false, 0);
    packet(true, 90000 * 5);
    put(d + "/air.ts", ts);
    p = probe_media(d + "/air.ts");
    CHECK(p.container == "ts");
    CHECK_EQ(p.length_ms, 4000);

    put(d + "/junk.mp4", {1, 2, 3});
    CHECK_EQ(probe_media(d + "/junk.mp4").length_ms, 0);
    CHECK_EQ(probe_media(d + "/missing.mp4").length_ms, 0);
    CHECK(media_kind("A.MOV") == "video" && media_kind("x.wav") == "audio");
    CHECK(media_kind("logo.png") == "image" && media_kind("cut.starproj") == "project");
    CHECK(media_kind("notes") == "other");
    for (const char* f : {"/clip.mp4", "/voice.wav", "/air.ts", "/junk.mp4"})
        std::remove((d + f).c_str());
    rmdir(dir);
}

} // namespace

int main() {
    json_basics();
    zip_round_trip();
    frames();
    placing();
    trims();
    cuts_and_deletes();
    speed_and_transitions();
    files();
    probing();
    captions();
    CHECK_DONE();
}
