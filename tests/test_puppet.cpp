// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// No Humans TV: the deep puppets. Smooth any-shape drawing, the emotion and
// gesture vocabulary, the spring-driven performance (the same frame is the
// same picture in any order), the scene file's new fields, and an episode
// script's moods and reactions turning into cues.
#include "check.hpp"
#include "playplay/show/episode.hpp"
#include "playplay/show/expression.hpp"
#include "playplay/show/puppet.hpp"
#include "playplay/show/raster.hpp"
#include "playplay/show/scene.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <memory>
#include <numbers>
#include <string>
#include <vector>

using namespace playplay;
using namespace playplay::show;

namespace {

std::shared_ptr<const WavClip> talk(double seconds, double hz, double from_s, double to_s) {
    auto c = std::make_shared<WavClip>();
    c->rate = 48000;
    c->channels = 1;
    c->samples.resize(std::size_t(seconds * 48000));
    for (std::size_t i = 0; i < c->samples.size(); ++i) {
        const double t = double(i) / 48000.0;
        // Syllables: the level rises and falls four times a second.
        const double env = 0.5 + 0.5 * std::sin(2 * std::numbers::pi * 4 * t);
        if (t >= from_s && t < to_s)
            c->samples[i] = float(0.4 * env * std::sin(2 * std::numbers::pi * hz * t));
    }
    return c;
}

Scene one_rig(std::uint64_t frames) {
    Scene s;
    s.name = "puppet";
    s.width = 320;
    s.height = 180;
    s.fps_num = 30;
    s.fps_den = 1;
    s.frames = frames;
    Rig a;
    a.name = "Gary";
    a.stem = "gary";
    a.x = 0.5;
    a.scale = 1.4;
    s.rigs = {a};
    return s;
}

std::uint64_t fnv(const gfx::Image& img) {
    std::uint64_t h = 1469598103934665603ull;
    for (auto b : img.px)
        h = (h ^ b) * 1099511628211ull;
    return h;
}

int count_diff(const gfx::Image& a, const gfx::Image& b) {
    int n = 0;
    for (std::size_t i = 0; i < a.px.size() && i < b.px.size(); i += 4)
        if (a.px[i] != b.px[i] || a.px[i + 1] != b.px[i + 1] || a.px[i + 2] != b.px[i + 2])
            ++n;
    return n;
}

std::optional<WavClip> hum(const CastMember& who, const std::string& text, std::string*) {
    WavClip c;
    c.rate = 24000;
    c.channels = 1;
    const std::size_t n = text.size() * 1200;
    c.samples.assign(n, 0.0f);
    const double hz = 110.0 + double(who.kokoro) * 20.0;
    for (std::size_t i = 0; i < n; ++i)
        c.samples[i] = float(0.5 * std::sin(2 * std::numbers::pi * hz * double(i) / 24000.0));
    return c;
}

} // namespace

