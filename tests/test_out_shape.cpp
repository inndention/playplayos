// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Output shaping: the resampling filters and the frame-rate converter.
#include "check.hpp"
#include "playplay/console/out_shape.hpp"

#include <cstdlib>
#include <vector>

using namespace playplay;
using namespace playplay::console;

namespace {

std::vector<std::uint8_t> uyvy(std::uint32_t w, std::uint32_t h, std::uint8_t y, std::uint8_t u = 128,
                               std::uint8_t v = 128) {
    std::vector<std::uint8_t> p(std::size_t(w) * 2 * h);
    for (std::size_t i = 0; i < p.size(); i += 4) {
        p[i] = u;
        p[i + 1] = y;
        p[i + 2] = v;
        p[i + 3] = y;
    }
    return p;
}

std::uint8_t luma(const std::vector<std::uint8_t>& p, std::uint32_t w, std::uint32_t x, std::uint32_t y) {
    return p[std::size_t(y) * w * 2 + std::size_t(x) * 2 + 1];
}

} // namespace

int main() {
    // Sizes and rates.
    std::uint32_t w = 0, h = 0;
    CHECK(parse_out_size("1920x1080", w, h) && w == 1920 && h == 1080);
    CHECK(!parse_out_size("1921x1080", w, h)); // odd width
    CHECK(!parse_out_size("8x8", w, h) && !parse_out_size("1920*1080", w, h) && !parse_out_size("x1080", w, h));
    CHECK(!parse_out_size("1920x1080 ", w, h));
    core::Rate r{};
    CHECK(parse_out_rate("59.94", r) && r.num == 60000 && r.den == 1001);
    CHECK(parse_out_rate("25", r) && r.num == 25 && r.den == 1);
    CHECK(parse_out_rate("120000/1001", r) && r.num == 120000);
    CHECK(!parse_out_rate("0/1", r) && !parse_out_rate("fast", r) && !parse_out_rate("1/2", r));
    CHECK(known_stretch("lanczos") && known_stretch("bicubic") && !known_stretch("magic"));

    // Every filter's taps add up to exactly one, growing and shrinking.
    for (const auto& f : stretch_filters())
        for (auto [src, dst] : {std::pair{1920u, 1280u}, {720u, 1920u}, {64u, 64u}, {100u, 7u}}) {
            bool ok = true;
            for (const auto& t : Stretcher::taps(src, dst, f)) {
                int sum = 0;
                for (auto x : t.w)
                    sum += x;
                ok = ok && sum == 1 << 14 && t.first + t.w.size() <= src;
            }
            CHECK(ok);
        }

    // A flat picture stays flat through every filter.
    for (const auto& f : stretch_filters()) {
        Stretcher s;
        CHECK(s.setup(64, 36, 100, 50, f));
        const auto in = uyvy(64, 36, 180, 90, 200);
        std::vector<std::uint8_t> out(100 * 2 * 50);
        s.run(in.data(), 64 * 2, out.data());
        bool flat = true;
        for (std::size_t i = 0; i < out.size(); i += 4)
            flat = flat && out[i] == 90 && out[i + 1] == 180 && out[i + 2] == 200 && out[i + 3] == 180;
        CHECK(flat);
    }
    Stretcher bad;
    CHECK(!bad.setup(64, 36, 99, 50, "bicubic") && !bad.setup(64, 36, 100, 50, "fancy"));

    // Doubling with nearest repeats each pixel; same size with bilinear changes nothing.
    {
        std::vector<std::uint8_t> in = uyvy(4, 2, 0);
        for (std::uint32_t x = 0; x < 4; ++x)
            in[std::size_t(x) * 2 + 1] = std::uint8_t(10 + 40 * x);
        Stretcher s;
        CHECK(s.setup(4, 2, 8, 4, "nearest"));
        std::vector<std::uint8_t> out(8 * 2 * 4);
        s.run(in.data(), 8, out.data());
        CHECK_EQ(luma(out, 8, 0, 0), 10);
        CHECK_EQ(luma(out, 8, 1, 0), 10);
        CHECK_EQ(luma(out, 8, 2, 0), 50);
        CHECK_EQ(luma(out, 8, 7, 1), 130);
        Stretcher same;
        CHECK(same.setup(4, 2, 4, 2, "bilinear"));
        std::vector<std::uint8_t> back(4 * 2 * 2);
        same.run(in.data(), 8, back.data());
        CHECK(back == in);
    }

    // An edge: Lanczos is sharper than bilinear (its first step after the
    // edge is bigger) and rings a little; bilinear never overshoots.
    {
        const std::uint32_t sw = 16, dw = 64;
        std::vector<std::uint8_t> in = uyvy(sw, 1, 40);
        for (std::uint32_t x = sw / 2; x < sw; ++x)
            in[std::size_t(x) * 2 + 1] = 200;
        auto run = [&](const char* f) {
            Stretcher s;
            s.setup(sw, 1, dw, 1, f);
            std::vector<std::uint8_t> out(dw * 2);
            s.run(in.data(), sw * 2, out.data());
            return out;
        };
        const auto lin = run("bilinear"), lan = run("lanczos");
        int lin_min = 255, lan_min = 255;
        for (std::uint32_t x = 0; x < dw; ++x) {
            lin_min = std::min<int>(lin_min, luma(lin, dw, x, 0));
            lan_min = std::min<int>(lan_min, luma(lan, dw, x, 0));
        }
        CHECK(lin_min >= 40 && lan_min < 40); // ringing below the dark side
        CHECK(luma(lan, dw, dw / 2 + 1, 0) > luma(lin, dw, dw / 2 + 1, 0));
    }

    // The rate converter: blending mixes the two neighbours by time.
    {
        Retimer rt;
        rt.reset({50, 1}, true);
        CHECK(!rt.ready());
        const auto a = uyvy(4, 2, 0), b = uyvy(4, 2, 200);
        const std::int64_t ms = 1'000'000;
        rt.push(a.data(), 4, 2, 0);
        CHECK(rt.ready() && rt.period_ns() == 20 * ms);
        std::vector<std::uint8_t> out;
        CHECK(rt.at(5 * ms, out) && out == a);
        rt.push(b.data(), 4, 2, 40 * ms); // one source frame every 40 ms (25 a second)
        CHECK(rt.at(40 * ms, out) && out[1] == 0);    // shown a frame late: still the first
        CHECK(rt.at(60 * ms, out) && out[1] == 100);  // half way
        CHECK(rt.at(80 * ms, out) && out[1] == 200);  // the second
        Retimer rep;
        rep.reset({50, 1}, false);
        rep.push(a.data(), 4, 2, 0);
        rep.push(b.data(), 4, 2, 40 * ms);
        CHECK(rep.at(60 * ms, out) && out[1] == 200); // repeat: the newest whole frame
        rt.push(uyvy(8, 2, 50).data(), 8, 2, 80 * ms); // a new size starts over
        CHECK(rt.at(100 * ms, out) && out.size() == 8 * 2 * 2 && out[1] == 50);
    }
    // Presets and their labels.
    CHECK(shape_presets().size() >= 4 && shape_presets()[0].size.empty() && shape_presets()[0].rate.empty());
    for (const auto& p : shape_presets()) {
        std::uint32_t pw = 0, ph = 0;
        core::Rate pr{};
        CHECK(p.size.empty() || parse_out_size(p.size, pw, ph));
        CHECK(p.rate.empty() || parse_out_rate(p.rate, pr));
        CHECK(known_stretch(p.stretch));
    }
    CHECK(shape_label("", "bicubic", "", "blend") == "as it comes");
    CHECK(shape_label("1920x1080", "lanczos", "", "blend") == "1920x1080 lanczos");
    CHECK(shape_label("1920x1080", "bicubic", "59.94", "blend") == "1920x1080 bicubic, 59.94 blended");
    CHECK(shape_label("", "bicubic", "50", "repeat") == "50 repeated");
    CHECK_DONE();
}
