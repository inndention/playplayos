// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/show/scene.hpp"

#include "playplay/core/frame.hpp"
#include "playplay/show/raster.hpp"
#include "playplay/show/show_audio.hpp"

#include <algorithm>
#include <cstdio>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace playplay::show {

namespace fs = std::filesystem;
using gfx::Colour;
using gfx::Image;

namespace {

bool fail(std::string* e, std::string why) {
    if (e)
        *e = std::move(why);
    return false;
}

Colour colour_or(const json::Value& v, Colour def) {
    if (!v.is_string())
        return def;
    return draw::parse_colour(v.str()).value_or(def);
}

double num(const json::Value& v, double def, double lo, double hi) {
    return std::clamp(v.as_number(def), lo, hi);
}

Colour darker(Colour c, int pct) {
    return {std::uint8_t(c.r * (100 - pct) / 100), std::uint8_t(c.g * (100 - pct) / 100),
            std::uint8_t(c.b * (100 - pct) / 100), c.a};
}

std::uint32_t mix32(std::uint32_t x) {
    x ^= x >> 16;
    x *= 0x7feb352dU;
    x ^= x >> 15;
    x *= 0x846ca68bU;
    x ^= x >> 16;
    return x;
}

std::uint32_t name_seed(const std::string& s) {
    std::uint32_t h = 2166136261u;
    for (unsigned char c : s)
        h = (h ^ c) * 16777619u;
    return h;
}

} // namespace

