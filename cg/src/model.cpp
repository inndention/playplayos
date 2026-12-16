// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The CG's data: names, colours, JSON, the ready-made graphics and the
// generator.
#include "playplay/cg/cg.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace playplay::cg {

namespace {

template <typename E, std::size_t N>
const char* name_in(const char* const (&names)[N], E e) noexcept {
    const auto i = static_cast<std::size_t>(e);
    return i < N ? names[i] : "?";
}

template <typename E, std::size_t N>
std::optional<E> named_in(const char* const (&names)[N], std::string_view s) noexcept {
    for (std::size_t i = 0; i < N; ++i)
        if (s == names[i])
            return static_cast<E>(i);
    return std::nullopt;
}

const char* const kMoves[] = {"cut",       "fade",       "slide_left", "slide_right", "slide_up", "slide_down",
                              "wipe_left", "wipe_right", "wipe_up",    "wipe_down",   "scale",    "type"};
const char* const kEases[] = {"linear", "ease_in", "ease_out", "ease_in_out", "back"};
const char* const kLoops[] = {"none", "pulse", "blink", "bob", "scroll", "shine"};
const char* const kKinds[] = {"box", "text", "image", "clock"};
const char* const kAligns[] = {"left", "center", "right"};

int hexval(char c) noexcept {
    if (c >= '0' && c <= '9')
        return c - '0';
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    return -1;
}

int clampi(std::int64_t v, int lo, int hi) { return static_cast<int>(std::clamp<std::int64_t>(v, lo, hi)); }

json::Value anim_json(const Anim& a) {
    json::Value o = json::Value::object();
    o["move"] = name_of(a.move);
    o["delay_ms"] = a.delay_ms;
    o["duration_ms"] = a.duration_ms;
    o["ease"] = name_of(a.ease);
    if (a.distance)
        o["distance"] = a.distance;
    return o;
}

bool anim_from(const json::Value& v, Anim& a, std::string* error) {
    if (v.is_null())
        return true;
    if (!v.is_object()) {
        if (error)
            *error = "an animation must be an object";
        return false;
    }
    if (const auto* m = v.find("move")) {
        auto mm = move_named(m->str());
        if (!mm) {
            if (error)
                *error = "unknown move \"" + m->str() + "\"";
            return false;
        }
        a.move = *mm;
    }
    if (const auto* e = v.find("ease")) {
        auto ee = ease_named(e->str());
        if (!ee) {
            if (error)
                *error = "unknown ease \"" + e->str() + "\"";
            return false;
        }
        a.ease = *ee;
    }
    a.delay_ms = clampi(v["delay_ms"].as_int(a.delay_ms), 0, 60000);
    a.duration_ms = clampi(v["duration_ms"].as_int(a.duration_ms), 0, 60000);
    a.distance = clampi(v["distance"].as_int(a.distance), -20000, 20000);
    return true;
}

} // namespace

const char* name_of(Move m) noexcept { return name_in(kMoves, m); }
const char* name_of(Ease e) noexcept { return name_in(kEases, e); }
const char* name_of(LoopKind k) noexcept { return name_in(kLoops, k); }
const char* name_of(Element::Kind k) noexcept { return name_in(kKinds, k); }
std::optional<Move> move_named(std::string_view s) noexcept { return named_in<Move>(kMoves, s); }
std::optional<Ease> ease_named(std::string_view s) noexcept { return named_in<Ease>(kEases, s); }
std::optional<LoopKind> loop_named(std::string_view s) noexcept { return named_in<LoopKind>(kLoops, s); }
Move next(Move m) noexcept { return static_cast<Move>((static_cast<int>(m) + 1) % 12); }
Ease next(Ease e) noexcept { return static_cast<Ease>((static_cast<int>(e) + 1) % 5); }
LoopKind next(LoopKind k) noexcept { return static_cast<LoopKind>((static_cast<int>(k) + 1) % 6); }

std::string hex(gfx::Colour c) {
    char buf[16];
    if (c.a == 255)
        std::snprintf(buf, sizeof buf, "#%02x%02x%02x", c.r, c.g, c.b);
    else
        std::snprintf(buf, sizeof buf, "#%02x%02x%02x%02x", c.r, c.g, c.b, c.a);
    return buf;
}

