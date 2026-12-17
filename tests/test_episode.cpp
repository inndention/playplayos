// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// No Humans TV episodes (docs/nhtv.md): a script of beats becomes lines on a
// timeline, rig states, camera cuts, graphics, stems and a program mix. The
// voices here are a stand-in that hums for as long as the text is, so the
// timeline is known to the sample.
#include "check.hpp"
#include "playplay/show/episode.hpp"
#include "playplay/show/scene.hpp"
#include "playplay/gfx/image.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <numbers>
#include <string>
#include <unistd.h>
#include <vector>

using namespace playplay;
using namespace playplay::show;

namespace {

// 0.05 s of speech per character at 24 kHz (Kokoro's rate), with 0.3 s of
// silence each side that the producer trims.
std::optional<WavClip> hum(const CastMember& who, const std::string& text, std::string* error) {
    if (text.find("FAIL") != std::string::npos) {
        if (error)
            *error = "no voice";
        return std::nullopt;
    }
    WavClip c;
    c.rate = 24000;
    c.channels = 1;
    const std::size_t pad = 7200, n = text.size() * 1200;
    c.samples.assign(pad + n + pad, 0.0f);
    const double hz = 110.0 + double(who.kokoro) * 20.0;
    for (std::size_t i = 0; i < n; ++i)
        c.samples[pad + i] = float(0.5 * std::sin(2 * std::numbers::pi * hz * double(i) / 24000.0));
    return c;
}

// A quick stand-in for checking every script in the show pack: a short tick
// per character, so two hours of shows produce in seconds even in sanitizer
// builds. Timing still grows with the text.
std::optional<WavClip> blip(const CastMember&, const std::string& text, std::string*) {
    WavClip c;
    c.rate = 24000;
    c.channels = 1;
    c.samples.assign(480 + text.size() * 48, 0.25f);
    return c;
}

json::Value parse(const char* s) {
    auto v = json::parse(s);
    if (!v) {
        std::fprintf(stderr, "bad JSON in the test\n");
        std::abort();
    }
    return *v;
}

const char* kEpisode = R"({
  "episode_id": "test_ep",
  "title": "Test episode",
  "head": 1.0, "tail": 2.0, "gap": 0.5,
  "monitor_stem": "caller",
  "cameras": {
    "CAM_1_WIDE": {"x": 0.5, "y": 0.5, "zoom": 1},
    "CAM_2_GARY_CU": {"x": 0.3, "y": 0.5, "zoom": 2},
    "CAM_3_VIXEN_CU": {"x": 0.7, "y": 0.5, "zoom": 2}
  },
  "cast": {
    "gary": {"name": "Gary", "rig": "Gary", "camera": "CAM_2_GARY_CU", "kokoro": 6, "pan": -0.5},
    "vixen": {"name": "Vixen", "rig": "vixen", "camera": "CAM_3_VIXEN_CU", "kokoro": 1, "pan": 0.5},
    "darlene": {"name": "Darlene", "kokoro": 3, "phone": true},
    "mara": {"name": "Mara", "kokoro": 7, "bus": "talkback"}
  },
  "beats": [
    {"cam": "CAM_1_WIDE"},
    {"cam": "auto"},
    {"cg": "lower_third", "fields": {"name": "Gary", "title": "Host"}, "seconds": 3},
    {"say": "gary", "text": "0123456789012345678901234567890123456789"},
    {"say": "vixen", "text": "0123456789", "react": {"gary": "listening_surprised"}},
    {"say": "mara", "text": "01234"},
    {"say": "gary", "text": "01234567890123456789012345678901234567890123456789"},
    {"say": "darlene", "text": "0123456789", "cut_in": 1.0},
    {"pause": 1.0},
    {"event": "THROW_TO_WEATHER", "who": "gary", "data": {"cpu_c": 81}},
    {"say": "vixen", "text": "01234", "cam": "CAM_1_WIDE"}
  ]
})";

