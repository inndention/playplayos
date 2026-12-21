// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The CG's timing (where each element is at a moment) and its renderer.
// Each element is drawn once into its own picture at the output's scale; a
// frame is then just those pictures moved, faded, wiped, scaled, scrolled or
// lit, composited "over" in premultiplied BGRA.
#include "playplay/cg/cg.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>
#include <numbers>

namespace playplay::cg {

// --- timing ----------------------------------------------------------------------------

double ease(Ease e, double x) noexcept {
    x = std::clamp(x, 0.0, 1.0);
    switch (e) {
    case Ease::Linear:
        return x;
    case Ease::In:
        return x * x * x;
    case Ease::Out:
        return 1 - std::pow(1 - x, 3);
    case Ease::InOut:
        return x < 0.5 ? 4 * x * x * x : 1 - std::pow(-2 * x + 2, 3) / 2;
    case Ease::Back: {
        constexpr double c1 = 1.70158, c3 = c1 + 1;
        return 1 + c3 * std::pow(x - 1, 3) + c1 * std::pow(x - 1, 2);
    }
    }
    return x;
}

namespace {

/// Applies a move at `s` (1 = fully in place, 0 = fully away). `arriving`
/// picks which side a slide or wipe starts from.
void apply(const Element& e, const Anim& a, double s, bool arriving, Look& L) {
    const double gone = 1 - s;
    auto dist = [&](bool horizontal) {
        return a.distance ? double(a.distance) : double(horizontal ? std::max(e.w, 1) : std::max(e.h, 1));
    };
    const double c = std::clamp(s, 0.0, 1.0);
    switch (a.move) {
    case Move::Cut:
        break;
    case Move::Fade:
        L.opacity *= c;
        break;
    case Move::SlideLeft:
        L.dx += (arriving ? 1 : -1) * dist(true) * gone;
        break;
    case Move::SlideRight:
        L.dx += (arriving ? -1 : 1) * dist(true) * gone;
        break;
    case Move::SlideUp:
        L.dy += (arriving ? 1 : -1) * dist(false) * gone;
        break;
    case Move::SlideDown:
        L.dy += (arriving ? -1 : 1) * dist(false) * gone;
        break;
    case Move::WipeRight:
        (arriving ? L.clip_r : L.clip_l) = arriving ? c : 1 - c;
        break;
    case Move::WipeLeft:
        (arriving ? L.clip_l : L.clip_r) = arriving ? 1 - c : c;
        break;
    case Move::WipeDown:
        (arriving ? L.clip_b : L.clip_t) = arriving ? c : 1 - c;
        break;
    case Move::WipeUp:
        (arriving ? L.clip_t : L.clip_b) = arriving ? 1 - c : c;
        break;
    case Move::Scale:
        L.scale = std::max(0.0, s);
        break;
    case Move::Type:
        L.chars = c;
        break;
    }
}

} // namespace

Look look_at(const Element& e, Phase p, double t_ms, double clock_ms) noexcept {
    Look L;
    if (p == Phase::Off) {
        L.visible = false;
        return L;
    }
    if (p == Phase::In || p == Phase::Out) {
        const Anim& a = p == Phase::In ? e.in : e.out;
        const double local = t_ms - a.delay_ms;
        if (p == Phase::In) {
            if (local < 0) {
                L.visible = false;
                return L;
            }
            if (a.move != Move::Cut) {
                const double x = a.duration_ms > 0 ? local / a.duration_ms : 1;
                apply(e, a, ease(a.ease, x), true, L);
            }
        } else if (local >= 0) {
            if (a.move == Move::Cut) {
                L.visible = false;
                return L;
            }
            const double x = a.duration_ms > 0 ? local / a.duration_ms : 1;
            if (x >= 1) {
                L.visible = false;
                return L;
            }
            apply(e, a, 1 - ease(a.ease, x), false, L);
        }
    }
    // The loop runs on its own clock from the moment the graphic went in.
    const double period = std::max(e.loop.period_ms, 1);
    const double ph = std::fmod(std::max(clock_ms, 0.0), period) / period;
    switch (e.loop.kind) {
    case LoopKind::None:
        break;
    case LoopKind::Pulse:
        L.opacity *= 1 - e.loop.amount * (0.5 - 0.5 * std::cos(2 * std::numbers::pi * ph));
        break;
    case LoopKind::Blink:
        if (ph >= 1 - e.loop.amount)
            L.opacity = 0;
        break;
    case LoopKind::Bob:
        L.dy += e.loop.amount * e.h * std::sin(2 * std::numbers::pi * ph);
        break;
    case LoopKind::Scroll:
        L.scroll = ph;
        break;
    case LoopKind::Shine:
        // The band crosses in the first 40% of the period, then rests.
        L.shine = ph < 0.4 ? ph / 0.4 : -1;
        break;
    }
    L.opacity = std::clamp(L.opacity, 0.0, 1.0);
    L.clip_l = std::clamp(L.clip_l, 0.0, 1.0);
    L.clip_t = std::clamp(L.clip_t, 0.0, 1.0);
    L.clip_r = std::clamp(L.clip_r, 0.0, 1.0);
    L.clip_b = std::clamp(L.clip_b, 0.0, 1.0);
    if (L.opacity <= 0.001 || L.scale <= 0.001 || L.clip_r <= L.clip_l || L.clip_b <= L.clip_t)
        L.visible = false;
    return L;
}

bool Renderer::moving(const Graphic& g, Phase p, double t_ms) noexcept {
    switch (p) {
    case Phase::Off:
        return false;
    case Phase::In:
        return t_ms < in_ms(g);
    case Phase::Out:
        return t_ms < out_ms(g);
    case Phase::On:
        for (const auto& e : g.elements)
            if (e.loop.kind != LoopKind::None || e.kind == Element::Kind::Clock)
                return true;
        return false;
    }
    return false;
}

// --- drawing ---------------------------------------------------------------------------

namespace {

using u8 = std::uint8_t;

std::uint8_t mul8(int a, int b) noexcept { return static_cast<u8>((a * b + 127) / 255); }

/// Premultiplied BGRA of a straight colour.
void premul(gfx::Colour c, u8 out[4]) noexcept {
    out[0] = mul8(c.b, c.a);
    out[1] = mul8(c.g, c.a);
    out[2] = mul8(c.r, c.a);
    out[3] = c.a;
}

/// A rounded rectangle filling the whole image.
void fill_rounded(gfx::Image& img, gfx::Colour c, double radius) {
    if (c.a == 0)
        return;
    u8 p[4];
    premul(c, p);
    const double r = std::min({radius, img.width / 2.0, img.height / 2.0});
    for (std::uint32_t y = 0; y < img.height; ++y) {
        u8* row = img.row(y);
        for (std::uint32_t x = 0; x < img.width; ++x) {
            double cover = 1;
            if (r > 0.5) {
                const double px = x + 0.5, py = y + 0.5;
                const double cx = std::clamp(px, r, img.width - r), cy = std::clamp(py, r, img.height - r);
                const double d = std::hypot(px - cx, py - cy);
                cover = std::clamp(r - d + 0.5, 0.0, 1.0);
            }
            const int k = static_cast<int>(cover * 255 + 0.5);
            for (int i = 0; i < 4; ++i)
                row[x * 4 + static_cast<std::uint32_t>(i)] = mul8(p[i], k);
        }
    }
}

/// Bilinear sample of premultiplied BGRA at (u, v) in pixel units.
void sample(const gfx::Image& s, double u, double v, double out[4]) noexcept {
    const double fx = u - 0.5, fy = v - 0.5;
    const auto x0 = static_cast<long>(std::floor(fx)), y0 = static_cast<long>(std::floor(fy));
    const double ax = fx - static_cast<double>(x0), ay = fy - static_cast<double>(y0);
    const long W = static_cast<long>(s.width), H = static_cast<long>(s.height);
    auto px = [&](long x, long y, int i) -> double {
        if (x < 0 || y < 0 || x >= W || y >= H)
            return 0;
        return s.px[static_cast<std::size_t>((y * W + x) * 4 + i)];
    };
    for (int i = 0; i < 4; ++i)
        out[i] = (px(x0, y0, i) * (1 - ax) + px(x0 + 1, y0, i) * ax) * (1 - ay) +
                 (px(x0, y0 + 1, i) * (1 - ax) + px(x0 + 1, y0 + 1, i) * ax) * ay;
}

struct Place {
    double x = 0, y = 0;   ///< top-left of the picture on the frame
    double scale = 1;      ///< about the picture's centre
    double opacity = 1;
    double cl = 0, ct = 0, cr = 0, cb = 0; ///< kept part of the picture, in its pixels
    double dl = 0, dt = 0, dr = 1e9, db = 1e9; ///< frame clip
    double shine = -1, shine_amount = 0;
};

/// `src` over `dst` as placed.
void over(core::Frame& dst, const gfx::Image& src, const Place& p) noexcept {
    if (src.width == 0 || src.height == 0 || p.opacity <= 0 || p.scale <= 0)
        return;
    const double sw = src.width, sh = src.height;
    const double cx = p.x + sw / 2, cy = p.y + sh / 2;
    double x0 = cx + (p.cl - sw / 2) * p.scale, x1 = cx + (p.cr - sw / 2) * p.scale;
    double y0 = cy + (p.ct - sh / 2) * p.scale, y1 = cy + (p.cb - sh / 2) * p.scale;
    x0 = std::max({x0, p.dl, 0.0});
    y0 = std::max({y0, p.dt, 0.0});
    x1 = std::min({x1, p.dr, double(dst.desc.width)});
    y1 = std::min({y1, p.db, double(dst.desc.height)});
    if (x1 <= x0 || y1 <= y0)
        return;
    const auto X0 = static_cast<std::uint32_t>(std::floor(x0)), X1 = static_cast<std::uint32_t>(std::ceil(x1));
    const auto Y0 = static_cast<std::uint32_t>(std::floor(y0)), Y1 = static_cast<std::uint32_t>(std::ceil(y1));
    // An unscaled picture on whole pixels is copied, not resampled.
    const bool exact = p.scale == 1 && std::floor(p.x) == p.x && std::floor(p.y) == p.y;
    const int op = static_cast<int>(std::clamp(p.opacity, 0.0, 1.0) * 256 + 0.5);
    auto* base = reinterpret_cast<u8*>(dst.data);
    for (std::uint32_t y = Y0; y < Y1 && y < dst.desc.height; ++y) {
        u8* row = base + std::size_t(y) * dst.stride;
        const double v = (y + 0.5 - cy) / p.scale + sh / 2;
        if (v < p.ct || v >= p.cb)
            continue;
        for (std::uint32_t x = X0; x < X1 && x < dst.desc.width; ++x) {
            const double u = (x + 0.5 - cx) / p.scale + sw / 2;
            if (u < p.cl || u >= p.cr)
                continue;
            double s[4];
            if (exact) {
                const auto ui = static_cast<std::size_t>(u), vi = static_cast<std::size_t>(v);
                const u8* q = src.px.data() + (vi * src.width + ui) * 4;
                for (int i = 0; i < 4; ++i)
                    s[i] = q[i];
            } else {
                sample(src, u, v, s);
            }
            if (op < 256)
                for (double& c : s)
                    c = c * op / 256;
            if (s[3] <= 0.5)
                continue;
            if (p.shine >= 0) {
                const double c = p.shine * 1.6 - 0.3, d = std::abs(u / sw - c);
                if (d < 0.15) {
                    const double k = p.shine_amount * (1 - d / 0.15);
                    for (int i = 0; i < 3; ++i)
                        s[i] += (s[3] - s[i]) * k;
                }
            }
            u8* d = row + x * 4;
            const double inv = 1 - s[3] / 255;
            for (int i = 0; i < 4; ++i)
                d[i] = static_cast<u8>(std::clamp(s[i] + d[i] * inv + 0.5, 0.0, 255.0));
        }
    }
}

std::size_t utf8_count(const std::string& s) {
    std::size_t n = 0;
    for (unsigned char c : s)
        n += (c & 0xC0) != 0x80;
    return n;
}

std::string utf8_prefix(const std::string& s, std::size_t chars) {
    std::size_t n = 0, i = 0;
    for (; i < s.size(); ++i) {
        if ((static_cast<unsigned char>(s[i]) & 0xC0) != 0x80) {
            if (n == chars)
                break;
            ++n;
        }
    }
    return s.substr(0, i);
}

std::string clock_text(const std::string& format) {
    const std::time_t now = std::time(nullptr);
    std::tm tm{};
    localtime_r(&now, &tm);
    char buf[128];
    const std::size_t n = std::strftime(buf, sizeof buf, format.empty() ? "%H:%M:%S" : format.c_str(), &tm);
    std::string s(buf, n);
    // "%l" pads with a space; a clock reads better without it.
    while (!s.empty() && s.front() == ' ')
        s.erase(s.begin());
    return s;
}

std::string colour_key(gfx::Colour c) {
    return std::to_string(c.r) + "," + std::to_string(c.g) + "," + std::to_string(c.b) + "," + std::to_string(c.a);
}

} // namespace

struct Renderer::Impl {
    std::string font;
    std::map<std::uint32_t, std::unique_ptr<gfx::TextRenderer>> fonts;
    std::map<std::string, gfx::Image> pngs;
    struct Kept {
        std::string key;
        gfx::Image pic;
        std::string strip_key;
        gfx::Image strip; ///< scrolling text, its whole width
    };
    std::vector<Kept> kept;