std::optional<gfx::Colour> colour_named(std::string_view s) noexcept {
    static const struct {
        const char* name;
        gfx::Colour c;
    } kNamed[] = {{"white", {255, 255, 255, 255}}, {"black", {0, 0, 0, 255}},      {"red", {200, 30, 40, 255}},
                  {"blue", {20, 70, 170, 255}},     {"navy", {10, 25, 70, 255}},    {"green", {20, 140, 70, 255}},
                  {"gold", {230, 170, 30, 255}},    {"yellow", {250, 210, 40, 255}}, {"orange", {240, 120, 20, 255}},
                  {"purple", {110, 50, 160, 255}},  {"grey", {90, 95, 105, 255}},   {"gray", {90, 95, 105, 255}},
                  {"clear", {0, 0, 0, 0}}};
    for (const auto& n : kNamed)
        if (s == n.name)
            return n.c;
    if (s.empty() || s[0] != '#' || (s.size() != 7 && s.size() != 9))
        return std::nullopt;
    int v[4] = {0, 0, 0, 255};
    for (std::size_t i = 0; i * 2 + 1 < s.size(); ++i) {
        const int hi = hexval(s[1 + i * 2]), lo = hexval(s[2 + i * 2]);
        if (hi < 0 || lo < 0)
            return std::nullopt;
        v[i] = hi * 16 + lo;
    }
    return gfx::Colour{static_cast<std::uint8_t>(v[0]), static_cast<std::uint8_t>(v[1]),
                       static_cast<std::uint8_t>(v[2]), static_cast<std::uint8_t>(v[3])};
}

// --- JSON ------------------------------------------------------------------------------

json::Value to_json(const Graphic& g) {
    json::Value v = json::Value::object();
    v["playplay_cg"] = 1;
    v["name"] = g.name;
    v["width"] = g.width;
    v["height"] = g.height;
    v["hold_ms"] = g.hold_ms;
    json::Value rep = json::Value::object();
    rep["count"] = g.repeat.count;
    rep["gap_ms"] = g.repeat.gap_ms;
    v["repeat"] = std::move(rep);
    json::Value f = json::Value::object();
    for (const auto& [k, val] : g.fields)
        f[k] = val;
    v["fields"] = std::move(f);
    auto& els = v["elements"];
    els = json::Value::array();
    for (const auto& e : g.elements) {
        json::Value o = json::Value::object();
        o["kind"] = name_of(e.kind);
        o["name"] = e.name;
        o["x"] = e.x;
        o["y"] = e.y;
        o["w"] = e.w;
        o["h"] = e.h;
        o["fill"] = hex(e.fill);
        if (e.kind == Element::Kind::Text || e.kind == Element::Kind::Clock) {
            o["colour"] = hex(e.colour);
            o["size"] = e.size;
            o["align"] = name_in(kAligns, e.align);
            o["fit"] = e.fit;
            o["pad"] = e.pad;
        }
        if (e.kind == Element::Kind::Text)
            o["text"] = e.text;
        if (e.kind == Element::Kind::Clock)
            o["format"] = e.format;
        if (e.kind == Element::Kind::Image)
            o["image"] = e.image;
        if (e.radius)
            o["radius"] = e.radius;
        o["in"] = anim_json(e.in);
        o["out"] = anim_json(e.out);
        json::Value lp = json::Value::object();
        lp["kind"] = name_of(e.loop.kind);
        lp["period_ms"] = e.loop.period_ms;
        lp["amount"] = e.loop.amount;
        o["loop"] = std::move(lp);
        els.push(std::move(o));
    }
    return v;
}

