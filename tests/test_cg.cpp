// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The character generator: JSON round trips and refusals, every ready-made
// kind, the generator, where elements are during in, on and out, pixels the
// renderer draws, and the player stepping through in, on, out and repeats.
#include "check.hpp"
#include "playplay/cg/cg.hpp"

#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <thread>
#include <unistd.h>

using namespace playplay;
namespace fs = std::filesystem;

namespace {

void json_round_trip() {
    for (const auto& kind : cg::presets()) {
        auto g = cg::preset(kind);
        CHECK(g.has_value());
        if (!g)
            continue;
        CHECK(!g->elements.empty());
        const std::string text = json::dump(cg::to_json(*g), 2);
        auto v = json::parse(text);
        CHECK(v.has_value());
        std::string err;
        auto back = cg::from_json(*v, &err);
        CHECK(back.has_value());
        if (!back)
            continue;
        // Writing it again gives the same JSON.
        CHECK(json::dump(cg::to_json(*back), 2) == text);
        CHECK(cg::in_ms(*g) > 0);
        CHECK(cg::out_ms(*g) > 0);
    }
    CHECK(!cg::preset("nope").has_value());

    std::string err;
    auto bad = json::parse(R"({"name":"x","elements":[{"kind":"box","in":{"move":"zoom"}}]})");
    CHECK(!cg::from_json(*bad, &err).has_value());
    CHECK(err.find("zoom") != std::string::npos);
    bad = json::parse(R"({"name":"x","elements":[{"kind":"box","fill":"#12345"}]})");
    CHECK(!cg::from_json(*bad, &err).has_value());
    bad = json::parse(R"({"name":"","elements":[]})");
    CHECK(!cg::from_json(*bad, &err).has_value());
    bad = json::parse(R"({"name":"x","elements":[{"kind":"video"}]})");
    CHECK(!cg::from_json(*bad, &err).has_value());

    // Numbers are kept inside sensible bounds.
    auto big = json::parse(R"({"name":"x","width":99999999,"elements":[{"kind":"text","size":1e9,"in":{"move":"fade","duration_ms":-5}}]})");
    auto g = cg::from_json(*big, &err);
    CHECK(g.has_value());
    if (g) {
        CHECK(g->width <= 7680);
        CHECK(g->elements[0].size <= 1000);
        CHECK(g->elements[0].in.duration_ms == 0);
    }

    CHECK(cg::hex({255, 0, 16, 255}) == "#ff0010");
    CHECK(cg::hex({1, 2, 3, 4}) == "#01020304");
    auto c = cg::colour_named("#ff001080");
    CHECK(c && c->r == 255 && c->b == 16 && c->a == 128);
    CHECK(cg::colour_named("gold").has_value());
    CHECK(!cg::colour_named("#zz0000").has_value());

    for (auto m = cg::Move::Cut;;) {
        CHECK(cg::move_named(cg::name_of(m)) == m);
        m = cg::next(m);
        if (m == cg::Move::Cut)
            break;
    }
    CHECK(cg::next(cg::LoopKind::Shine) == cg::LoopKind::None);
}

void save_and_load() {
    const fs::path dir = fs::temp_directory_path() / ("pp-cg-" + std::to_string(getpid()));
    fs::create_directories(dir);
    auto g = cg::preset("score");
    std::string err;
    CHECK(cg::save(*g, (dir / "s.ppcg").string(), &err));
    auto back = cg::load((dir / "s.ppcg").string(), &err);
    CHECK(back && back->name == g->name && back->elements.size() == g->elements.size());
    CHECK(!cg::load((dir / "missing.ppcg").string(), &err).has_value());
    fs::remove_all(dir);
}

void generator() {
    cg::Brief b;
    b.kind = "lower_third";
    b.title = "Sam Rivera";
    b.subtitle = "City Council";
    b.accent = {20, 120, 200, 255};
    b.position = "top";
    b.style = "snappy";
    b.loop = true;
    auto g = cg::generate(b);
    CHECK(g.fields["name"] == "Sam Rivera");
    CHECK(g.fields["title"] == "City Council");
    CHECK(g.name.find("Sam Rivera") != std::string::npos);
    bool accent = false, looped = false;
    int top = 99999;
    for (const auto& e : g.elements) {
        accent = accent || (e.fill.r == 20 && e.fill.g == 120 && e.fill.b == 200);
        looped = looped || e.loop.kind != cg::LoopKind::None;
        top = std::min(top, e.y);
    }
    CHECK(accent);
    CHECK(looped);
    CHECK(top < 1080 / 2); // moved to the top
    auto normal = cg::preset("lower_third");
    CHECK(cg::in_ms(g) < cg::in_ms(*normal)); // snappy is quicker

    b.style = "calm";
    b.kind = "unknown";
    auto calm = cg::generate(b);
    CHECK(cg::in_ms(calm) > cg::in_ms(*normal)); // falls back to a lower third
}

void timing() {
    cg::Element e;
    e.w = 200;
    e.h = 50;
    e.in = {cg::Move::SlideLeft, 100, 200, cg::Ease::Linear, 0};
    e.out = {cg::Move::WipeRight, 0, 100, cg::Ease::Linear, 0};
    CHECK(!cg::look_at(e, cg::Phase::Off, 0, 0).visible);
    CHECK(!cg::look_at(e, cg::Phase::In, 50, 0).visible); // still waiting for its delay
    auto L = cg::look_at(e, cg::Phase::In, 100, 0);
    CHECK(L.visible && std::abs(L.dx - 200) < 1e-6); // starts its own width to the right
    L = cg::look_at(e, cg::Phase::In, 200, 0);
    CHECK(std::abs(L.dx - 100) < 1e-6);
    L = cg::look_at(e, cg::Phase::In, 400, 0);
    CHECK(std::abs(L.dx) < 1e-6);
    L = cg::look_at(e, cg::Phase::On, 0, 0);
    CHECK(L.visible && L.dx == 0 && L.clip_l == 0 && L.clip_r == 1);
    L = cg::look_at(e, cg::Phase::Out, 50, 0);
    CHECK(std::abs(L.clip_l - 0.5) < 1e-6 && L.clip_r == 1);
    CHECK(!cg::look_at(e, cg::Phase::Out, 100, 0).visible);

    e.in = {cg::Move::Fade, 0, 100, cg::Ease::Linear, 0};
    CHECK(std::abs(cg::look_at(e, cg::Phase::In, 25, 0).opacity - 0.25) < 1e-6);
    e.in = {cg::Move::Type, 0, 100, cg::Ease::Linear, 0};
    CHECK(std::abs(cg::look_at(e, cg::Phase::In, 50, 0).chars - 0.5) < 1e-6);
    e.out = {cg::Move::Cut, 30, 0, cg::Ease::Linear, 0};
    CHECK(cg::look_at(e, cg::Phase::Out, 20, 0).visible);
    CHECK(!cg::look_at(e, cg::Phase::Out, 30, 0).visible);

    e.loop = {cg::LoopKind::Blink, 1000, 0.25};
    CHECK(cg::look_at(e, cg::Phase::On, 0, 500).visible);
    CHECK(!cg::look_at(e, cg::Phase::On, 0, 800).visible);
    e.loop = {cg::LoopKind::Pulse, 1000, 0.5};
    CHECK(std::abs(cg::look_at(e, cg::Phase::On, 0, 500).opacity - 0.5) < 1e-6);
    e.loop = {cg::LoopKind::Bob, 1000, 0.2};
    CHECK(std::abs(cg::look_at(e, cg::Phase::On, 0, 250).dy - 10) < 1e-6);
    e.loop = {cg::LoopKind::Scroll, 1000, 1};
    CHECK(std::abs(cg::look_at(e, cg::Phase::On, 0, 1250).scroll - 0.25) < 1e-6);

    CHECK(cg::ease(cg::Ease::Back, 0.6) > 1); // overshoots
    CHECK(std::abs(cg::ease(cg::Ease::InOut, 0.5) - 0.5) < 1e-9);
    CHECK(cg::ease(cg::Ease::Out, 2) == 1);

    std::map<std::string, std::string> f{{"a", "A"}}, d{{"a", "x"}, {"b", "B"}};
    CHECK(cg::fill_in("{a}-{b}-{c}", f, d) == "A-B-{c}");
}

std::uint8_t px(const gfx::Image& img, std::uint32_t x, std::uint32_t y, int c) {
    return img.row(y)[x * 4 + static_cast<std::uint32_t>(c)];
}

void renderer() {
    cg::Graphic g;
    g.width = 200;
    g.height = 100;
    cg::Element b;
    b.kind = cg::Element::Kind::Box;
    b.x = 20, b.y = 20, b.w = 40, b.h = 20;
    b.fill = {255, 0, 0, 255};
    b.in = {cg::Move::WipeRight, 0, 100, cg::Ease::Linear, 0};
    g.elements.push_back(b);
    cg::Renderer r;
    gfx::Image out(400, 200); // twice the design size
    r.draw(g, {}, cg::Phase::On, 0, 0, out);
    CHECK_EQ(px(out, 60, 50, 2), 255); // red, in BGRA
    CHECK_EQ(px(out, 60, 50, 3), 255);
    CHECK_EQ(px(out, 30, 30, 3), 0);   // outside the box
    CHECK_EQ(px(out, 115, 75, 3), 255); // inside the scaled box (40..120, 40..80)

    // Half way through the wipe: only the left half is there.
    gfx::Image half(400, 200);
    r.draw(g, {}, cg::Phase::In, 50, 0, half);
    CHECK_EQ(px(half, 50, 60, 3), 255);
    CHECK_EQ(px(half, 110, 60, 3), 0);

    // Faded to a quarter.
    g.elements[0].in = {cg::Move::Fade, 0, 100, cg::Ease::Linear, 0};
    gfx::Image faded(400, 200);
    r.draw(g, {}, cg::Phase::In, 25, 0, faded);
    CHECK(px(faded, 60, 50, 3) > 55 && px(faded, 60, 50, 3) < 75);

    // Off draws nothing.
    gfx::Image off(400, 200);
    r.draw(g, {}, cg::Phase::Off, 0, 0, off);
    bool any = false;
    for (auto v : off.px)
        any = any || v != 0;
    CHECK(!any);

    // Text: a field's value is drawn inside its box and nowhere else.
    if (!gfx::default_font_path().empty()) {
        cg::Graphic t;
        t.width = 400;
        t.height = 100;
        cg::Element e;
        e.kind = cg::Element::Kind::Text;
        e.x = 10, e.y = 10, e.w = 300, e.h = 60;
        e.text = "{name}";
        e.size = 40;
        e.colour = {255, 255, 255, 255};
        t.elements.push_back(e);
        t.fields["name"] = "Hello";
        gfx::Image a(400, 100);
        r.reset();
        r.draw(t, {}, cg::Phase::On, 0, 0, a);
        int inside = 0, outside = 0;
        for (std::uint32_t y = 0; y < 100; ++y)
            for (std::uint32_t x = 0; x < 400; ++x) {
                const bool in = x >= 10 && x < 310 && y >= 10 && y < 70;
                (in ? inside : outside) += px(a, x, y, 3) > 0;
            }
        CHECK(inside > 100);
        CHECK_EQ(outside, 0);
        // A long name is shrunk to fit its box.
        gfx::Image l(400, 100);
        r.draw(t, {{"name", "A much much longer name than fits in the box"}}, cg::Phase::On, 0, 0, l);
        int past = 0;
        for (std::uint32_t y = 0; y < 100; ++y)
            for (std::uint32_t x = 310; x < 400; ++x)
                past += px(l, x, y, 3) > 0;
        CHECK_EQ(past, 0);
        // Typing on: fewer letters drawn half way.
        t.elements[0].in = {cg::Move::Type, 0, 100, cg::Ease::Linear, 0};
        gfx::Image h(400, 100), full(400, 100);
        r.draw(t, {}, cg::Phase::In, 40, 0, h);
        r.draw(t, {}, cg::Phase::On, 0, 0, full);
        int nh = 0, nf = 0;
        for (std::size_t i = 3; i < h.px.size(); i += 4) {
            nh += h.px[i] > 0;
            nf += full.px[i] > 0;
        }
        CHECK(nh > 0 && nh < nf);
        // Every ready-made graphic draws something when on.
        for (const auto& kind : cg::presets()) {
            auto p = cg::preset(kind, 640, 360);
            gfx::Image img(640, 360);
            r.reset();
            r.draw(*p, {}, cg::Phase::On, 0, 0, img);
            int n = 0;
            for (std::size_t i = 3; i < img.px.size(); i += 4)
                n += img.px[i] > 0;
            if (n == 0)
                std::fprintf(stderr, "preset %s drew nothing\n", kind.c_str());
            CHECK(n > 0);
        }
    }
    CHECK(cg::Renderer::moving(*cg::preset("clock"), cg::Phase::On, 0));
    CHECK(!cg::Renderer::moving(*cg::preset("slate"), cg::Phase::On, 0));
    CHECK(cg::Renderer::moving(*cg::preset("slate"), cg::Phase::In, 10));
}

core::FrameDesc bgra(std::uint32_t w, std::uint32_t h) {
    core::FrameDesc d;
    d.width = w;
    d.height = h;
    d.format = core::PixelFormat::BGRA8;
    return d;
}

template <typename F> bool wait_for(F f, int ms) {
    for (int i = 0; i < ms / 5; ++i) {
        if (f())
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return f();
}

void player() {
    core::FramePool pool(bgra(160, 90), 4);
    gfx::GraphicLayer layer(pool);
    // Stands in for the program tick, which takes each newest picture.
    std::atomic<bool> ticking{true};
    std::thread tick([&] {
        while (ticking) {
            (void)layer.current();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    });
    cg::Player p(layer, 100);
    CHECK(p.state().graphic.empty());
    p.take_in(); // nothing loaded: nothing happens
    CHECK(p.state().phase == cg::Phase::Off);

    cg::Graphic g;
    g.name = "Test";
    g.width = 160;
    g.height = 90;
    cg::Element b;
    b.w = 40, b.h = 20;
    b.fill = {0, 255, 0, 255};
    b.in = {cg::Move::Fade, 0, 60, cg::Ease::Linear, 0};
    b.out = {cg::Move::Fade, 0, 60, cg::Ease::Linear, 0};
    g.elements.push_back(b);
    // Holds and gaps are long enough that a busy test machine still sees
    // every phase when it looks every few milliseconds.
    g.hold_ms = 300;
    g.repeat = {1, 300}; // once more after a short wait
    p.load(g);
    CHECK(p.state().graphic == "Test");
    p.set_field("x", "y");
    CHECK(p.fields().at("x") == "y");
    p.take_in();
    CHECK(p.state().phase == cg::Phase::In);
    CHECK(wait_for([&] { return p.state().phase == cg::Phase::On; }, 2000));
    CHECK(wait_for([&] { return p.state().phase == cg::Phase::Out; }, 2000));
    CHECK(wait_for([&] { return p.state().phase == cg::Phase::Off; }, 2000));
    // The repeat brings it in again by itself, then it stays off.
    CHECK(wait_for([&] { return p.state().phase == cg::Phase::In; }, 2000));
    CHECK(wait_for([&] { return p.state().phase == cg::Phase::Off && p.state().repeats_left == 0; }, 3000));
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    CHECK(p.state().phase == cg::Phase::Off);
    CHECK(p.state().frames > 4);

    // Taken out by hand while on, and toggle.
    g.hold_ms = 0;
    g.repeat = {};
    p.load(g);
    p.toggle();
    CHECK(wait_for([&] { return p.state().phase == cg::Phase::On; }, 2000));
    const auto frames = p.state().frames;
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    CHECK(p.state().frames == frames); // a still graphic is not redrawn
    p.toggle();
    CHECK(p.state().phase == cg::Phase::Out);
    CHECK(wait_for([&] { return p.state().phase == cg::Phase::Off; }, 2000));
    ticking = false;
    tick.join();
}

} // namespace

int main() {
    json_round_trip();
    save_and_load();
    generator();
    timing();
    renderer();
    player();
    CHECK_DONE();
}