const Scene& base() {
    static const Scene s = [] {
        Scene b = sample_scene();
        b.width = 320;
        b.height = 180;
        b.fps_num = 30;
        b.cg.clear();
        return b;
    }();
    return s;
}

} // namespace

int main() {
    auto ep = episode_from_json(parse(kEpisode));
    CHECK(ep.has_value());
    if (!ep)
        CHECK_DONE();
    CHECK_EQ(ep->cast.size(), std::size_t(4));
    CHECK(ep->cast.at("darlene").phone);
    CHECK(ep->cast.at("mara").bus == std::string("talkback"));

    std::string err;
    auto p = produce(*ep, base(), hum, &err);
    CHECK(p.has_value());
    if (!p) {
        std::fprintf(stderr, "%s\n", err.c_str());
        CHECK_DONE();
    }
    const double fps = 30;
    CHECK_EQ(p->lines.size(), std::size_t(6));

    // 1. Lines follow one another with the gap; trimmed speech is 0.05 s a
    //    character (give or take the 20 ms the trim keeps).
    const auto& l = p->lines;
    CHECK(std::abs(l[0].start - 1.5) < 1e-6);
    CHECK(std::abs((l[0].end - l[0].start) - 2.0) < 0.06);
    CHECK(std::abs(l[1].start - (l[0].end + 0.5)) < 1e-6);
    CHECK(std::abs(l[2].start - (l[1].end + 0.5)) < 1e-6);

    // 2. Darlene cuts in 1 s into Gary's long line: his line ends there,
    //    he's annoyed from that frame, and a barge-in is logged.
    CHECK(l[3].cut_off);
    CHECK(std::abs(l[4].start - (l[3].start + 1.0)) < 1e-6);
    CHECK(std::abs(l[3].end - l[4].start) < 1e-6);
    const Rig* gary = nullptr;
    for (const Rig& r : p->scene.rigs)
        if (r.name == "Gary")
            gary = &r;
    CHECK(gary != nullptr);
    if (gary) {
        CHECK(gary->stem == std::string("gary"));
        const auto cut = std::uint64_t(std::llround(l[4].start * fps));
        CHECK(gary->state_at(cut + 2) == RigState::ListeningAnnoyed);
        CHECK(gary->state_at(std::uint64_t(std::llround((l[3].start + 0.5) * fps))) == RigState::Talking);
        // Vixen's line surprised him; he listens while she talks.
        CHECK(gary->state_at(std::uint64_t(std::llround((l[1].start + 0.2) * fps))) == RigState::ListeningSurprised);
    }
    bool barge = false, weather = false;
    for (const auto& e : p->events) {
        if (e.type == "BARGE_IN" && e.who == "darlene" && e.data["host"].str() == "gary")
            barge = true;
        if (e.type == "THROW_TO_WEATHER" && e.data["cpu_c"].as_int(0) == 81)
            weather = true;
    }
    CHECK(barge);
    CHECK(weather);
    //    The rest of Gary's line never plays: the timeline goes on from Darlene.
    CHECK(std::abs(l[5].start - (l[4].end + 1.0 + 0.5)) < 1e-6);
    CHECK(std::abs(p->seconds - (l[5].end + 2.0)) < 1e-6);

    // 3. Cameras: wide, then each host's close-up as they start, then the
    //    wide shot the last line asked for. Mara and Darlene have no camera.
    const auto& cams = p->scene.cameras;
    CHECK(cams.size() >= 4);
    if (cams.size() >= 4) {
        CHECK(cams[0].name == std::string("CAM_1_WIDE"));
        CHECK(cams[1].name == std::string("CAM_2_GARY_CU"));
        CHECK(cams[2].name == std::string("CAM_3_VIXEN_CU"));
        CHECK(cams.back().name == std::string("CAM_1_WIDE"));
        CHECK_EQ(cams.back().frame, std::uint64_t(std::llround(l[5].start * fps)));
    }
    CHECK(p->scene.camera_at(std::uint64_t(std::llround((l[0].start + 0.5) * fps))).zoom > 1.9);

    // 4. The lower third waits for the next line and stays 3 s.
    CHECK_EQ(p->scene.cg.size(), std::size_t(1));
    if (!p->scene.cg.empty()) {
        CHECK_EQ(p->scene.cg[0].in_frame, std::uint64_t(45));
        CHECK_EQ(p->scene.cg[0].out_frame, std::uint64_t(135));
        CHECK(p->scene.cg[0].fields.at("name") == std::string("Gary"));
    }

    // 5. Stems: as long as the show, silent outside their lines; talkback
    //    stays off the program; Gary sits left; the monitor carries the phone.
    const std::size_t total = std::size_t(std::llround(p->seconds * 48000));
    for (const auto& [id, st] : p->stems)
        CHECK_EQ(st.size(), total);
    CHECK(p->stems.count("caller") == 1);
    auto rms = [](const std::vector<float>& v, std::size_t from, std::size_t n, std::size_t step = 1, std::size_t off = 0) {
        double s = 0;
        std::size_t k = 0;
        for (std::size_t i = from; i < from + n && i * step + off < v.size(); ++i, ++k)
            s += double(v[i * step + off]) * v[i * step + off];
        return k ? std::sqrt(s / double(k)) : 0.0;
    };
    const auto at = [](double s) { return std::size_t(std::llround(s * 48000)); };
    CHECK(rms(p->stems.at("gary"), at(l[0].start + 0.2), 4800) > 0.2);
    CHECK(rms(p->stems.at("gary"), at(l[1].start + 0.1), 4800) < 1e-6);
    CHECK(rms(p->stems.at("gary"), at(l[4].start + 0.05), 4800) < 1e-6); // cut off
    CHECK(rms(p->stems.at("caller"), at(l[4].start + 0.1), 4800) > 0.05);
    CHECK(rms(p->stems.at("caller"), at(l[0].start + 0.1), 4800) < 1e-6);
    CHECK(rms(p->stems.at("mara"), at(l[2].start + 0.05), 2400) > 0.2);
    CHECK(rms(p->program, at(l[2].start + 0.05), 2400, 2, 0) < 1e-6); // talkback, left
    CHECK(rms(p->program, at(l[2].start + 0.05), 2400, 2, 1) < 1e-6); // and right
    const double gl = rms(p->program, at(l[0].start + 0.2), 4800, 2, 0);
    const double gr = rms(p->program, at(l[0].start + 0.2), 4800, 2, 1);
    CHECK(gl > 2 * gr);
    float peak = 0;
    for (float s : p->program)
        peak = std::max(peak, std::abs(s));
    CHECK(peak <= 0.995f); // the limiter holds

    // 6. The camera crops: a close-up frame differs from the wide one, and
    //    the same frame comes out the same twice.
    {
        std::map<std::string, std::shared_ptr<const WavClip>> stems;
        for (const auto& [id, st] : p->stems) {
            auto c = std::make_shared<WavClip>();
            c->rate = 48000;
            c->channels = 1;
            c->samples = st;
            stems[id] = c;
        }
        Scene wide = p->scene;
        wide.cameras.clear();
        Compositor a(p->scene, stems), b(wide, stems), c(p->scene, stems);
        const auto f = std::uint64_t(std::llround((l[0].start + 0.5) * fps));
        gfx::Image ia, ib, ic;
        a.render(f, ia);
        b.render(f, ib);
        c.render(f, ic);
        CHECK(image_hash(ia) != image_hash(ib));
        CHECK_EQ(image_hash(ia), image_hash(ic));
        CHECK_EQ(ia.width, 320u);
        CHECK_EQ(ia.height, 180u);
    }

    // 7. The scene, lines and events save, and won't overwrite.
    {
        char tmpl[] = "/tmp/test_episode_XXXXXX";
        const char* d = mkdtemp(tmpl);
        CHECK(d != nullptr);
        if (d) {
            const std::string dir = std::string(d) + "/out";
            CHECK(write_production(*p, dir, &err));
            namespace fs = std::filesystem;
            CHECK(fs::exists(dir + "/stems/gary_iso.wav"));
            CHECK(fs::exists(dir + "/stems/caller_iso.wav"));
            CHECK(fs::exists(dir + "/bus_tx_main.wav"));
            CHECK(fs::exists(dir + "/lines.json"));
            CHECK(fs::exists(dir + "/events.jsonl"));
            auto back = load_scene(dir + "/scene.json", &err);
            CHECK(back.has_value());
            if (back) {
                CHECK_EQ(back->cameras.size(), p->scene.cameras.size());
                CHECK_EQ(back->frames, p->scene.frames);
            }
            CHECK(!write_production(*p, dir, &err));
            std::error_code ec;
            fs::remove_all(d, ec);
        }
    }

    // 8. Mistakes are refused with a reason.
    {
        auto bad = *ep;
        bad.beats = parse(R"([{"say": "nobody", "text": "hi"}])");
        CHECK(!produce(bad, base(), hum, &err));
        bad.beats = parse(R"([{"say": "gary", "text": "FAIL"}])");
        CHECK(!produce(bad, base(), hum, &err));
        bad.beats = parse(R"([{"cam": "CAM_9"}, {"say": "gary", "text": "hi"}])");
        CHECK(!produce(bad, base(), hum, &err));
        bad.beats = parse(R"([{"say": "gary", "text": "hi", "react": {"vixen": "dancing"}}])");
        CHECK(!produce(bad, base(), hum, &err));
        bad.beats = parse(R"([{"pause": 1}])");
        CHECK(!produce(bad, base(), hum, &err));
        auto norig = *ep;
        norig.cast["gary"].rig = "Keith";
        CHECK(!produce(norig, base(), hum, &err));
    }

    // 9. Crew who come and go: a voice that isn't on the set gets no cut, a
    //    caller on the monitor gets the monitor's shot, and a walk-on gets
    //    their own; the comings and goings are logged, kept in the scene,
    //    and drawn.
    {
        Scene set = base();
        Rig karen = set.rigs.front();
        karen.name = "Karen";
        karen.stem = "karen";
        karen.x = 0.5;
        karen.here = false;
        set.rigs.push_back(karen);
        auto crew = episode_from_json(parse(R"({
          "episode_id": "crew", "monitor_camera": "CAM_4_MONITOR", "gap": 0.5,
          "cameras": {
            "CAM_1_WIDE": {"x": 0.5, "y": 0.5, "zoom": 1},
            "CAM_2_GARY_CU": {"x": 0.3, "y": 0.5, "zoom": 2},
            "CAM_4_MONITOR": {"x": 0.5, "y": 0.22, "zoom": 2.6},
            "CAM_6_GUEST": {"x": 0.5, "y": 0.55, "zoom": 1.9}
          },
          "cast": {
            "gary": {"name": "Gary", "rig": "Gary", "camera": "CAM_2_GARY_CU"},
            "karen": {"name": "Karen", "rig": "Karen", "camera": "CAM_6_GUEST", "kokoro": 4}
          },
          "beats": [
            {"cam": "CAM_1_WIDE"},
            {"cam": "auto"},
            {"say": "karen", "text": "0123456789"},
            {"enter": "karen", "place": "monitor"},
            {"say": "karen", "text": "0123456789"},
            {"exit": "karen"},
            {"say": "gary", "text": "0123456789"},
            {"enter": "karen"},
            {"pause": 2.0},
            {"say": "karen", "text": "0123456789"}
          ]
        })"));
        CHECK(crew.has_value());
        if (crew) {
            CHECK(crew->monitor_camera == std::string("CAM_4_MONITOR"));
            auto made = produce(*crew, set, hum, &err);
            CHECK(made.has_value());
            if (!made)
                std::fprintf(stderr, "crew: %s\n", err.c_str());
            if (made) {
                const Scene& sc = made->scene;
                const auto& ln = made->lines;
                CHECK_EQ(ln.size(), std::size_t(4));
                auto shot = [&](double t) {
                    return sc.camera_at(std::uint64_t(std::llround(t * fps)) + 1).name;
                };
                if (ln.size() == 4) {
                    CHECK(shot(ln[0].start) == std::string("CAM_1_WIDE"));
                    CHECK(shot(ln[1].start) == std::string("CAM_4_MONITOR"));
                    CHECK(shot(ln[2].start) == std::string("CAM_2_GARY_CU"));
                    CHECK(shot(ln[3].start) == std::string("CAM_6_GUEST"));
                }
                const Rig& k = sc.rigs.back();
                CHECK_EQ(k.presence.size(), std::size_t(3));
                int ins = 0, outs = 0;
                for (const auto& e : made->events) {
                    ins += e.type == "ENTER";
                    outs += e.type == "EXIT";
                }
                CHECK_EQ(ins, 2);
                CHECK_EQ(outs, 1);
                if (k.presence.size() == 3) {
                    CHECK(k.presence[0].place == std::string("monitor"));
                    CHECK(!k.presence[1].here);
                    CHECK(k.presence[2].place == std::string("stage"));
                    std::uint64_t since = 0;
                    const auto mid = (k.presence[2].frame + kEntranceFrames / 2);
                    CHECK(k.presence_at(mid, &since).here);
                    CHECK_EQ(since, std::uint64_t(kEntranceFrames / 2));
                    CHECK(!k.presence_at(0).here);
                }

                // Kept in the scene file.
                auto again = scene_from_json(scene_to_json(sc), ".", &err);
                CHECK(again.has_value());
                if (again) {
                    CHECK(!again->rigs.back().here);
                    CHECK_EQ(again->rigs.back().presence.size(), std::size_t(3));
                }

                // Drawn: the set looks different with Karen on the monitor,
                // walking on, and standing at her spot, than with her away.
                Scene wide = sc;
                wide.cameras.clear();
                Compositor comp(wide, {});
                gfx::Image away, call, walking, there;
                comp.render(1, away);
                comp.render(k.presence[0].frame + 2, call);
                comp.render(k.presence[2].frame + kEntranceFrames / 3, walking);
                comp.render(k.presence[2].frame + kEntranceFrames + 2, there);
                CHECK(away.px != call.px);
                CHECK(away.px != there.px);
                CHECK(walking.px != there.px);
            }
        }
    }

    // 10. Every episode of every show in the show pack reads and produces.
    if (const char* src = std::getenv("PLAYPLAY_SOURCE_DIR")) {
      std::vector<std::string> episodes;
      for (const auto& show : std::filesystem::directory_iterator(std::string(src) + "/show/pack"))
          if (show.is_directory())
          for (const auto& f : std::filesystem::directory_iterator(show.path())) {
              const std::string leaf = f.path().filename().string();
              if (leaf.rfind("ep", 0) == 0 && f.path().extension() == ".json")
                  episodes.push_back(f.path().string());
          }
      std::sort(episodes.begin(), episodes.end());
      CHECK(episodes.size() >= 10);  // After Dark's two and a pilot for each of the eight spin-offs
      for (const std::string& path : episodes) {
        const char* name = path.c_str();
        auto pack = load_episode(path, &err);
        CHECK(pack.has_value());
        if (!pack)
            std::fprintf(stderr, "%s: %s\n", name, err.c_str());
        if (pack) {
            CHECK(pack->cast.size() >= 6);
            CHECK(!pack->beats.items().empty());
            auto set = load_scene(pack->base_scene, &err);
            CHECK(set.has_value());
            if (set) {
                auto made = produce(*pack, *set, blip, &err);
                if (!made)
                    std::fprintf(stderr, "%s: %s\n", name, err.c_str());
                CHECK(made.has_value());
            }
        }
      }
    }
    CHECK_DONE();
}