std::optional<Graphic> from_json(const json::Value& v, std::string* error) {
    auto fail = [&](const std::string& why) -> std::optional<Graphic> {
        if (error)
            *error = why;
        return std::nullopt;
    };
    if (!v.is_object())
        return fail("a graphic must be a JSON object");
    Graphic g;
    g.name = v["name"].str("Untitled");
    if (g.name.empty() || g.name.size() > 80)
        return fail("a graphic needs a name of 1 to 80 characters");
    g.width = clampi(v["width"].as_int(1920), 16, 7680);
    g.height = clampi(v["height"].as_int(1080), 16, 4320);
    g.hold_ms = clampi(v["hold_ms"].as_int(0), 0, 86400000);
    g.repeat.count = clampi(v["repeat"]["count"].as_int(0), -1, 100000);
    g.repeat.gap_ms = clampi(v["repeat"]["gap_ms"].as_int(5000), 0, 86400000);
    for (const auto& [k, val] : v["fields"].members())
        g.fields[k] = val.is_string() ? val.as_string() : json::dump(val);
    const auto& els = v["elements"];
    if (!els.is_null() && !els.is_array())
        return fail("elements must be a list");
    if (els.size() > 64)
        return fail("a graphic holds at most 64 elements");
    for (const auto& o : els.items()) {
        Element e;
        const std::string kind = o["kind"].str("box");
        auto k = named_in<Element::Kind>(kKinds, kind);
        if (!k)
            return fail("unknown element kind \"" + kind + "\"");
        e.kind = *k;
        e.name = o["name"].str();
        e.x = clampi(o["x"].as_int(0), -20000, 20000);
        e.y = clampi(o["y"].as_int(0), -20000, 20000);
        e.w = clampi(o["w"].as_int(0), 0, 20000);
        e.h = clampi(o["h"].as_int(0), 0, 20000);
        if (const auto* c = o.find("fill")) {
            auto cc = colour_named(c->str());
            if (!cc)
                return fail("not a colour: \"" + c->str() + "\" (use #rrggbb, #rrggbbaa or a name)");
            e.fill = *cc;
        } else if (e.kind == Element::Kind::Box) {
            e.fill = {0, 0, 0, 200};
        }
        if (const auto* c = o.find("colour")) {
            auto cc = colour_named(c->str());
            if (!cc)
                return fail("not a colour: \"" + c->str() + "\"");
            e.colour = *cc;
        }
        e.text = o["text"].str();
        e.image = o["image"].str();
        e.format = o["format"].str("%H:%M:%S");
        e.size = clampi(o["size"].as_int(40), 4, 1000);
        if (auto a = named_in<Element::Align>(kAligns, o["align"].str("left")))
            e.align = *a;
        e.fit = o["fit"].as_bool(true);
        e.pad = clampi(o["pad"].as_int(0), 0, 2000);
        e.radius = clampi(o["radius"].as_int(0), 0, 2000);
        if (!anim_from(o["in"], e.in, error) || !anim_from(o["out"], e.out, error))
            return std::nullopt;
        const auto& lp = o["loop"];
        if (lp.is_object()) {
            auto lk = loop_named(lp["kind"].str("none"));
            if (!lk)
                return fail("unknown loop \"" + lp["kind"].str() + "\"");
            e.loop.kind = *lk;
            e.loop.period_ms = clampi(lp["period_ms"].as_int(2000), 100, 600000);
            e.loop.amount = std::clamp(lp["amount"].as_number(0.25), 0.0, 1.0);
        }
        g.elements.push_back(std::move(e));
    }
    return g;
}

std::optional<Graphic> load(const std::string& path, std::string* error) {
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        if (error)
            *error = "can't open " + path;
        return std::nullopt;
    }
    std::stringstream ss;
    ss << f.rdbuf();
    auto v = json::parse(ss.str());
    if (!v) {
        if (error)
            *error = path + " isn't JSON";
        return std::nullopt;
    }
    return from_json(*v, error);
}

bool save(const Graphic& g, const std::string& path, std::string* error) {
    std::error_code ec;
    const std::string tmp = path + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) {
            if (error)
                *error = "can't write " + path;
            return false;
        }
        f << json::dump(to_json(g), 2) << "\n";
        if (!f) {
            if (error)
                *error = "can't write " + path;
            return false;
        }
    }
    std::filesystem::rename(tmp, path, ec);
    if (ec && error)
        *error = "can't save " + path + ": " + ec.message();
    return !ec;
}

// --- ready-made graphics -----------------------------------------------------------------

