// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/console/mv_build.hpp"

#include "playplay/console/console.hpp"
#include "playplay/console/settings.hpp"
#include "playplay/edit/json.hpp"
#include "playplay/gfx/image.hpp"
#include "playplay/gfx/pixels.hpp"

#include <algorithm>
#include <cctype>
#include <ctime>
#include <fstream>
#include <sstream>

namespace playplay::console {

namespace {

const gfx::Colour kBg{10, 12, 16, 255}, kBar{28, 31, 40, 255}, kText{235, 237, 242, 255}, kDim{140, 146, 160, 255},
    kRed{220, 30, 40, 255}, kGreen{30, 190, 80, 255}, kStale{255, 115, 0, 255};

std::string lower(std::string s) {
    for (char& c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool digits_in_range(std::string_view s, int lo, int hi, int* out = nullptr) {
    if (s.empty() || s.size() > 3)
        return false;
    int n = 0;
    for (char c : s) {
        if (c < '0' || c > '9')
            return false;
        n = n * 10 + (c - '0');
    }
    if (n < lo || n > hi)
        return false;
    if (out)
        *out = n;
    return true;
}

void outline(core::Frame& f, core::Rect r, std::uint32_t t, gfx::Colour c) noexcept {
    if (r.w < 2 * t || r.h < 2 * t)
        return;
    gfx::fill_rect_bgra(f, {r.x, r.y, r.w, t}, c);
    gfx::fill_rect_bgra(f, {r.x, r.y + r.h - t, r.w, t}, c);
    gfx::fill_rect_bgra(f, {r.x, r.y, t, r.h}, c);
    gfx::fill_rect_bgra(f, {r.x + r.w - t, r.y, t, r.h}, c);
}

/// A still (BGR) drawn into `area`, shape kept, centred.
void blit_still(const MvStill& s, core::Frame& dst, core::Rect area) noexcept {
    if (s.width == 0 || s.height == 0 || s.bgr.size() < std::size_t(s.width) * s.height * 3 || area.empty())
        return;
    area.w = std::min(area.w, dst.desc.width > area.x ? dst.desc.width - area.x : 0);
    area.h = std::min(area.h, dst.desc.height > area.y ? dst.desc.height - area.y : 0);
    if (area.empty())
        return;
    std::uint32_t w = area.w, h = static_cast<std::uint32_t>(std::uint64_t(area.w) * s.height / s.width);
    if (h > area.h) {
        h = area.h;
        w = static_cast<std::uint32_t>(std::uint64_t(area.h) * s.width / s.height);
    }
    const std::uint32_t x0 = area.x + (area.w - w) / 2, y0 = area.y + (area.h - h) / 2;
    for (std::uint32_t y = 0; y < h; ++y) {
        const std::uint32_t sy = static_cast<std::uint32_t>(std::uint64_t(y) * s.height / h);
        auto* d = reinterpret_cast<std::uint8_t*>(dst.data) + std::size_t(y0 + y) * dst.stride + std::size_t(x0) * 4;
        for (std::uint32_t x = 0; x < w; ++x) {
            const std::uint32_t sx = static_cast<std::uint32_t>(std::uint64_t(x) * s.width / w);
            const std::uint8_t* p = s.bgr.data() + (std::size_t(sy) * s.width + sx) * 3;
            d[0] = p[0];
            d[1] = p[1];
            d[2] = p[2];
            d[3] = 255;
            d += 4;
        }
    }
}

} // namespace

// ------------------------------------------------------------------ checks

bool mv_name_ok(const std::string& n) noexcept {
    if (n.empty() || n.size() > 40 || n.front() == ' ' || n.back() == ' ')
        return false;
    for (char c : n)
        if (!(std::isalnum(static_cast<unsigned char>(c)) || c == ' ' || c == '.' || c == '-' || c == '_'))
            return false;
    return true;
}

bool mv_source_ok(const std::string& s) noexcept {
    if (s == "program" || s == "preview" || s == "clock" || s == "empty")
        return true;
    if (s.rfind("input:", 0) == 0)
        return digits_in_range(std::string_view(s).substr(6), 1, 64);
    if (s.rfind("link:", 0) == 0)
        return mv_name_ok(s.substr(5));
    return false;
}

bool mv_check(const MvLayout& l, std::string* why) {
    auto no = [&](std::string w) {
        if (why)
            *why = std::move(w);
        return false;
    };
    if (!mv_name_ok(l.name))
        return no("a layout name is 1 to 40 letters, digits, spaces, dots, dashes or underscores");
    if (l.cols < 1 || l.rows < 1 || l.cols > kMvMaxGrid || l.rows > kMvMaxGrid)
        return no("the grid is 1 to " + std::to_string(kMvMaxGrid) + " cells each way");
    if (l.tiles.empty())
        return no("a layout needs at least one tile");
    if (l.tiles.size() > std::size_t(kMvMaxGrid) * kMvMaxGrid)
        return no("too many tiles");
    std::vector<char> used(std::size_t(l.cols) * l.rows, 0);
    for (std::size_t i = 0; i < l.tiles.size(); ++i) {
        const MvTile& t = l.tiles[i];
        const std::string which = "tile " + std::to_string(i + 1);
        if (!mv_source_ok(t.source))
            return no(which + ": \"" + t.source + "\" isn't a source (program, preview, input:N, link:<box>, clock or empty)");
        if (t.label.size() > 60)
            return no(which + ": the label is longer than 60 characters");
        if (t.w < 1 || t.h < 1 || t.x >= l.cols || t.y >= l.rows || t.w > l.cols - t.x || t.h > l.rows - t.y)
            return no(which + " doesn't fit in the " + std::to_string(l.cols) + " by " + std::to_string(l.rows) + " grid");
        for (std::uint32_t y = t.y; y < t.y + t.h; ++y)
            for (std::uint32_t x = t.x; x < t.x + t.w; ++x) {
                char& u = used[std::size_t(y) * l.cols + x];
                if (u)
                    return no(which + " overlaps another tile");
                u = 1;
            }
    }
    return true;
}

// ------------------------------------------------------------------ JSON

json::Value mv_to_json(const MvLayout& l) {
    json::Value o = json::Value::object();
    o["name"] = l.name;
    o["slot"] = std::int64_t(l.slot);
    o["cols"] = std::int64_t(l.cols);
    o["rows"] = std::int64_t(l.rows);
    o["labels"] = l.labels;
    o["tally"] = l.tally;
    json::Value ts = json::Value::array();
    for (const MvTile& t : l.tiles) {
        json::Value j = json::Value::object();
        j["source"] = t.source;
        if (!t.label.empty())
            j["label"] = t.label;
        j["x"] = std::int64_t(t.x);
        j["y"] = std::int64_t(t.y);
        j["w"] = std::int64_t(t.w);
        j["h"] = std::int64_t(t.h);
        ts.push(std::move(j));
    }
    o["tiles"] = std::move(ts);
    return o;
}

std::optional<MvLayout> mv_from_json(const json::Value& v, std::string* why) {
    if (!v.is_object()) {
        if (why)
            *why = "a layout is an object";
        return std::nullopt;
    }
    auto num = [&](const char* k, std::int64_t def) {
        const json::Value* x = v.find(k);
        const std::int64_t n = x ? x->as_int(def) : def;
        return static_cast<std::uint32_t>(std::clamp<std::int64_t>(n, 0, 1000));
    };
    MvLayout l;
    l.name = v["name"].str();
    l.slot = num("slot", 0);
    l.cols = num("cols", 4);
    l.rows = num("rows", 4);
    l.labels = v.find("labels") ? v["labels"].as_bool(true) : true;
    l.tally = v.find("tally") ? v["tally"].as_bool(true) : true;
    if (const json::Value* ts = v.find("tiles"); ts && ts->is_array()) {
        for (const json::Value& j : ts->items()) {
            if (!j.is_object())
                continue;
            MvTile t;
            t.source = j["source"].str("empty");
            t.label = j["label"].str();
            auto n = [&](const char* k, std::int64_t def) {
                const json::Value* x = j.find(k);
                return static_cast<std::uint32_t>(std::clamp<std::int64_t>(x ? x->as_int(def) : def, 0, 1000));
            };
            t.x = n("x", 0);
            t.y = n("y", 0);
            t.w = n("w", 1);
            t.h = n("h", 1);
            l.tiles.push_back(std::move(t));
        }
    }
    if (!mv_check(l, why))
        return std::nullopt;
    return l;
}

// ------------------------------------------------------------------ presets

std::vector<MvLayout> mv_presets(std::uint32_t inputs) {
    auto input = [&](std::uint32_t n) { return n <= inputs ? "input:" + std::to_string(n) : std::string("empty"); };
    std::vector<MvLayout> out;
    {
        MvLayout l{"Quad", 0, 2, 2, {}, true, true};
        l.tiles = {{"preview", "", 0, 0, 1, 1}, {"program", "", 1, 0, 1, 1}, {input(1), "", 0, 1, 1, 1}, {input(2), "", 1, 1, 1, 1}};
        out.push_back(std::move(l));
    }
    for (std::uint32_t g : {3u, 4u}) {
        MvLayout l{std::to_string(g) + " by " + std::to_string(g), 0, g, g, {}, true, true};
        std::uint32_t n = 1;
        for (std::uint32_t y = 0; y < g; ++y)
            for (std::uint32_t x = 0; x < g; ++x) {
                std::string src = y == 0 && x == 0 ? "preview" : y == 0 && x == 1 ? "program" : input(n++);
                if (y == g - 1 && x == g - 1)
                    src = "clock";
                l.tiles.push_back({src, "", x, y, 1, 1});
            }
        out.push_back(std::move(l));
    }
    {
        // Program large on the left, five down the side and along the bottom.
        MvLayout l{"Program and 5", 0, 3, 3, {}, true, true};
        l.tiles = {{"program", "", 0, 0, 2, 2}, {"preview", "", 2, 0, 1, 1}, {input(1), "", 2, 1, 1, 1},
                   {input(2), "", 0, 2, 1, 1},  {input(3), "", 1, 2, 1, 1},  {"clock", "", 2, 2, 1, 1}};
        out.push_back(std::move(l));
    }
    {
        MvLayout l{"Preview program and 8", 0, 4, 4, {}, true, true};
        l.tiles = {{"preview", "", 0, 0, 2, 2}, {"program", "", 2, 0, 2, 2}};
        std::uint32_t n = 1;
        for (std::uint32_t y = 2; y < 4; ++y)
            for (std::uint32_t x = 0; x < 4; ++x)
                l.tiles.push_back({input(n++), "", x, y, 1, 1});
        out.push_back(std::move(l));
    }
    return out;
}

// ------------------------------------------------------------------ book

MvBook::MvBook(std::string path) : path_(std::move(path)) {}

bool MvBook::load(std::string* why) {
    std::lock_guard<std::mutex> l(m_);
    list_.clear();
    std::ifstream in(path_);
    if (!in)
        return true; // nothing saved yet
    std::stringstream ss;
    ss << in.rdbuf();
    json::ParseError err;
    auto v = json::parse(ss.str(), &err);
    if (!v || !(*v)["layouts"].is_array()) {
        if (why)
            *why = "the multiviewer file can't be read";
        return false;
    }
    for (const json::Value& j : (*v)["layouts"].items()) {
        auto lay = mv_from_json(j);
        if (!lay || lay->slot < 1 || lay->slot > kMvMaxSlots)
            continue;
        bool clash = false;
        for (const MvLayout& o : list_)
            clash |= o.slot == lay->slot || lower(o.name) == lower(lay->name);
        if (!clash)
            list_.push_back(std::move(*lay));
    }
    return true;
}

std::vector<MvLayout> MvBook::layouts() const {
    std::lock_guard<std::mutex> l(m_);
    return list_;
}

std::optional<MvLayout> MvBook::find(const std::string& name) const {
    std::lock_guard<std::mutex> l(m_);
    for (const MvLayout& x : list_)
        if (lower(x.name) == lower(name))
            return x;
    return std::nullopt;
}

std::optional<MvLayout> MvBook::by_slot(std::uint32_t slot) const {
    std::lock_guard<std::mutex> l(m_);
    for (const MvLayout& x : list_)
        if (x.slot == slot)
            return x;
    return std::nullopt;
}

bool MvBook::put(MvLayout lay, std::string* why) {
    if (!mv_check(lay, why))
        return false;
    std::lock_guard<std::mutex> l(m_);
    for (MvLayout& x : list_)
        if (lower(x.name) == lower(lay.name)) {
            lay.slot = x.slot;
            x = std::move(lay);
            return save_locked(why);
        }
    std::uint32_t slot = 0;
    for (std::uint32_t s = 1; s <= kMvMaxSlots && !slot; ++s)
        if (std::none_of(list_.begin(), list_.end(), [&](const MvLayout& x) { return x.slot == s; }))
            slot = s;
    if (!slot) {
        if (why)
            *why = "there are already " + std::to_string(kMvMaxSlots) + " multiviewer layouts; remove one first";
        return false;
    }
    lay.slot = slot;
    list_.push_back(std::move(lay));
    return save_locked(why);
}

bool MvBook::remove(const std::string& name) {
    std::lock_guard<std::mutex> l(m_);
    const auto it = std::find_if(list_.begin(), list_.end(), [&](const MvLayout& x) { return lower(x.name) == lower(name); });
    if (it == list_.end())
        return false;
    list_.erase(it);
    return save_locked(nullptr);
}

bool MvBook::save_locked(std::string* why) {
    json::Value o = json::Value::object();
    json::Value arr = json::Value::array();
    for (const MvLayout& x : list_)
        arr.push(mv_to_json(x));
    o["layouts"] = std::move(arr);
    return write_private(path_, json::dump(o, 1) + "\n", why);
}

// ------------------------------------------------------------------ stills

std::string mv_base64(const std::uint8_t* p, std::size_t n) {
    static const char* const k = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((n + 2) / 3 * 4);
    std::size_t i = 0;
    for (; i + 2 < n; i += 3) {
        const std::uint32_t v = (std::uint32_t(p[i]) << 16) | (std::uint32_t(p[i + 1]) << 8) | p[i + 2];
        out += k[(v >> 18) & 63];
        out += k[(v >> 12) & 63];
        out += k[(v >> 6) & 63];
        out += k[v & 63];
    }
    if (i < n) {
        const std::uint32_t v = (std::uint32_t(p[i]) << 16) | (i + 1 < n ? std::uint32_t(p[i + 1]) << 8 : 0u);
        out += k[(v >> 18) & 63];
        out += k[(v >> 12) & 63];
        out += i + 1 < n ? k[(v >> 6) & 63] : '=';
        out += '=';
    }
    return out;
}

std::optional<std::vector<std::uint8_t>> mv_unbase64(const std::string& s) {
    auto val = [](char c) -> int {
        if (c >= 'A' && c <= 'Z')
            return c - 'A';
        if (c >= 'a' && c <= 'z')
            return c - 'a' + 26;
        if (c >= '0' && c <= '9')
            return c - '0' + 52;
        if (c == '+')
            return 62;
        if (c == '/')
            return 63;
        return -1;
    };
    if (s.size() % 4)
        return std::nullopt;
    std::vector<std::uint8_t> out;
    out.reserve(s.size() / 4 * 3);
    for (std::size_t i = 0; i < s.size(); i += 4) {
        int v[4];
        int pad = 0;
        for (int j = 0; j < 4; ++j) {
            const char c = s[i + std::size_t(j)];
            if (c == '=' && i + 4 == s.size() && j >= 2) {
                v[j] = 0;
                ++pad;
            } else if (pad || (v[j] = val(c)) < 0) {
                return std::nullopt;
            }
        }
        const std::uint32_t x = (std::uint32_t(v[0]) << 18) | (std::uint32_t(v[1]) << 12) | (std::uint32_t(v[2]) << 6) |
                                std::uint32_t(v[3]);
        out.push_back(static_cast<std::uint8_t>(x >> 16));
        if (pad < 2)
            out.push_back(static_cast<std::uint8_t>((x >> 8) & 255));
        if (pad < 1)
            out.push_back(static_cast<std::uint8_t>(x & 255));
    }
    return out;
}

json::Value mv_still_json(const core::Frame& f, std::uint32_t max_w, std::uint32_t max_h) {
    json::Value o = json::Value::object();
    const bool uyvy = f.desc.format == core::PixelFormat::UYVY, bgra = f.desc.format == core::PixelFormat::BGRA8;
    if (!f.data || f.desc.width == 0 || f.desc.height == 0 || !(uyvy || bgra) || max_w == 0 || max_h == 0) {
        o["width"] = 0;
        o["height"] = 0;
        o["bgr"] = "";
        return o;
    }
    std::uint32_t w = std::min(max_w, f.desc.width);
    std::uint32_t h = static_cast<std::uint32_t>(std::uint64_t(w) * f.desc.height / f.desc.width);
    if (h > max_h) {
        h = max_h;
        w = static_cast<std::uint32_t>(std::uint64_t(h) * f.desc.width / f.desc.height);
    }
    w = std::max(1u, w);
    h = std::max(1u, h);
    std::vector<std::uint8_t> px(std::size_t(w) * h * 3);
    auto c8 = [](int v) { return static_cast<std::uint8_t>(v < 0 ? 0 : v > 255 ? 255 : v); };
    for (std::uint32_t y = 0; y < h; ++y) {
        const std::uint32_t sy = static_cast<std::uint32_t>(std::uint64_t(y) * f.desc.height / h);
        const auto* row = reinterpret_cast<const std::uint8_t*>(f.data) + std::size_t(sy) * f.stride;
        for (std::uint32_t x = 0; x < w; ++x) {
            const std::uint32_t sx = static_cast<std::uint32_t>(std::uint64_t(x) * f.desc.width / w);
            std::uint8_t* d = px.data() + (std::size_t(y) * w + x) * 3;
            if (bgra) {
                const std::uint8_t* p = row + std::size_t(sx) * 4;
                d[0] = p[0];
                d[1] = p[1];
                d[2] = p[2];
            } else {
                const std::uint8_t* p = row + std::size_t(sx / 2) * 4;
                const int c = 298 * (int(p[1 + (sx & 1u) * 2]) - 16);
                const int u = int(p[0]) - 128, v = int(p[2]) - 128;
                d[0] = c8((c + 541 * u + 128) >> 8);
                d[1] = c8((c - 55 * u - 136 * v + 128) >> 8);
                d[2] = c8((c + 459 * v + 128) >> 8);
            }
        }
    }
    o["width"] = std::int64_t(w);
    o["height"] = std::int64_t(h);
    o["bgr"] = mv_base64(px.data(), px.size());
    return o;
}

std::optional<MvStill> mv_still_from_json(const json::Value& v) {
    if (!v.is_object())
        return std::nullopt;
    const std::int64_t w = v["width"].as_int(0), h = v["height"].as_int(0);
    if (w < 1 || h < 1 || w > 1920 || h > 1080)
        return std::nullopt;
    auto px = mv_unbase64(v["bgr"].as_string());
    if (!px || px->size() != std::size_t(w) * std::size_t(h) * 3)
        return std::nullopt;
    MvStill s;
    s.width = static_cast<std::uint32_t>(w);
    s.height = static_cast<std::uint32_t>(h);
    s.bgr = std::move(*px);
    return s;
}

// ------------------------------------------------------------------ drawing

struct MvRenderer::Fonts {
    std::uint32_t scale = 0;
    std::unique_ptr<gfx::TextRenderer> label, clock;
};

MvRenderer::MvRenderer() : f_(std::make_unique<Fonts>()) {}
MvRenderer::~MvRenderer() = default;

void MvRenderer::draw(const MvLayout& l, const MvFeed& feed, core::Frame& out) {
    const std::uint32_t W = out.desc.width, H = out.desc.height;
    if (!out.data || W == 0 || H == 0 || out.desc.format != core::PixelFormat::BGRA8)
        return;
    gfx::fill_rect_bgra(out, {0, 0, W, H}, kBg);
    if (l.cols == 0 || l.rows == 0)
        return;
    const std::uint32_t ch = H / l.rows;
    if (f_->scale != ch) {
        const std::string font = gfx::default_font_path();
        f_->label = std::make_unique<gfx::TextRenderer>(font, std::clamp(ch / 12, 10u, 28u));
        f_->clock = std::make_unique<gfx::TextRenderer>(font, std::clamp(ch / 4, 14u, 120u));
        f_->scale = ch;
    }
    const bool text = f_->label->ok();
    const std::uint32_t gap = std::max(2u, W / 400);
    const std::int64_t now = feed.now_ms();
    for (const MvTile& t : l.tiles) {
        const std::uint32_t x0 = t.x * W / l.cols, y0 = t.y * H / l.rows;
        const std::uint32_t x1 = (t.x + t.w) * W / l.cols, y1 = (t.y + t.h) * H / l.rows;
        if (x1 <= x0 + 2 * gap || y1 <= y0 + 2 * gap)
            continue;
        const core::Rect cell{x0 + gap, y0 + gap, x1 - x0 - 2 * gap, y1 - y0 - 2 * gap};
        const std::uint32_t lh = l.labels && text ? f_->label->line_height() + 6 : 0;
        const core::Rect pic{cell.x, cell.y, cell.w, cell.h > lh ? cell.h - lh : 0};
        gfx::fill_rect_bgra(out, cell, {0, 0, 0, 255});
        std::string name = t.label.empty() ? feed.name(t.source) : t.label;
        gfx::Colour bar = kBar;
        if (t.source == "clock") {
            if (text) {
                char buf[32];
                const std::time_t secs = static_cast<std::time_t>(now / 1000);
                std::tm tm{};
                localtime_r(&secs, &tm);
                std::strftime(buf, sizeof buf, "%H:%M:%S", &tm);
                const std::string s = buf;
                const std::uint32_t tw = f_->clock->measure(s);
                const std::uint32_t tx = pic.x + (pic.w > tw ? (pic.w - tw) / 2 : 0);
                const std::uint32_t ty = pic.y + (pic.h > f_->clock->line_height() ? (pic.h - f_->clock->line_height()) / 2 : 0);
                f_->clock->draw(out, std::int32_t(tx), std::int32_t(ty + f_->clock->ascender()), s, kText);
            }
        } else if (t.source.rfind("link:", 0) == 0) {
            const MvStill* s = feed.still(t.source.substr(5));
            if (s) {
                blit_still(*s, out, pic);
                const std::int64_t age = now - s->at_ms;
                if (age > 5000) {
                    name += "  (" + std::to_string(age / 1000) + " s old)";
                    bar = kStale;
                }
            } else {
                name += "  (waiting)";
                bar = kStale;
            }
        } else if (t.source != "empty") {
            if (const core::FrameRef* f = feed.frame(t.source); f && *f)
                blit_scaled(**f, out, pic);
        }
        const int tally = l.tally ? feed.tally(t.source) : 0;
        if (tally == 2)
            bar = kRed;
        else if (tally == 1)
            bar = kGreen;
        if (lh) {
            gfx::fill_rect_bgra(out, {cell.x, cell.y + cell.h - lh, cell.w, lh}, bar);
            std::string shown = name;
            while (shown.size() > 1 && f_->label->measure(shown) + 8 > cell.w)
                shown.pop_back();
            f_->label->draw(out, std::int32_t(cell.x + 4), std::int32_t(cell.y + cell.h - lh + 3 + f_->label->ascender()), shown,
                            tally ? kText : kDim);
        }
        if (tally)
            outline(out, cell, std::max(2u, W / 480), tally == 2 ? kRed : kGreen);
    }
}

const core::FrameRef* MvRenderer::render(const MvLayout& l, const MvFeed& feed, const core::FrameDesc& out,
                                        std::int64_t frame_index, std::int64_t every) {
    if (out.width < 2 || out.height < 2)
        return nullptr;
    core::FrameDesc u = out;
    u.width &= ~1u;
    u.format = core::PixelFormat::UYVY;
    if (!pool_ || !(pool_->desc() == u)) {
        core::FrameDesc b = u;
        b.format = core::PixelFormat::BGRA8;
        last_.reset();
        canvas_ = std::make_unique<core::FramePool>(b, 1);
        pool_ = std::make_unique<core::FramePool>(u, 4);
        last_index_ = -1;
    }
    if (last_ && last_name_ == l.name && frame_index >= last_index_ && frame_index - last_index_ < std::max<std::int64_t>(1, every))
        return &last_;
    core::FrameRef f = pool_->acquire();
    if (!f)
        return last_ ? &last_ : nullptr;
    {
        core::FrameRef c = canvas_->acquire();
        if (!c)
            return last_ ? &last_ : nullptr;
        draw(l, feed, *c);
        gfx::bgra_to_uyvy(*c, *f);
    }
    f->index = frame_index;
    last_ = std::move(f);
    last_index_ = frame_index;
    last_name_ = l.name;
    return &last_;
}

} // namespace playplay::console