std::optional<Scene> scene_from_json(const json::Value& v, const std::string& base_dir, std::string* error) {
    if (!v.is_object()) {
        fail(error, "a scene is a JSON object");
        return std::nullopt;
    }
    Scene s;
    s.name = v["name"].str(s.name);
    s.width = int(num(v["width"], 1920, 16, 7680)) & ~1;
    s.height = int(num(v["height"], 1080, 16, 4320)) & ~1;
    if (v["fps"].is_array() && v["fps"].size() == 2) {
        s.fps_num = int(v["fps"].items()[0].as_int(60));
        s.fps_den = int(v["fps"].items()[1].as_int(1));
    } else if (v["fps"].is_number()) {
        s.fps_num = int(v["fps"].as_int(60));
        s.fps_den = 1;
    }
    if (s.fps_num < 1 || s.fps_num > 240000 || s.fps_den < 1 || s.fps_den > 1001) {
        fail(error, "fps must be a number like 60 or a pair like [30000, 1001]");
        return std::nullopt;
    }
    s.frames = std::uint64_t(num(v["frames"], 1800, 1, 60.0 * 60 * 60 * 240));
    const json::Value& set = v["set"];
    s.set.top = colour_or(set["top"], s.set.top);
    s.set.bottom = colour_or(set["bottom"], s.set.bottom);
    s.set.floor = colour_or(set["floor"], s.set.floor);
    s.set.floor_y = num(set["floor_y"], s.set.floor_y, 0, 1);
    s.set.desk = colour_or(set["desk"], s.set.desk);
    s.set.desk_y = num(set["desk_y"], s.set.desk_y, 0, 1);
    s.set.desk_h = num(set["desk_h"], s.set.desk_h, 0, 1);
    for (const auto& l : set["lights"].items())
        s.set.lights.push_back({num(l["x"], 0.5, 0, 1), colour_or(l["colour"], Colour{255, 120, 200, 60})});
    const json::Value& mon = v["monitor"];
    if (mon.is_object()) {
        s.monitor.on = mon["on"].as_bool(true);
        s.monitor.x = num(mon["x"], s.monitor.x, 0, 1);
        s.monitor.y = num(mon["y"], s.monitor.y, 0, 1);
        s.monitor.w = num(mon["w"], s.monitor.w, 0.01, 1);
        s.monitor.h = num(mon["h"], s.monitor.h, 0.01, 1);
        s.monitor.kind = mon["kind"].str("bars");
        if (s.monitor.kind != "bars" && s.monitor.kind != "meter" && s.monitor.kind != "image") {
            fail(error, "the monitor's kind is bars, meter or image");
            return std::nullopt;
        }
        if (!mon["image"].str().empty())
            s.monitor.image = (fs::path(base_dir) / mon["image"].str()).string();
        s.monitor.meter_stem = mon["stem"].str();
        s.monitor.bezel = colour_or(mon["bezel"], s.monitor.bezel);
    }
    for (const auto& r : v["rigs"].items()) {
        Rig g;
        g.name = r["name"].str();
        if (g.name.empty()) {
            fail(error, "every rig needs a name");
            return std::nullopt;
        }
        g.stem = r["stem"].str();
        g.x = num(r["x"], g.x, -0.5, 1.5);
        g.y = num(r["y"], g.y, -0.5, 1.5);
        g.scale = num(r["scale"], 1.0, 0.05, 10);
        g.skin = colour_or(r["skin"], g.skin);
        g.hair = colour_or(r["hair"], g.hair);
        g.shirt = colour_or(r["shirt"], g.shirt);
        g.accent = colour_or(r["accent"], g.accent);
        g.eyes = colour_or(r["eyes"], g.eyes);
        g.head = r["head"].str("round");
        g.look_left = r["look_left"].as_bool();
        for (const auto& c : r["states"].items()) {
            const auto st = rig_state_from_name(c["state"].str());
            if (!st) {
                fail(error, "rig " + g.name + ": unknown state \"" + c["state"].str() +
                                "\" (talking, listening, listening_annoyed, listening_surprised)");
                return std::nullopt;
            }
            g.states.push_back({std::uint64_t(std::max<std::int64_t>(0, c["frame"].as_int(0))), *st});
        }
        std::stable_sort(g.states.begin(), g.states.end(),
                         [](const RigCue& a, const RigCue& b) { return a.frame < b.frame; });
        s.rigs.push_back(std::move(g));
    }
    for (const auto& c : v["cameras"].items()) {
        CameraCue k;
        k.frame = std::uint64_t(std::max<std::int64_t>(0, c["frame"].as_int(0)));
        k.name = c["name"].str(c["cam"].str("CAM"));
        k.zoom = num(c["zoom"], 1.0, 1.0, 8.0);
        k.x = num(c["x"], 0.5, 0, 1);
        k.y = num(c["y"], 0.5, 0, 1);
        k.ease_frames = std::uint32_t(std::clamp<std::int64_t>(c["ease_frames"].as_int(0), 0, 100000));
        s.cameras.push_back(std::move(k));
    }
    std::stable_sort(s.cameras.begin(), s.cameras.end(),
                     [](const CameraCue& a, const CameraCue& b) { return a.frame < b.frame; });
    const json::Value& sh = v["shader"];
    if (sh.is_object()) {
        s.shader.kind = sh["kind"].str("none");
        if (s.shader.kind != "none" && s.shader.kind != "crt" && s.shader.kind != "vignette" &&
            s.shader.kind != "grain") {
            fail(error, "the shader's kind is none, crt, vignette or grain");
            return std::nullopt;
        }
        s.shader.strength = num(sh["strength"], 0.3, 0, 1);
        s.shader.seed = std::uint32_t(sh["seed"].as_int(1));
    }
    for (const auto& c : v["cg"].items()) {
        CgCue cue;
        std::optional<cg::Graphic> g;
        std::string err;
        if (c["graphic"].is_object())
            g = cg::from_json(c["graphic"], &err);
        else if (!c["file"].str().empty())
            g = cg::load((fs::path(base_dir) / c["file"].str()).string(), &err);
        else if (!c["preset"].str().empty())
            g = cg::preset(c["preset"].str(), s.width, s.height);
        if (!g) {
            fail(error, "a CG cue's graphic can't be read" + (err.empty() ? std::string() : ": " + err));
            return std::nullopt;
        }
        cue.graphic = std::move(*g);
        for (const auto& [k, fv] : c["fields"].members())
            cue.fields[k] = fv.str();
        cue.in_frame = std::uint64_t(std::max<std::int64_t>(0, c["in_frame"].as_int(0)));
        cue.out_frame = std::uint64_t(std::max<std::int64_t>(0, c["out_frame"].as_int(0)));
        s.cg.push_back(std::move(cue));
    }
    return s;
}

std::optional<Scene> load_scene(const std::string& path, std::string* error) {
    std::ifstream f(path);
    if (!f) {
        fail(error, "can't open " + path);
        return std::nullopt;
    }
    std::stringstream ss;
    ss << f.rdbuf();
    auto v = json::parse(ss.str());
    if (!v) {
        fail(error, path + " isn't JSON");
        return std::nullopt;
    }
    return scene_from_json(*v, fs::path(path).parent_path().string(), error);
}

