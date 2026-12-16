// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// No Humans TV phase 2 (docs/nhtv.md): the puppet compositor. Every frame is
// drawn from the scene, the voice stems and the frame number alone, so the
// same frame comes out the same in any order and in any process, and each
// mouth moves with exactly the samples that play during its frame.
#include "check.hpp"
#include "playplay/show/lipsync.hpp"
#include "playplay/show/raster.hpp"
#include "playplay/show/scene.hpp"
#include "playplay/show/show_audio.hpp"

#include <cmath>
#include <cstdint>
#include <memory>
#include <numbers>
#include <string>
#include <vector>

using namespace playplay;
using namespace playplay::show;

namespace {

constexpr int kFps = 30;

std::shared_ptr<const WavClip> tone(double seconds, double hz, double amp, double from_s, double to_s) {
    auto c = std::make_shared<WavClip>();
    c->rate = 48000;
    c->channels = 1;
    c->samples.resize(std::size_t(seconds * 48000));
    for (std::size_t i = 0; i < c->samples.size(); ++i) {
        const double t = double(i) / 48000.0;
        if (t >= from_s && t < to_s)
            c->samples[i] = float(amp * std::sin(2 * std::numbers::pi * hz * t));
    }
    return c;
}

Scene small_scene() {
    Scene s;
    s.name = "test";
    s.width = 320;
    s.height = 180;
    s.fps_num = kFps;
    s.fps_den = 1;
    s.frames = 120;
    s.monitor.on = true;
    s.monitor.kind = "bars";
    Rig a;
    a.name = "Gary";
    a.stem = "gary";
    a.x = 0.3;
    Rig b;
    b.name = "Vixen";
    b.stem = "vixen";
    b.x = 0.7;
    b.look_left = true;
    s.rigs = {a, b};
    return s;
}

} // namespace

