// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Multiviewer builder: layout checks, JSON, presets, the layout book, stills
// and drawing tiles with tally.
#include "check.hpp"
#include "playplay/console/io.hpp"
#include "playplay/console/mv_build.hpp"
#include "playplay/core/frame_pool.hpp"
#include "playplay/gfx/pixels.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>

using namespace playplay;
using namespace playplay::console;

namespace {

std::string temp_dir() {
    char tmpl[] = "/tmp/pp-mv-XXXXXX";
    const char* d = ::mkdtemp(tmpl);
    return d ? d : "";
}

struct Px {
    std::uint8_t b, g, r;
};
Px at(const core::Frame& f, std::uint32_t x, std::uint32_t y) {
    const auto* p = reinterpret_cast<const std::uint8_t*>(f.data) + std::size_t(y) * f.stride + std::size_t(x) * 4;
    return {p[0], p[1], p[2]};
}

/// A feed with two coloured inputs: input 1 red (on air), input 2 blue (in preview).
struct TestFeed final : MvFeed {
    core::FrameRef red, blue;
    MvStill still_;
    bool have_still = false;
    std::int64_t now = 1'700'000'000'000;
    const core::FrameRef* frame(const std::string& s) const noexcept override {
        if (s == "input:1" || s == "program")
            return &red;
        if (s == "input:2" || s == "preview")
            return &blue;
        return nullptr;
    }
    const MvStill* still(const std::string& box) const noexcept override {
        return have_still && box == "Studio B" ? &still_ : nullptr;
    }
    int tally(const std::string& s) const noexcept override {
        return s == "input:1" || s == "program" ? 2 : s == "input:2" || s == "preview" ? 1 : 0;
    }
    std::string name(const std::string& s) const override { return s; }
    std::int64_t now_ms() const noexcept override { return now; }
};

} // namespace