namespace {

json::Value colour_json(Colour c) {
    char b[12];
    if (c.a == 255)
        std::snprintf(b, sizeof b, "#%02x%02x%02x", c.r, c.g, c.b);
    else
        std::snprintf(b, sizeof b, "#%02x%02x%02x%02x", c.r, c.g, c.b, c.a);
    return json::Value(std::string(b));
}

} // namespace

json::Value scene_to_json(const Scene& s) {
    json::Value v = json::Value::object();
    v["name"] = s.name;
    v["width"] = s.width;
    v["height"] = s.height;
    json::Value fps = json::Value::array();
    fps.push(s.fps_num);
    fps.push(s.fps_den);
    v["fps"] = std::move(fps);
    v["frames"] = std::int64_t(s.frames);
    json::Value& set = v["set"];
    set = json::Value::object();
    set["top"] = colour_json(s.set.top);
    set["bottom"] = colour_json(s.set.bottom);
    set["floor"] = colour_json(s.set.floor);
    set["floor_y"] = s.set.floor_y;
    set["desk"] = colour_json(s.set.desk);
    set["desk_y"] = s.set.desk_y;
    set["desk_h"] = s.set.desk_h;
    json::Value lights = json::Value::array();
    for (const auto& [x, c] : s.set.lights) {
        json::Value l = json::Value::object();
        l["x"] = x;
        l["colour"] = colour_json(c);
        lights.push(std::move(l));
    }
    set["lights"] = std::move(lights);
    json::Value& mon = v["monitor"];
    mon = json::Value::object();
    mon["on"] = s.monitor.on;
    mon["x"] = s.monitor.x;
    mon["y"] = s.monitor.y;
    mon["w"] = s.monitor.w;
    mon["h"] = s.monitor.h;
    mon["kind"] = s.monitor.kind;
    if (!s.monitor.image.empty())
        mon["image"] = s.monitor.image;
    if (!s.monitor.meter_stem.empty())
        mon["stem"] = s.monitor.meter_stem;
    mon["bezel"] = colour_json(s.monitor.bezel);
    json::Value rigs = json::Value::array();
    for (const Rig& r : s.rigs) {
        json::Value g = json::Value::object();
        g["name"] = r.name;
        g["stem"] = r.stem;
        g["x"] = r.x;
        g["y"] = r.y;
        g["scale"] = r.scale;
        g["skin"] = colour_json(r.skin);
        g["hair"] = colour_json(r.hair);
        g["shirt"] = colour_json(r.shirt);
        g["accent"] = colour_json(r.accent);
        g["eyes"] = colour_json(r.eyes);
        g["head"] = r.head;
        g["look_left"] = r.look_left;
        if (!r.states.empty()) {
            json::Value st = json::Value::array();
            for (const RigCue& c : r.states) {
                json::Value e = json::Value::object();
                e["frame"] = std::int64_t(c.frame);
                e["state"] = rig_state_name(c.state);
                st.push(std::move(e));
            }
            g["states"] = std::move(st);
        }
        rigs.push(std::move(g));
    }
    v["rigs"] = std::move(rigs);
    if (!s.cameras.empty()) {
        json::Value cams = json::Value::array();
        for (const CameraCue& k : s.cameras) {
            json::Value c = json::Value::object();
            c["frame"] = std::int64_t(k.frame);
            c["name"] = k.name;
            c["x"] = k.x;
            c["y"] = k.y;
            c["zoom"] = k.zoom;
            if (k.ease_frames)
                c["ease_frames"] = std::int64_t(k.ease_frames);
            cams.push(std::move(c));
        }
        v["cameras"] = std::move(cams);
    }
    json::Value& sh = v["shader"];
    sh = json::Value::object();
    sh["kind"] = s.shader.kind;
    sh["strength"] = s.shader.strength;
    sh["seed"] = std::int64_t(s.shader.seed);
    json::Value cues = json::Value::array();
    for (const CgCue& c : s.cg) {
        json::Value q = json::Value::object();
        q["graphic"] = cg::to_json(c.graphic);
        json::Value f = json::Value::object();
        for (const auto& [k, val] : c.fields)
            f[k] = val;
        q["fields"] = std::move(f);
        q["in_frame"] = std::int64_t(c.in_frame);
        q["out_frame"] = std::int64_t(c.out_frame);
        cues.push(std::move(q));
    }
    v["cg"] = std::move(cues);
    return v;
}