namespace {

Element box(std::string name, int x, int y, int w, int h, gfx::Colour c, int radius = 0) {
    Element e;
    e.kind = Element::Kind::Box;
    e.name = std::move(name);
    e.x = x, e.y = y, e.w = w, e.h = h;
    e.fill = c;
    e.radius = radius;
    return e;
}

Element text(std::string name, int x, int y, int w, int h, std::string t, int size,
             gfx::Colour c = {255, 255, 255, 255}, Element::Align a = Element::Align::Left) {
    Element e;
    e.kind = Element::Kind::Text;
    e.name = std::move(name);
    e.x = x, e.y = y, e.w = w, e.h = h;
    e.text = std::move(t);
    e.size = size;
    e.colour = c;
    e.align = a;
    return e;
}

Anim anim(Move m, int delay, int dur, Ease e = Ease::Out) { return Anim{m, delay, dur, e, 0}; }

gfx::Colour dim(gfx::Colour c, int pct) {
    auto f = [&](std::uint8_t v) { return static_cast<std::uint8_t>(v * pct / 100); };
    return {f(c.r), f(c.g), f(c.b), c.a};
}

} // namespace

std::vector<std::string> presets() {
    return {"lower_third", "lower_third_simple", "bug", "slate", "breaking", "ots", "score", "clock", "headline",
            "locator"};
}

