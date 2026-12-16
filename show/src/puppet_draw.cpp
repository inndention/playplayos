// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Drawing the puppets (puppet.hpp): every part is an outline worked out from
// the pose, moved by the body's and the head's transforms, and filled with
// the 4 x 4 sampled polygon fill, so curves, strokes and turns stay smooth.
#include "playplay/show/puppet.hpp"
#include "playplay/show/raster.hpp"

#include <algorithm>
#include <cmath>

namespace playplay::show {

namespace {

using draw::Pt;
using gfx::Colour;
using gfx::Image;

constexpr double kPi = 3.14159265358979323846;

double clampd(double v, double lo, double hi) { return std::min(hi, std::max(lo, v)); }

std::uint8_t u8(double v) { return std::uint8_t(clampd(std::round(v), 0, 255)); }

Colour darker(Colour c, double pct) {
    const double k = 1 - pct / 100.0;
    return {u8(c.r * k), u8(c.g * k), u8(c.b * k), c.a};
}
Colour lighter(Colour c, double pct) {
    const double k = pct / 100.0;
    return {u8(c.r + (255 - c.r) * k), u8(c.g + (255 - c.g) * k), u8(c.b + (255 - c.b) * k), c.a};
}
Colour alpha(Colour c, double a) { return {c.r, c.g, c.b, u8(clampd(a, 0, 1) * c.a)}; }
Colour mixc(Colour a, Colour b, double t) {
    return {u8(a.r + (b.r - a.r) * t), u8(a.g + (b.g - a.g) * t), u8(a.b + (b.b - a.b) * t), u8(a.a + (b.a - a.a) * t)};
}

// An affine transform: x' = a x + c y + e, y' = b x + d y + f.
struct Xf {
    double a = 1, b = 0, c = 0, d = 1, e = 0, f = 0;
    Pt operator()(Pt p) const { return {a * p.x + c * p.y + e, b * p.x + d * p.y + f}; }
    double scale() const { return std::sqrt(std::fabs(a * d - b * c)); }
};
Xf operator*(const Xf& m, const Xf& n) { // m after n
    return {m.a * n.a + m.c * n.b, m.b * n.a + m.d * n.b, m.a * n.c + m.c * n.d,
            m.b * n.c + m.d * n.d, m.a * n.e + m.c * n.f + m.e, m.b * n.e + m.d * n.f + m.f};
}
Xf translate(double x, double y) { return {1, 0, 0, 1, x, y}; }
Xf rotate(double r) { return {std::cos(r), std::sin(r), -std::sin(r), std::cos(r), 0, 0}; }
Xf scale(double sx, double sy) { return {sx, 0, 0, sy, 0, 0}; }

using Path = std::vector<Pt>;

// Draws outlines given in a part's own units through its transform.
struct Pen {
    Image& img;
    Xf xf;
    int segs(double r) const { return std::clamp(int(2 * kPi * r * xf.scale() / 5) + 8, 10, 72); }
    void fill(const Path& p, Colour c) const {
        if (c.a == 0 || p.size() < 3)
            return;
        Path q;
        q.reserve(p.size());
        for (const Pt& v : p)
            q.push_back(xf(v));
        draw::fill_polygon(img, q, c);
    }
    // Several outlines in one colour, filled together.
    void fill_many(const std::vector<Path>& ps, Colour c) const {
        if (c.a == 0 || ps.empty())
            return;
        std::vector<Path> q;
        q.reserve(ps.size());
        for (const Path& p : ps) {
            Path t;
            t.reserve(p.size());
            for (const Pt& v : p)
                t.push_back(xf(v));
            q.push_back(std::move(t));
        }
        draw::fill_polygons(img, q, c);
    }
};

Path ellipse(const Pen& pen, double cx, double cy, double rx, double ry, double rot = 0) {
    const int n = pen.segs(std::max(rx, ry));
    Path p;
    p.reserve(std::size_t(n));
    const double cr = std::cos(rot), sr = std::sin(rot);
    for (int i = 0; i < n; ++i) {
        const double a = 2 * kPi * i / n, x = rx * std::cos(a), y = ry * std::sin(a);
        p.push_back({cx + x * cr - y * sr, cy + x * sr + y * cr});
    }
    return p;
}

// |x/rx|^n + |y/ry|^n = 1: n 2 is an ellipse, 4 and up a rounded square.
// The lower half can be longer (ry_low) and slide sideways (jaw_dx).
Path superellipse(const Pen& pen, double rx, double ry, double ry_low, double n, double jaw_dx = 0) {
    const int segs = pen.segs(std::max(rx, ry)) + 8;
    Path p;
    for (int i = 0; i < segs; ++i) {
        const double a = 2 * kPi * i / segs, ca = std::cos(a), sa = std::sin(a);
        const double x = rx * (ca < 0 ? -1 : 1) * std::pow(std::fabs(ca), 2 / n);
        const double yy = (sa < 0 ? -1 : 1) * std::pow(std::fabs(sa), 2 / n);
        const double y = yy * (yy > 0 ? ry_low : ry);
        p.push_back({x + (yy > 0 ? jaw_dx * yy : 0), y});
    }
    return p;
}

Path round_rect(const Pen& pen, double x, double y, double w, double h, double r) {
    r = clampd(r, 0, std::min(w, h) / 2);
    const int q = std::max(3, pen.segs(r) / 4);
    Path p;
    const double cx[4] = {x + w - r, x + r, x + r, x + w - r}, cy[4] = {y + r, y + r, y + h - r, y + h - r};
    const double a0[4] = {-kPi / 2, -kPi, kPi / 2, 0};
    for (int k = 0; k < 4; ++k) { // round the corners in turn: top right, top left, bottom left, bottom right
        for (int i = 0; i <= q; ++i) {
            const double a = a0[k] - kPi / 2 * i / q + kPi / 2;
            p.push_back({cx[k] + r * std::cos(a), cy[k] + r * std::sin(a)});
        }
    }
    return p;
}

Pt bez(Pt a, Pt b, Pt c, Pt d, double t) {
    const double u = 1 - t;
    return {u * u * u * a.x + 3 * u * u * t * b.x + 3 * u * t * t * c.x + t * t * t * d.x,
            u * u * u * a.y + 3 * u * u * t * b.y + 3 * u * t * t * c.y + t * t * t * d.y};
}
Path cubic(Pt a, Pt b, Pt c, Pt d, int n = 16) {
    Path p;
    for (int i = 0; i <= n; ++i)
        p.push_back(bez(a, b, c, d, double(i) / n));
    return p;
}

// A line along `pts`, `w0` wide at the start tapering to `w1`, round ends.
Path stroke(const Pen& pen, const Path& pts, double w0, double w1) {
    const std::size_t n = pts.size();
    if (n < 2)
        return {};
    Path left, right;
    std::vector<Pt> nrm(n);
    for (std::size_t i = 0; i < n; ++i) {
        const Pt a = pts[i == 0 ? 0 : i - 1], b = pts[i + 1 < n ? i + 1 : n - 1];
        double dx = b.x - a.x, dy = b.y - a.y;
        const double l = std::hypot(dx, dy);
        if (l < 1e-9) {
            dx = 1;
            dy = 0;
        } else {
            dx /= l;
            dy /= l;
        }
        nrm[i] = {-dy, dx};
    }
    for (std::size_t i = 0; i < n; ++i) {
        const double w = (w0 + (w1 - w0) * double(i) / double(n - 1)) / 2;
        left.push_back({pts[i].x + nrm[i].x * w, pts[i].y + nrm[i].y * w});
        right.push_back({pts[i].x - nrm[i].x * w, pts[i].y - nrm[i].y * w});
    }
    Path out = left;
    // The far end's cap, then back along the right side, then the near cap.
    const int cap = std::max(3, pen.segs(std::max(w0, w1)) / 4);
    auto arc = [&](Pt c, Pt nv, double w, bool end) {
        const double a0 = std::atan2(nv.y, nv.x);
        for (int i = 1; i < cap; ++i) {
            const double a = end ? a0 - kPi * i / cap : a0 + kPi - kPi * i / cap;
            out.push_back({c.x + std::cos(a) * w, c.y + std::sin(a) * w});
        }
    };
    arc(pts[n - 1], nrm[n - 1], w1 / 2, true);
    for (std::size_t i = n; i-- > 0;)
        out.push_back(right[i]);
    arc(pts[0], nrm[0], w0 / 2, false);
    return out;
}

// A limb from a (radius ra) to b (radius rb).
Path capsule(const Pen& pen, Pt a, Pt b, double ra, double rb) { return stroke(pen, {a, b}, ra * 2, rb * 2); }

// A circle cut to the region between two curves sampled at the same xs
// (top[i] <= bottom[i]): the part of an iris an eyelid doesn't cover.
Path clipped_disc(double cx, double cy, double r, const std::vector<double>& xs, const std::vector<double>& top,
                  const std::vector<double>& bottom) {
    Path up, down;
    for (std::size_t i = 0; i < xs.size(); ++i) {
        const double dx = xs[i] - cx;
        if (std::fabs(dx) > r)
            continue;
        const double h = std::sqrt(r * r - dx * dx);
        const double y0 = std::clamp(cy - h, top[i], bottom[i]), y1 = std::clamp(cy + h, top[i], bottom[i]);
        up.push_back({xs[i], y0});
        down.push_back({xs[i], y1});
    }
    Path p = up;
    for (std::size_t i = down.size(); i-- > 0;)
        p.push_back(down[i]);
    return p;
}

// y on a path that runs left to right, at x.
double y_at(const Path& p, double x) {
    if (p.empty())
        return 0;
    if (x <= p.front().x)
        return p.front().y;
    for (std::size_t i = 1; i < p.size(); ++i)
        if (x <= p[i].x) {
            const double k = (x - p[i - 1].x) / std::max(1e-9, p[i].x - p[i - 1].x);
            return p[i - 1].y + (p[i].y - p[i - 1].y) * k;
        }
    return p.back().y;
}

Path star(double cx, double cy, double r) {
    Path p;
    for (int i = 0; i < 8; ++i) {
        const double a = kPi / 4 * i - kPi / 2, rr = (i % 2) ? r * 0.3 : r;
        p.push_back({cx + std::cos(a) * rr, cy + std::sin(a) * rr});
    }
    return p;
}

Path teardrop(const Pen& pen, double cx, double cy, double r) {
    Path p = ellipse(pen, cx, cy, r, r);
    // Pull the top point up into a tip.
    for (Pt& v : p)
        if (v.y < cy)
            v.x = cx + (v.x - cx) * (1 - (cy - v.y) / r * 0.55);
    p.push_back({cx, cy - r * 2.2});
    std::stable_sort(p.begin(), p.end(), [&](const Pt& a, const Pt& b) {
        return std::atan2(a.y - cy, a.x - cx) < std::atan2(b.y - cy, b.x - cx);
    });
    return p;
}

// Where the body and head sit for a pose.
struct Frame {
    Xf body, head;
    double u = 1, co = 1, lean_in = 0, bob = 0;
};

Frame frame_of(const Scene& sc, const Rig& r, const PuppetPose& p) {
    Frame fr;
    fr.u = sc.height / 1080.0 * r.scale;
    fr.co = r.look_left ? -1 : 1;
    const double t = p.seconds;
    const double shake = clampd(p.face[Shake], 0, 1.5), tremble = clampd(p.face[Tremble], 0, 1.5);
    const double bounce = std::fabs(std::sin(t * 2 * kPi * 4.2)) * shake;
    const double jitter = std::sin(t * 2 * kPi * 11.0) * 1.6 * tremble;
    const double cx = r.x * sc.width, by = r.y * sc.height;
    const double dy = -p.breath * 1.5 - bounce * 3;
    fr.body = translate(cx + (p.sway + jitter) * fr.u, by + dy * fr.u) * scale(fr.u, fr.u) * translate(0, 240) *
              rotate(p.lean * fr.co) * translate(0, -240);
    const std::uint32_t seed = [&] {
        std::uint32_t h = 2166136261u;
        for (unsigned char c : r.name)
            h = (h ^ c) * 16777619u;
        return h;
    }();
    fr.lean_in = clampd(p.face[Lean], -1, 1);
    fr.bob = std::sin(t * 1.6 + double(seed % 628) / 100.0) * 3 - p.mouth_open * 3 - bounce * 5;
    fr.head = fr.body * translate(jitter * 0.6, -12 - p.shoulder * 0.4 + fr.lean_in * 10) * rotate(p.tilt) *
              translate(0, -98 + p.nod * 6 + fr.bob) * scale(1 + 0.04 * fr.lean_in, 1 - 0.03 * clampd(p.nod, -2, 2));
    return fr;
}

// The mouth's shape for a pose, in head units.
struct MouthShape {
    Pt lc, rc;          // corners
    double top = 0, bottom = 0; // the control heights of the upper and lower lip curves
    double mx = 0, my = 45, w = 50, h = 0;
    bool open = false;
};

MouthShape mouth_of(const PuppetPose& p) {
    const Face& f = p.face;
    MouthShape m;
    double w0 = 50, h0 = 0;
    if (p.talking || p.lip.open > 0) {
        switch (p.lip.shape) {
        case Viseme::Rest: break;
        case Viseme::Small: w0 = 44, h0 = 10 + p.lip.open * 20; break;
        case Viseme::Open: w0 = 56, h0 = 14 + p.lip.open * 40; break;
        case Viseme::Wide: w0 = 72, h0 = 10 + p.lip.open * 26; break;
        case Viseme::Round: w0 = 34, h0 = 18 + p.lip.open * 34; break;
        }
    }
    const double jaw = clampd(f[JawOpen], 0, 1.2) * 40 + std::max(0.0, p.mouth_open - p.lip.open - f[JawOpen]) * 40;
    m.h = h0 + jaw * (1 - std::min(1.0, h0 / 60) * 0.5);
    const double teeth = clampd(f[Teeth], 0, 1);
    if (teeth > 0.5)
        m.h = std::max(m.h, 10 * teeth);
    const double smile = (clampd(f[SmileL], 0, 1.2) + clampd(f[SmileR], 0, 1.2)) / 2;
    m.w = w0 * (1 + 0.25 * f[MouthWide] + 0.18 * smile - 0.35 * clampd(f[Pucker], 0, 1) - 0.08 * f[Press] +
                0.08 * teeth);
    m.mx = p.turn * 22 + f[MouthShift] * 7;
    m.my = 45;
    const double shift = clampd(f[MouthShift], -1, 1);
    m.lc = {m.mx - m.w / 2 + std::min(0.0, shift) * 6, m.my - 13 * f[SmileL] + 10 * f[FrownL] + std::min(0.0, shift) * -4};
    m.rc = {m.mx + m.w / 2 + std::max(0.0, shift) * 6, m.my - 13 * f[SmileR] + 10 * f[FrownR] - std::max(0.0, shift) * 4};
    m.top = m.my - m.h * 0.32 - 5 * f[UpperLip] + 2 * f[Press];
    m.bottom = m.my + m.h * 0.68 + 4 * f[LowerLip] - 2 * f[Press];
    m.open = m.h > 1.5 || teeth > 0.15;
    if (!m.open) {
        m.top = m.my - 5 * f[UpperLip];
        m.bottom = m.top;
    }
    return m;
}

Path mouth_upper(const MouthShape& m) {
    return cubic(m.lc, {m.lc.x + m.w * 0.22, m.top}, {m.rc.x - m.w * 0.22, m.top}, m.rc, 18);
}
Path mouth_lower(const MouthShape& m) {
    return cubic(m.lc, {m.lc.x + m.w * 0.22, m.bottom}, {m.rc.x - m.w * 0.22, m.bottom}, m.rc, 18);
}

void draw_eye(const Pen& pen, const Rig& r, const PuppetPose& p, double side, Colour skin) {
    const Face& f = p.face;
    const bool L = side < 0;
    const double tx = p.turn * 24;
    const double ex = side * 32 + tx, ey = -14;
    const double w = 20 * (1 - 0.22 * side * p.turn);
    const double wide = clampd(f[EyeWide], -0.5, 1.5);
    const double hu = 13 * (1 + 0.5 * wide), hl = 10 * (1 + 0.3 * wide);
    const double close = clampd(std::max(p.blink, f[L ? LidUpL : LidUpR] * 0.85), 0, 1);
    const double lo = clampd(f[L ? LidLoL : LidLoR] * 0.6 + f[CheekRaise] * 0.45, -0.3, 1.4);
    const double down = clampd(f[L ? BrowDownL : BrowDownR], 0, 1.2);
    const double sad = clampd(f[L ? BrowInL : BrowInR] - f[L ? BrowOutL : BrowOutR], 0, 1.5);
    const int n = 22;
    std::vector<double> xs(n + 1), up(n + 1), lw(n + 1);
    for (int i = 0; i <= n; ++i) {
        const double x = -w + 2 * w * i / n, k = std::sqrt(std::max(0.0, 1 - (x / w) * (x / w)));
        const double inner = (-side * x / w + 1) / 2; // 1 at the corner by the nose
        double u = -hu * k;
        u += down * 0.35 * hu * inner * k;     // anger presses the inner lid down
        u += sad * 0.22 * hu * (1 - inner) * k; // sadness droops the outer lid
        const double l = hl * k * (1 - 1.6 * lo);
        xs[std::size_t(i)] = ex + x;
        lw[std::size_t(i)] = ey + l;
        up[std::size_t(i)] = ey + std::min(u + (l - u) * close, l);
    }
    Path white;
    for (int i = 0; i <= n; ++i)
        white.push_back({xs[std::size_t(i)], up[std::size_t(i)]});
    for (int i = n; i >= 0; --i)
        white.push_back({xs[std::size_t(i)], lw[std::size_t(i)]});
    double gap = 0;
    for (int i = 0; i <= n; ++i)
        gap = std::max(gap, lw[std::size_t(i)] - up[std::size_t(i)]);
    if (gap > 0.6) {
        pen.fill(white, {250, 248, 242, 255});
        // A soft shadow under the upper lid.
        std::vector<double> sh(n + 1);
        for (int i = 0; i <= n; ++i)
            sh[std::size_t(i)] = std::min(lw[std::size_t(i)], up[std::size_t(i)] + 3.5);
        Path shade;
        for (int i = 0; i <= n; ++i)
            shade.push_back({xs[std::size_t(i)], up[std::size_t(i)]});
        for (int i = n; i >= 0; --i)
            shade.push_back({xs[std::size_t(i)], sh[std::size_t(i)]});
        pen.fill(shade, {120, 90, 90, 50});
        const double gx = ex + p.gaze_x * 7 * (w / 20), gy = ey - 1 + p.gaze_y * 4;
        const double ri = 9 * (1 + 0.04 * wide), rp = 4.6 * clampd(1 + 0.35 * f[Pupil], 0.35, 1.6);
        pen.fill(clipped_disc(gx, gy, ri, xs, up, lw), r.eyes);
        pen.fill(clipped_disc(gx, gy, ri * 0.72, xs, up, lw), lighter(r.eyes, 18));
        pen.fill(clipped_disc(gx, gy, rp, xs, up, lw), {14, 10, 12, 255});
        pen.fill(clipped_disc(gx - 2.8, gy - 3.2, 2.4, xs, up, lw), {255, 255, 255, 235});
        pen.fill(clipped_disc(gx + 3, gy + 2.6, 1.1, xs, up, lw), {255, 255, 255, 150});
    }
    // The lash line along the upper lid, heavier at the outer corner.
    Path lid;
    for (int i = 0; i <= n; ++i)
        lid.push_back({xs[std::size_t(i)], up[std::size_t(i)]});
    const Colour lash{38, 26, 30, 255};
    pen.fill(stroke(pen, lid, side < 0 ? 4.2 : 2.6, side < 0 ? 2.6 : 4.2), lash);
    // The lower lid's line, faint.
    Path lower;
    for (int i = 2; i <= n - 2; ++i)
        lower.push_back({xs[std::size_t(i)], lw[std::size_t(i)] + 0.8});
    pen.fill(stroke(pen, lower, 1.6, 1.6), alpha(darker(skin, 35), 0.55));
    if (r.lashes) {
        const Pt outer = lid[side < 0 ? 0 : lid.size() - 1];
        for (int k = 0; k < 3; ++k) {
            const double a = -kPi / 2 + side * (0.6 + 0.35 * k);
            pen.fill(stroke(pen, {outer, {outer.x + std::cos(a) * 8, outer.y + std::sin(a) * 8}}, 2.4, 1.0), lash);
        }
    }
    // Bags under tired eyes.
    if (f[L ? LidUpL : LidUpR] > 0.5) {
        Path bag;
        for (int i = 4; i <= n - 4; ++i)
            bag.push_back({xs[std::size_t(i)], lw[std::size_t(i)] + 5});
        pen.fill(stroke(pen, bag, 2, 2), alpha(darker(skin, 30), (f[L ? LidUpL : LidUpR] - 0.5) * 1.2));
    }
}

void draw_brow(const Pen& pen, const Rig& r, const PuppetPose& p, double side) {
    const Face& f = p.face;
    const bool L = side < 0;
    const double tx = p.turn * 24;
    const double in = f[L ? BrowInL : BrowInR], out = f[L ? BrowOutL : BrowOutR], dn = f[L ? BrowDownL : BrowDownR];
    const double wide = f[EyeWide], kick = p.brow_kick;
    const Pt a{side * 12 + tx - side * 4 * dn, -40 - 11 * in + 9 * dn - 6 * kick - 4 * wide};
    const Pt d{side * 54 + tx, -42 - 10 * out + 2 * dn - 4 * kick - 3 * wide};
    const double arch = 5 + 3 * out - 3 * dn;
    const Pt b{a.x + (d.x - a.x) / 3, a.y + (d.y - a.y) / 3 - arch}, c{a.x + (d.x - a.x) * 2 / 3, a.y + (d.y - a.y) * 2 / 3 - arch};
    pen.fill(stroke(pen, cubic(a, b, c, d, 14), 8.5, 4.2), darker(r.hair, 10));
}

void draw_hair_back(const Pen& pen, const Rig& r, const PuppetPose& p) {
    const double dx = p.hair_dx, dy = p.hair_dy;
    if (r.hair_style == "bob") {
        Path back = round_rect(pen, -110 + dx * 1.5, -112 + dy, 220, 230, 80);
        pen.fill(back, darker(r.hair, 8));
    } else if (r.hair_style != "bald") {
        pen.fill(ellipse(pen, dx * 0.6, -44 + dy * 0.6, 94, 76), darker(r.hair, 6));
    }
}

void draw_hair_front(const Pen& pen, const Rig& r, const PuppetPose& p, double rx, double ry, double n) {
    const double dx = p.hair_dx, dy = p.hair_dy;
    const Colour hair = r.hair;
    if (r.hair_style == "bald") {
        pen.fill(ellipse(pen, -24, -72, 22, 12, -0.3), {255, 255, 255, 40});
        return;
    }
    // The top of the head, a little bigger, back from right to left.
    auto crown = [&](double grow, double from_deg, double to_deg) {
        Path c;
        const int segs = 28;
        for (int i = 0; i <= segs; ++i) {
            const double a = (from_deg + (to_deg - from_deg) * i / segs) * kPi / 180, ca = std::cos(a), sa = std::sin(a);
            const double x = (rx + grow) * (ca < 0 ? -1 : 1) * std::pow(std::fabs(ca), 2 / n);
            const double y = (ry + grow) * (sa < 0 ? -1 : 1) * std::pow(std::fabs(sa), 2 / n);
            c.push_back({x + dx * (1 + y / 100) * 0.5, y + dy * 0.5});
        }
        return c;
    };
    Path h;
    if (r.hair_style == "spiky") {
        h = crown(4, -8, -172);
        const int spikes = 7;
        for (int i = 0; i <= spikes * 2; ++i) {
            const double x = -rx - 4 + (2 * rx + 8) * i / (spikes * 2);
            const double y = (i % 2 ? -52 : -40) + dy;
            h.push_back({x + dx * 0.4, y});
        }
        Path tops;
        for (int i = 0; i < spikes; ++i) {
            const double x = -rx * 0.8 + 1.6 * rx * i / (spikes - 1);
            const double tip = -ry - 26 - 10 * std::sin(i * 1.7);
            tops = {{x - 16, -ry + 14}, {x + dx * 1.3, tip + dy}, {x + 16, -ry + 14}};
            pen.fill(tops, hair);
        }
    } else {
        h = crown(5, -6, -174);
        const bool swoop = r.hair_style == "swoop";
        const int segs = 24;
        for (int i = 0; i <= segs; ++i) {
            const double x = -rx - 5 + (2 * rx + 10) * i / segs;
            double y = swoop ? -70 + 0.22 * (x + rx) - 10 * std::sin((x + rx) / (2 * rx) * kPi) : -54 + 5 * std::sin(x * 0.11);
            if (r.hair_style == "bob")
                y = -60 + 4 * std::sin(x * 0.2);
            h.push_back({x + dx * 0.7, y + dy * 0.8});
        }
        if (r.hair_style == "bob") {
            // The sides down past the ears.
            pen.fill(round_rect(pen, -rx - 14 + dx * 1.4, -70 + dy, 30, 165, 14), hair);
            pen.fill(round_rect(pen, rx - 16 + dx * 1.4, -70 + dy, 30, 165, 14), hair);
        }
    }
    pen.fill(h, hair);
    // A shine.
    pen.fill(stroke(pen, cubic({-48 + dx, -84 + dy}, {-28 + dx, -96 + dy}, {-4 + dx, -98 + dy}, {14 + dx, -94 + dy}, 10), 6, 3),
             alpha(lighter(hair, 35), 0.45));
}

void draw_effects(const Pen& pen, const Rig& r, const PuppetPose& p, double co) {
    const Face& f = p.face;
    const double t = p.seconds, tx = p.turn * 24;
    if (f[Sweat] > 0.05) {
        for (int k = 0; k < 2; ++k) {
            const double ph = std::fmod(t * 0.55 + k * 0.5, 1.0);
            const double x = -co * (72 - k * 8) + tx * 0.3, y = -62 + 70 * ph;
            pen.fill(teardrop(pen, x, y, 6.5), {150, 205, 255, u8(f[Sweat] * 220 * (1 - ph * 0.6))});
            pen.fill(ellipse(pen, x - 1.8, y - 1.5, 1.6, 1.6), {255, 255, 255, u8(f[Sweat] * 200)});
        }
    }
    if (f[Tears] > 0.05) {
        for (double side : {-1.0, 1.0}) {
            const double x = side * 46 + tx, len = 45 * clampd(f[Tears], 0, 1.2);
            pen.fill(stroke(pen, cubic({x, -6}, {x + side * 4, 6}, {x + side * 2, 18}, {x + side * 5, -6 + len}, 10), 5, 6.5),
                     {140, 195, 255, u8(160 * clampd(f[Tears], 0, 1))});
            const double ph = std::fmod(t * 1.2 + (side > 0 ? 0.5 : 0), 1.0);
            pen.fill(teardrop(pen, x + side * 5, -6 + len + 70 * ph, 4.5), {140, 195, 255, u8(200 * clampd(f[Tears], 0, 1) * (1 - ph))});
        }
    }
    if (f[Vein] > 0.05) {
        const double k = 1 + 0.12 * std::sin(t * 9), cx = co * 52 + tx * 0.5, cy = -74;
        const Colour red{235, 45, 60, u8(255 * clampd(f[Vein], 0, 1))};
        for (int q = 0; q < 4; ++q) {
            const double a = kPi / 4 + q * kPi / 2;
            const Pt c{cx + std::cos(a) * 9 * k, cy + std::sin(a) * 9 * k};
            const Pt e1{c.x + std::cos(a + kPi / 2) * 6 * k, c.y + std::sin(a + kPi / 2) * 6 * k};
            const Pt e2{c.x + std::cos(a - kPi / 2) * 6 * k, c.y + std::sin(a - kPi / 2) * 6 * k};
            pen.fill(stroke(pen, cubic(e1, {c.x - std::cos(a) * 4, c.y - std::sin(a) * 4}, {c.x - std::cos(a) * 4, c.y - std::sin(a) * 4}, e2, 8), 3.2, 3.2), red);
        }
    }
    if (f[Sparkle] > 0.05) {
        const std::uint64_t slot = std::uint64_t(std::max(0.0, t / 0.8));
        for (int k = 0; k < 3; ++k) {
            std::uint32_t h = std::uint32_t(slot * 2654435761u) ^ std::uint32_t(k * 40503 + 977);
            h ^= h >> 13;
            h *= 0x5bd1e995u;
            h ^= h >> 15;
            const double a = (h % 360) * kPi / 180, rad = 110 + (h >> 9) % 30;
            const double tw = std::sin(std::fmod(t / 0.8, 1.0) * kPi);
            pen.fill(star(std::cos(a) * rad, std::sin(a) * rad * 0.9 - 20, 10 * tw * clampd(f[Sparkle], 0, 1.2)),
                     {255, 240, 175, u8(230 * clampd(f[Sparkle], 0, 1))});
        }
    }
    if (f[ShockLines] > 0.05) {
        const Colour c{255, 255, 255, u8(210 * clampd(f[ShockLines], 0, 1))};
        for (int k = -1; k <= 1; ++k) {
            const double a = -kPi / 2 + k * 0.45 + 0.04 * std::sin(t * 30 + k);
            pen.fill(stroke(pen, {{std::cos(a) * 114, std::sin(a) * 114 - 6}, {std::cos(a) * 138, std::sin(a) * 138 - 6}}, 4.5, 2),
                     c);
        }
    }
    (void)r;
}

void draw_hand(const Pen& pen, Pt wrist, Pt dir, double side, const PuppetPose& p, std::size_t i, Colour skin,
               bool robot = false) {
    const Pt n0{-dir.y, dir.x};
    // The thumb goes toward the body's middle.
    const Pt nn = (n0.x * side > 0) ? Pt{-n0.x, -n0.y} : n0;
    const Pt palm{wrist.x + dir.x * 13, wrist.y + dir.y * 13};
    const Colour shade = darker(skin, 10);
    pen.fill(ellipse(pen, palm.x, palm.y, 16, 14, std::atan2(dir.y, dir.x)), skin);
    const double len[5] = {14, 20, 22, 20, 16}, off[5] = {0.9, 0.55, 0.15, -0.25, -0.62};
    for (std::size_t k = 0; k < 5; ++k) {
        const double c = p.curls[i * 5 + k];
        Pt base{palm.x + dir.x * (k == 0 ? 2 : 10) + nn.x * off[k] * 13, palm.y + dir.y * (k == 0 ? 2 : 10) + nn.y * off[k] * 13};
        Pt d = dir;
        if (k == 0) { // the thumb splays out to the side
            d = {dir.x * 0.45 + nn.x * 0.9, dir.y * 0.45 + nn.y * 0.9};
            if (p.gesture[i] == Gesture::ThumbsUp)
                d = {0, -1};
        } else {
            const double spread = (2.0 - double(k)) * -0.12;
            d = {dir.x + nn.x * spread, dir.y + nn.y * spread};
        }
        const double dl = std::hypot(d.x, d.y);
        d = {d.x / dl, d.y / dl};
        // Curling shortens the finger and folds its tip back toward the palm.
        const Pt mid{base.x + d.x * len[k] * 0.5 * (1 - 0.3 * c), base.y + d.y * len[k] * 0.5 * (1 - 0.3 * c)};
        const Pt tip{mid.x + d.x * len[k] * 0.5 * (1 - c) - dir.x * c * 7, mid.y + d.y * len[k] * 0.5 * (1 - c) - dir.y * c * 7};
        pen.fill(stroke(pen, {base, mid, tip}, robot ? 8.5 : 9.5, robot ? 7 : 8), k == 0 ? shade : skin);
        if (robot) { // knuckle joints and a fingertip cap
            const Colour joint = darker(skin, 40);
            pen.fill(ellipse(pen, base.x, base.y, 3.6, 3.6), joint);
            pen.fill(ellipse(pen, mid.x, mid.y, 3.0, 3.0), joint);
            pen.fill(ellipse(pen, tip.x, tip.y, 2.2, 2.2), lighter(skin, 30));
        }
    }
    if (robot) { // a bolt in the back of the hand
        pen.fill(ellipse(pen, palm.x, palm.y, 4.5, 4.5), darker(skin, 35));
        pen.fill(ellipse(pen, palm.x - 1, palm.y - 1, 1.6, 1.6), lighter(skin, 40));
    }
}

void draw_arm(const Pen& pen, const Rig& r, const PuppetPose& p, std::size_t i) {
    const double side = i == 0 ? -1 : 1;
    const Pt sh{side * 100 * (1 + 0.012 * p.breath), 38 - p.shoulder};
    Pt hand{p.hands[i * 2], p.hands[i * 2 + 1]};
    const double l1 = 100, l2 = 92;
    double dx = hand.x - sh.x, dy = hand.y - sh.y, d = std::hypot(dx, dy);
    const double dmin = std::fabs(l1 - l2) + 1, dmax = l1 + l2 - 0.5;
    if (d < 1e-6) {
        dx = 0;
        dy = 1;
        d = 1;
    }
    if (d > dmax || d < dmin) {
        const double k = std::clamp(d, dmin, dmax) / d;
        hand = {sh.x + dx * k, sh.y + dy * k};
        dx *= k;
        dy *= k;
        d = std::hypot(dx, dy);
    }
    const double base = std::atan2(dy, dx);
    const double ang = std::acos(std::clamp((l1 * l1 + d * d - l2 * l2) / (2 * l1 * d), -1.0, 1.0));
    Pt best{};
    double score = -1e300;
    for (double s : {-1.0, 1.0}) {
        const Pt e{sh.x + std::cos(base + s * ang) * l1, sh.y + std::sin(base + s * ang) * l1};
        const double sc = (e.x - sh.x) * side + 0.3 * (e.y - sh.y);
        if (sc > score) {
            score = sc;
            best = e;
        }
    }
    const Pt elbow = best;
    const Colour sleeve = r.shirt;
    pen.fill(capsule(pen, sh, elbow, 27, 23), sleeve);
    pen.fill(stroke(pen, {{sh.x + side * 6, sh.y + 10}, {elbow.x + side * 8, elbow.y}}, 6, 5), alpha(darker(sleeve, 30), 0.35));
    double fx = hand.x - elbow.x, fy = hand.y - elbow.y;
    const double fl = std::max(1e-6, std::hypot(fx, fy));
    fx /= fl;
    fy /= fl;
    const Pt cuff{hand.x - fx * 12, hand.y - fy * 12};
    pen.fill(capsule(pen, elbow, cuff, 23, 19), sleeve);
    const bool robot = r.head == "screen";
    if (robot) {
        // A white shirt cuff, then a metal wrist joint.
        pen.fill(capsule(pen, cuff, {hand.x - fx * 6, hand.y - fy * 6}, 20, 19), {236, 232, 222, 255});
        pen.fill(capsule(pen, {hand.x - fx * 6, hand.y - fy * 6}, {hand.x - fx * 1, hand.y - fy * 1}, 10, 10),
                 darker(r.skin, 25));
    } else {
        pen.fill(capsule(pen, cuff, {hand.x - fx * 3, hand.y - fy * 3}, 19, 18), r.accent);
    }
    draw_hand(pen, hand, {fx, fy}, side, p, i, robot ? darker(r.skin, 6) : r.skin, robot);
}

// --- Robots: an old monitor for a head, a face of glowing pixels ---------

std::uint32_t mix32(std::uint32_t h) {
    h ^= h >> 16;
    h *= 0x7feb352du;
    h ^= h >> 15;
    h *= 0x846ca68bu;
    h ^= h >> 16;
    return h;
}

std::uint32_t name_hash(const std::string& name) {
    std::uint32_t h = 2166136261u;
    for (unsigned char c : name)
        h = (h ^ c) * 16777619u;
    return h;
}

// The cells of the screen's pixel grid, gathered by colour and filled
// together. Centres sit on a grid that slides with the head's turn; cells
// past the glass aren't drawn.
struct Pixels {
    double cs = 6.6, gap = 1.4, ox = 0, oy = 0;
    double x0 = -76, x1 = 76, y0 = -72, y1 = 58;
    std::vector<Path> cells;