Scene sample_scene() {
    Scene s;
    s.name = "42c After Dark LIVE (sample)";
    s.set.lights = {{0.12, {255, 80, 180, 50}}, {0.5, {120, 90, 255, 40}}, {0.88, {255, 80, 180, 50}}};
    s.monitor.on = true;
    s.monitor.kind = "meter";
    s.monitor.meter_stem = "radio";
    s.monitor.x = 0.40;
    s.monitor.y = 0.08;
    s.monitor.w = 0.20;
    s.monitor.h = 0.22;
    Rig gary;
    gary.name = "Gary";
    gary.stem = "gary";
    gary.x = 0.30;
    gary.shirt = {170, 60, 50, 255};
    gary.hair = {70, 50, 40, 255};
    gary.head = "square";
    Rig vixen;
    vixen.name = "Vixen";
    vixen.stem = "vixen";
    vixen.x = 0.70;
    vixen.skin = {236, 196, 170, 255};
    vixen.hair = {150, 30, 90, 255};
    vixen.shirt = {30, 30, 40, 255};
    vixen.accent = {255, 60, 160, 255};
    vixen.look_left = true;
    s.rigs = {gary, vixen};
    s.shader.kind = "crt";
    s.shader.strength = 0.35;
    if (auto lt = cg::preset("lower_third", s.width, s.height)) {
        CgCue cue;
        cue.graphic = std::move(*lt);
        cue.fields = {{"name", "42c After Dark LIVE"}, {"title", "The lines are open"}};
        cue.in_frame = 120;
        cue.out_frame = 1500;
        s.cg.push_back(std::move(cue));
    }
    return s;
}

const char* rig_state_name(RigState s) noexcept {
    switch (s) {
    case RigState::Talking: return "talking";
    case RigState::Listening: return "listening";
    case RigState::ListeningAnnoyed: return "listening_annoyed";
    case RigState::ListeningSurprised: return "listening_surprised";
    }
    return "talking";
}

std::optional<RigState> rig_state_from_name(std::string_view s) {
    for (RigState r : {RigState::Talking, RigState::Listening, RigState::ListeningAnnoyed,
                       RigState::ListeningSurprised})
        if (s == rig_state_name(r))
            return r;
    return std::nullopt;
}

CameraCue Scene::camera_at(std::uint64_t frame) const {
    CameraCue now, before;
    bool seen = false;
    for (const CameraCue& c : cameras) {
        if (c.frame > frame)
            break;
        before = seen ? now : c;
        now = c;
        seen = true;
    }
    if (!seen || now.ease_frames == 0 || frame >= now.frame + now.ease_frames)
        return now;
    double t = double(frame - now.frame) / double(now.ease_frames);
    t = t * t * (3 - 2 * t); // smoothstep
    CameraCue k = now;
    k.x = before.x + (now.x - before.x) * t;
    k.y = before.y + (now.y - before.y) * t;
    k.zoom = before.zoom + (now.zoom - before.zoom) * t;
    return k;
}

RigState Rig::state_at(std::uint64_t frame) const noexcept {
    RigState st = RigState::Talking;
    for (const RigCue& c : states) {
        if (c.frame > frame)
            break;
        st = c.state;
    }
    return st;
}

struct Compositor::Pose {
    double cx = 0, by = 0, u = 1, bob = 0, blink = 0, look = 0;
    LipFrame lip;
    RigState state = RigState::Talking;
};

