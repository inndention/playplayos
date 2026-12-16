// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Pixel maths and picture nodes: known BT.709 values, keying, dissolves,
// wipes, bars, text, PNG, tickers and templates.
#include "check.hpp"
#include "playplay/core/counters.hpp"
#include "playplay/gfx/image.hpp"
#include "playplay/gfx/layer.hpp"
#include "playplay/gfx/nodes.hpp"
#include "playplay/gfx/pixels.hpp"

#include <cstdlib>
#include <cstring>
#include <string>
#include <unistd.h>

using namespace playplay;
using namespace playplay::gfx;
using core::FieldOrder;
using core::FrameDesc;
using core::PixelFormat;

namespace {

constexpr std::uint32_t W = 320, H = 180;
FrameDesc video_desc() { return {W, H, PixelFormat::UYVY}; }
FrameDesc bgra_desc() { return {W, H, PixelFormat::BGRA8}; }

const std::uint8_t* px(const core::Frame& f, std::uint32_t x, std::uint32_t y) {
    return reinterpret_cast<const std::uint8_t*>(f.data) + std::size_t(y) * f.stride + x * 2;
}
std::uint8_t luma(const core::Frame& f, std::uint32_t x, std::uint32_t y) { return px(f, x, y)[1]; }
bool near(int a, int b, int tol = 1) { return std::abs(a - b) <= tol; }

void ycbcr_values() {
    const YCbCr w = to_ycbcr709(255, 255, 255), k = to_ycbcr709(0, 0, 0);
    CHECK_EQ(w.y, 235);
    CHECK_EQ(w.cb, 128);
    CHECK_EQ(w.cr, 128);
    CHECK_EQ(k.y, 16);
    const YCbCr r = to_ycbcr709(191, 0, 0); // 75% red: 51, 109, 212 in BT.709
    CHECK(near(r.y, 51));
    CHECK(near(r.cb, 109));
    CHECK(near(r.cr, 212));
    const YCbCr b = to_ycbcr709(0, 0, 255); // 100% blue: 32, 240, 118
    CHECK(near(b.y, 32));
    CHECK(near(b.cb, 240));
    CHECK(near(b.cr, 118));
}

void bars() {
    core::FramePool vp(video_desc(), 2);
    BarsSource bars("bars", vp);
    core::FrameRef a, b;
    bars.process({0, core::rates::ntsc_29_97, 0}, nullptr, 0, a);
    bars.process({1, core::rates::ntsc_29_97, 0}, nullptr, 0, b);
    CHECK(a && a.get() == b.get()); // drawn once, handed out every tick
    CHECK(near(luma(*a, 4, 4), 180));                     // 75% white
    CHECK(near(luma(*a, W * 13 / 14, 4), 28));            // 75% blue bar
    CHECK(near(luma(*a, W * 13 / 14, H / 2), 28));        // still blue lower down the bar
    CHECK(near(luma(*a, W / 7 + 4, H * 7 / 10), 16));     // reverse bars: black between
}

void keying() {
    core::FramePool vp(video_desc(), 3), kp(bgra_desc(), 2);
    core::FrameRef v = vp.acquire(), k = kp.acquire(), d = vp.acquire();
    fill_uyvy(*v, to_ycbcr709(0, 0, 0));
    clear_bgra(*k);
    fill_rect_bgra(*k, {0, 0, 64, 64}, {255, 255, 255, 255});
    fill_rect_bgra(*k, {64, 0, 64, 64}, {255, 255, 255, 128});
    k->active = coverage_bgra(*k);
    CHECK(k->active == (core::Rect{0, 0, 128, 64}));
    key_bgra_over_uyvy(*v, *k, 255, *d);
    CHECK_EQ(luma(*d, 10, 10), 235);           // opaque white
    CHECK(near(luma(*d, 90, 10), 126, 1));     // half white over black
    CHECK_EQ(luma(*d, 200, 100), 16);          // outside the key: video untouched
    CHECK_EQ(px(*d, 10, 10)[0], 128);          // white has no chroma
    key_bgra_over_uyvy(*v, *k, 0, *d);         // opacity 0: video only
    CHECK_EQ(luma(*d, 10, 10), 16);
    key_bgra_over_uyvy(*v, *k, 128, *d);       // half opacity of opaque white
    CHECK(near(luma(*d, 10, 10), 126, 1));
    // Coloured key: opaque 75% red should land on the bars' red values.
    clear_bgra(*k);
    fill_rect_bgra(*k, {0, 0, W, H}, {191, 0, 0, 255});
    k->active = coverage_bgra(*k);
    key_bgra_over_uyvy(*v, *k, 255, *d);
    CHECK(near(px(*d, 20, 20)[1], 51));
    CHECK(near(px(*d, 20, 20)[0], 109));
    CHECK(near(px(*d, 20, 20)[2], 212));
}

void dissolve_and_wipe() {
    core::FramePool vp(video_desc(), 3);
    core::FrameRef a = vp.acquire(), b = vp.acquire(), d = vp.acquire();
    fill_uyvy(*a, to_ycbcr709(0, 0, 0));
    fill_uyvy(*b, to_ycbcr709(255, 255, 255));
    dissolve_uyvy(*a, *b, 0, *d);
    CHECK_EQ(luma(*d, 5, 5), 16);
    dissolve_uyvy(*a, *b, 256, *d);
    CHECK_EQ(luma(*d, 5, 5), 235);
    dissolve_uyvy(*a, *b, 128, *d);
    CHECK(near(luma(*d, 5, 5), 125, 1));
    wipe_uyvy(*a, *b, 0, 0, *d);
    CHECK_EQ(luma(*d, 0, 5), 16);
    CHECK_EQ(luma(*d, W - 1, 5), 16);
    wipe_uyvy(*a, *b, 65536, 0, *d);
    CHECK_EQ(luma(*d, 0, 5), 235);
    CHECK_EQ(luma(*d, W - 1, 5), 235);
    wipe_uyvy(*a, *b, 32768, 0, *d);
    CHECK_EQ(luma(*d, 10, 5), 235); // left of the edge shows b
    CHECK_EQ(luma(*d, W - 10, 5), 16);
    wipe_uyvy(*a, *b, 32768, 32, *d); // soft edge: a ramp around the middle
    CHECK(luma(*d, W / 2, 5) > 16 && luma(*d, W / 2, 5) < 235);
}

void bgra_conversion() {
    core::FramePool vp(video_desc(), 1), kp(bgra_desc(), 1);
    core::FrameRef v = vp.acquire(), k = kp.acquire();
    clear_bgra(*k);
    fill_rect_bgra(*k, {0, 0, W, H}, {0, 0, 255, 255});
    bgra_to_uyvy(*k, *v);
    CHECK(near(px(*v, 8, 8)[1], 32));
    CHECK(near(px(*v, 8, 8)[0], 240));
    CHECK(near(px(*v, 8, 8)[2], 118));
}

void keyer_node() {
    core::FramePool vp(video_desc(), 4), kp(bgra_desc(), 2);
    core::FrameRef v = vp.acquire(), k = kp.acquire();
    fill_uyvy(*v, to_ycbcr709(0, 0, 0));
    clear_bgra(*k);
    fill_rect_bgra(*k, {0, 0, 32, 32}, {255, 255, 255, 255});
    k->active = coverage_bgra(*k);
    DownstreamKeyer dsk("dsk", vp);
    core::FrameRef in[2] = {v, k}, out;
    const auto passes = core::counters().composite_passes.load();
    dsk.process({0, core::rates::ntsc_29_97, 0}, in, 2, out);
    CHECK(out.get() == v.get()); // off: the video itself
    CHECK_EQ(core::counters().composite_passes.load(), passes);
    dsk.cut_on();
    dsk.process({1, core::rates::ntsc_29_97, 0}, in, 2, out);
    CHECK(out.get() != v.get());
    CHECK_EQ(luma(*out, 4, 4), 235);
    CHECK(dsk.on_air());
    dsk.mix_off(4);
    for (int i = 0; i < 4; ++i)
        dsk.process({2 + i, core::rates::ntsc_29_97, 0}, in, 2, out);
    CHECK(out.get() == v.get());
    CHECK(!dsk.on_air());
}

void mixer_node() {
    core::FramePool vp(video_desc(), 6);
    core::FrameRef a = vp.acquire(), b = vp.acquire();
    fill_uyvy(*a, to_ycbcr709(0, 0, 0));
    fill_uyvy(*b, to_ycbcr709(255, 255, 255));
    Mixer mix("mix", vp);
    core::FrameRef in[2] = {a, b}, out;
    mix.process({0, core::rates::ntsc_29_97, 0}, in, 2, out);
    CHECK(out.get() == a.get());
    mix.take(Transition::Cut, 0);
    mix.process({1, core::rates::ntsc_29_97, 0}, in, 2, out);
    CHECK(out.get() == b.get());
    CHECK_EQ(mix.program(), 1u);
    mix.take(Transition::Dissolve, 10);
    int mixed = 0;
    std::uint8_t last = 255;
    bool falling = true;
    for (int i = 0; i < 10; ++i) {
        mix.process({2 + i, core::rates::ntsc_29_97, 0}, in, 2, out);
        if (out.get() != a.get() && out.get() != b.get()) {
            ++mixed;
            falling = falling && luma(*out, 3, 3) <= last;
            last = luma(*out, 3, 3);
        }
    }
    CHECK_EQ(mixed, 9);
    CHECK(falling);
    CHECK(out.get() == a.get());
    CHECK_EQ(mix.program(), 0u);
    CHECK(!mix.in_transition());
    mix.take(Transition::Wipe, 4);
    for (int i = 0; i < 4; ++i)
        mix.process({20 + i, core::rates::ntsc_29_97, 0}, in, 2, out);
    CHECK(out.get() == b.get());
}

void text_png_ticker_template() {
    const std::string font = default_font_path();
    if (font.empty()) {
        std::puts("no font installed: skipping text checks");
        return;
    }
    TextRenderer tr(font, 32);
    CHECK(tr.ok());
    CHECK(tr.measure("PlayPlay") > 60);
    CHECK(tr.measure("PlayPlay OS") > tr.measure("PlayPlay"));

    core::FramePool kp(bgra_desc(), 4);
    {
        core::FrameRef k = kp.acquire();
        clear_bgra(*k);
        tr.draw(*k, 10, 50, "PlayPlay", {255, 255, 255, 255});
        const core::Rect c = coverage_bgra(*k);
        CHECK(!c.empty() && c.x >= 10 && c.y < 50 && c.y + c.h <= 60);

        char path[] = "/tmp/pp-gfx-XXXXXX.png";
        const int fd = mkstemps(path, 4);
        CHECK(fd >= 0);
        close(fd);
        std::string err;
        CHECK(save_png(path, *k, &err));
        const Image img = load_png(path, &err);
        CHECK_EQ(img.width, W);
        CHECK_EQ(img.height, H);
        int diff = 0;
        for (std::uint32_t y = 0; y < H; ++y)
            for (std::uint32_t x = 0; x < W * 4; ++x)
                diff = std::max(diff, std::abs(int(img.row(y)[x]) -
                                               int(reinterpret_cast<std::uint8_t*>(k->data)[y * k->stride + x])));
        CHECK(diff <= 2); // premultiply round trip
        unlink(path);
    }

    Ticker::Style st;
    st.band_y = 140;
    st.band_h = 40;
    st.speed = 5;
    Ticker tick("crawl", kp, st);
    core::FrameRef out;
    tick.process({0, core::rates::ntsc_29_97, 0}, nullptr, 0, out);
    CHECK(!out); // nothing to crawl yet
    CHECK(tick.set_text("Breaking: PlayPlay OS ticker test"));
    tick.process({100, core::rates::ntsc_29_97, 0}, nullptr, 0, out);
    CHECK(out && out->active == (core::Rect{0, 140, W, 40}));
    tick.process({110, core::rates::ntsc_29_97, 0}, nullptr, 0, out);
    // After 10 frames at 5 px the crawl has come in 50 px from the right.
    const auto* r = reinterpret_cast<const std::uint8_t*>(out->data) + 150 * out->stride;
    CHECK_EQ(r[(W - 51) * 4 + 3], 0);
    CHECK(r[(W - 49) * 4 + 3] > 0);
    out.reset();

    GraphicLayer layer(kp);
    Template lt = Template::lower_third(W, H, font);
    lt.set("name", "Shawn");
    lt.set("title", "PlayPlay OS");
    CHECK(lt.render(layer));
    CHECK(!lt.render(layer)); // nothing changed
    lt.set("title", "PlayPlay OS");
    CHECK(!lt.render(layer)); // same value: still nothing changed
    const core::FrameRef& cur = layer.current();
    CHECK(cur && !cur->active.empty() && cur->active.y >= H * 3 / 4);
    lt.set("name", "Someone else");
    CHECK(lt.render(layer));
    CHECK(layer.current().get() != nullptr);
}

} // namespace

