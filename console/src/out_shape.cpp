// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Output shaping: separable resampling (nearest, bilinear, Catmull-Rom
// bicubic, three-lobe Lanczos) of UYVY pictures in Q14 fixed point, and
// frame-rate conversion by repeating or blending frames.
#include "playplay/console/out_shape.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>

namespace playplay::console {

namespace {

constexpr int kOne = 1 << 14;
constexpr double kPi = 3.14159265358979323846;

double sinc(double x) {
    if (std::fabs(x) < 1e-9)
        return 1.0;
    const double p = kPi * x;
    return std::sin(p) / p;
}

/// The filter's weight at distance x (in source samples at 1:1), and how far it reaches.
double kernel(std::string_view f, double x) {
    x = std::fabs(x);
    if (f == "nearest")
        return x < 0.5 ? 1.0 : x == 0.5 ? 0.5 : 0.0;
    if (f == "bilinear")
        return x < 1.0 ? 1.0 - x : 0.0;
    if (f == "bicubic") { // Catmull-Rom (a = -0.5)
        const double a = -0.5;
        if (x < 1.0)
            return ((a + 2) * x - (a + 3)) * x * x + 1;
        if (x < 2.0)
            return ((a * x - 5 * a) * x + 8 * a) * x - 4 * a;
        return 0.0;
    }
    // lanczos, three lobes
    return x < 3.0 ? sinc(x) * sinc(x / 3.0) : 0.0;
}

double reach(std::string_view f) {
    return f == "nearest" ? 0.5 : f == "bilinear" ? 1.0 : f == "bicubic" ? 2.0 : 3.0;
}

std::uint8_t clamp8(int v) { return static_cast<std::uint8_t>(std::clamp(v, 0, 255)); }

/// One sample from its taps, Q14, over a run of bytes `step` apart.
inline std::uint8_t apply(const Stretcher::Taps& t, const std::uint8_t* src, std::size_t step) {
    int acc = 0;
    const std::uint8_t* p = src + std::size_t(t.first) * step;
    for (std::size_t k = 0; k < t.w.size(); ++k, p += step)
        acc += int(t.w[k]) * int(*p);
    return clamp8((acc + kOne / 2) >> 14);
}

} // namespace

const std::vector<std::string>& stretch_filters() {
    static const std::vector<std::string> f = {"nearest", "bilinear", "bicubic", "lanczos"};
    return f;
}

bool known_stretch(std::string_view name) noexcept {
    for (const auto& f : stretch_filters())
        if (f == name)
            return true;
    return false;
}

const std::vector<std::string>& retime_modes() {
    static const std::vector<std::string> m = {"blend", "repeat"};
    return m;
}

const std::vector<ShapePreset>& shape_presets() {
    static const std::vector<ShapePreset> p = {
        {"", "bicubic", "", "blend"},
        {"1920x1080", "bicubic", "", "blend"},
        {"1920x1080", "lanczos", "", "blend"},
        {"1280x720", "bicubic", "", "blend"},
        {"3840x2160", "lanczos", "", "blend"},
        {"1920x1080", "lanczos", "59.94", "blend"},
        {"1920x1080", "lanczos", "50", "blend"},
        {"1280x720", "bilinear", "30", "repeat"},
    };
    return p;
}

std::string shape_label(const std::string& size, const std::string& stretch, const std::string& rate,
                        const std::string& retime) {
    if (size.empty() && rate.empty())
        return "as it comes";
    std::string s;
    if (!size.empty())
        s = size + " " + (stretch.empty() ? std::string("bicubic") : stretch);
    if (!rate.empty())
        s += (s.empty() ? "" : ", ") + rate + (retime == "repeat" ? " repeated" : " blended");
    return s;
}

bool parse_out_size(std::string_view s, std::uint32_t& w, std::uint32_t& h) noexcept {
    const auto x = s.find('x');
    if (x == std::string_view::npos)
        return false;
    std::uint32_t a = 0, b = 0;
    const auto r1 = std::from_chars(s.data(), s.data() + x, a);
    const auto r2 = std::from_chars(s.data() + x + 1, s.data() + s.size(), b);
    if (r1.ec != std::errc() || r1.ptr != s.data() + x || r2.ec != std::errc() || r2.ptr != s.data() + s.size())
        return false;
    if (a < 16 || a > 7680 || b < 16 || b > 4320 || (a & 1))
        return false;
    w = a;
    h = b;
    return true;
}

bool parse_out_rate(std::string_view s, core::Rate& r) noexcept {
    static const struct {
        const char* name;
        core::Rate rate;
    } named[] = {{"23.976", {24000, 1001}}, {"24", {24, 1}},       {"25", {25, 1}},
                 {"29.97", {30000, 1001}},  {"30", {30, 1}},       {"48", {48, 1}},
                 {"50", {50, 1}},           {"59.94", {60000, 1001}}, {"60", {60, 1}},
                 {"119.88", {120000, 1001}}, {"120", {120, 1}}};
    for (const auto& n : named)
        if (s == n.name) {
            r = n.rate;
            return true;
        }
    const auto sl = s.find('/');
    if (sl == std::string_view::npos)
        return false;
    std::int64_t a = 0, b = 0;
    const auto r1 = std::from_chars(s.data(), s.data() + sl, a);
    const auto r2 = std::from_chars(s.data() + sl + 1, s.data() + s.size(), b);
    if (r1.ec != std::errc() || r1.ptr != s.data() + sl || r2.ec != std::errc() || r2.ptr != s.data() + s.size())
        return false;
    if (a < 1 || b < 1 || a > 240000 || b > 1001 || a < b) // 1 to 240 frames a second
        return false;
    r = {a, b};
    return true;
}

std::vector<Stretcher::Taps> Stretcher::taps(std::uint32_t src, std::uint32_t dst, std::string_view f) {
    std::vector<Taps> out(dst);
    if (!src || !dst)
        return out;
    const double scale = double(src) / double(dst);
    const double widen = std::max(1.0, scale); // shrinking: stretch the filter so it averages
    const double support = reach(f) * widen;
    for (std::uint32_t i = 0; i < dst; ++i) {
        const double centre = (double(i) + 0.5) * scale - 0.5;
        const int lo = std::max(0, int(std::floor(centre - support)) + (f == "nearest" ? 0 : 1));
        const int hi = std::min(int(src) - 1, int(std::ceil(centre + support)) - (f == "nearest" ? 0 : 1));
        std::vector<double> w;
        double sum = 0;
        for (int k = lo; k <= hi; ++k) {
            const double v = kernel(f, (double(k) - centre) / widen);
            w.push_back(v);
            sum += v;
        }
        Taps& t = out[i];
        t.first = std::uint32_t(lo);
        if (w.empty() || std::fabs(sum) < 1e-9) { // the nearest sample
            t.first = std::uint32_t(std::clamp(int(std::lround(centre)), 0, int(src) - 1));
            t.w = {std::int16_t(kOne)};
            continue;
        }
        // Q14, adjusted so they add up to exactly one (flat areas stay flat).
        int total = 0, big = 0;
        for (std::size_t k = 0; k < w.size(); ++k) {
            t.w.push_back(std::int16_t(std::lround(w[k] / sum * kOne)));
            total += t.w.back();
            if (std::abs(t.w[k]) > std::abs(t.w[std::size_t(big)]))
                big = int(k);
        }
        t.w[std::size_t(big)] = std::int16_t(t.w[std::size_t(big)] + (kOne - total));
        // Trim zero taps at the ends.
        while (t.w.size() > 1 && t.w.back() == 0)
            t.w.pop_back();
        while (t.w.size() > 1 && t.w.front() == 0) {
            t.w.erase(t.w.begin());
            ++t.first;
        }
    }
    return out;
}

bool Stretcher::setup(std::uint32_t sw, std::uint32_t sh, std::uint32_t dw, std::uint32_t dh, std::string_view f) {
    if (!known_stretch(f) || sw < 2 || sh < 1 || dw < 2 || dh < 1 || (sw & 1) || (dw & 1))
        return false;
    sw_ = sw;
    sh_ = sh;
    dw_ = dw;
    dh_ = dh;
    hy_ = taps(sw, dw, f);
    hc_ = taps(sw / 2, dw / 2, f);
    vy_ = taps(sh, dh, f);
    y_.assign(std::size_t(dw) * sh, 0);
    u_.assign(std::size_t(dw / 2) * sh, 0);
    v_.assign(std::size_t(dw / 2) * sh, 0);
    return true;
}

void Stretcher::run(const std::uint8_t* src, std::uint32_t stride, std::uint8_t* dst) {
    const std::uint32_t cw = dw_ / 2;
    // Across: UYVY rows into three planes at the new width.
    for (std::uint32_t y = 0; y < sh_; ++y) {
        const std::uint8_t* row = src + std::size_t(y) * stride;
        std::uint8_t* yo = y_.data() + std::size_t(y) * dw_;
        std::uint8_t* uo = u_.data() + std::size_t(y) * cw;
        std::uint8_t* vo = v_.data() + std::size_t(y) * cw;
        for (std::uint32_t x = 0; x < dw_; ++x)
            yo[x] = apply(hy_[x], row + 1, 2);
        for (std::uint32_t x = 0; x < cw; ++x) {
            uo[x] = apply(hc_[x], row, 4);
            vo[x] = apply(hc_[x], row + 2, 4);
        }
    }
    // Down: the planes into UYVY rows at the new height.
    for (std::uint32_t y = 0; y < dh_; ++y) {
        const Taps& t = vy_[y];
        std::uint8_t* out = dst + std::size_t(y) * dw_ * 2;
        for (std::uint32_t x = 0; x < cw; ++x) {
            out[4 * x] = apply(t, u_.data() + x, cw);
            out[4 * x + 1] = apply(t, y_.data() + 2 * x, dw_);
            out[4 * x + 2] = apply(t, v_.data() + x, cw);
            out[4 * x + 3] = apply(t, y_.data() + 2 * x + 1, dw_);
        }
    }
}

void Retimer::reset(core::Rate out, bool blend) {
    period_ = out.valid() ? std::int64_t(1'000'000'000) * out.den / out.num : 0;
    blend_ = blend;
    have_ = 0;
    w_ = h_ = 0;
    prev_.clear();
    cur_.clear();
    t_prev_ = t_cur_ = gap_ = 0;
}

void Retimer::push(const std::uint8_t* pic, std::uint32_t w, std::uint32_t h, std::int64_t t_ns) {
    const std::size_t bytes = std::size_t(w) * 2 * h;
    if (w != w_ || h != h_) { // a new size: start over
        have_ = 0;
        w_ = w;
        h_ = h;
    }
    prev_.swap(cur_);
    cur_.assign(pic, pic + bytes);
    t_prev_ = t_cur_;
    t_cur_ = t_ns;
    if (have_ > 0)
        gap_ = t_cur_ - t_prev_;
    have_ = std::min(have_ + 1, 2);
}

bool Retimer::at(std::int64_t t_ns, std::vector<std::uint8_t>& out) const {
    if (!have_)
        return false;
    if (!blend_ || have_ < 2 || gap_ <= 0) {
        out = cur_;
        return true;
    }
    // Shown one source frame late, so both neighbours are here.
    const std::int64_t r = t_ns - gap_;
    if (r <= t_prev_) {
        out = prev_;
        return true;
    }
    if (r >= t_cur_) {
        out = cur_;
        return true;
    }
    const int a = int((r - t_prev_) * 256 / gap_); // weight of the newer frame, 0 to 256
    out.resize(cur_.size());
    const std::uint8_t* p = prev_.data();
    const std::uint8_t* c = cur_.data();
    for (std::size_t i = 0; i < cur_.size(); ++i)
        out[i] = static_cast<std::uint8_t>((int(p[i]) * (256 - a) + int(c[i]) * a + 128) >> 8);
    return true;
}

} // namespace playplay::console