Compositor::Compositor(Scene scene, const std::map<std::string, std::shared_ptr<const WavClip>>& stems)
    : scene_(std::move(scene)) {
    for (const Rig& r : scene_.rigs) {
        auto it = stems.find(r.stem);
        lips_.push_back(it != stems.end() && it->second
                            ? LipTrack::from_clip(*it->second, scene_.fps_num, scene_.fps_den, scene_.frames)
                            : LipTrack());
    }
    if (scene_.monitor.on && scene_.monitor.kind == "meter") {
        auto it = stems.find(scene_.monitor.meter_stem);
        if (it != stems.end() && it->second)
            meter_ = LipTrack::from_clip(*it->second, scene_.fps_num, scene_.fps_den, scene_.frames);
    }
    const std::uint32_t W = std::uint32_t(scene_.width), H = std::uint32_t(scene_.height);
    set_cache_ = Image(W, H);
    draw_set(set_cache_);
    if (scene_.monitor.on && scene_.monitor.kind == "image" && !scene_.monitor.image.empty()) {
        Image src = gfx::load_png(scene_.monitor.image);
        if (src.width)
            monitor_image_ = gfx::cover_image(src, std::uint32_t(scene_.monitor.w * W), std::uint32_t(scene_.monitor.h * H));
    }
    // The shader's fixed parts, worked out once.
    vig_row_.assign(H, 256);
    vig_col_.assign(W, 256);
    const double st = scene_.shader.strength;
    if (scene_.shader.kind == "crt" || scene_.shader.kind == "vignette") {
        for (std::uint32_t x = 0; x < W; ++x) {
            const double d = (double(x) / W - 0.5) * 2;
            vig_col_[x] = std::uint16_t(std::lround(256 - st * 90 * d * d));
        }
        for (std::uint32_t y = 0; y < H; ++y) {
            const double d = (double(y) / H - 0.5) * 2;
            double k = 256 - st * 90 * d * d;
            if (scene_.shader.kind == "crt" && (y & 1))
                k *= 1.0 - st * 0.3;
            vig_row_[y] = std::uint16_t(std::lround(std::max(0.0, k)));
        }
    }
    if (!scene_.cg.empty()) {
        cg_ = std::make_unique<cg::Renderer>();
        cg_layer_ = Image(W, H);
    }
}

Compositor::~Compositor() = default;

void Compositor::draw_set(Image& img) const {
    const int H = scene_.height, W = scene_.width;
    const int floor = int(scene_.set.floor_y * H);
    draw::vertical_gradient(img, scene_.set.top, scene_.set.bottom, 0, floor);
    // Light columns on the back wall, then the floor in front of them.
    for (const auto& [lx, c] : scene_.set.lights)
        for (int k = 0; k < 4; ++k)
            draw::fill_ellipse(img, lx * W, floor * 0.45, W * (0.03 + 0.025 * k), floor * (0.5 + 0.08 * k),
                               {c.r, c.g, c.b, std::uint8_t(c.a / (k + 1))});
    draw::fill_round_rect(img, 0, floor, W, H - floor, 0, scene_.set.floor);
    draw::fill_round_rect(img, 0, floor, W, std::max(1.0, H / 360.0), 0, {255, 255, 255, 28});
}

void Compositor::draw_monitor(Image& img, std::uint64_t frame) const {
    const MonitorLayer& m = scene_.monitor;
    if (!m.on)
        return;
    const double W = scene_.width, H = scene_.height;
    const double x = m.x * W, y = m.y * H, w = m.w * W, h = m.h * H, pad = std::max(3.0, h * 0.04);
    draw::fill_round_rect(img, x - pad, y - pad, w + 2 * pad, h + 2 * pad, pad * 2, m.bezel);
    draw::fill_round_rect(img, x, y, w, h, 0, {8, 8, 12, 255});
    if (m.kind == "bars") {
        static const Colour bars[7] = {{191, 191, 191, 255}, {191, 191, 0, 255}, {0, 191, 191, 255}, {0, 191, 0, 255},
                                       {191, 0, 191, 255},   {191, 0, 0, 255},   {0, 0, 191, 255}};
        for (int i = 0; i < 7; ++i)
            draw::fill_round_rect(img, x + w * i / 7.0, y, w / 7.0 + 0.5, h, 0, bars[i]);
    } else if (m.kind == "meter") {
        // Twelve bars of the stem's level, newest on the right.
        for (int i = 0; i < 12; ++i) {
            const std::uint64_t f = frame >= std::uint64_t(11 - i) ? frame - std::uint64_t(11 - i) : 0;
            const double level = std::clamp((meter_.at(f).level_db + 60.0) / 60.0, 0.0, 1.0);
            const double bh = std::max(2.0, level * (h - 8));
            const Colour c = level > 0.85 ? Colour{255, 70, 70, 255} : level > 0.6 ? Colour{255, 200, 60, 255}
                                                                                    : Colour{70, 220, 120, 255};
            draw::fill_round_rect(img, x + 4 + i * (w - 8) / 12.0, y + h - 4 - bh, (w - 8) / 12.0 - 3, bh, 2, c);
        }
    } else if (m.kind == "image" && monitor_image_.width) {
        core::Frame f;
        img.view(f);
        gfx::draw_image(f, monitor_image_, std::int32_t(x), std::int32_t(y));
    }
}