    gfx::TextRenderer* at(std::uint32_t px) {
        px = std::clamp<std::uint32_t>(px, 4, 1000);
        auto it = fonts.find(px);
        if (it == fonts.end()) {
            if (fonts.size() > 48)
                fonts.clear();
            auto t = std::make_unique<gfx::TextRenderer>(font, px);
            if (!t->ok())
                return nullptr;
            it = fonts.emplace(px, std::move(t)).first;
        }
        return it->second.get();
    }

    const gfx::Image* png(const std::string& path) {
        if (path.empty())
            return nullptr;
        auto it = pngs.find(path);
        if (it == pngs.end()) {
            if (pngs.size() > 32)
                pngs.clear();
            it = pngs.emplace(path, gfx::load_png(path)).first;
        }
        return it->second.width ? &it->second : nullptr;
    }

    /// The font size that fits `text` in `avail` pixels (when fitting).
    std::uint32_t fit_size(const Element& e, const std::string& text, double sy, double avail) {
        auto size = static_cast<std::uint32_t>(std::max(4.0, std::round(e.size * sy)));
        if (!e.fit || avail <= 0 || text.empty())
            return size;
        for (int i = 0; i < 3; ++i) {
            auto* t = at(size);
            if (!t)
                return size;
            const double w = t->measure(text);
            if (w <= avail || size <= 4)
                break;
            size = static_cast<std::uint32_t>(std::max(4.0, std::floor(size * avail / w)));
        }
        return size;
    }