std::optional<Graphic> preset(std::string_view kind, int W, int H) {
    W = std::clamp(W, 16, 7680);
    H = std::clamp(H, 16, 4320);
    const gfx::Colour red{200, 30, 40, 255}, navy{10, 25, 70, 235}, white{255, 255, 255, 255};
    const int m = W / 24; // safe-title margin, about 4%
    Graphic g;
    g.width = W;
    g.height = H;
    if (kind == "lower_third") {
        g.name = "Lower third";
        const int bh = H / 9, y = H - m - bh * 3 / 2;
        const int bw = W * 5 / 9;
        auto accent = box("accent", m, y, W / 120 + 4, bh, red);
        accent.in = anim(Move::WipeDown, 0, 250);
        accent.out = anim(Move::WipeUp, 250, 200, Ease::In);
        auto bar = box("bar", m + W / 120 + 4, y, bw, bh * 2 / 3, navy);
        bar.in = anim(Move::WipeRight, 150, 400);
        bar.out = anim(Move::WipeLeft, 100, 300, Ease::In);
        auto sub = box("title bar", m + W / 120 + 4, y + bh * 2 / 3, bw * 3 / 4, bh / 3, dim(red, 85));
        sub.in = anim(Move::WipeRight, 350, 350);
        sub.out = anim(Move::WipeLeft, 0, 250, Ease::In);
        auto name = text("name", m + W / 120 + 4, y, bw, bh * 2 / 3, "{name}", bh / 2);
        name.pad = W / 80;
        name.in = anim(Move::SlideUp, 400, 350);
        name.in.distance = bh / 3;
        name.out = anim(Move::Fade, 0, 200, Ease::In);
        auto title = text("title", m + W / 120 + 4, y + bh * 2 / 3, bw * 3 / 4, bh / 3, "{title}", bh / 4);
        title.pad = W / 80;
        title.in = anim(Move::Fade, 600, 300);
        title.out = anim(Move::Fade, 0, 150, Ease::In);
        g.elements = {accent, bar, sub, name, title};
        g.fields = {{"name", "Jane Doe"}, {"title", "Reporter"}};
    } else if (kind == "lower_third_simple") {
        g.name = "Lower third, one line";
        const int bh = H / 13, y = H - m - bh * 2;
        auto bar = box("bar", m, y, W / 2, bh, navy, bh / 6);
        bar.in = anim(Move::SlideRight, 0, 400);
        bar.in.distance = W / 2 + m;
        bar.out = bar.in;
        bar.out.move = Move::SlideLeft;
        bar.out.ease = Ease::In;
        auto t = text("text", m, y, W / 2, bh, "{text}", bh * 3 / 5);
        t.pad = W / 80;
        t.in = bar.in;
        t.out = bar.out;
        g.elements = {bar, t};
        g.fields = {{"text", "Live from the studio"}};
    } else if (kind == "bug") {
        g.name = "Corner bug";
        const int s = H / 8;
        auto b = box("plate", W - m - s * 2, m, s * 2, s * 2 / 3, gfx::Colour{0, 0, 0, 150}, s / 8);
        b.in = anim(Move::Fade, 0, 600);
        b.out = anim(Move::Fade, 0, 600, Ease::In);
        auto t = text("call", W - m - s * 2, m, s * 2, s * 2 / 3, "{call}", s / 3, white, Element::Align::Center);
        t.in = b.in;
        t.out = b.out;
        t.loop = {LoopKind::Pulse, 4000, 0.3};
        g.elements = {b, t};
        g.fields = {{"call", "PLAYPLAY"}};
    } else if (kind == "slate") {
        g.name = "Full-screen slate";
        auto bg = box("background", 0, 0, W, H, gfx::Colour{8, 14, 40, 255});
        bg.in = anim(Move::Fade, 0, 500);
        bg.out = anim(Move::Fade, 300, 500, Ease::In);
        auto stripe = box("stripe", 0, H / 2 + H / 12, W, H / 90 + 2, red);
        stripe.in = anim(Move::WipeRight, 300, 500);
        stripe.out = anim(Move::WipeLeft, 0, 300, Ease::In);
        auto head = text("headline", m, H / 2 - H / 8, W - 2 * m, H / 6, "{headline}", H / 9, white,
                         Element::Align::Center);
        head.in = anim(Move::Scale, 400, 500, Ease::Back);
        head.out = anim(Move::Fade, 0, 300, Ease::In);
        auto sub = text("subline", m, H / 2 + H / 9, W - 2 * m, H / 12, "{subline}", H / 22, white,
                        Element::Align::Center);
        sub.in = anim(Move::Fade, 800, 400);
        sub.out = anim(Move::Fade, 0, 200, Ease::In);
        g.elements = {bg, stripe, head, sub};
        g.fields = {{"headline", "We'll be right back"}, {"subline", ""}};
    } else if (kind == "breaking") {
        g.name = "Breaking banner";
        const int bh = H / 10, y = H - m - bh * 2;
        auto tag = box("tag", m, y, W / 5, bh, red);
        tag.in = anim(Move::Scale, 0, 300, Ease::Back);
        tag.out = anim(Move::Fade, 200, 200, Ease::In);
        auto tagt = text("tag text", m, y, W / 5, bh, "{tag}", bh / 2, white, Element::Align::Center);
        tagt.in = tag.in;
        tagt.out = tag.out;
        tagt.loop = {LoopKind::Blink, 1200, 0.25};
        auto bar = box("bar", m + W / 5, y, W - 2 * m - W / 5, bh, gfx::Colour{250, 250, 250, 240});
        bar.in = anim(Move::WipeRight, 250, 450);
        bar.out = anim(Move::WipeLeft, 0, 300, Ease::In);
        auto head = text("headline", m + W / 5, y, W - 2 * m - W / 5, bh, "{headline}", bh / 2,
                         gfx::Colour{20, 20, 20, 255});
        head.pad = W / 80;
        head.in = anim(Move::Type, 650, 900, Ease::Linear);
        head.out = anim(Move::Fade, 0, 200, Ease::In);
        g.elements = {tag, tagt, bar, head};
        g.fields = {{"tag", "BREAKING"}, {"headline", "Headline goes here"}};
    } else if (kind == "ots") {
        g.name = "Over the shoulder";
        const int bw = W * 2 / 5, bh = bw * 9 / 16;
        auto frame = box("frame", W - m - bw - 8, m + H / 12 - 8, bw + 16, bh + 16, white, 6);
        frame.in = anim(Move::Scale, 0, 400, Ease::Back);
        frame.out = anim(Move::Scale, 0, 300, Ease::In);
        Element pic;
        pic.kind = Element::Kind::Image;
        pic.name = "picture";
        pic.x = W - m - bw, pic.y = m + H / 12, pic.w = bw, pic.h = bh;
        pic.image = "";
        pic.fill = navy;
        pic.in = frame.in;
        pic.out = frame.out;
        auto cap = text("caption", W - m - bw, m + H / 12 + bh - H / 14, bw, H / 14, "{caption}", H / 26, white,
                        Element::Align::Center);
        cap.fill = gfx::Colour{0, 0, 0, 170};
        cap.in = anim(Move::Fade, 350, 300);
        cap.out = anim(Move::Fade, 0, 150, Ease::In);
        g.elements = {frame, pic, cap};
        g.fields = {{"caption", "Story"}};
    } else if (kind == "score") {
        g.name = "Score bug";
        const int rh = H / 20, cw = W / 7, x = m, y = m;
        auto bg = box("plate", x, y, cw + rh * 2, rh * 2, navy, rh / 4);
        bg.in = anim(Move::SlideRight, 0, 350);
        bg.in.distance = cw + rh * 2 + m;
        bg.out = bg.in;
        bg.out.move = Move::SlideLeft;
        bg.out.ease = Ease::In;
        auto t1 = text("home", x, y, cw, rh, "{home}", rh * 2 / 3);
        auto s1 = text("home score", x + cw, y, rh * 2, rh, "{home_score}", rh * 2 / 3, white, Element::Align::Right);
        auto t2 = text("away", x, y + rh, cw, rh, "{away}", rh * 2 / 3);
        auto s2 = text("away score", x + cw, y + rh, rh * 2, rh, "{away_score}", rh * 2 / 3, white,
                       Element::Align::Right);
        for (auto* e : {&t1, &s1, &t2, &s2}) {
            e->pad = rh / 4;
            e->in = bg.in;
            e->out = bg.out;
        }
        auto per = text("period", x, y + rh * 2, cw + rh * 2, rh * 3 / 4, "{period}", rh / 2,
                        gfx::Colour{255, 220, 120, 255}, Element::Align::Center);
        per.fill = dim(red, 90);
        per.in = anim(Move::WipeDown, 350, 250);
        per.out = anim(Move::Fade, 0, 150, Ease::In);
        g.elements = {bg, t1, s1, t2, s2, per};
        g.fields = {{"home", "HOME"}, {"away", "AWAY"}, {"home_score", "0"}, {"away_score", "0"}, {"period", "1ST"}};
    } else if (kind == "clock") {
        g.name = "Clock";
        const int bh = H / 16;
        auto b = box("plate", W - m - W / 7, H - m - bh, W / 7, bh, gfx::Colour{0, 0, 0, 160}, bh / 5);
        b.in = anim(Move::Fade, 0, 400);
        b.out = anim(Move::Fade, 0, 400, Ease::In);
        Element c;
        c.kind = Element::Kind::Clock;
        c.name = "time";
        c.x = b.x, c.y = b.y, c.w = b.w, c.h = b.h;
        c.size = bh * 3 / 5;
        c.align = Element::Align::Center;
        c.format = "%l:%M:%S %p";
        c.in = b.in;
        c.out = b.out;
        g.elements = {b, c};
    } else if (kind == "headline") {
        g.name = "Scrolling headline";
        const int bh = H / 14, y = H - m - bh;
        auto bar = box("bar", 0, y, W, bh, navy);
        bar.in = anim(Move::SlideUp, 0, 350);
        bar.in.distance = bh + m;
        bar.out = bar.in;
        bar.out.move = Move::SlideDown;
        bar.out.ease = Ease::In;
        auto t = text("text", 0, y, W, bh, "{text}", bh * 3 / 5);
        t.fit = false;
        t.in = bar.in;
        t.out = bar.out;
        t.loop = {LoopKind::Scroll, 20000, 1.0};
        g.elements = {bar, t};
        g.fields = {{"text", "Headlines go here. Add more with the text field."}};
    } else if (kind == "locator") {
        g.name = "Locator";
        const int bh = H / 16;
        auto b = box("plate", m, m, W / 4, bh, gfx::Colour{0, 0, 0, 170});
        b.in = anim(Move::WipeRight, 0, 400);
        b.out = anim(Move::WipeLeft, 0, 300, Ease::In);
        auto bar = box("accent", m, m + bh, W / 4, bh / 10 + 2, red);
        bar.in = anim(Move::WipeRight, 200, 400);
        bar.out = anim(Move::WipeLeft, 0, 200, Ease::In);
        auto t = text("place", m, m, W / 4, bh, "{place}", bh * 3 / 5);
        t.pad = W / 100;
        t.in = anim(Move::Fade, 300, 300);
        t.out = anim(Move::Fade, 0, 150, Ease::In);
        t.loop = {LoopKind::Shine, 5000, 0.5};
        g.elements = {b, bar, t};
        g.fields = {{"place", "LIVE: Downtown"}};
    } else {
        return std::nullopt;
    }
    return g;
}