Compositor::Pose Compositor::pose(std::size_t rig, std::uint64_t frame) const {
    const Rig& r = scene_.rigs[rig];
    Pose p;
    p.u = scene_.height / 1080.0 * r.scale;
    p.cx = r.x * scene_.width;
    p.by = r.y * scene_.height;
    p.lip = lips_[rig].at(frame);
    p.state = r.state_at(frame);
    if (p.state != RigState::Talking)
        p.lip = LipFrame{}; // listening: the mouth rests, whatever the stem says
    const double fps = double(scene_.fps_num) / scene_.fps_den;
    const std::uint32_t seed = name_seed(r.name);
    const double t = double(frame) / fps;
    p.bob = std::sin(t * 1.6 + (seed % 628) / 100.0) * 3 * p.u - p.lip.open * 5 * p.u;
    // Blinks: one every 2.5 to 5 s, at frames set by the rig's name.
    const std::uint64_t span = std::uint64_t(fps * 2.5) + 1;
    const std::uint64_t slot = frame / span;
    const std::uint64_t at = slot * span + mix32(seed ^ std::uint32_t(slot)) % (span / 2 + 1);
    const double blink_len = std::max(3.0, fps * 0.12);
    if (frame >= at && double(frame - at) < blink_len) {
        const double k = double(frame - at) / blink_len;
        p.blink = 1.0 - std::fabs(k * 2 - 1);
    }
    p.look = (r.look_left ? -1 : 1) * (5 + 2 * std::sin(t * 0.7 + seed % 7)) * p.u;
    return p;
}

LipFrame Compositor::lips(std::size_t rig, std::uint64_t frame) const { return lips_.at(rig).at(frame); }

namespace {

struct Mouth {
    double w, h;
};

Mouth mouth_size(const LipFrame& l, double u) {
    switch (l.shape) {
    case Viseme::Rest: return {50 * u, 6 * u};
    case Viseme::Small: return {44 * u, (10 + l.open * 20) * u};
    case Viseme::Open: return {56 * u, (14 + l.open * 40) * u};
    case Viseme::Wide: return {72 * u, (10 + l.open * 26) * u};
    case Viseme::Round: return {34 * u, (18 + l.open * 34) * u};
    }
    return {50 * u, 6 * u};
}

} // namespace

std::array<double, 4> Compositor::mouth_box(std::size_t rig, std::uint64_t frame) const {
    const Pose p = pose(rig, frame);
    const Mouth m = mouth_size(p.lip, p.u);
    const double hy = p.by - 110 * p.u + p.bob;
    return {p.cx - m.w / 2, hy + 45 * p.u - m.h / 2, m.w, m.h};
}