    void draw_text(gfx::Image& img, const Element& e, const std::string& full, const std::string& shown,
                   std::uint32_t size, double pad) {
        auto* t = at(size);
        if (!t)
            return;
        const double w = t->measure(full);
        double x = pad;
        if (e.align == Element::Align::Center)
            x = (img.width - w) / 2;
        else if (e.align == Element::Align::Right)
            x = img.width - pad - w;
        const double baseline = (img.height - double(t->line_height())) / 2 + t->ascender();
        t->draw(img, static_cast<std::int32_t>(std::round(x)), static_cast<std::int32_t>(std::round(baseline)), shown,
                e.colour);
    }
};

Renderer::Renderer(std::string font) : impl_(std::make_unique<Impl>()) {
    impl_->font = font.empty() ? gfx::default_font_path() : std::move(font);
}
Renderer::~Renderer() = default;
void Renderer::reset() {
    impl_->kept.clear();
    impl_->pngs.clear();
}

void Renderer::draw(const Graphic& g, const std::map<std::string, std::string>& fields, Phase p, double t_ms,
                    double clock_ms, gfx::Image& dst) {
    core::Frame f;
    dst.view(f);
    draw(g, fields, p, t_ms, clock_ms, f);
}

void Renderer::draw(const Graphic& g, const std::map<std::string, std::string>& fields, Phase p, double t_ms,
                    double clock_ms, core::Frame& dst) {
    if (dst.desc.format != core::PixelFormat::BGRA8 || !dst.data || g.width <= 0 || g.height <= 0)
        return;
    auto& I = *impl_;
    const double sx = double(dst.desc.width) / g.width, sy = double(dst.desc.height) / g.height;
    I.kept.resize(g.elements.size());
    for (std::size_t i = 0; i < g.elements.size(); ++i) {
        const Element& e = g.elements[i];
        const Look L = look_at(e, p, t_ms, clock_ms);
        if (!L.visible)
            continue;
        const auto pw = static_cast<std::uint32_t>(std::max(1.0, std::round(e.w * sx)));
        const auto ph = static_cast<std::uint32_t>(std::max(1.0, std::round(e.h * sy)));
        const bool texty = e.kind == Element::Kind::Text || e.kind == Element::Kind::Clock;
        const bool scrolling = texty && L.scroll >= 0;
        std::string full, shown;
        if (texty) {
            full = e.kind == Element::Kind::Clock ? clock_text(e.format) : fill_in(e.text, fields, g.fields);
            shown = full;
            if (L.chars >= 0)
                shown = utf8_prefix(full, static_cast<std::size_t>(std::round(L.chars * double(utf8_count(full)))));
        }
        const double pad = e.pad * sx;
        const std::uint32_t size = texty && !scrolling ? I.fit_size(e, full, sy, pw - 2 * pad)
                                                         : static_cast<std::uint32_t>(std::max(4.0, std::round(e.size * sy)));
        auto& k = I.kept[i];
        std::string key = std::to_string(int(e.kind)) + "|" + std::to_string(pw) + "x" + std::to_string(ph) + "|" +
                          colour_key(e.fill) + "|" + std::to_string(e.radius);
        if (texty && !scrolling)
            key += "|" + colour_key(e.colour) + "|" + std::to_string(size) + "|" + std::to_string(int(e.align)) +
                   "|" + std::to_string(e.pad) + "|" + full + "\x1f" + shown;
        if (e.kind == Element::Kind::Image)
            key += "|" + e.image;
        if (key != k.key) {
            k.key = key;
            k.pic = gfx::Image(pw, ph);
            fill_rounded(k.pic, e.fill, e.radius * sy);
            if (e.kind == Element::Kind::Image) {
                if (const gfx::Image* src = I.png(e.image)) {
                    // Fit inside the box, keeping its shape, centred.
                    const double s = std::min(double(pw) / src->width, double(ph) / src->height);
                    gfx::Image scaled(static_cast<std::uint32_t>(std::max(1.0, src->width * s)),
                                      static_cast<std::uint32_t>(std::max(1.0, src->height * s)));
                    for (std::uint32_t y = 0; y < scaled.height; ++y)
                        for (std::uint32_t x = 0; x < scaled.width; ++x) {
                            double c[4];
                            sample(*src, (x + 0.5) / s, (y + 0.5) / s, c);
                            for (int j = 0; j < 4; ++j)
                                scaled.row(y)[x * 4 + std::uint32_t(j)] = static_cast<u8>(std::clamp(c[j] + 0.5, 0.0, 255.0));
                        }
                    core::Frame f;
                    k.pic.view(f);
                    gfx::draw_image(f, scaled, static_cast<std::int32_t>((pw - scaled.width) / 2),
                                    static_cast<std::int32_t>((ph - scaled.height) / 2));
                }
            } else if (texty && !scrolling) {
                I.draw_text(k.pic, e, full, shown, size, pad);
            }
        }
        Place pl;
        pl.x = std::round((e.x + L.dx) * sx);
        pl.y = std::round((e.y + L.dy) * sy);
        pl.scale = L.scale;
        pl.opacity = L.opacity;
        pl.cl = L.clip_l * pw;
        pl.cr = L.clip_r * pw;
        pl.ct = L.clip_t * ph;
        pl.cb = L.clip_b * ph;
        if (!scrolling && L.shine >= 0) {
            pl.shine = L.shine;
            pl.shine_amount = e.loop.amount;
        }
        over(dst, k.pic, pl);
        if (scrolling) {
            const std::string skey = colour_key(e.colour) + "|" + std::to_string(size) + "|" + full;
            if (skey != k.strip_key) {
                k.strip_key = skey;
                auto* t = I.at(size);
                const std::uint32_t tw = t ? t->measure(full) : 0;
                k.strip = gfx::Image(std::max<std::uint32_t>(1, tw), ph);
                Element left = e;
                left.align = Element::Align::Left;
                I.draw_text(k.strip, left, full, full, size, 0);
            }
            // Enters at the right edge, leaves past the left, round and round.
            const double trip = pw + double(k.strip.width);
            Place sp;
            sp.x = std::round(pl.x + pw - L.scroll * trip);
            sp.y = pl.y;
            sp.opacity = L.opacity;
            sp.cr = k.strip.width;
            sp.cb = k.strip.height;
            sp.dl = pl.x + pl.cl;
            sp.dr = pl.x + pl.cr;
            sp.dt = pl.y + pl.ct;
            sp.db = pl.y + pl.cb;
            over(dst, k.strip, sp);
        }
    }
}

} // namespace playplay::cg