int main() {
    // Any shape, smooth edges: a square covers its area, a star's points
    // and a ring's hole come out right (non-zero winding), edges are blended.
    {
        gfx::Image img(40, 40);
        draw::fill(img, {0, 0, 0, 255});
        draw::fill_polygon(img, {{10, 10}, {30, 10}, {30, 30}, {10, 30}}, {255, 255, 255, 255});
        int lit = 0;
        for (std::uint32_t y = 0; y < 40; ++y)
            for (std::uint32_t x = 0; x < 40; ++x)
                lit += img.row(y)[x * 4] > 127;
        CHECK(lit >= 390 && lit <= 410); // 20 x 20
        gfx::Image ring(40, 40);
        draw::fill(ring, {0, 0, 0, 255});
        draw::fill_polygons(ring, {{{4, 4}, {36, 4}, {36, 36}, {4, 36}}, {{12, 12}, {12, 28}, {28, 28}, {28, 12}}},
                            {255, 255, 255, 255});
        CHECK_EQ(int(ring.row(20)[20 * 4]), 0);  // the hole (wound the other way)
        CHECK_EQ(int(ring.row(8)[8 * 4]), 255);  // the ring
        gfx::Image slope(40, 40);
        draw::fill(slope, {0, 0, 0, 255});
        draw::fill_polygon(slope, {{0, 0}, {40, 0}, {0, 37}}, {255, 255, 255, 255});
        bool partial = false;
        for (std::uint32_t x = 0; x < 40; ++x) {
            const int v = slope.row(20)[x * 4];
            partial = partial || (v > 0 && v < 255);
        }
        CHECK(partial);
        gfx::Image none(8, 8);
        draw::fill_polygon(none, {{1, 1}, {2, 2}}, {255, 255, 255, 255}); // not a shape: nothing, no crash
        draw::fill_polygon(none, {{-100, -100}, {100, -100}, {100, 100}}, {255, 0, 0, 255});
        CHECK_EQ(int(none.row(1)[7 * 4 + 2]), 255); // huge and clipped still fills
    }

    // The vocabulary: every emotion and gesture has a name that reads back.
    {
        CHECK(int(Emotion::Count) >= 27);
        CHECK(int(Gesture::Count) >= 15);
        for (int i = 0; i < int(Emotion::Count); ++i) {
            const auto e = Emotion(i);
            CHECK(emotion_from_name(emotion_name(e)) == e);
        }
        for (int i = 0; i < int(Gesture::Count); ++i) {
            const auto g = Gesture(i);
            CHECK(gesture_from_name(gesture_name(g)) == g);
        }
        CHECK(!emotion_from_name("hangry"));
        CHECK(!gesture_from_name("moonwalk"));
        CHECK(emotion_face(Emotion::Neutral)[Ctl::SmileL] == 0.0);
        CHECK(emotion_face(Emotion::Happy)[Ctl::SmileL] > 0.3);
        CHECK(emotion_face(Emotion::Angry)[Ctl::BrowDownL] > 0.3);
        CHECK(emotion_face(Emotion::Crying)[Ctl::Tears] > 0.5);
    }

    // Every emotion shows on the face: held for a second, each one draws a
    // picture different from neutral, and no two of the strong ones match.
    {
        std::vector<std::uint64_t> seen;
        gfx::Image neutral;
        {
            Scene s = one_rig(40);
            Compositor c(s, {});
            c.render(36, neutral);
        }
        for (int i = int(Emotion::Neutral) + 1; i < int(Emotion::Count); ++i) {
            Scene s = one_rig(40);
            s.rigs[0].emotions.push_back({0, Emotion(i), 1.0, 0});
            Compositor c(s, {});
            gfx::Image img;
            c.render(36, img);
            const int d = count_diff(img, neutral);
            if (d < 60)
                std::printf("emotion %s barely shows (%d pixels)\n", emotion_name(Emotion(i)), d);
            CHECK(d >= 60);
            seen.push_back(fnv(img));
        }
        std::sort(seen.begin(), seen.end());
        CHECK(std::unique(seen.begin(), seen.end()) == seen.end());
    }

    // Robots: a rig with a monitor for a head draws a screen whose face
    // glows in the rig's eye colour, and every emotion still shows on it.
    {
        auto robot = [](std::uint64_t frames) {
            Scene s = one_rig(frames);
            s.rigs[0].head = "screen";
            s.rigs[0].skin = {142, 144, 138, 255};
            s.rigs[0].eyes = {255, 138, 36, 255};
            return s;
        };
        gfx::Image human, neutral;
        {
            Scene s = one_rig(40);
            Compositor c(s, {});
            c.render(36, human);
        }
        {
            Scene s = robot(40);
            Compositor c(s, {});
            c.render(36, neutral);
        }
        CHECK(count_diff(human, neutral) > 2000);
        // The face's glow: orange pixels (high red, middling green, low blue).
        auto orange = [](const gfx::Image& img) {
            int n = 0;
            for (std::uint32_t y = 0; y < img.height; ++y)
                for (std::uint32_t x = 0; x < img.width; ++x) {
                    const std::uint8_t* q = img.row(y) + x * 4; // B, G, R, A
                    n += q[2] > 100 && q[1] * 100 < q[2] * 72 && q[0] * 100 < q[1] * 50;
                }
            return n;
        };
        const int glow = orange(neutral), skin = orange(human);
        if (glow <= 20 || skin * 4 >= glow)
            std::printf("robot face glow %d, human %d\n", glow, skin);
        CHECK(glow > 20 && skin * 4 < glow);
        std::vector<std::uint64_t> seen;
        for (int i = int(Emotion::Neutral) + 1; i < int(Emotion::Count); ++i) {
            Scene s = robot(40);
            s.rigs[0].emotions.push_back({0, Emotion(i), 1.0, 0});
            Compositor c(s, {});
            gfx::Image img;
            c.render(36, img);
            const int d = count_diff(img, neutral);
            if (d < 40)
                std::printf("robot emotion %s barely shows (%d pixels)\n", emotion_name(Emotion(i)), d);
            CHECK(d >= 40);
            seen.push_back(fnv(img));
        }
        std::sort(seen.begin(), seen.end());
        CHECK(std::unique(seen.begin(), seen.end()) == seen.end());

        // The scene file: a screen head, a curtain and a phone go in and
        // come back out; a head it doesn't know is an error.
        Scene s = robot(40);
        s.set.curtain = {122, 20, 32, 255};
        s.set.phone = {200, 32, 30, 255};
        s.set.phone_x = 0.4;
        auto back = scene_from_json(scene_to_json(s), ".");
        CHECK(back.has_value());
        if (back) {
            CHECK(back->rigs[0].head == "screen");
            CHECK_EQ(back->set.curtain.r, 122);
            CHECK_EQ(back->set.phone.g, 32);
            CHECK(std::fabs(back->set.phone_x - 0.4) < 1e-9);
            Compositor c(*back, {});
            gfx::Image img;
            c.render(10, img);
            CHECK(img.width == 320);
        }
        auto v = scene_to_json(s);
        v["rigs"].items()[0]["head"] = "toaster";
        std::string err;
        CHECK(!scene_from_json(v, ".", &err) && err.find("screen") != std::string::npos);
    }

    // Gestures move the arms: a cued point and a facepalm draw differently
    // from resting hands.
    {
        gfx::Image rest, point, palm;
        Scene s = one_rig(40);
        Compositor c0(s, {});
        c0.render(30, rest);
        s.rigs[0].gestures = {{0, Gesture::Point, 40}};
        Compositor c1(s, {});
        c1.render(30, point);
        s.rigs[0].gestures = {{0, Gesture::Facepalm, 40}};
        Compositor c2(s, {});
        c2.render(30, palm);
        CHECK(count_diff(rest, point) > 200);
        CHECK(count_diff(rest, palm) > 200);
        CHECK(count_diff(point, palm) > 200);
    }

    // Springs and secondary motion, but random access still works: the
    // same frame is the same picture played forward, backward or jumped to,
    // from any compositor.
    {
        Scene s = one_rig(300);
        s.rigs.push_back(s.rigs[0]);
        s.rigs[0].x = 0.3;
        s.rigs[1].name = "Vixen";
        s.rigs[1].stem = "vixen";
        s.rigs[1].x = 0.7;
        s.rigs[1].look_left = true;
        s.rigs[1].hair_style = "bob";
        s.rigs[1].lashes = true;
        s.rigs[0].emotions = {{40, Emotion::Angry, 1.0, 0}, {150, Emotion::Joy, 1.0, 10}};
        s.rigs[1].emotions = {{100, Emotion::Shocked, 1.0, 0}};
        std::map<std::string, std::shared_ptr<const WavClip>> stems{{"gary", talk(10, 220, 0.5, 4)},
                                                                    {"vixen", talk(10, 900, 4.5, 8)}};
        Compositor a(s, stems);
        std::vector<std::uint64_t> fwd;
        for (std::uint64_t f = 0; f < 300; f += 7) {
            gfx::Image img;
            a.render(f, img);
            fwd.push_back(fnv(img));
        }
        Compositor b(s, stems);
        bool same = true;
        std::size_t k = fwd.size();
        for (std::uint64_t f = 7 * (fwd.size() - 1);; f -= 7) {
            gfx::Image img;
            b.render(f, img);
            same = same && fnv(img) == fwd[--k];
            if (f == 0)
                break;
        }
        CHECK(same);
        gfx::Image x, y;
        Compositor c(s, stems);
        c.render(203, x); // straight to a frame, no history
        a.render(203, y);
        CHECK(fnv(x) == fnv(y));
        // Motion keeps going after a cue: consecutive frames differ.
        gfx::Image p, q;
        a.render(41, p);
        a.render(44, q);
        CHECK(fnv(p) != fnv(q));
        // The voice still drives the mouth through the deeper face.
        CHECK(a.mouth_box(0, 60)[3] > 0);
    }

    // The scene file carries the new fields both ways, and rejects unknown names.
    {
        auto v = json::parse(R"({"width":64,"height":36,"frames":10,"rigs":[{"name":"A","stem":"a",
            "hair_style":"spiky","lashes":true,"lips":"#c8506e","mood":"smug","mood_level":0.7,"energy":1.5,
            "emotions":[{"frame":8,"emotion":"furious","intensity":0.9},{"frame":2,"emotion":"sad","ease":12}],
            "gestures":[{"frame":3,"gesture":"thumbs_up","frames":20}]}]})");
        CHECK(v.has_value());
        std::string err;
        auto s = scene_from_json(*v, ".", &err);
        CHECK(s.has_value());
        if (s) {
            const Rig& r = s->rigs[0];
            CHECK(r.hair_style == "spiky" && r.lashes && r.lips.r == 0xc8);
            CHECK(r.mood == Emotion::Smug && std::fabs(r.mood_level - 0.7) < 1e-9);
            CHECK(r.emotions.size() == 2 && r.emotions[0].emotion == Emotion::Sad && r.emotions[0].ease_frames == 12);
            CHECK(r.gestures.size() == 1 && r.gestures[0].gesture == Gesture::ThumbsUp && r.gestures[0].frames == 20);
            auto back = scene_from_json(scene_to_json(*s), ".", &err);
            CHECK(back.has_value());
            if (back) {
                const Rig& b = back->rigs[0];
                CHECK(b.hair_style == "spiky" && b.lashes && b.mood == Emotion::Smug);
                CHECK(b.emotions.size() == 2 && b.emotions[1].emotion == Emotion::Furious);
                CHECK(b.gestures.size() == 1 && b.gestures[0].frames == 20);
            }
        }
        auto bad = json::parse(R"({"rigs":[{"name":"A","emotions":[{"frame":1,"emotion":"hangry"}]}]})");
        CHECK(!scene_from_json(*bad, ".", &err) && err.find("hangry") != std::string::npos);
        auto bad2 = json::parse(R"({"rigs":[{"name":"A","gestures":[{"frame":1,"gesture":"moonwalk"}]}]})");
        CHECK(!scene_from_json(*bad2, ".", &err) && err.find("moonwalk") != std::string::npos);
        auto bad3 = json::parse(R"({"rigs":[{"name":"A","hair_style":"mohawk"}]}]})");
        CHECK(!bad3 || !scene_from_json(*bad3, ".", &err));
    }

    // An episode's moods, gestures and reactions become cues on the rigs.
    {
        auto v = json::parse(R"({
          "episode_id": "t", "title": "t", "head": 1.0, "tail": 1.0, "gap": 0.5,
          "cameras": {"CAM_1_WIDE": {"x": 0.5, "y": 0.5, "zoom": 1}},
          "cast": {"gary": {"name": "Gary", "rig": "Gary", "kokoro": 6},
                   "vixen": {"name": "Vixen", "rig": "Vixen", "kokoro": 1}},
          "beats": [
            {"say": "gary", "text": "0123456789", "mood": "angry", "gesture": "fist"},
            {"say": "vixen", "text": "0123456789", "mood": "laughing", "mood_level": 0.8,
             "react": {"gary": {"state": "listening_annoyed", "mood": "embarrassed", "gesture": "facepalm"}}},
            {"say": "gary", "text": "01234", "react": {"vixen": "shocked"}}
          ]})");
        CHECK(v.has_value());
        std::string err;
        auto ep = episode_from_json(*v, &err);
        CHECK(ep.has_value());
        Scene base = sample_scene();
        base.width = 320;
        base.height = 180;
        base.fps_num = 30;
        base.cg.clear();
        if (ep) {
            auto p = produce(*ep, base, hum, &err);
            CHECK(p.has_value());
            if (p) {
                const Rig* g = nullptr;
                const Rig* x = nullptr;
                for (const Rig& r : p->scene.rigs) {
                    if (r.name == "Gary")
                        g = &r;
                    if (r.name == "Vixen")
                        x = &r;
                }
                CHECK(g && x);
                if (g && x) {
                    // Gary: angry for his line, embarrassed when Vixen answers, then his own mood.
                    CHECK(!g->emotions.empty() && g->emotions.front().emotion == Emotion::Angry);
                    bool emb = false, back = false;
                    for (const EmotionCue& c : g->emotions) {
                        emb = emb || c.emotion == Emotion::Embarrassed;
                        back = back || c.emotion == Emotion::Mood;
                    }
                    CHECK(emb && back);
                    CHECK(g->gestures.size() == 2 && g->gestures[0].gesture == Gesture::Fist &&
                          g->gestures[1].gesture == Gesture::Facepalm);
                    bool laugh = false, shock = false;
                    for (const EmotionCue& c : x->emotions) {
                        laugh = laugh || (c.emotion == Emotion::Laughing && std::fabs(c.intensity - 0.8) < 1e-9);
                        shock = shock || c.emotion == Emotion::Shocked;
                    }
                    CHECK(laugh && shock);
                    bool sorted = true;
                    for (std::size_t i = 1; i < g->emotions.size(); ++i)
                        sorted = sorted && g->emotions[i - 1].frame <= g->emotions[i].frame;
                    CHECK(sorted);
                    // The produced scene renders with them.
                    Compositor c(p->scene, {});
                    gfx::Image img;
                    c.render(30, img);
                    CHECK(img.width == 320);
                }
            }
            auto bad = *v;
            bad["beats"].items()[0]["mood"] = "hangry";
            auto eb = episode_from_json(bad, &err);
            CHECK(eb && !produce(*eb, base, hum, &err) && err.find("hangry") != std::string::npos);
        }
    }
    CHECK_DONE();
}