void Compositor::draw_rig(Image& img, std::size_t rig, std::uint64_t frame) const {
    const Rig& r = scene_.rigs[rig];
    const Pose p = pose(rig, frame);
    const double u = p.u, cx = p.cx, by = p.by;
    const double hy = by - 110 * u + p.bob;
    draw::fill_ellipse(img, cx, by + 230 * u, 130 * u, 20 * u, {0, 0, 0, 90});
    draw::fill_round_rect(img, cx - 115 * u, by + 10 * u, 230 * u, 280 * u, 70 * u, r.shirt);
    draw::fill_round_rect(img, cx - 30 * u, by + 6 * u, 60 * u, 46 * u, 14 * u, r.accent);
    draw::fill_round_rect(img, cx - 24 * u, by - 24 * u + p.bob * 0.5, 48 * u, 44 * u, 10 * u, darker(r.skin, 12));
    draw::fill_ellipse(img, cx - 85 * u, hy + 4 * u, 14 * u, 22 * u, darker(r.skin, 6));
    draw::fill_ellipse(img, cx + 85 * u, hy + 4 * u, 14 * u, 22 * u, darker(r.skin, 6));
    if (r.head == "square")
        draw::fill_round_rect(img, cx - 86 * u, hy - 100 * u, 172 * u, 200 * u, 44 * u, r.skin);
    else
        draw::fill_ellipse(img, cx, hy, 86 * u, 100 * u, r.skin);
    draw::fill_ellipse(img, cx, hy - 66 * u, 92 * u, 50 * u, r.hair);
    // Eyes, with lids that close on a blink, looking toward the other host.
    const double open_eye = 1.0 - p.blink;
    const bool surprised = p.state == RigState::ListeningSurprised;
    const bool annoyed = p.state == RigState::ListeningAnnoyed;
    const double eye_h = surprised ? 19 : annoyed ? 10 : 14;
    for (int side : {-1, 1}) {
        const double ex = cx + side * 32 * u;
        draw::fill_ellipse(img, ex, hy - 14 * u, 18 * u, eye_h * u * open_eye + 0.5, {250, 250, 245, 255});
        draw::fill_ellipse(img, ex + p.look, hy - 13 * u, 8 * u, 8 * u * open_eye + 0.25, r.eyes);
        const Colour brow = darker(r.hair, 10);
        if (annoyed) {
            // Brows pulled down toward the nose: two steps, the inner one lower.
            draw::fill_round_rect(img, ex - side * 2 * u - 10 * u, hy - 30 * u, 20 * u, 7 * u, 3 * u, brow);
            draw::fill_round_rect(img, ex + side * 12 * u - 10 * u, hy - 36 * u, 20 * u, 7 * u, 3 * u, brow);
        } else {
            const double lift = surprised ? 56 : 40 + p.lip.open * 6;
            draw::fill_round_rect(img, ex - 20 * u, hy - lift * u, 40 * u, 7 * u, 3 * u, brow);
        }
    }
    // The mouth, from the voice.
    const Mouth m = mouth_size(p.lip, u);
    const double my = hy + 45 * u;
    draw::fill_ellipse(img, cx, my, m.w / 2, m.h / 2, {90, 20, 34, 255});
    if (p.lip.shape == Viseme::Open || p.lip.shape == Viseme::Wide)
        draw::fill_round_rect(img, cx - m.w * 0.32, my - m.h / 2 + 1, m.w * 0.64, m.h * 0.22, 2 * u, {245, 245, 240, 255});
    if (p.lip.shape == Viseme::Open || p.lip.shape == Viseme::Round)
        draw::fill_ellipse(img, cx, my + m.h * 0.22, m.w * 0.25, m.h * 0.18, {200, 70, 90, 255});
}

void Compositor::draw_shader(Image& img, std::uint64_t frame) {
    const ShaderLayer& s = scene_.shader;
    if (s.kind == "crt" || s.kind == "vignette")
        draw::shade(img, vig_row_, vig_col_);
    if (s.kind == "grain") {
        const int amp = int(std::lround(s.strength * 24));
        if (amp == 0)
            return;
        for (std::uint32_t y = 0; y < img.height; ++y) {
            std::uint8_t* row = img.row(y);
            for (std::uint32_t x = 0; x < img.width; ++x) {
                const std::uint32_t h = mix32(x * 73856093u ^ y * 19349663u ^ std::uint32_t(frame) * 83492791u ^ s.seed);
                const int d = int(h % std::uint32_t(2 * amp + 1)) - amp;
                for (int c = 0; c < 3; ++c)
                    row[x * 4 + std::uint32_t(c)] = std::uint8_t(std::clamp(int(row[x * 4 + std::uint32_t(c)]) + d, 0, 255));
            }
        }
    }
}

void Compositor::draw_cg(Image& img, std::uint64_t frame) {
    if (!cg_)
        return;
    const double ms_per_frame = 1000.0 * scene_.fps_den / scene_.fps_num;
    for (const CgCue& c : scene_.cg) {
        if (frame < c.in_frame)
            continue;
        const double since = double(frame - c.in_frame) * ms_per_frame;
        const double in_len = cg::in_ms(c.graphic), out_len = cg::out_ms(c.graphic);
        double out_at = -1; // ms after the cue's start that the out begins
        if (c.out_frame > c.in_frame)
            out_at = double(c.out_frame - c.in_frame) * ms_per_frame;
        else if (c.graphic.hold_ms > 0)
            out_at = in_len + c.graphic.hold_ms;
        cg::Phase ph;
        double t;
        if (out_at >= 0 && since >= out_at) {
            ph = cg::Phase::Out;
            t = since - out_at;
            if (t >= out_len)
                continue;
        } else if (since < in_len) {
            ph = cg::Phase::In;
            t = since;
        } else {
            ph = cg::Phase::On;
            t = since - in_len;
        }
        std::fill(cg_layer_.px.begin(), cg_layer_.px.end(), std::uint8_t(0));
        cg_->draw(c.graphic, c.fields, ph, t, since, cg_layer_);
        draw::over(img, cg_layer_);
    }
}