Graphic generate(const Brief& b, int width, int height) {
    auto made = preset(b.kind, width, height);
    Graphic g = made ? *made : *preset("lower_third", width, height);
    // The words: the brief's title and subtitle go into the first two fields
    // the graphic shows, in the order it shows them.
    std::vector<std::string> order;
    for (const auto& e : g.elements) {
        const auto a = e.text.find('{'), z = e.text.find('}');
        if (a != std::string::npos && z != std::string::npos && z > a) {
            std::string f = e.text.substr(a + 1, z - a - 1);
            if (std::find(order.begin(), order.end(), f) == order.end())
                order.push_back(f);
        }
    }
    if (!b.title.empty() && !order.empty())
        g.fields[order[0]] = b.title;
    if (!b.subtitle.empty() && order.size() > 1)
        g.fields[order[1]] = b.subtitle;
    if (!b.title.empty())
        g.name = g.name + ": " + b.title.substr(0, 40);
    // The colour: every element that used the house red takes the accent.
    for (auto& e : g.elements) {
        if (e.fill.r == 200 && e.fill.g == 30 && e.fill.b == 40)
            e.fill = gfx::Colour{b.accent.r, b.accent.g, b.accent.b, e.fill.a};
        else if (e.fill.r == 170 && e.fill.g == 25 && e.fill.b == 34) // the darker red
            e.fill = gfx::Colour{static_cast<std::uint8_t>(b.accent.r * 85 / 100),
                                 static_cast<std::uint8_t>(b.accent.g * 85 / 100),
                                 static_cast<std::uint8_t>(b.accent.b * 85 / 100), e.fill.a};
    }
    // Where: move a bottom graphic to the top (or the other way).
    if (b.position == "top" || b.position == "bottom") {
        int top = height, bottom = 0;
        for (const auto& e : g.elements) {
            top = std::min(top, e.y);
            bottom = std::max(bottom, e.y + e.h);
        }
        const bool is_bottom = top > height / 2;
        if ((b.position == "top") == is_bottom) {
            const int shift = is_bottom ? -(top - (height - bottom)) : (height - bottom) - top;
            for (auto& e : g.elements)
                e.y += shift;
        }
    }
    if (b.position == "left" || b.position == "right") {
        int left = width, right = 0;
        for (const auto& e : g.elements) {
            left = std::min(left, e.x);
            right = std::max(right, e.x + e.w);
        }
        const bool is_right = left > width - right;
        if ((b.position == "left") == is_right) {
            const int shift = is_right ? -(left - (width - right)) : (width - right) - left;
            for (auto& e : g.elements)
                e.x += shift;
        }
    }
    // How fast: snappy halves the times, calm makes them half again as long.
    const double pace = b.style == "snappy" ? 0.5 : b.style == "calm" ? 1.5 : 1.0;
    for (auto& e : g.elements)
        for (Anim* a : {&e.in, &e.out}) {
            a->delay_ms = static_cast<int>(a->delay_ms * pace);
            a->duration_ms = static_cast<int>(a->duration_ms * pace);
        }
    if (b.loop)
        for (auto& e : g.elements)
            if (e.kind == Element::Kind::Text && e.loop.kind == LoopKind::None) {
                e.loop = {LoopKind::Shine, 6000, 0.5};
                break;
            }
    return g;
}