    template <class Lit> void scan(double bx0, double by0, double bx1, double by1, Lit lit) {
        const int i0 = int(std::floor((bx0 - ox) / cs)), i1 = int(std::ceil((bx1 - ox) / cs));
        const int j0 = int(std::floor((by0 - oy) / cs)), j1 = int(std::ceil((by1 - oy) / cs));
        for (int j = j0; j <= j1; ++j)
            for (int i = i0; i <= i1; ++i) {
                const double cx = ox + (i + 0.5) * cs, cy = oy + (j + 0.5) * cs;
                if (lit(cx, cy))
                    add(cx, cy);
            }
    }
    void add(double cx, double cy, double grow = 0) {
        if (cx - cs / 2 < x0 || cx + cs / 2 > x1 || cy - cs / 2 < y0 || cy + cs / 2 > y1)
            return;
        const double h = (cs - gap) / 2 + grow;
        cells.push_back({{cx - h, cy - h}, {cx + h, cy - h}, {cx + h, cy + h}, {cx - h, cy + h}});
    }
    // The lit cells with a soft glow round them.
    void flush(const Pen& pen, Colour c, double glow = 0.22) {
        if (glow > 0) {
            std::vector<Path> halo = cells;
            for (Path& q : halo) {
                q[0].x -= 2.6, q[0].y -= 2.6, q[1].x += 2.6, q[1].y -= 2.6;
                q[2].x += 2.6, q[2].y += 2.6, q[3].x -= 2.6, q[3].y += 2.6;
            }
            pen.fill_many(halo, alpha(c, glow));
        }
        pen.fill_many(cells, c);
        cells.clear();
    }
};

// Distance from q to the polyline pts.
double dist_to(const Path& pts, Pt q) {
    double best = 1e300;
    for (std::size_t i = 1; i < pts.size(); ++i) {
        const Pt a = pts[i - 1], b = pts[i];
        const double vx = b.x - a.x, vy = b.y - a.y, l2 = vx * vx + vy * vy;
        const double t = l2 > 0 ? clampd(((q.x - a.x) * vx + (q.y - a.y) * vy) / l2, 0, 1) : 0;
        best = std::min(best, std::hypot(q.x - a.x - vx * t, q.y - a.y - vy * t));
    }
    return best;
}

// The monitor case: dented grey metal, a vent on top, round ear cans with
// knobs, and an antenna with a blinking red light.
void draw_monitor_case(const Pen& head, const Rig& r, const PuppetPose& p) {
    const Colour metal = r.skin;
    const double t = p.seconds, turn = p.turn;
    const std::uint32_t seed = name_hash(r.name);

    // The antenna, behind the case: it lags the head like hair does.
    const Pt base{30 + turn * 6, -100};
    const Pt tip{base.x + 26 + p.hair_dx * 1.6, base.y - 62 + p.hair_dy * 0.8};
    head.fill(stroke(head, cubic(base, {base.x + 6, base.y - 24}, {tip.x - 8, tip.y + 20}, tip, 12), 4.2, 2.6),
              darker(metal, 30));
    const bool on = std::fmod(t * 0.9 + double(seed % 97) / 97.0, 1.0) < 0.55;
    const Colour red{235, 40, 40, 255};
    if (on)
        head.fill(ellipse(head, tip.x, tip.y, 13, 13), {255, 60, 50, 70});
    head.fill(ellipse(head, tip.x, tip.y, 6.4, 6.4), on ? red : darker(red, 55));
    head.fill(ellipse(head, tip.x - 1.8, tip.y - 2, 2.0, 2.0), {255, 255, 255, u8(on ? 220 : 90)});
    head.fill(round_rect(head, base.x - 9, base.y - 8, 18, 10, 3), darker(metal, 20));

    // The ear cans and their knobs.
    for (double sd : {-1.0, 1.0}) {
        const double far = std::max(0.0, sd * turn);
        const double x = sd * 112 - turn * 10, w = 22 * (1 - 0.5 * far);
        head.fill(round_rect(head, x - w / 2, -36, w, 66, 9), darker(metal, 18));
        head.fill(round_rect(head, x - w / 2, -36, w, 12, 6), alpha(lighter(metal, 25), 0.5));
        const double kx = x + sd * 8 * (1 - far);
        head.fill(ellipse(head, kx, -4, 8.5 * (1 - 0.5 * far), 8.5), darker(metal, 45));
        head.fill(ellipse(head, kx, -4, 5.5 * (1 - 0.5 * far), 5.5), darker(metal, 25));
        head.fill(stroke(head, {{kx, -4}, {kx + 3.5, -8.5}}, 2, 2), lighter(metal, 35));
    }

    // The case's depth shows as the head turns, then its face.
    head.fill(round_rect(head, -104 - turn * 18, -98, 208, 190, 26), darker(metal, 38));
    head.fill(round_rect(head, -104, -100, 208, 190, 26), metal);
    // Light from the upper left.
    head.fill(round_rect(head, -100, -97, 196, 20, 16), alpha(lighter(metal, 30), 0.45));
    Path shade = round_rect(head, -104, -100, 208, 190, 26);
    for (Pt& q : shade)
        q.x = std::max(q.x, 62.0);
    head.fill(shade, alpha(darker(metal, 35), 0.35));
    // The vent on top.
    head.fill(round_rect(head, -44 + turn * 6, -112, 76, 16, 5), darker(metal, 22));
    std::vector<Path> slats;
    for (int k = 0; k < 6; ++k) {
        const double x = -38 + turn * 6 + k * 12.4;
        slats.push_back(round_rect(head, x, -109, 6, 10, 2));
    }
    head.fill_many(slats, darker(metal, 55));
    // Dents and scratches, the same on a rig every time.
    for (int k = 0; k < 4; ++k) {
        const std::uint32_t h = mix32(seed + std::uint32_t(k) * 7919u);
        // On the frame round the screen: along the top, bottom or a side.
        const int edge = int(h % 4);
        const double u = double((h >> 8) % 1000) / 1000.0 * 2 - 1;
        Pt c = edge == 0 ? Pt{u * 80, -90} : edge == 1 ? Pt{u * 80, 77} : Pt{(edge == 2 ? -1 : 1) * 93.0, u * 60};
        const double rr = 5 + double((h >> 18) % 5);
        head.fill(ellipse(head, c.x, c.y, rr * 1.3, rr, double(h % 31) / 10), alpha(darker(metal, 30), 0.55));
        head.fill(stroke(head, cubic({c.x - rr, c.y - rr * 0.6}, {c.x - rr * 0.3, c.y - rr * 1.1},
                                     {c.x + rr * 0.3, c.y - rr * 1.1}, {c.x + rr, c.y - rr * 0.6}, 6),
                         1.6, 1.6),
                  alpha(lighter(metal, 45), 0.7));
    }
    for (int k = 0; k < 3; ++k) {
        const std::uint32_t h = mix32(seed ^ (0x9e3779b9u * std::uint32_t(k + 1)));
        const double x = double(h % 160) - 80, y = (h & 256) ? -86 : 72;
        head.fill(stroke(head, {{x, y}, {x + 10 + double((h >> 10) % 12), y + 3}}, 1.1, 1.1), alpha(lighter(metal, 40), 0.6));
    }
    // Screws at the corners.
    for (double sx : {-1.0, 1.0})
        for (double sy : {-1.0, 1.0}) {
            const double x = sx * 92, y = sy > 0 ? 78 : -88;
            head.fill(ellipse(head, x, y, 3.6, 3.6), darker(metal, 40));
            head.fill(stroke(head, {{x - 2.4, y}, {x + 2.4, y}}, 1.1, 1.1), lighter(metal, 25));
        }
}

// The face on the screen: pixel eyes with lids, brows, a mouth that lights
// as the voice comes, and the cartoon effects as pixels.
void draw_screen_face(const Pen& head, const Rig& r, const PuppetPose& p, double co) {
    const Face& f = p.face;
    const double t = p.seconds;
    const Colour glow = r.eyes, hot = lighter(r.eyes, 55);
    const Colour mouth_c = r.lips.a ? r.lips : r.eyes;

    // The bezel and the dark glass.
    head.fill(round_rect(head, -86, -82, 172, 150, 20), darker(r.skin, 48));
    head.fill(round_rect(head, -78, -74, 156, 134, 16), {12, 13, 16, 255});
    // The tube glows faintly in the face's colour; an angry face goes red.
    head.fill(ellipse(head, p.turn * 20, -8, 70, 56), alpha(glow, 0.07));
    const double vein = clampd(f[Vein], 0, 1.2);
    if (vein > 0.05)
        head.fill(round_rect(head, -78, -74, 156, 134, 16), {220, 30, 30, u8(55 * vein * (0.8 + 0.2 * std::sin(t * 9)))});

    Pixels px;
    px.ox = p.turn * 22;
    px.oy = 0;
    const double sx = p.turn * 22;

    // The eyes. The resting lid sits half shut, for the deadpan look; a wide
    // eye opens past it.
    const double wide = clampd(f[EyeWide], -0.5, 1.5);
    const double rest_lid = 0.32 * (1 - clampd(wide, 0, 1)) * (1 - clampd(f[CheekRaise], 0, 1) * 0.5);
    for (double side : {-1.0, 1.0}) {
        const bool L = side < 0;
        const double ex = side * 36 + sx + p.gaze_x * 6, ey = -16 + p.gaze_y * 4;
        const double w = 25 * (1 + 0.12 * wide) * (1 - 0.15 * side * p.turn);
        const double hu = 16 * (1 + 0.6 * wide), hl = 13 * (1 + 0.3 * wide);
        const double lid = clampd(f[L ? LidUpL : LidUpR], 0, 1);
        const double close = clampd(std::max(p.blink, rest_lid + lid * 0.85 * (1 - rest_lid)), 0, 1);
        const double lo = clampd(f[L ? LidLoL : LidLoR] * 0.6 + f[CheekRaise] * 0.45, -0.3, 1.4);
        const double down = clampd(f[L ? BrowDownL : BrowDownR], 0, 1.2);
        const double sad = clampd(f[L ? BrowInL : BrowInR] - f[L ? BrowOutL : BrowOutR], 0, 1.5);
        auto inside = [&](double x, double y) {
            const double dx = (x - ex) / w;
            if (std::fabs(dx) > 1)
                return false;
            const double k = std::sqrt(1 - dx * dx), inner = (-side * dx + 1) / 2;
            const double top = ey - hu * k, bottom = ey + hl * k * (1 - 1.6 * lo);
            const double lid_y = top + (bottom - top) * close + down * 0.6 * hu * inner * k + sad * 0.4 * hu * (1 - inner) * k;
            return y >= std::max(top, lid_y) && y <= bottom;
        };
        px.scan(ex - w, ey - hu, ex + w, ey + hl, inside);
        px.flush(head, glow);
        // The pupil: a hotter core where they look.
        const double gx = ex + p.gaze_x * 5, gy = ey + 1 + p.gaze_y * 3;
        const double rp = 7.5 * clampd(1 + 0.4 * f[Pupil], 0.4, 1.7);
        px.scan(gx - rp, gy - rp, gx + rp, gy + rp,
                [&](double x, double y) { return std::hypot(x - gx, y - gy) <= rp && inside(x, y); });
        px.flush(head, hot, 0);
        // Lashes: three pixels off the outer corner.
        if (r.lashes && close < 0.9) {
            const double cx = ex + side * w, cy = ey - hu * 0.15 + (hu + hl) * close * 0.3;
            for (int k = 0; k < 3; ++k)
                px.add(cx + side * px.cs * (0.6 + k * 0.7), cy - px.cs * (0.2 + k * 0.9));
            px.flush(head, alpha(glow, 0.85), 0.15);
        }
    }

    // The brows: a bar of pixels over each eye that slants with the face.
    for (double side : {-1.0, 1.0}) {
        const bool L = side < 0;
        const double in = f[L ? BrowInL : BrowInR], out = f[L ? BrowOutL : BrowOutR], dn = f[L ? BrowDownL : BrowDownR];
        const double kick = p.brow_kick;
        const double tx = sx + p.gaze_x * 3;
        const Pt a{side * 14 + tx, -46 - 10 * in + 11 * dn - 6 * kick - 4 * wide};
        const Pt d{side * 58 + tx, -48 - 10 * out + 1 * dn - 4 * kick - 3 * wide};
        const Path line = cubic(a, {a.x + (d.x - a.x) / 3, a.y + (d.y - a.y) / 3 - 3},
                                {a.x + (d.x - a.x) * 2 / 3, a.y + (d.y - a.y) * 2 / 3 - 3}, d, 10);
        const double strength = clampd(std::fabs(in) + std::fabs(out) + dn + kick + std::fabs(wide), 0, 1);
        if (strength < 0.08)
            continue; // a calm face shows no brows, as in the art
        px.scan(std::min(a.x, d.x) - 6, std::min(a.y, d.y) - 10, std::max(a.x, d.x) + 6, std::max(a.y, d.y) + 6,
                [&](double x, double y) { return dist_to(line, {x, y}) < px.cs * 0.62; });
        px.flush(head, alpha(glow, 0.4 + 0.55 * strength), 0.18);
    }

    // The mouth: dark until the voice or the face moves it, then lit pixels
    // in its shape, like a level meter.
    const MouthShape m = mouth_of(p);
    const Path up = mouth_upper(m), lo = mouth_lower(m);
    const double shaped = std::fabs(f[SmileL]) + std::fabs(f[SmileR]) + f[FrownL] + f[FrownR] + f[Press] + f[Pucker] +
                          std::fabs(f[MouthShift]) + f[UpperLip];
    if (m.open) {
        px.scan(m.lc.x, std::min(m.lc.y, m.top) - px.cs, m.rc.x, std::max(m.rc.y, m.bottom) + px.cs,
                [&](double x, double y) {
                    const double a = y_at(up, x), b = y_at(lo, x);
                    return y >= std::min(a, b) - px.cs * 0.5 && y <= std::max(a, b) + px.cs * 0.3;
                });
        px.flush(head, mouth_c);
        // Teeth: a brighter row along the top.
        if (f[Teeth] > 0.3) {
            px.scan(m.lc.x, m.top - px.cs, m.rc.x, m.bottom, [&](double x, double y) {
                return std::fabs(y - (y_at(up, x) + px.cs * 0.2)) < px.cs * 0.5;
            });
            px.flush(head, hot, 0);
        }
    } else if (shaped > 0.18) {
        px.scan(m.lc.x, std::min({m.lc.y, m.rc.y, m.top}) - px.cs, m.rc.x, std::max({m.lc.y, m.rc.y, m.top}) + px.cs,
                [&](double x, double y) { return std::fabs(y - y_at(up, x)) < px.cs * 0.55; });
        px.flush(head, alpha(mouth_c, clampd(0.35 + shaped * 0.6, 0, 1)));
    }

    // Blush: a pink patch under each eye.
    const double blush = clampd(f[Blush], 0, 1.2);
    if (blush > 0.05) {
        for (double side : {-1.0, 1.0}) {
            const double cx = side * 54 + sx, cy = 14;
            px.scan(cx - 12, cy - 6, cx + 12, cy + 6, [&](double x, double y) {
                return ((x - cx) / 12) * ((x - cx) / 12) + ((y - cy) / 6) * ((y - cy) / 6) <= 1;
            });
        }
        px.flush(head, {255, 110, 150, u8(210 * clampd(blush, 0, 1))});
    }
    // Tears: pixels falling from the eyes.
    const double tears = clampd(f[Tears], 0, 1.2);
    if (tears > 0.05) {
        for (double side : {-1.0, 1.0}) {
            const double x = side * 46 + sx;
            for (int k = 0; k < 4; ++k) {
                const double ph = std::fmod(t * 1.3 + k * 0.25 + (side > 0 ? 0.13 : 0), 1.0);
                px.add(x, -4 + ph * 60);
            }
            px.add(x, -4);
        }
        px.flush(head, {110, 190, 255, u8(235 * clampd(tears, 0, 1))});
    }
    // Sweat: a drop running down the screen's edge.
    if (f[Sweat] > 0.05) {
        for (int k = 0; k < 2; ++k) {
            const double ph = std::fmod(t * 0.6 + k * 0.5, 1.0);
            const double x = -co * (64 - k * 9) + sx * 0.3, y = -64 + 90 * ph;
            px.add(x, y);
            px.add(x, y - px.cs);
        }
        px.flush(head, {150, 205, 255, u8(220 * clampd(f[Sweat], 0, 1))});
    }
    // Anger: a pulsing mark in the top corner.
    if (vein > 0.05) {
        const double cx = co * 52 + sx * 0.5, cy = -60, k = std::sin(t * 9) > 0 ? 1.0 : 0.0;
        for (int q = 0; q < 4; ++q) {
            const double qx = (q & 1) ? 1 : -1, qy = (q & 2) ? 1 : -1;
            px.add(cx + qx * px.cs * (1 + k * 0.2), cy + qy * px.cs * 2);
            px.add(cx + qx * px.cs * 2, cy + qy * px.cs * (1 + k * 0.2));
        }
        px.flush(head, {255, 60, 60, u8(255 * clampd(vein, 0, 1))});
    }
    // Sparkle: little plus signs that twinkle.
    if (f[Sparkle] > 0.05) {
        const std::uint64_t slot = std::uint64_t(std::max(0.0, t / 0.7));
        const double tw = std::sin(std::fmod(t / 0.7, 1.0) * kPi);
        for (int k = 0; k < 3; ++k) {
            const std::uint32_t h = mix32(std::uint32_t(slot * 2654435761u) ^ std::uint32_t(k * 40503 + 977));
            const double x = double(h % 130) - 65, y = (h & 512) ? -60 : 46;
            px.add(x, y);
            if (tw > 0.4) {
                px.add(x - px.cs, y);
                px.add(x + px.cs, y);
                px.add(x, y - px.cs);
                px.add(x, y + px.cs);
            }
        }
        px.flush(head, {255, 240, 175, u8(230 * clampd(f[Sparkle], 0, 1))});
    }
    // Shock: static across the screen.
    const double shock = clampd(f[ShockLines], 0, 1.2);
    if (shock > 0.05) {
        const std::uint32_t frame = std::uint32_t(std::max(0.0, t * 30));
        px.scan(-76, -72, 76, 58, [&](double x, double y) {
            const std::uint32_t h = mix32(std::uint32_t(int(x * 3) * 73856093) ^ std::uint32_t(int(y * 3) * 19349663) ^ (frame * 83492791u));
            return double(h % 1000) < shock * 160;
        });
        px.flush(head, {200, 205, 215, 150}, 0);
        const Colour c{255, 255, 255, u8(210 * clampd(shock, 0, 1))};
        for (int k = -1; k <= 1; ++k) {
            const double a = -kPi / 2 + k * 0.5 + 0.04 * std::sin(t * 30 + k);
            head.fill(stroke(head, {{std::cos(a) * 150, std::sin(a) * 150 - 6}, {std::cos(a) * 176, std::sin(a) * 176 - 6}}, 4.5, 2), c);
        }
    }

    // Scanlines, a slow rolling band, and the curve of the glass.
    std::vector<Path> lines;
    for (double y = -73; y < 60; y += 4.4)
        lines.push_back({{-78, y}, {78, y}, {78, y + 1.4}, {-78, y + 1.4}});
    head.fill_many(lines, {0, 0, 0, 70});
    const double band = -74 + std::fmod(t * 22, 150);
    head.fill(round_rect(head, -76, band, 152, 12, 0), {255, 255, 255, 8});
    head.fill(ellipse(head, -34, -50, 42, 16, -0.25), {255, 255, 255, 22});
    head.fill(ellipse(head, -46, -58, 12, 5, -0.25), {255, 255, 255, 30});
}

// The rusty neck under a monitor head.
void draw_robot_neck(const Pen& body, const Rig& r, const PuppetPose& p) {
    const Colour rust{128, 86, 58, 255};
    const double y0 = -48 - p.shoulder * 0.4;
    body.fill(round_rect(body, -18, y0, 36, 64, 5), rust);
    body.fill(round_rect(body, -18, y0, 12, 64, 5), alpha(lighter(rust, 25), 0.5));
    for (int k = 0; k < 4; ++k)
        body.fill(round_rect(body, -21, y0 + 8 + k * 13, 42, 5, 2), darker(rust, 30));
    body.fill(ellipse(body, 9, y0 + 20, 4, 3), alpha(darker(r.skin, 10), 0.6));
}

// A suit over a white shirt and a tie (the accent colour), in the rig's
// suit colour with a tweed weave.
void draw_suit(const Pen& body, const Rig& r, double s) {
    const Colour suit = r.shirt, shirt{236, 232, 222, 255}, tie = r.accent;
    // The weave: short flecks in two directions, lighter and darker.
    std::vector<Path> light, dark;
    for (int j = 0; j < 9; ++j)
        for (int i = 0; i < 9; ++i) {
            const double x = -96 + i * 24 + (j % 2) * 12, y = 30 + j * 24;
            if (std::fabs(x) < 40 * (1 - (y - 20) / 140.0) + 6)
                continue; // under the shirt and tie
            const double d = ((i + j) % 2) ? 1 : -1;
            ((i * 3 + j) % 2 ? light : dark)
                .push_back(stroke(body, {{x - 4, y - 4 * d}, {x + 4, y + 4 * d}}, 2.2, 2.2));
        }
    body.fill_many(light, alpha(lighter(suit, 25), 0.35));
    body.fill_many(dark, alpha(darker(suit, 35), 0.35));
    // The shirt and its collar points.
    body.fill({{-32, -s + 1}, {32, -s + 1}, {0, 86 - s * 0.5}}, shirt);
    body.fill({{-32, -s}, {-4, -s + 6}, {-20, 20}}, darker(shirt, 6));
    body.fill({{32, -s}, {4, -s + 6}, {20, 20}}, darker(shirt, 6));
    // The tie: a knot, then the blade into the jacket.
    body.fill(round_rect(body, -8, -s + 4, 16, 14, 4), tie);
    body.fill({{-6, -s + 16}, {6, -s + 16}, {12, 66}, {0, 80}, {-12, 66}}, tie);
    body.fill({{-6, -s + 16}, {0, -s + 16}, {0, 80}, {-12, 66}}, alpha(lighter(tie, 15), 0.4));
    // The lapels, wide, then the jacket's buttons.
    body.fill({{-36, -s}, {-14, 30}, {-2, 96}, {-24, 70}, {-50, 34}}, darker(suit, 18));
    body.fill({{36, -s}, {14, 30}, {2, 96}, {24, 70}, {50, 34}}, darker(suit, 24));
    body.fill(stroke(body, {{-36, -s}, {-14, 30}, {-2, 96}}, 2, 2), alpha(darker(suit, 45), 0.7));
    body.fill(stroke(body, {{36, -s}, {14, 30}, {2, 96}}, 2, 2), alpha(darker(suit, 45), 0.7));
    for (double by : {120.0, 158.0})
        body.fill(ellipse(body, 0, by, 4.2, 4.2), darker(suit, 45));
    // A pocket square.
    body.fill({{-82, 70}, {-60, 66}, {-66, 78}, {-74, 72}}, alpha(tie, 0.9));
}

} // namespace

std::array<double, 4> puppet_mouth_box(const Scene& scene, const Rig& rig, const PuppetPose& pose) {
    const Frame fr = frame_of(scene, rig, pose);
    const MouthShape m = mouth_of(pose);
    double gap = 0, mid = m.my;
    if (m.open) {
        const Path up = mouth_upper(m), lo = mouth_lower(m);
        const double yu = y_at(up, m.mx), yl = y_at(lo, m.mx);
        gap = std::max(0.0, yl - yu);
        mid = (yu + yl) / 2;
    }
    const double h = std::max(gap, 3.0);
    const Pt c = fr.head({m.mx, mid});
    const double s = fr.head.scale();
    return {c.x - m.w * s / 2, c.y - h * s / 2, m.w * s, h * s};
}

void draw_puppet(Image& img, const Scene& sc, const Rig& r, const PuppetPose& p) {
    const Frame fr = frame_of(sc, r, p);
    const Face& f = p.face;
    Pen body{img, fr.body};
    Pen head{img, fr.head};
    const Colour skin = r.skin;
    const Colour lips = r.lips.a ? r.lips : mixc(darker(skin, 18), Colour{190, 70, 85, 255}, 0.45);

    // The shadow on the floor.
    Pen floor{img, translate(r.x * sc.width + p.sway * fr.u, r.y * sc.height) * scale(fr.u, fr.u)};
    floor.fill(ellipse(floor, 0, 230, 130 + 6 * p.lean, 20), {0, 0, 0, 90});

    const bool robot = r.head == "screen";
    if (robot) {
        draw_robot_neck(body, r, p);
    } else {
        draw_hair_back(head, r, p);
        // Neck.
        body.fill(round_rect(body, -24, -42 - p.shoulder * 0.4, 48, 58, 12), darker(skin, 12));
        body.fill(ellipse(body, 0, -16 - p.shoulder * 0.4, 25, 9), alpha(darker(skin, 35), 0.45));
    }

    // The torso, breathing.
    const double bw = 1 + 0.012 * p.breath, s = p.shoulder + p.breath * 2;
    Path torso = cubic({-34 * bw, -s}, {-70 * bw, 4 - s}, {-96 * bw, 12 - s}, {-108 * bw, 40 - s}, 10);
    for (const Pt& q : cubic({-108 * bw, 40 - s}, {-118 * bw, 70}, {-116 * bw, 160}, {-112 * bw, 300}, 10))
        torso.push_back(q);
    torso.push_back({112 * bw, 300});
    for (const Pt& q : cubic({112 * bw, 300}, {116 * bw, 160}, {118 * bw, 70}, {108 * bw, 40 - s}, 10))
        torso.push_back(q);
    for (const Pt& q : cubic({108 * bw, 40 - s}, {96 * bw, 12 - s}, {70 * bw, 4 - s}, {34 * bw, -s}, 10))
        torso.push_back(q);
    for (const Pt& q : cubic({34 * bw, -s}, {20, 10 - s}, {-20, 10 - s}, {-34 * bw, -s}, 8))
        torso.push_back(q);
    body.fill(torso, r.shirt);
    // Light from the upper left: the right side a little darker.
    Path side = torso;
    for (Pt& q : side)
        q.x = std::max(q.x, 58.0);
    body.fill(side, alpha(darker(r.shirt, 40), 0.35));
    if (robot) {
        draw_suit(body, r, s);
        draw_monitor_case(head, r, p);
        draw_screen_face(head, r, p, fr.co);
        draw_arm(body, r, p, 0);
        draw_arm(body, r, p, 1);
        return;
    }
    // Collar: a V of the accent colour, lapels and buttons.
    body.fill({{-30, -s + 1}, {30, -s + 1}, {0, 52 - s * 0.5}}, r.accent);
    body.fill(stroke(body, {{-34, -s}, {-14, 40}, {-6, 92}}, 4, 3), alpha(darker(r.shirt, 35), 0.8));
    body.fill(stroke(body, {{34, -s}, {14, 40}, {6, 92}}, 4, 3), alpha(darker(r.shirt, 35), 0.8));
    for (double by : {74.0, 114.0, 154.0})
        body.fill(ellipse(body, 0, by, 3.4, 3.4), darker(r.shirt, 30));

    // The head.
    const double n = r.head == "square" ? 4.5 : 2.0, rx = 86, ry = 100;
    const double ry_low = ry * (1 + 0.08 * clampd(f[JawOpen], 0, 1.2) + 0.04 * clampd(p.mouth_open, 0, 1.4));
    for (double sd : {-1.0, 1.0}) {
        const double far = std::max(0.0, sd * p.turn);
        const double ex = sd * 84 - p.turn * 10;
        head.fill(ellipse(head, ex, 4, 14 * (1 - 0.6 * far), 22), darker(skin, 6));
        head.fill(ellipse(head, ex, 6, 7 * (1 - 0.6 * far), 12), darker(skin, 22));
    }
    head.fill(superellipse(head, rx, ry, ry_low, n, p.turn * 8), skin);
    head.fill(ellipse(head, -26 + p.turn * 10, -36, 40, 46, -0.3), {255, 255, 255, 22});
    head.fill(ellipse(head, p.turn * 14, 78 + 6 * f[JawOpen], 52, 18), alpha(darker(skin, 25), 0.25));
    // Cheeks.
    const double blush = clampd(f[Blush], 0, 1.2);
    for (double sd : {-1.0, 1.0}) {
        const double cx = sd * 52 + p.turn * 20;
        if (blush > 0.03) {
            head.fill(ellipse(head, cx, 24, 21, 11), {240, 90, 110, u8(120 * blush)});
            if (blush > 0.6)
                for (int k = -1; k <= 1; ++k)
                    head.fill(stroke(head, {{cx + k * 8 - 3, 28}, {cx + k * 8 + 3, 18}}, 2.2, 2.2), {200, 60, 80, u8(160 * (blush - 0.6) * 2)});
        }
        if (f[CheekRaise] > 0.1)
            head.fill(stroke(head, cubic({cx - 14, 10}, {cx - 6, 4}, {cx + 6, 4}, {cx + 14, 10}, 8), 2.4, 2.4),
                      alpha(darker(skin, 22), clampd(f[CheekRaise], 0, 1) * 0.6));
    }
    // Worry lines and the frown between the brows.
    const double worry = (f[BrowInL] + f[BrowInR]) / 2, furrow = (f[BrowDownL] + f[BrowDownR]) / 2;
    if (worry > 0.45)
        for (double y : {-64.0, -73.0})
            head.fill(stroke(head, cubic({-28 + p.turn * 20, y + 2}, {-10, y - 4}, {10, y + 4}, {28 + p.turn * 20, y - 2}, 10), 2, 2),
                      alpha(darker(skin, 25), (worry - 0.45) * 1.4));
    if (furrow > 0.3)
        for (double sd : {-1.0, 1.0})
            head.fill(stroke(head, {{sd * 6 + p.turn * 24, -38}, {sd * 4 + p.turn * 24, -27}}, 2.4, 1.6),
                      alpha(darker(skin, 30), (furrow - 0.3) * 1.3));

    draw_eye(head, r, p, -1, skin);
    draw_eye(head, r, p, 1, skin);
    draw_brow(head, r, p, -1);
    draw_brow(head, r, p, 1);

    // Nose.
    const double nx = p.turn * 34, wr = clampd(f[NoseWrinkle], 0, 1.2);
    head.fill(stroke(head, {{nx * 0.6 - 2, -10}, {nx - 1, 4}, {nx + 2, 12 - 3 * wr}}, 2.6, 2.2), alpha(darker(skin, 22), 0.5));
    head.fill(ellipse(head, nx, 14 - 3 * wr, 11, 8), darker(skin, 7));
    head.fill(ellipse(head, nx - 3, 11 - 3 * wr, 4, 3), {255, 255, 255, 40});
    for (double sd : {-1.0, 1.0})
        head.fill(ellipse(head, nx + sd * 5, 18 - 3 * wr, 2.6, 1.7), darker(skin, 38));
    if (wr > 0.3)
        for (int k = 0; k < 2; ++k)
            head.fill(stroke(head, {{nx - 7, -2 + k * 4.0}, {nx + 7, -4 + k * 4.0}}, 1.8, 1.8),
                      alpha(darker(skin, 30), (wr - 0.3) * 1.2));

    // Mouth.
    const MouthShape m = mouth_of(p);
    const Path up = mouth_upper(m), lo = mouth_lower(m);
    const double puck = clampd(f[Pucker], 0, 1);
    if (!m.open) {
        head.fill(stroke(head, up, 3.2, 3.2), darker(lips, 40));
        const Path under = cubic({m.mx - m.w * 0.22, m.top + 3}, {m.mx - m.w * 0.1, m.top + 6.5 + 2 * puck},
                                 {m.mx + m.w * 0.1, m.top + 6.5 + 2 * puck}, {m.mx + m.w * 0.22, m.top + 3}, 10);
        head.fill(stroke(head, under, 3.5 + 3 * puck, 3.5 + 3 * puck), alpha(lips, 0.55));
    } else {
        Path inside = up;
        for (std::size_t i = lo.size(); i-- > 0;)
            inside.push_back(lo[i]);
        head.fill(inside, {72, 14, 28, 255});
        // Teeth: the top row under the upper lip, the bottom row when the
        // mouth is wide or clenched, all inside the lips.
        const double teeth = clampd(f[Teeth], 0, 1);
        const int ns = 20;
        std::vector<double> xs, yu, yl;
        for (int i = 0; i <= ns; ++i) {
            const double x = m.lc.x + (m.rc.x - m.lc.x) * i / ns;
            xs.push_back(x);
            const double a = y_at(up, x), b = y_at(lo, x);
            yu.push_back(std::min(a, b));
            yl.push_back(std::max(a, b));
        }
        const double gap = std::max(0.0, y_at(lo, m.mx) - y_at(up, m.mx));
        const double th = std::min(gap * 0.5, gap * 0.26 + 4 + 6 * teeth);
        Path tt, tb;
        for (std::size_t i = 2; i + 2 < xs.size(); ++i)
            tt.push_back({xs[i], yu[i]});
        for (std::size_t i = xs.size() - 2; i-- > 2;)
            tt.push_back({xs[i], std::min(yl[i], yu[i] + th)});
        const Colour enamel{246, 244, 236, 255};
        if (gap > 4 || teeth > 0.15)
            head.fill(tt, enamel);
        if (p.lip.shape == Viseme::Wide || teeth > 0.3) {
            const double bh = teeth > 0.5 ? gap * 0.5 : th * 0.8;
            for (std::size_t i = 3; i + 3 < xs.size(); ++i)
                tb.push_back({xs[i], std::max(yu[i], yl[i] - bh)});
            for (std::size_t i = xs.size() - 3; i-- > 3;)
                tb.push_back({xs[i], yl[i]});
            head.fill(tb, darker(enamel, 6));
            if (teeth > 0.5) {
                Path seam;
                for (std::size_t i = 3; i + 3 < xs.size(); ++i)
                    seam.push_back({xs[i], (yu[i] + yl[i]) / 2});
                head.fill(stroke(head, seam, 1.4, 1.4), {120, 110, 110, 200});
            }
        }
        if (gap > 8 && teeth < 0.6) {
            const double ty = y_at(lo, m.mx) - gap * 0.14;
            head.fill(clipped_disc(m.mx, ty + gap * 0.1, std::min(m.w * 0.26, gap * 0.36), xs, yu, yl), {200, 75, 95, 255});
        }
        head.fill(stroke(head, up, 3.2 + 2 * puck, 3.2 + 2 * puck), darker(lips, 10));
        head.fill(stroke(head, lo, 4.6 + 3 * puck, 4.6 + 3 * puck), lips);
    }
    // Dimples at a smile's corners.
    for (double sd : {-1.0, 1.0}) {
        const double sm = f[sd < 0 ? SmileL : SmileR];
        if (sm > 0.45) {
            const Pt c = sd < 0 ? m.lc : m.rc;
            head.fill(stroke(head, cubic({c.x + sd * 2, c.y - 6}, {c.x + sd * 6, c.y - 2}, {c.x + sd * 6, c.y + 2}, {c.x + sd * 2, c.y + 6}, 6), 2, 2),
                      alpha(darker(skin, 28), (sm - 0.45) * 1.3));
        }
    }

    draw_hair_front(head, r, p, rx, ry, n);
    draw_effects(head, r, p, fr.co);

    // The arms last: hands come up in front of the chest and the face.
    draw_arm(body, r, p, 0);
    draw_arm(body, r, p, 1);
}

} // namespace playplay::show