void Compositor::render(std::uint64_t frame, Image& out) {
    if (out.width != set_cache_.width || out.height != set_cache_.height)
        out = Image(set_cache_.width, set_cache_.height);
    out.px = set_cache_.px;
    draw_monitor(out, frame);
    // Back to front by height on screen, so a rig lower down stands in front.
    std::vector<std::size_t> order(scene_.rigs.size());
    for (std::size_t i = 0; i < order.size(); ++i)
        order[i] = i;
    std::stable_sort(order.begin(), order.end(),
                     [&](std::size_t a, std::size_t b) { return scene_.rigs[a].y < scene_.rigs[b].y; });
    for (std::size_t i : order)
        draw_rig(out, i, frame);
    if (scene_.set.desk_h > 0) {
        const double dy = scene_.set.desk_y * scene_.height, u = scene_.height / 1080.0;
        draw::fill_round_rect(out, -20, dy, scene_.width + 40, scene_.set.desk_h * scene_.height + 20, 18 * u,
                              scene_.set.desk);
        draw::fill_round_rect(out, -20, dy, scene_.width + 40, 6 * u, 3 * u, {255, 255, 255, 40}); // its top edge
    }
    apply_camera(out, frame);
    draw_shader(out, frame);
    draw_cg(out, frame);
}

void Compositor::apply_camera(Image& img, std::uint64_t frame) {
    const CameraCue k = scene_.camera_at(frame);
    if (k.zoom <= 1.0001)
        return; // the wide shot is the stage as it is
    stage_.width = img.width;
    stage_.height = img.height;
    stage_.px.swap(img.px);
    img.px.resize(stage_.px.size());
    const int W = img.width, H = img.height;
    const double vw = W / k.zoom, vh = H / k.zoom;
    // Keep the shot on the stage.
    const double x0 = std::clamp(k.x * W - vw / 2, 0.0, W - vw), y0 = std::clamp(k.y * H - vh / 2, 0.0, H - vh);
    const double step = 1.0 / k.zoom;
    std::vector<int> xi(static_cast<std::size_t>(W)), xw(static_cast<std::size_t>(W));
    for (int x = 0; x < W; ++x) {
        const double sx = std::clamp(x0 + (x + 0.5) * step - 0.5, 0.0, double(W - 1));
        xi[std::size_t(x)] = std::min(int(sx), W - 2);
        xw[std::size_t(x)] = int((sx - xi[std::size_t(x)]) * 256.0);
    }
    const std::uint8_t* src = stage_.px.data();
    std::uint8_t* dst = img.px.data();
    const std::size_t stride = std::size_t(W) * 4;
    for (int y = 0; y < H; ++y) {
        const double sy = std::clamp(y0 + (y + 0.5) * step - 0.5, 0.0, double(H - 1));
        const int yi = std::min(int(sy), H - 2);
        const int yw = int((sy - yi) * 256.0);
        const std::uint8_t* r0 = src + std::size_t(yi) * stride;
        const std::uint8_t* r1 = r0 + stride;
        std::uint8_t* o = dst + std::size_t(y) * stride;
        for (int x = 0; x < W; ++x) {
            const std::size_t a = std::size_t(xi[std::size_t(x)]) * 4;
            const int w = xw[std::size_t(x)];
            for (int c = 0; c < 4; ++c) {
                const int top = r0[a + std::size_t(c)] * (256 - w) + r0[a + 4 + std::size_t(c)] * w;
                const int bot = r1[a + std::size_t(c)] * (256 - w) + r1[a + 4 + std::size_t(c)] * w;
                o[std::size_t(x) * 4 + std::size_t(c)] = std::uint8_t((top * (256 - yw) + bot * yw + 32768) >> 16);
            }
        }
    }
}

std::uint64_t image_hash(const Image& img, std::uint64_t seed) noexcept {
    std::uint64_t h = seed;
    for (std::uint8_t b : img.px)
        h = (h ^ b) * 0x100000001b3ull;
    return h;
}

} // namespace playplay::show