int main() {
    // ---- names, sources and checks
    CHECK(mv_name_ok("Studio wall"));
    CHECK(!mv_name_ok(" lead"));
    CHECK(!mv_name_ok("a/b"));
    CHECK(!mv_name_ok(std::string(41, 'a')));
    CHECK(mv_source_ok("program") && mv_source_ok("preview") && mv_source_ok("clock") && mv_source_ok("empty"));
    CHECK(mv_source_ok("input:1") && mv_source_ok("input:64"));
    CHECK(!mv_source_ok("input:0") && !mv_source_ok("input:65") && !mv_source_ok("input:x"));
    CHECK(mv_source_ok("link:Studio B") && !mv_source_ok("link:") && !mv_source_ok("link:a/b"));
    CHECK(!mv_source_ok("multiview:1"));

    MvLayout l{"Wall", 0, 2, 2, {}, true, true};
    std::string why;
    CHECK(!mv_check(l, &why) && why.find("at least one") != std::string::npos);
    l.tiles = {{"input:1", "", 0, 0, 1, 1}, {"input:2", "", 1, 0, 1, 1}, {"clock", "", 0, 1, 2, 1}};
    CHECK(mv_check(l, &why));
    MvLayout bad = l;
    bad.tiles[2].w = 3;
    CHECK(!mv_check(bad, &why) && why.find("doesn't fit") != std::string::npos);
    bad = l;
    bad.tiles.push_back({"program", "", 1, 1, 1, 1});
    CHECK(!mv_check(bad, &why) && why.find("overlaps") != std::string::npos);
    bad = l;
    bad.cols = 9;
    CHECK(!mv_check(bad, &why));
    bad = l;
    bad.tiles[0].source = "nonsense";
    CHECK(!mv_check(bad, &why) && why.find("isn't a source") != std::string::npos);

    // ---- JSON round trip
    l.tiles[0].label = "Cam 1";
    l.slot = 3;
    auto back = mv_from_json(mv_to_json(l), &why);
    CHECK(back && *back == l);
    CHECK(!mv_from_json(json::Value("nope"), &why));

    // ---- presets: all valid; inputs past the count are empty
    for (std::uint32_t inputs : {0u, 2u, 6u, 12u}) {
        const auto ps = mv_presets(inputs);
        CHECK(ps.size() == 5);
        for (const MvLayout& p : ps) {
            CHECK(mv_check(p, &why));
            for (const MvTile& t : p.tiles)
                if (t.source.rfind("input:", 0) == 0)
                    CHECK(std::atoi(t.source.c_str() + 6) <= int(inputs));
        }
    }

    // ---- the book: slots, replace keeps slot, reload, remove
    const std::string dir = temp_dir();
    CHECK(!dir.empty());
    const std::string path = dir + "/multiviews.json";
    {
        MvBook book(path);
        CHECK(book.load());
        CHECK(book.layouts().empty());
        MvLayout a = l;
        a.slot = 9; // ignored: the book picks the slot
        CHECK(book.put(a));
        MvLayout b = mv_presets(4)[0];
        b.name = "Quad";
        CHECK(book.put(b));
        CHECK(book.find("wall") && book.find("wall")->slot == 1);
        CHECK(book.find("Quad")->slot == 2);
        a.tiles[1].source = "preview";
        CHECK(book.put(a));
        CHECK(book.find("Wall")->slot == 1 && book.find("Wall")->tiles[1].source == "preview");
        CHECK(book.by_slot(2) && book.by_slot(2)->name == "Quad");
        CHECK(!book.put(bad, &why));
    }
    {
        struct stat stt{};
        CHECK(::stat(path.c_str(), &stt) == 0 && (stt.st_mode & 077) == 0);
        MvBook book(path);
        CHECK(book.load());
        CHECK(book.layouts().size() == 2);
        CHECK(book.remove("WALL"));
        CHECK(!book.remove("Wall"));
        MvLayout c = l;
        c.name = "Third";
        CHECK(book.put(c));
        CHECK(book.find("Third")->slot == 1); // the freed slot is used again
        for (int i = 0; i < 20; ++i) {
            MvLayout d = l;
            d.name = "More " + std::to_string(i);
            const bool ok = book.put(d, &why);
            CHECK(ok == (i < 14));
        }
        CHECK(why.find("remove one") != std::string::npos);
    }
    {
        std::ofstream(path) << "not json";
        MvBook book(path);
        CHECK(!book.load(&why));
    }
    std::remove(path.c_str());
    ::rmdir(dir.c_str());

    // ---- base64 and stills
    {
        const std::uint8_t raw[] = {0, 1, 2, 250, 251, 252, 7};
        for (std::size_t n = 0; n <= sizeof raw; ++n) {
            const auto b = mv_unbase64(mv_base64(raw, n));
            CHECK(b && b->size() == n && std::memcmp(b->data(), raw, n) == 0);
        }
        CHECK(!mv_unbase64("abc"));
        CHECK(!mv_unbase64("ab$="));
        CHECK(!mv_unbase64("a=bc"));
    }
    core::FrameDesc bd;
    bd.width = 640;
    bd.height = 360;
    bd.format = core::PixelFormat::BGRA8;
    core::FramePool bp(bd, 4);
    TestFeed feed;
    feed.red = bp.acquire();
    feed.blue = bp.acquire();
    gfx::fill_rect_bgra(*feed.red, {0, 0, 640, 360}, {200, 0, 0, 255});
    gfx::fill_rect_bgra(*feed.blue, {0, 0, 640, 360}, {0, 0, 200, 255});
    {
        const json::Value s = mv_still_json(*feed.red);
        CHECK(s["width"].as_int() == 256 && s["height"].as_int() == 144);
        auto st = mv_still_from_json(s);
        CHECK(st && st->bgr.size() == 256u * 144u * 3u);
        CHECK(st && st->bgr[2] == 200 && st->bgr[0] == 0);
        json::Value broken = s;
        broken["width"] = 300;
        CHECK(!mv_still_from_json(broken));
        // A UYVY picture comes out as BGR too.
        core::FrameDesc ud = bd;
        ud.format = core::PixelFormat::UYVY;
        core::FramePool up(ud, 1);
        core::FrameRef u = up.acquire();
        gfx::bgra_to_uyvy(*feed.blue, *u);
        auto us = mv_still_from_json(mv_still_json(*u, 64, 64));
        CHECK(us && us->width == 64 && us->height == 36);
        CHECK(us && us->bgr[0] > 150 && us->bgr[2] < 60);
        feed.still_ = *st;
        feed.still_.at_ms = feed.now;
        feed.have_still = true;
    }

    // ---- drawing: tiles in their cells with tally
    core::FrameDesc od;
    od.width = 800;
    od.height = 400;
    od.format = core::PixelFormat::BGRA8;
    core::FramePool op(od, 1);
    core::FrameRef out = op.acquire();
    MvRenderer r;
    MvLayout w{"Wall", 1, 2, 2, {}, true, true};
    w.tiles = {{"input:1", "", 0, 0, 1, 1}, {"input:2", "", 1, 0, 1, 1}, {"link:Studio B", "", 0, 1, 1, 1}, {"empty", "", 1, 1, 1, 1}};
    r.draw(w, feed, *out);
    {
        const Px a = at(*out, 200, 80), b = at(*out, 600, 80);
        CHECK(a.r > 150 && a.b < 60); // input 1, red
        CHECK(b.b > 150 && b.r < 60); // input 2, blue
        const Px edge_a = at(*out, 3, 100), edge_b = at(*out, 403, 100);
        CHECK(edge_a.r > 180 && edge_a.g < 80);  // red tally frame
        CHECK(edge_b.g > 150 && edge_b.r < 80);  // green tally frame
        CHECK(at(*out, 200, 280).r > 150);        // the linked box's still (red)
        const Px e = at(*out, 600, 280);
        CHECK(e.r < 20 && e.g < 20 && e.b < 20); // empty: black
    }
    // Without its still a linked tile stays black with an orange bar.
    feed.have_still = false;
    r.draw(w, feed, *out);
    CHECK(at(*out, 200, 250).r < 20);
    // Tally off: no coloured frame.
    w.tally = false;
    r.draw(w, feed, *out);
    CHECK(at(*out, 3, 100).r < 40);

    // ---- render for outputs: UYVY at the program's size, held between frames
    core::FrameDesc pd;
    pd.width = 1280;
    pd.height = 720;
    pd.format = core::PixelFormat::UYVY;
    const core::FrameRef* f1 = r.render(w, feed, pd, 10, 2);
    CHECK(f1 && *f1 && (*f1)->desc.format == core::PixelFormat::UYVY && (*f1)->desc.width == 1280);
    Frame* first = f1 ? f1->get() : nullptr;
    const core::FrameRef* f2 = r.render(w, feed, pd, 11, 2);
    CHECK(f2 && f2->get() == first); // held
    const core::FrameRef* f3 = r.render(w, feed, pd, 12, 2);
    CHECK(f3 && f3->get() != nullptr);

    // ---- outputs can name a layout
    CHECK(output_source_code("multiview:1") == kSourceMultiview(1));
    CHECK(output_source_code("multiview:16") == kSourceMultiview(16));
    CHECK(output_source_code("multiview:17") == kSourceNone);
    CHECK(output_source_code("multiview:0") == kSourceNone);
    CHECK(output_source_code("multiview:") == kSourceNone);
    CHECK(kSourceMultiview(1) < kSourceNone);

    CHECK_DONE();
}