void scaling() {
    // A 4x2 picture: left half white, right half clear.
    Image src(4, 2);
    for (std::uint32_t y = 0; y < 2; ++y)
        for (std::uint32_t x = 0; x < 2; ++x)
            for (int c = 0; c < 4; ++c)
                src.row(y)[x * 4 + std::uint32_t(c)] = 255;
    // Shrinking averages: one pixel per half.
    const Image half = scale_image(src, 2, 1);
    CHECK(half.width == 2 && half.height == 1);
    CHECK(half.row(0)[3] == 255 && half.row(0)[2] == 255);
    CHECK(half.row(0)[7] == 0);
    // One pixel is the average of everything.
    const Image one = scale_image(src, 1, 1);
    CHECK(one.row(0)[3] >= 127 && one.row(0)[3] <= 128);
    // Growing keeps the ends and blends the middle.
    const Image big = scale_image(src, 16, 8);
    CHECK(big.row(4)[3] == 255);             // far left
    CHECK(big.row(4)[15 * 4 + 3] == 0);      // far right
    const unsigned m = big.row(4)[8 * 4 + 3]; // the edge between them
    CHECK(m > 0 && m < 255);
    for (std::uint32_t x = 0; x < 16; ++x) // premultiplied stays valid
        CHECK(big.row(2)[x * 4] <= big.row(2)[x * 4 + 3]);
    CHECK(scale_image(src, 0, 3).width == 0);
    // Cover: a wide picture on a square keeps the middle.
    Image wide(8, 2);
    for (std::uint32_t y = 0; y < 2; ++y)
        for (std::uint32_t x = 0; x < 8; ++x)
            wide.row(y)[x * 4 + 3] = (x >= 3 && x <= 4) ? 255 : 0;
    const Image sq = cover_image(wide, 4, 4);
    CHECK(sq.width == 4 && sq.height == 4);
    CHECK(sq.row(2)[1 * 4 + 3] > 200 && sq.row(2)[2 * 4 + 3] > 200);
    // Faded drawing.
    std::vector<std::uint8_t> buf(4 * 4 * 4, 0);
    Frame f;
    f.desc = {4, 4, PixelFormat::BGRA8};
    f.data = reinterpret_cast<std::byte*>(buf.data());
    f.stride = 16;
    draw_image(f, half, 0, 0, 128);
    CHECK(buf[3] >= 127 && buf[3] <= 129);
}

int main() {
    scaling();
    ycbcr_values();
    bars();
    keying();
    dissolve_and_wipe();
    bgra_conversion();
    keyer_node();
    mixer_node();
    text_png_ticker_template();
    CHECK_DONE();
}