int in_ms(const Graphic& g) noexcept {
    int t = 0;
    for (const auto& e : g.elements)
        t = std::max(t, e.in.move == Move::Cut ? e.in.delay_ms : e.in.delay_ms + e.in.duration_ms);
    return t;
}

int out_ms(const Graphic& g) noexcept {
    int t = 0;
    for (const auto& e : g.elements)
        t = std::max(t, e.out.move == Move::Cut ? e.out.delay_ms : e.out.delay_ms + e.out.duration_ms);
    return t;
}

std::string fill_in(const std::string& text, const std::map<std::string, std::string>& fields,
                    const std::map<std::string, std::string>& defaults) {
    std::string out;
    std::size_t i = 0;
    while (i < text.size()) {
        const auto a = text.find('{', i);
        if (a == std::string::npos) {
            out += text.substr(i);
            break;
        }
        const auto z = text.find('}', a);
        if (z == std::string::npos) {
            out += text.substr(i);
            break;
        }
        out += text.substr(i, a - i);
        const std::string key = text.substr(a + 1, z - a - 1);
        if (auto f = fields.find(key); f != fields.end())
            out += f->second;
        else if (auto d = defaults.find(key); d != defaults.end())
            out += d->second;
        else
            out += text.substr(a, z - a + 1);
        i = z + 1;
    }
    return out;
}

} // namespace playplay::cg