int main() {
    // Colours and drawing.
    {
        auto c = draw::parse_colour("#102030");
        CHECK(c && c->r == 0x10 && c->g == 0x20 && c->b == 0x30 && c->a == 255);
        auto d = draw::parse_colour("#10203080");
        CHECK(d && d->a == 0x80);
        CHECK(!draw::parse_colour("102030"));
        CHECK(!draw::parse_colour("#12345"));
        gfx::Image img(40, 40);
        draw::fill(img, {0, 0, 0, 255});
        draw::fill_ellipse(img, 20, 20, 10, 10, {255, 255, 255, 255});
        CHECK_EQ(int(img.row(20)[20 * 4 + 2]), 255); // centre is white
        CHECK_EQ(int(img.row(2)[2 * 4 + 2]), 0);     // a corner is not
        const int edge = img.row(27)[26 * 4 + 2];    // the edge is partly covered
        CHECK(edge > 0 && edge < 255);
    }

    // A scene from JSON, and the errors it gives.
    {
        auto v = json::parse(R"({"name":"t","width":64,"height":36,"fps":[30000,1001],"frames":10,
            "set":{"top":"#000000"},"monitor":{"kind":"meter","stem":"radio"},
            "rigs":[{"name":"A","stem":"a","x":0.5,"head":"square"}],"shader":{"kind":"grain","seed":7},
            "cg":[{"preset":"bug","in_frame":2}]})");
        CHECK(v.has_value());
        std::string err;
        auto s = scene_from_json(*v, ".", &err);
        CHECK(s.has_value());
        if (s) {
            CHECK_EQ(s->width, 64);
            CHECK_EQ(s->fps_num, 30000);
            CHECK_EQ(s->fps_den, 1001);
            CHECK_EQ(s->rigs.size(), 1u);
            CHECK(s->rigs[0].head == "square");
            CHECK_EQ(s->shader.seed, 7u);
            CHECK_EQ(s->cg.size(), 1u);
            CHECK(s->monitor.on);
        }
        auto bad = json::parse(R"({"rigs":[{"stem":"a"}]})");
        CHECK(!scene_from_json(*bad, ".", &err));
        CHECK(!err.empty());
        auto bad2 = json::parse(R"({"shader":{"kind":"bloom"}})");
        CHECK(!scene_from_json(*bad2, ".", &err));
        CHECK(!load_scene("/nonexistent/scene.json", &err));
    }

    // Lip sync reads exactly its frame's samples: a burst during frame 10
    // alone opens the mouth at frame 10, not a frame before.
    {
        const double f10 = double(ShowAudio::samples_at_frame(10, kFps, 1)) / 48000.0;
        const double f11 = double(ShowAudio::samples_at_frame(11, kFps, 1)) / 48000.0;
        auto burst = tone(2, 1000, 0.5, f10, f11);
        LipTrack t = LipTrack::from_clip(*burst, kFps, 1, 60);
        CHECK_EQ(t.size(), 60u);
        CHECK(t.at(9).open == 0.0f);
        CHECK(t.at(10).open > 0.9f);
        CHECK(t.at(11).open > 0.0f && t.at(11).open < t.at(10).open); // closing
        CHECK(t.at(20).open == 0.0f);
        CHECK(t.at(1000).shape == Viseme::Rest);
        // Dark, middle and bright sounds give different shapes.
        CHECK(LipTrack::from_clip(*tone(1, 220, 0.5, 0, 1), kFps, 1, 5).at(2).shape == Viseme::Round);
        CHECK(LipTrack::from_clip(*tone(1, 1000, 0.5, 0, 1), kFps, 1, 5).at(2).shape == Viseme::Open);
        CHECK(LipTrack::from_clip(*tone(1, 3500, 0.5, 0, 1), kFps, 1, 5).at(2).shape == Viseme::Wide);
        CHECK(LipTrack::from_clip(*tone(1, 1000, 0.01, 0, 1), kFps, 1, 5).at(2).shape == Viseme::Small);
    }

    // Gary talks for the first two seconds, Vixen for the next two.
    std::map<std::string, std::shared_ptr<const WavClip>> stems{{"gary", tone(4, 300, 0.4, 0, 2)},
                                                                {"vixen", tone(4, 1200, 0.4, 2, 4)}};

    // The same frame is the same picture, in any order and from any
    // compositor; frames that differ come out different.
    {
        Compositor a(small_scene(), stems);
        std::vector<std::uint64_t> seq;
        gfx::Image img;
        for (std::uint64_t f = 0; f < 120; f += 7) {
            a.render(f, img);
            CHECK_EQ(img.width, 320u);
            CHECK_EQ(img.height, 180u);
            seq.push_back(image_hash(img));
        }
        Compositor b(small_scene(), stems);
        std::size_t k = seq.size();
        for (std::uint64_t f = 7 * (k - 1);; f -= 7) {
            b.render(f, img);
            CHECK_EQ(image_hash(img), seq[--k]);
            if (f == 0)
                break;
        }
        a.render(14, img);
        CHECK_EQ(image_hash(img), seq[2]);
        CHECK(seq[0] != seq[1]); // the mouths and the bob move
        // Every pixel is opaque.
        bool opaque = true;
        for (std::uint32_t y = 0; y < img.height; ++y)
            for (std::uint32_t x = 0; x < img.width; ++x)
                opaque = opaque && img.row(y)[x * 4 + 3] == 255;
        CHECK(opaque);
    }

    // The mouths follow the voices, in the picture too.
    {
        Compositor c(small_scene(), stems);
        CHECK(c.lips(0, 30).open > 0.5f);  // Gary talking
        CHECK(c.lips(1, 30).open == 0.0f); // Vixen quiet
        CHECK(c.lips(0, 90).open == 0.0f);
        CHECK(c.lips(1, 90).open > 0.5f);
        const auto open_box = c.mouth_box(0, 30), shut_box = c.mouth_box(0, 90);
        CHECK(open_box[3] > shut_box[3] * 3);
        gfx::Image img;
        c.render(30, img);
        const auto px = img.row(std::uint32_t(open_box[1] + open_box[3] / 2));
        const std::uint32_t mx = std::uint32_t(open_box[0] + open_box[2] / 2);
        // The open mouth's middle is the dark inside of the mouth.
        CHECK(px[mx * 4 + 2] < 140 && px[mx * 4 + 1] < 80);
        c.render(90, img);
        // Shut, the same place a little below the lips is skin.
        const auto px2 = img.row(std::uint32_t(open_box[1] + open_box[3] * 0.85));
        CHECK(px2[mx * 4 + 2] > 150 && px2[mx * 4 + 1] > 120);
        // A rig with no stem keeps its mouth shut.
        Compositor quiet(small_scene(), {});
        CHECK(quiet.lips(0, 30).open == 0.0f);
    }

    // Shaders and CG: grain changes with the frame but not between runs; a
    // lower third comes in over its in animation and goes at its out frame.
    {
        Scene s = small_scene();
        s.shader.kind = "grain";
        s.shader.strength = 0.5;
        Compositor g1(s, stems), g2(s, stems);
        gfx::Image i1, i2;
        g1.render(5, i1);
        g2.render(5, i2);
        CHECK_EQ(image_hash(i1), image_hash(i2));
        s.shader.kind = "none";
        auto lt = cg::preset("lower_third", 320, 180);
        CHECK(lt.has_value());
        CgCue cue;
        cue.graphic = *lt;
        cue.fields = {{"name", "Gary"}, {"title", "Host"}};
        cue.in_frame = 10;
        cue.out_frame = 60;
        s.cg = {cue};
        Scene plain = s;
        plain.cg.clear();
        Compositor with(s, stems), without(plain, stems);
        gfx::Image a, b;
        for (std::uint64_t f : {5ull, 100ull}) { // before the in, after the out
            with.render(f, a);
            without.render(f, b);
            CHECK_EQ(image_hash(a), image_hash(b));
        }
        with.render(45, a); // fully on
        without.render(45, b);
        CHECK(image_hash(a) != image_hash(b));
    }

    // The sample scene draws at full size.
    {
        Scene s = sample_scene();
        CHECK_EQ(s.width, 1920);
        CHECK_EQ(s.rigs.size(), 2u);
        CHECK(!s.cg.empty());
        s.frames = 4;
        Compositor c(s, stems);
        gfx::Image img;
        c.render(3, img);
        CHECK_EQ(img.width, 1920u);
    }

    CHECK_DONE();
}
