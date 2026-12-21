// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The operator console without a screen: switching, tally, scaling, keys and
// the web control's request handling.
#include "check.hpp"
#include "loopback.hpp"
#include "playplay/cast/discover.hpp"
#include "playplay/console/brand.hpp"
#include "playplay/console/cast_hub.hpp"
#include "playplay/console/console.hpp"
#include "playplay/console/desktop.hpp"
#include "playplay/console/io.hpp"
#include "playplay/console/links.hpp"
#include "playplay/edit/project.hpp"
#include "playplay/mesh/mesh.hpp"
#include "playplay/spot/spot.hpp"
#include "playplay/show/render.hpp"
#include "playplay/show/wav.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <sys/stat.h>
#include <unistd.h>
#include <linux/input-event-codes.h>
#include <string>
#include <thread>

using namespace playplay;
using namespace playplay::console;

namespace {

std::string req(const std::string& method, const std::string& target, bool header = true) {
    std::string r = method + " " + target + " HTTP/1.1\r\nHost: localhost\r\n";
    if (header)
        r += "X-PlayPlay: 1\r\n";
    return r + "\r\n";
}

// A made-up mesh token for the Files test's loopback node.
const std::string kFilesTestToken = "files-test-token-0123456789";

int status(const std::string& resp) { return std::atoi(resp.c_str() + 9); }

// Click the middle of a named place on the desktop. False if it isn't there.
bool click(Desktop& d, const std::string& name) {
    const auto r = d.find(name);
    if (!r)
        return false;
    d.pointer_move(std::int32_t(r->x + r->w / 2), std::int32_t(r->y + r->h / 2));
    d.pointer_button(true);
    d.pointer_button(false);
    return true;
}

void press(Desktop& d, int code, bool ctrl = false) {
    KeyPress k;
    k.code = code;
    k.ctrl = ctrl;
    d.key(k);
}

// Type text the way a US keyboard would.
void type(Desktop& d, const std::string& text) {
    struct Row {
        int first;
        const char* plain;
        const char* shifted;
    };
    static const Row rows[] = {
        {KEY_1, "1234567890-=", "!@#$%^&*()_+"},
        {KEY_Q, "qwertyuiop[]", "QWERTYUIOP{}"},
        {KEY_A, "asdfghjkl;'`", "ASDFGHJKL:\"~"},
        {KEY_BACKSLASH, "\\zxcvbnm,./", "|ZXCVBNM<>?"},
    };
    for (char ch : text) {
        KeyPress k;
        for (const Row& r : rows) {
            if (const char* at = std::strchr(r.plain, ch); at && ch) {
                k.code = r.first + int(at - r.plain);
                break;
            }
            if (const char* at = std::strchr(r.shifted, ch); at && ch) {
                k.code = r.first + int(at - r.shifted);
                k.shift = true;
                break;
            }
        }
        if (ch == ' ')
            k.code = KEY_SPACE;
        CHECK(k.code != 0);
        d.key(k);
    }
}

WindowInfo info(const Desktop& d, App a) {
    for (const WindowInfo& w : d.windows())
        if (w.app == a)
            return w;
    return {App::Health, {}, true, false, false};
}

bool has(const Desktop& d, App a) {
    for (const WindowInfo& w : d.windows())
        if (w.app == a)
            return true;
    return false;
}

void run(Switcher& sw, std::int64_t& i, int n) {
    for (int k = 0; k < n; ++k)
        sw.tick(i++);
}

} // namespace

void brand() {
    using playplay::console::Brand;
    using playplay::console::BrandIcon;
    // The Titanium artwork, found in the source tree in a build.
    CHECK(!playplay::console::brand_dir().empty());
    Brand& b = Brand::get();
    CHECK(b.available());
    const auto* logo = b.logo(20);
    CHECK(logo && logo->height == 20 && logo->width == 138); // 1380 x 200
    CHECK(b.logo(20) == logo);                                // kept, not redone
    const auto* wall = b.wallpaper(640, 300);
    CHECK(wall && wall->width == 640 && wall->height == 300);
    for (BrandIcon i : {BrandIcon::Automation, BrandIcon::Edit, BrandIcon::Encode, BrandIcon::Monitor, BrandIcon::Audio}) {
        const auto* ic = b.icon(i, 24);
        CHECK(ic && ic->width == 24 && ic->height == 24);
    }
    CHECK(!b.icon(BrandIcon::Count, 24));
    CHECK(playplay::console::kBrandAccent.r == 0xFF && playplay::console::kBrandAccent.g == 0x73 &&
          playplay::console::kBrandAccent.b == 0x00);
}

int main() {
    brand();
    // Switching and tally.
    SwitcherConfig cfg;
    cfg.width = 320;
    cfg.height = 180;
    cfg.browser = false;
    Switcher sw(cfg);
    std::string err;
    CHECK(sw.build(&err));
    if (!err.empty())
        std::fprintf(stderr, "%s\n", err.c_str());
    std::int64_t i = 0;
    run(sw, i, 3);
    State st = sw.state();
    CHECK_EQ(st.sources.size(), std::size_t{3});
    CHECK_EQ(st.program, 0u);
    CHECK_EQ(st.preview, 2u);
    CHECK(sw.program());
    CHECK(sw.preview());

    sw.apply({Op::Preview, 1, {}, {}});
    run(sw, i, 1);
    CHECK_EQ(sw.state().preview, 1u);
    sw.apply({Op::Cut, 0, {}, {}});
    run(sw, i, 1);
    st = sw.state();
    CHECK_EQ(st.program, 1u);
    CHECK_EQ(st.preview, 0u);

    sw.apply({Op::Auto, 0, {}, {}});
    run(sw, i, 2);
    CHECK(sw.state().in_transition);
    run(sw, i, 40);
    st = sw.state();
    CHECK(!st.in_transition);
    CHECK_EQ(st.program, 0u);
    CHECK_EQ(st.preview, 1u);

    sw.apply({Op::SetLowerThird, 0, "Jane Doe", "Reporter"});
    sw.apply({Op::LowerThird, 0, {}, {}});
    sw.apply({Op::SetCrawl, 0, "Weather alert", {}});
    sw.apply({Op::Crawl, 0, {}, {}});
    run(sw, i, 15);
    st = sw.state();
    CHECK(st.lower_third);
    CHECK(st.crawl);
    CHECK(st.l3_name == "Jane Doe");
    CHECK(st.crawl_text == "Weather alert");
    CHECK(sw.program());
    CHECK_EQ(st.frames, static_cast<std::uint64_t>(i));

    // The CG channel: load a graphic, take it in, see it on program, take it out.
    {
        auto copy_program = [&] {
            const core::Frame& f = *sw.program();
            const auto* b = reinterpret_cast<const unsigned char*>(f.data);
            return std::vector<unsigned char>(b, b + std::size_t(f.stride) * f.desc.height);
        };
        const auto before = copy_program();
        const std::string g = R"({"playplay_cg":1,"name":"Full","width":320,"height":180,
            "elements":[{"kind":"box","x":0,"y":0,"w":320,"h":180,"fill":"#ffffff","in":{"move":"cut"},"out":{"move":"cut"}}]})";
        sw.apply({Op::CgLoad, 0, g, {}});
        sw.apply({Op::CgIn, 0, {}, {}});
        bool on = false;
        for (int k = 0; k < 200 && !on; ++k) {
            run(sw, i, 1);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            on = sw.state().cg_phase == "on" && copy_program() != before;
        }
        CHECK(on);
        CHECK(sw.state().cg_name == "Full");
        sw.apply({Op::CgOut, 0, {}, {}});
        bool off = false;
        for (int k = 0; k < 200 && !off; ++k) {
            run(sw, i, 1);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            off = sw.state().cg_phase == "off";
        }
        CHECK(off);
        // A broken graphic is refused and changes nothing.
        sw.apply({Op::CgLoad, 0, "{not json", {}});
        run(sw, i, 1);
        CHECK(sw.state().cg_name == "Full");
    }

    // A preview past the last source is ignored.
    sw.apply({Op::Preview, 9, {}, {}});
    run(sw, i, 1);
    CHECK_EQ(sw.state().preview, 1u);

    // Scaling: a 320x180 frame into a 4:3 box letterboxes top and bottom.
    core::FrameDesc d{};
    d.width = 160;
    d.height = 120;
    d.format = core::PixelFormat::BGRA8;
    core::FramePool pool(d, 1);
    FrameRef screen = pool.acquire();
    CHECK(screen);
    std::memset(screen->data, 0x55, core::frame_bytes(d));
    blit_scaled(*sw.program(), *screen, core::Rect{0, 0, 160, 120});
    const auto* top = reinterpret_cast<const std::uint8_t*>(screen->data);
    CHECK_EQ(top[3], 255); // opaque
    CHECK_EQ(top[0], 0);   // letterbox bar is black
    const auto* mid = top + static_cast<std::size_t>(60) * screen->stride + 80 * 4;
    CHECK_EQ(mid[3], 255);

    // Keys.
    Command c;
    CHECK(command_for_key(KEY_2, c) && c.op == Op::Preview && c.value == 1);
    CHECK(command_for_key(KEY_SPACE, c) && c.op == Op::Cut);
    CHECK(command_for_key(KEY_A, c) && c.op == Op::Auto);
    CHECK(command_for_key(KEY_W, c) && c.op == Op::Wipe);
    CHECK(command_for_key(KEY_L, c) && c.op == Op::LowerThird);
    CHECK(command_for_key(KEY_C, c) && c.op == Op::Crawl);
    CHECK(!command_for_key(KEY_Z, c));

    // Web control.
    ControlBus bus;
    WebControl web(bus);
    State pub = sw.state();
    pub.l3_name = "Quote \" and \\";
    bus.publish(pub, nullptr);
    CHECK_EQ(status(web.handle(req("GET", "/"))), 200);
    const std::string js = web.handle(req("GET", "/api/state"));
    CHECK_EQ(status(js), 200);
    CHECK(js.find("\"program\":0") != std::string::npos);
    CHECK(js.find("Quote \\\" and \\\\") != std::string::npos);
    CHECK_EQ(status(web.handle(req("GET", "/screen.bmp"))), 503);
    CHECK_EQ(status(web.handle(req("GET", "/api/cmd?op=cut"))), 405);
    CHECK_EQ(status(web.handle(req("POST", "/api/cmd?op=cut", false))), 403);
    CHECK_EQ(status(web.handle(req("POST", "/api/cmd?op=nope"))), 400);
    CHECK_EQ(status(web.handle(req("POST", "/api/cmd?op=preview&src=x"))), 400);
    CHECK_EQ(status(web.handle(req("POST", "/api/cmd?op=preview&src=2"))), 200);
    CHECK_EQ(status(web.handle(req("POST", "/api/cmd?op=l3set&name=A%20B&title=C+D"))), 200);
    CHECK_EQ(status(web.handle(req("GET", "/nothing"))), 404);
    CHECK_EQ(status(web.handle("garbage")), 400);
    auto cmds = bus.take();
    CHECK_EQ(cmds.size(), std::size_t{2});
    if (cmds.size() == 2) {
        CHECK(cmds[0].op == Op::Preview && cmds[0].value == 2);
        CHECK(cmds[1].op == Op::SetLowerThird && cmds[1].text == "A B" && cmds[1].text2 == "C D");
    }
    CHECK(bus.take().empty());
    bus.publish(pub, screen.get());
    const std::string bmp = web.handle(req("GET", "/screen.bmp"));
    CHECK_EQ(status(bmp), 200);
    CHECK(bmp.find("\r\n\r\nBM") != std::string::npos);
    CHECK(url_decode("%41%2b+x") == "A+ x");

    // The desktop: windows, taskbar, launcher, mouse and typing.
    {
        DesktopConfig dc;
        dc.web = false;
        Desktop dk(dc);
        std::vector<std::byte> px(std::size_t(1280) * 720 * 4);
        Frame canvas;
        canvas.desc = {1280, 720, core::PixelFormat::BGRA8};
        canvas.data = px.data();
        canvas.stride = 1280 * 4;
        auto draw = [&]() { dk.draw(canvas, sw, sw.state()); };
        draw();
        CHECK_EQ(dk.windows().size(), std::size_t{3});
        CHECK(dk.focused() == App::Switcher);
        for (const WindowInfo& w : dk.windows())
            CHECK(w.frame.x + w.frame.w <= 1280 && w.frame.y + w.frame.h <= 720);

        // Switcher buttons become commands.
        CHECK(click(dk, "switcher.cut"));
        auto got = dk.take_commands();
        CHECK(got.size() == 1 && got[0].op == Op::Cut);
        CHECK(click(dk, "switcher.pgm.black"));
        got = dk.take_commands();
        CHECK(got.size() == 2 && got[0].op == Op::Preview && got[0].value == 1 && got[1].op == Op::Cut);
        CHECK(click(dk, "switcher.pvw.colour"));
        got = dk.take_commands();
        CHECK(got.size() == 1 && got[0].op == Op::Preview && got[0].value == 2);

        // Shortcuts still work with no text box in use.
        press(dk, KEY_SPACE);
        got = dk.take_commands();
        CHECK(got.size() == 1 && got[0].op == Op::Cut);

        // Taskbar: minimise the focused window, then bring it back.
        CHECK(click(dk, "task.switcher"));
        CHECK(info(dk, App::Switcher).minimized);
        draw();
        CHECK(!dk.find("switcher.cut"));
        CHECK(click(dk, "task.switcher"));
        CHECK(!info(dk, App::Switcher).minimized);
        CHECK(dk.focused() == App::Switcher);
        draw();

        // Launcher: search and open.
        press(dk, KEY_F1);
        CHECK(dk.launcher_open());
        press(dk, KEY_H);
        press(dk, KEY_E);
        press(dk, KEY_A);
        CHECK(dk.launcher_items().size() == 1 && dk.launcher_items()[0] == App::Health);
        press(dk, KEY_ENTER);
        CHECK(!dk.launcher_open());
        CHECK(has(dk, App::Health));
        CHECK(dk.focused() == App::Health);
        CHECK(dk.take_commands().empty()); // typing in the launcher is not a shortcut
        draw();
        CHECK(click(dk, "start"));
        CHECK(dk.launcher_open());
        draw();
        CHECK(click(dk, "launch.browser inputs"));
        CHECK(!dk.launcher_open());
        CHECK(dk.focused() == App::BrowserInputs);
        draw();

        // Move a window by its title bar, and resize it from its corner.
        CHECK(click(dk, "task.graphics"));
        draw();
        const WindowInfo g0 = info(dk, App::Graphics);
        CHECK(dk.focused() == App::Graphics);
        dk.pointer_move(std::int32_t(g0.frame.x + 60), std::int32_t(g0.frame.y + 8));
        dk.pointer_button(true);
        dk.pointer_move(std::int32_t(g0.frame.x + 60 - 200), std::int32_t(g0.frame.y + 8 - 100));
        dk.pointer_button(false);
        const WindowInfo g1 = info(dk, App::Graphics);
        CHECK_EQ(g1.frame.x, g0.frame.x - 200);
        CHECK_EQ(g1.frame.y, g0.frame.y - 100);
        dk.pointer_move(std::int32_t(g1.frame.x + g1.frame.w - 3), std::int32_t(g1.frame.y + g1.frame.h - 3));
        dk.pointer_button(true);
        dk.pointer_move(std::int32_t(g1.frame.x + g1.frame.w + 37), std::int32_t(g1.frame.y + g1.frame.h + 17));
        dk.pointer_button(false);
        const WindowInfo g2 = info(dk, App::Graphics);
        CHECK_EQ(g2.frame.w, g1.frame.w + 40);
        CHECK_EQ(g2.frame.h, g1.frame.h + 20);
        draw();

        // Type a new lower third.
        CHECK(click(dk, "graphics.field.0"));
        press(dk, KEY_U, true); // clear
        KeyPress k;
        k.code = KEY_H;
        k.shift = true;
        dk.key(k);
        press(dk, KEY_I);
        press(dk, KEY_SPACE); // goes into the box, not a cut
        press(dk, KEY_BACKSPACE);
        press(dk, KEY_ENTER);
        got = dk.take_commands();
        CHECK(got.size() == 1 && got[0].op == Op::SetLowerThird && got[0].text == "Hi" && got[0].text2 == sw.state().l3_title);
        press(dk, KEY_ESC);
        press(dk, KEY_L);
        got = dk.take_commands();
        CHECK(got.size() == 1 && got[0].op == Op::LowerThird);

        // Maximise and close from the title bar.
        draw();
        CHECK(click(dk, "win.graphics.max"));
        CHECK(info(dk, App::Graphics).maximized);
        CHECK_EQ(info(dk, App::Graphics).frame.w, 1280u);
        draw();
        CHECK(click(dk, "win.graphics.close"));
        CHECK(!has(dk, App::Graphics));
        CHECK_EQ(dk.windows().size(), std::size_t{4});

        // Cast to screens: the window lists screens and asks for a cast.
        // The hub runs without the network here, so it reports that.
        CastHub::Options co;
        co.network = false;
        CastHub hub(co);
        cast::Screen tv;
        tv.kind = cast::ScreenKind::Dlna;
        tv.id = "uuid:test";
        tv.name = "Test TV";
        tv.address = "192.0.2.5";
        hub.add_screen(tv);
        auto draw_cast = [&]() {
            State cs = sw.state();
            hub.fill(cs);
            dk.draw(canvas, sw, cs);
            return cs;
        };
        dk.open(App::Cast);
        State cst = draw_cast();
        CHECK_EQ(cst.screens.size(), std::size_t{1});
        CHECK(!cst.cast.empty());
        CHECK(click(dk, "cast to screens.cast.0"));
        auto ccmds = dk.take_commands();
        CHECK_EQ(ccmds.size(), std::size_t{1});
        if (ccmds.size() == 1) {
            CHECK(ccmds[0].op == Op::CastStart);
            CHECK(ccmds[0].text == "uuid:test");
            CHECK(hub.apply(ccmds[0]));
        }
        cst = draw_cast();
        CHECK(cst.screens.size() == 1 && cst.screens[0].state.rfind("failed", 0) == 0);
        CHECK(click(dk, "cast to screens.scan"));
        ccmds = dk.take_commands();
        CHECK(ccmds.size() == 1 && ccmds[0].op == Op::CastScan);
        CHECK(!hub.apply(Command{Op::Cut, 0, {}, {}}));
        hub.offer(sw.program());
        CHECK(!hub.streaming());

        // The web page can cast too.
        ControlBus cbus;
        WebControl cweb(cbus);
        CHECK_EQ(status(cweb.handle(req("POST", "/api/cmd?op=cast&id=uuid%3Atest"))), 200);
        CHECK_EQ(status(cweb.handle(req("POST", "/api/cmd?op=cast"))), 400);
        const auto cgot = cbus.take();
        CHECK(cgot.size() == 1 && cgot[0].op == Op::CastStart && cgot[0].text == "uuid:test");
    }


    // The schedule windows: pick an hour, paint a recipe into it, edit a
    // recipe, see the hour's items, and save to the schedule file.
    {
        char tmpl[] = "/tmp/playplay-sched-XXXXXX";
        const int fd = mkstemp(tmpl);
        CHECK(fd >= 0);
        if (fd >= 0)
            close(fd);
        std::remove(tmpl); // a path with no file: starts from the demo
        DesktopConfig dc;
        dc.web = false;
        dc.schedule_path = tmpl;
        dc.today = sched::Date{2026, 12, 22};
        Desktop dk(dc);
        std::vector<std::byte> px(std::size_t(1920) * 1080 * 4);
        Frame canvas;
        canvas.desc = {1920, 1080, core::PixelFormat::BGRA8};
        canvas.data = px.data();
        canvas.stride = 1920 * 4;
        auto draw = [&]() { dk.draw(canvas, sw, sw.state()); };
        dk.open(App::Grid);
        draw();
        CHECK(dk.grid_monday() == (sched::Date{2026, 12, 21}));
        CHECK(dk.schedule().grid.week[0][3] == "music");
        CHECK(click(dk, "week grid.cell.0.3"));
        draw();
        CHECK(click(dk, "week grid.paint.feature"));
        CHECK(dk.schedule().grid.week[0][3] == "feature");
        draw();
        CHECK(click(dk, "week grid.paint.gospel")); // the pick moved down an hour
        CHECK(dk.schedule().grid.week[0][4] == "gospel");
        draw();
        CHECK(click(dk, "week grid.copy"));
        draw();
        CHECK(click(dk, "week grid.cell.3.0"));
        draw();
        CHECK(click(dk, "week grid.paste"));
        CHECK(dk.schedule().grid.week[3][3] == "feature");
        draw();
        CHECK(click(dk, "week grid.hour log"));
        draw();
        CHECK(dk.focused() == App::HourLog);
        dk.open(App::Recipes);
        draw();
        CHECK(click(dk, "recipes.pick.music"));
        draw();
        const auto before = dk.schedule().recipes.at("music").parts.size();
        CHECK(click(dk, "recipes.add.feature"));
        CHECK_EQ(dk.schedule().recipes.at("music").parts.size(), before + 1);
        draw();
        CHECK(click(dk, "recipes.part.1.more"));
        CHECK_EQ(dk.schedule().recipes.at("music").parts[1].count, 4);
        draw();
        CHECK(click(dk, "recipes.part." + std::to_string(before) + ".drop"));
        CHECK_EQ(dk.schedule().recipes.at("music").parts.size(), before);
        draw();
        CHECK(click(dk, "recipes.turns more"));
        CHECK_EQ(dk.schedule().recipes.at("music").cycles, 1);
        dk.open(App::Grid);
        draw();
        CHECK(click(dk, "week grid.next"));
        CHECK(dk.grid_monday() == (sched::Date{2026, 12, 28}));
        draw();
        CHECK(click(dk, "week grid.save"));
        std::string why;
        CHECK(dk.save_schedule(&why));
        {
            DesktopConfig again = dc;
            Desktop reloaded(again);
            CHECK(reloaded.schedule().grid.week[0][3] == "feature");
            CHECK_EQ(reloaded.schedule().recipes.at("music").parts[1].count, 4);
        }
        std::remove(tmpl);
        DesktopConfig none;
        none.web = false;
        Desktop demo(none);
        CHECK(!demo.save_schedule(&why)); // no file set: nothing to save to
    }

    // Star Edit: bring in a clip, put it on the timeline, split it, add a
    // title, set a dissolve, drag a clip, undo, and save the project.
    {
        char dir[] = "/tmp/playplay-edit-XXXXXX";
        CHECK(mkdtemp(dir) != nullptr);
        const std::string clip = std::string(dir) + "/interview.mp4";
        std::FILE* fp = std::fopen(clip.c_str(), "wb");
        CHECK(fp != nullptr);
        if (fp)
            std::fclose(fp);
        DesktopConfig dc;
        dc.web = false;
        dc.edit_project = std::string(dir) + "/news.starproj";
        dc.ai_key_file = std::string(dir) + "/no-keys";
        Desktop dk(dc);
        std::vector<std::byte> px(std::size_t(1920) * 1080 * 4);
        Frame canvas;
        canvas.desc = {1920, 1080, core::PixelFormat::BGRA8};
        canvas.data = px.data();
        canvas.stride = 1920 * 4;
        auto draw = [&]() { dk.draw(canvas, sw, sw.state()); };
        dk.open(App::StarEdit);
        draw();
        CHECK(dk.focused() == App::StarEdit);
        CHECK(click(dk, "star edit.field.6"));
        type(dk, clip);
        press(dk, KEY_ENTER);
        const edit::Project& P = dk.star_editor().project();
        CHECK_EQ(P.media.size(), 1u);
        CHECK(P.media.size() == 1 && P.media[0].name == "interview.mp4");
        draw();
        CHECK(click(dk, "star edit.btn.place"));
        CHECK_EQ(P.tracks[0].clips.size(), 1u);
        // Captions need a Whisper model; the button says so.
        CHECK(click(dk, "star edit.btn.captions"));
        CHECK(dk.star_status().find("Whisper") != std::string::npos);
        CHECK_EQ(dk.star_playhead(), 10 * edit::kSecond);
        dk.star_seek(4 * edit::kSecond);
        press(dk, KEY_S); // split
        CHECK_EQ(P.tracks[0].clips.size(), 2u);
        press(dk, KEY_T); // a title on the graphics track
        CHECK_EQ(P.tracks[2].clips.size(), 1u);
        CHECK(P.tracks[2].clips.size() == 1 && P.tracks[2].clips[0].card.has_value());
        draw();
        const std::uint64_t second = P.tracks[0].clips.size() == 2 ? P.tracks[0].clips[1].id : 0;
        CHECK(click(dk, "star edit.clip." + std::to_string(second)));
        draw();
        CHECK(click(dk, "star edit.btn.dissolve"));
        CHECK(P.find(second) && P.find(second)->transition.kind == edit::TransitionKind::Dissolve);
        draw();
        // Drag the second half right along V1.
        press(dk, KEY_N); // snapping off, so the drop lands where the pointer is
        const edit::Us was = P.find(second) ? P.find(second)->start : 0;
        if (const auto r = dk.find("star edit.clip." + std::to_string(second))) {
            const auto cx = std::int32_t(r->x + r->w / 2), cy = std::int32_t(r->y + r->h / 2);
            dk.pointer_move(cx, cy);
            dk.pointer_button(true);
            dk.pointer_move(cx + 120, cy);
            draw();
            dk.pointer_button(false);
        } else {
            CHECK(false);
        }
        CHECK(P.find(second) && P.find(second)->start > was);
        press(dk, KEY_Z, true); // undo the move
        CHECK(P.find(second) && P.find(second)->start == was);
        press(dk, KEY_M);
        CHECK_EQ(P.markers.size(), 1u);
        press(dk, KEY_L);
        draw();
        press(dk, KEY_K);
        press(dk, KEY_S, true); // save
        CHECK(dk.star_status().rfind("Saved", 0) == 0);
        std::string why;
        const auto back = edit::load_project(dc.edit_project, &why);
        CHECK(back.has_value());
        if (back) {
            CHECK_EQ(back->tracks[0].clips.size(), 2u);
            CHECK_EQ(back->tracks[2].clips.size(), 1u);
            CHECK_EQ(back->markers.size(), 1u);
        }
        {
            Desktop reopened(dc);
            CHECK_EQ(reopened.star_editor().project().tracks[0].clips.size(), 2u);
        }
        // Right-click a clip: a menu of what can be done to it.
        draw();
        if (const auto r = dk.find("star edit.clip." + std::to_string(second))) {
            dk.pointer_move(std::int32_t(r->x + r->w / 2), std::int32_t(r->y + r->h / 2));
            dk.pointer_secondary(true);
            dk.pointer_secondary(false);
            const auto e = dk.menu_entries();
            CHECK(std::find(e.begin(), e.end(), "Fade in") != e.end());
            CHECK(std::find(e.begin(), e.end(), "Delete") != e.end());
            draw(); // the menu draws over everything
            press(dk, KEY_ESC);
            CHECK(dk.menu_entries().empty());
            dk.pointer_secondary(true);
            CHECK(dk.menu_choose("Delete"));
            CHECK(dk.menu_entries().empty());
            CHECK_EQ(P.tracks[0].clips.size(), 1u);
            press(dk, KEY_Z, true);
            CHECK_EQ(P.tracks[0].clips.size(), 2u);
            // A left click outside closes it and does nothing else.
            dk.pointer_secondary(true);
            draw();
            dk.pointer_move(2, 2);
            dk.pointer_button(true);
            dk.pointer_button(false);
            CHECK(dk.menu_entries().empty());
            CHECK_EQ(P.tracks[0].clips.size(), 2u);
            // A left click on an entry runs it.
            dk.pointer_move(std::int32_t(r->x + r->w / 2), std::int32_t(r->y + r->h / 2));
            dk.pointer_secondary(true);
            draw();
            if (const auto mi = dk.find("menu.Fade in")) {
                dk.pointer_move(std::int32_t(mi->x + mi->w / 2), std::int32_t(mi->y + mi->h / 2));
                dk.pointer_button(true);
                dk.pointer_button(false);
                CHECK(dk.menu_entries().empty());
            } else {
                CHECK(false);
            }
        } else {
            CHECK(false);
        }
        // Right-click the empty desktop: open apps from there.
        dk.close(App::StarEdit);
        draw();
        dk.pointer_move(5, 5);
        dk.pointer_secondary(true);
        {
            const auto e = dk.menu_entries();
            CHECK(!e.empty() && std::find(e.begin(), e.end(), "Open Files") != e.end());
            CHECK(dk.menu_choose("Open Files"));
            CHECK(dk.focused() == App::Files);
        }
        std::remove(dc.edit_project.c_str());
        std::remove(clip.c_str());
        rmdir(dir);
    }

    // Spot Lab: type a brief, pick a length and mood, make the spot,
    // approve it, put it in the schedule's library and open it in Star Edit.
    {
        char dir[] = "/tmp/playplay-spots-XXXXXX";
        CHECK(mkdtemp(dir) != nullptr);
        DesktopConfig dc;
        dc.web = false;
        dc.spot_folder = dir;
        dc.ai_key_file = std::string(dir) + "/no-keys";
        Desktop dk(dc);
        std::vector<std::byte> px(std::size_t(1920) * 1080 * 4);
        Frame canvas;
        canvas.desc = {1920, 1080, core::PixelFormat::BGRA8};
        canvas.data = px.data();
        canvas.stride = 1920 * 4;
        auto draw = [&]() { dk.draw(canvas, sw, sw.state()); };
        dk.open(App::SpotLab);
        draw();
        CHECK(dk.focused() == App::SpotLab);
        CHECK(click(dk, "spot lab.field.7"));
        type(dk, "Corner Bakery");
        press(dk, KEY_TAB);
        type(dk, "Fresh bread every morning");
        press(dk, KEY_TAB);
        type(dk, "Open at 6 AM; Sourdough and rye");
        press(dk, KEY_ENTER);
        const spot::Brief& b = dk.spot_job().brief();
        CHECK(b.name == "Corner Bakery");
        CHECK(b.headline == "Fresh bread every morning");
        CHECK_EQ(b.points.size(), 2u);
        draw();
        CHECK(click(dk, "spot lab.len.15 s"));
        CHECK_EQ(dk.spot_job().brief().seconds, 15);
        draw();
        CHECK(click(dk, "spot lab.mood.bright"));
        CHECK(dk.spot_job().brief().mood == "bright");
        draw();
        CHECK(click(dk, "spot lab.voice")); // no voice engine in the tests
        CHECK(dk.spot_job().brief().voice.engine == "none");
        draw();
        CHECK(click(dk, "spot lab.make"));
        dk.spot_wait();
        CHECK(dk.spot_job().info(spot::Stage::Finish).state == spot::State::Done);
        CHECK(dk.spot_job().info(spot::Stage::Review).state == spot::State::Waiting);
        draw(); // the scene pictures
        CHECK(click(dk, "spot lab.air")); // not approved yet
        CHECK(dk.schedule().library.find(dk.spot_job().asset_id()) == nullptr);
        draw();
        CHECK(click(dk, "spot lab.approve"));
        CHECK(dk.spot_job().info(spot::Stage::Review).state == spot::State::Done);
        draw();
        CHECK(click(dk, "spot lab.air"));
        const sched::Asset* a = dk.schedule().library.find("spot-corner-bakery");
        CHECK(a != nullptr);
        CHECK(a && a->length == 15000 && a->category == "ad");
        draw();
        CHECK(click(dk, "spot lab.staredit"));
        CHECK(dk.focused() == App::StarEdit);
        CHECK(!dk.star_editor().project().tracks.empty() && !dk.star_editor().project().tracks[0].clips.empty());
        {
            // The window comes back to the newest spot.
            Desktop again(dc);
            CHECK(again.spot_job().brief().name == "Corner Bakery");
        }
        std::filesystem::remove_all(dir);
    }

    // Files: browse a folder, sort and filter it, ingest a sound file into
    // the schedule's library, make a folder, move a file to the trash, and
    // copy to and from another node on the mesh.
    {
        namespace fs = std::filesystem;
        char tmpl[] = "/tmp/playplay-files-XXXXXX";
        CHECK(mkdtemp(tmpl) != nullptr);
        const fs::path dir = tmpl;
        const fs::path inbox = dir / "Inbox", media = dir / "Media", far = dir / "far-share";
        fs::create_directories(inbox / "Shows");
        fs::create_directories(far);
        auto write = [](const fs::path& p, const std::vector<unsigned char>& b) {
            std::ofstream o(p, std::ios::binary);
            o.write(reinterpret_cast<const char*>(b.data()), std::streamsize(b.size()));
        };
        // A 2.5 second sound file (48 kHz, 16-bit stereo).
        std::vector<unsigned char> wav;
        auto tag = [&](const char* t) { wav.insert(wav.end(), t, t + 4); };
        auto le32 = [&](std::uint32_t x) {
            for (int bi = 0; bi < 4; ++bi)
                wav.push_back(static_cast<unsigned char>(x >> (8 * bi)));
        };
        const std::uint32_t data = 48000 * 4 * 5 / 2;
        tag("RIFF"); le32(36 + data); tag("WAVE");
        tag("fmt "); le32(16);
        wav.insert(wav.end(), {1, 0, 2, 0});
        le32(48000); le32(48000 * 4);
        wav.insert(wav.end(), {4, 0, 16, 0});
        tag("data"); le32(data);
        wav.resize(wav.size() + data, 0);
        write(inbox / "Morning Tone.wav", wav);
        write(inbox / "notes.txt", {'h', 'i', '\n'});
        write(inbox / "big clip.ts", std::vector<unsigned char>(5000, 0x47));
        write(far / "from-studio.wav", wav);

        // Another node on the mesh, and this box's config that names it.
        mesh::Config other;
        other.name = "studio-b";
        other.node_id = "pp-studio-b";
        other.listen = "127.0.0.1";
        other.port = 0;
        other.token = kFilesTestToken;
        other.shares = {{"incoming", far.string(), true}};
        other.dropbox = far.string();
        other.spool = (dir / "spool").string();
        mesh::Peer peer(other);
        std::string perr;
        const bool tcp = playplay::check::loopback_ok();
        if (tcp)
            CHECK(peer.start(&perr));
        const fs::path conf = dir / "mesh.conf";
        {
            std::ofstream mc(conf);
            mc << "token = " << other.token << "\nshare = media:" << media.string() << ":rw\n"
              << "node = Studio B:http://127.0.0.1:" << peer.port() << "\n";
        }
        ::chmod(conf.c_str(), 0600);

        DesktopConfig dc;
        dc.web = false;
        dc.files_home = dir.string();
        dc.media_folder = media.string();
        dc.mesh_config = conf.string();
        dc.spot_folder = (dir / "spots").string();
        dc.ai_key_file = (dir / "no-keys").string();
        Desktop dk(dc);
        std::vector<std::byte> px(std::size_t(1920) * 1080 * 4);
        Frame canvas;
        canvas.desc = {1920, 1080, core::PixelFormat::BGRA8};
        canvas.data = px.data();
        canvas.stride = 1920 * 4;
        auto draw = [&]() { dk.draw(canvas, sw, sw.state()); };
        dk.open(App::Files);
        draw();
        CHECK(dk.focused() == App::Files);
        CHECK(dk.find("files.place.Studio B").has_value()); // the node from the config

        // Folders first, then by name; then biggest first.
        dk.files_go(inbox.string());
        draw();
        auto names = dk.files_names();
        CHECK(names.size() == 4 && names[0] == "Shows" && names[1] == "big clip.ts" && names[2] == "Morning Tone.wav");
        CHECK(click(dk, "files.sort.size"));
        names = dk.files_names();
        CHECK(names.size() == 4 && names[1] == "Morning Tone.wav" && names[3] == "notes.txt");
        draw();
        CHECK(click(dk, "files.field.13"));
        type(dk, "tone");
        draw();
        CHECK(dk.files_names().size() == 1);
        press(dk, KEY_ESC);
        CHECK(click(dk, "files.field.13"));
        press(dk, KEY_U, true); // clear the filter
        press(dk, KEY_ESC);
        draw();
        CHECK_EQ(dk.files_names().size(), 4u);

        // Right-click a sound file: captions, renders, the library, the trash.
        if (const auto r = dk.find("files.row.Morning Tone.wav")) {
            dk.pointer_move(std::int32_t(r->x + r->w / 2), std::int32_t(r->y + r->h / 2));
            dk.pointer_secondary(true);
            const auto e = dk.menu_entries();
            auto has = [&](const char* l) { return std::find(e.begin(), e.end(), l) != e.end(); };
            CHECK(has("Make captions (Whisper)") && has("Open in Star Edit") && has("Move to the trash"));
            CHECK(has("Add to the library as a program"));
            press(dk, KEY_ESC);
        } else {
            CHECK(false);
        }
        // A text file gets no captions or renders.
        if (const auto r = dk.find("files.row.notes.txt")) {
            dk.pointer_move(std::int32_t(r->x + r->w / 2), std::int32_t(r->y + r->h / 2));
            dk.pointer_secondary(true);
            const auto e = dk.menu_entries();
            CHECK(std::find(e.begin(), e.end(), "Make captions (Whisper)") == e.end());
            CHECK(std::find(e.begin(), e.end(), "Move to the trash") != e.end());
            press(dk, KEY_ESC);
        } else {
            CHECK(false);
        }
        draw();

        // Ingest the sound file as music: copied into Media, in the library.
        CHECK(click(dk, "files.row.Morning Tone.wav"));
        draw();
        CHECK(click(dk, "files.cat.music"));
        draw();
        CHECK(click(dk, "files.ingest"));
        dk.files_wait();
        CHECK(fs::exists(media / "Morning Tone.wav"));
        CHECK(fs::exists(inbox / "Morning Tone.wav")); // a copy, not a move
        const sched::Asset* tone = dk.schedule().library.find("morning-tone");
        CHECK(tone && tone->length == 2500 && tone->category == "music");
        // A text file has no length, so it stays out of the library.
        draw();
        CHECK(click(dk, "files.row.notes.txt"));
        draw();
        CHECK(click(dk, "files.addlib"));
        dk.files_wait();
        CHECK(dk.schedule().library.find("notes") == nullptr);

        // A new folder, and a move to the trash (never a delete).
        draw();
        CHECK(click(dk, "files.row.notes.txt")); // picked: clicking again keeps it picked
        CHECK(click(dk, "files.trash"));
        CHECK(!fs::exists(inbox / "notes.txt"));
        CHECK(fs::exists(dir / ".trash" / "notes.txt"));
        draw();
        CHECK(click(dk, "files.field.14"));
        type(dk, "Promos");
        press(dk, KEY_ENTER);
        CHECK(fs::is_directory(inbox / "Promos"));

        if (!tcp) {
            std::printf("skip: loopback is down here, so the Files mesh checks did not run\n");
        } else {
            // Send the sound file to Studio B; it lands in its drop box.
            draw();
            CHECK(click(dk, "files.row.Morning Tone.wav"));
            draw();
            CHECK(click(dk, "files.send"));
            dk.files_wait();
            CHECK(fs::exists(far / "Morning Tone.wav") && fs::file_size(far / "Morning Tone.wav") == wav.size());

            // Open Studio B: its shares, then the share's files; copy one here.
            draw();
            CHECK(click(dk, "files.place.Studio B"));
            dk.files_wait();
            names = dk.files_names();
            CHECK_EQ(names.size(), 1u);
            draw();
            CHECK(!names.empty() && click(dk, "files.row." + names[0]));
            draw();
            CHECK(!names.empty() && click(dk, "files.row." + names[0])); // a picked folder opens
            dk.files_wait();
            names = dk.files_names();
            CHECK(std::find(names.begin(), names.end(), "from-studio.wav") != names.end());
            draw();
            CHECK(click(dk, "files.row.from-studio.wav"));
            draw();
            CHECK(click(dk, "files.copyhere"));
            dk.files_wait();
            CHECK(fs::exists(media / "from-studio.wav") && fs::file_size(media / "from-studio.wav") == wav.size());
            draw();
            CHECK(click(dk, "files.trash")); // files on other nodes are never removed from here
            CHECK(fs::exists(far / "from-studio.wav"));
        }
        peer.stop();
        fs::remove_all(dir);
    }

    // Settings: model keys go to a file only this user can read and show only
    // as their last four; the mesh and the assistant's limits are kept too.
    {
        char tmpl[] = "/tmp/pp-settings-XXXXXX";
        CHECK(mkdtemp(tmpl) != nullptr);
        const std::string sdir = tmpl;
        // The Settings window's text boxes, as the desktop numbers them.
        constexpr int desk_field_anthropic = 20, desk_field_mesh_name = 22;
        DesktopConfig dc;
        dc.web = false;
        dc.state_dir = sdir;
        Desktop dk(dc);
        CHECK(dk.key_file() == sdir + "/ai-keys");
        std::string got_token;
        dk.on_new_api_token = [&](const std::string& t) { got_token = t; };
        std::vector<std::byte> px(std::size_t(1600) * 900 * 4);
        Frame canvas;
        canvas.desc = {1600, 900, core::PixelFormat::BGRA8};
        canvas.data = px.data();
        canvas.stride = 1600 * 4;
        auto draw = [&]() { dk.draw(canvas, sw, sw.state()); };
        dk.open(App::Settings);
        draw();
        CHECK(click(dk, "settings.field." + std::to_string(int(desk_field_anthropic))));
        type(dk, "sk-test-0123456789abcd");
        press(dk, KEY_ENTER);
        struct stat kst{};
        CHECK(stat((sdir + "/ai-keys").c_str(), &kst) == 0 && (kst.st_mode & 0777) == 0600);
        std::ifstream kin(sdir + "/ai-keys");
        std::string ktext((std::istreambuf_iterator<char>(kin)), std::istreambuf_iterator<char>());
        CHECK(ktext.find("ANTHROPIC_API_KEY=sk-test-0123456789abcd\n") != std::string::npos);
        draw();
        CHECK(click(dk, "settings.ai_on_air"));
        CHECK(dk.settings().ai_on_air);
        CHECK(ConsoleSettings::load(sdir + "/console.conf").ai_on_air);
        CHECK(click(dk, "settings.cpu_down"));
        CHECK_EQ(dk.settings().cpu_alert_pct, 85);
        draw();
        CHECK(click(dk, "settings.render_rate")); // as it comes -> 23.976
        CHECK(dk.settings().render_rate == "23.976");
        draw();
        CHECK(click(dk, "settings.render_retime")); // motion -> blend
        CHECK(dk.settings().render_retime == "blend");
        CHECK(ConsoleSettings::load(sdir + "/console.conf").render_rate == "23.976");
        CHECK(click(dk, "settings.route"));
        CHECK(dk.settings().ai_route != "sonnet");
        CHECK(click(dk, "settings.field." + std::to_string(int(desk_field_mesh_name))));
        type(dk, "studio a");
        press(dk, KEY_ENTER);
        CHECK(conf_value(sdir + "/mesh.conf", "name", true) == "studio a");
        draw();
        CHECK(click(dk, "settings.new_api_token"));
        CHECK(got_token.size() == 67 && got_token == api_token(sdir + "/api-token"));
        draw();
        CHECK(click(dk, "settings.clear.anthropic"));
        // Linked boxes: the switch, and linking from the text boxes.
        constexpr int desk_field_link_address = 47, desk_field_link_code = 48;
        draw();
        CHECK(click(dk, "settings.link_server"));
        CHECK(dk.settings().link_server);
        CHECK(ConsoleSettings::load(sdir + "/console.conf").link_server);
        draw();
        CHECK(click(dk, "settings.link_server"));
        CHECK(!dk.settings().link_server);
        draw();
        CHECK(click(dk, "settings.link_show_code")); // off: says to turn it on, shows nothing
        draw();
        CHECK(click(dk, "settings.field." + std::to_string(desk_field_link_address)));
        type(dk, "127.0.0.1:1");
        press(dk, KEY_ENTER); // no code yet: nothing happens
        draw();
        CHECK(click(dk, "settings.field." + std::to_string(desk_field_link_code)));
        type(dk, "abcd efgh jkmn pqrs");
        press(dk, KEY_ENTER); // nobody answers there
        for (int n = 0; n < 50; ++n) {
            dk.tick(sw.state());
            ::usleep(10000);
        }
        {
            const ActionResult lr = dk.actions().call("links.list", json::Value::object(), "operator");
            CHECK(lr.ok);
            CHECK(lr.value["name"].str() == "studio a");
            CHECK_EQ(lr.value["this_box_can_use"].size(), 0u);
            CHECK(!lr.value["server"]["running"].as_bool());
            json::Value ca = json::Value::object();
            ca["box"] = "Nowhere";
            ca["action"] = "playout.status";
            CHECK(!dk.actions().call("links.read", ca, "operator").ok);
            ca["action"] = "links.list";
            CHECK(!dk.actions().call("links.call", ca, "operator").ok);
            json::Value ja = json::Value::object();
            ja["job"] = 12345;
            CHECK(dk.actions().call("links.result", ja, "operator").value["state"].str() == "unknown");
        }
        // Multiviewer layouts: save from a ready-made one, change a tile, show it, route it, remove it.
        {
            auto call = [&](const std::string& name, const json::Value& args) {
                return dk.actions().call(name, args, "operator");
            };
            const ActionResult l0 = call("mv.list", json::Value::object());
            CHECK(l0.ok);
            CHECK_EQ(l0.value["layouts"].size(), 0u);
            CHECK(l0.value["shown"].str() == "Standard");
            CHECK(l0.value["presets"].size() >= 4u);
            json::Value sa = json::Value::object();
            sa["preset"] = "Quad";
            sa["name"] = "Wall";
            const ActionResult s1 = call("mv.save", sa);
            CHECK(s1.ok);
            CHECK(s1.value["route"].str() == "multiview:1");
            sa["preset"] = "No such layout";
            CHECK(!call("mv.save", sa).ok);
            CHECK(!call("mv.save", json::Value::object()).ok);
            json::Value ta = json::Value::object();
            ta["layout"] = "wall";
            ta["tile"] = 1;
            ta["source"] = "input:2";
            ta["label"] = "Camera two";
            const ActionResult t1 = call("mv.tile", ta);
            CHECK(t1.ok);
            CHECK(t1.value["tiles"].items()[0]["source"].str() == "input:2");
            ta["tile"] = 9;
            CHECK(!call("mv.tile", ta).ok);
            ta["tile"] = 1;
            ta["source"] = "input:0";
            CHECK(!call("mv.tile", ta).ok); // inputs count from 1
            const ActionResult l1 = call("mv.list", json::Value::object());
            CHECK_EQ(l1.value["layouts"].size(), 1u);
            CHECK(l1.value["layouts"].items()[0]["route"].str() == "multiview:1");
            // console.still: a small picture of program once the switcher is known.
            draw();
            json::Value cs = json::Value::object();
            const ActionResult c1 = call("console.still", cs);
            CHECK(c1.ok);
            CHECK(c1.value["width"].as_int(0) > 0 && !c1.value["bgr"].str().empty());
            cs["source"] = "link:Nowhere";
            CHECK(!call("console.still", cs).ok);
            // Route it: the output frame is UYVY at the program's size, and held between frames.
            const core::FrameRef* mf = dk.multiview_frame(1, sw, 0);
            CHECK(mf && *mf);
            if (mf && *mf) {
                CHECK((*mf)->desc.format == core::PixelFormat::UYVY);
                CHECK_EQ((*mf)->desc.width, sw.program()->desc.width);
            }
            CHECK(dk.multiview_frame(1, sw, 1) == mf);
            CHECK(!dk.multiview_frame(2, sw, 0));
            // The window: show it, edit a tile, add another, remove the shown one.
            json::Value sh = json::Value::object();
            sh["layout"] = "Wall";
            CHECK(call("mv.show", sh).ok);
            draw();
            CHECK(dk.find("multiviewer.mv_layout").has_value());
            CHECK(click(dk, "multiviewer.mv_edit"));
            draw();
            CHECK(click(dk, "multiviewer.mv_tile.1"));
            CHECK(call("mv.list", json::Value::object()).value["layouts"].items()[0]["tiles"].items()[0]["source"].str() != "input:2");
            CHECK(click(dk, "multiviewer.mv_new"));
            CHECK_EQ(call("mv.list", json::Value::object()).value["layouts"].size(), 2u);
            draw();
            CHECK(click(dk, "multiviewer.mv_layout"));
            draw();
            sh["layout"] = "Standard";
            CHECK(call("mv.show", sh).ok);
            CHECK(call("mv.list", json::Value::object()).value["shown"].str() == "Standard");
            sh["layout"] = "Nowhere";
            CHECK(!call("mv.show", sh).ok);
            json::Value ra = json::Value::object();
            ra["layout"] = "WALL";
            CHECK(call("mv.remove", ra).ok);
            CHECK(!call("mv.remove", ra).ok);
            CHECK(!dk.multiview_frame(1, sw, 2));
            CHECK_EQ(call("mv.list", json::Value::object()).value["layouts"].size(), 1u);
            struct stat mst{};
            CHECK(stat((sdir + "/multiviews.json").c_str(), &mst) == 0 && (mst.st_mode & 0777) == 0600);
        }
        std::ifstream kin2(sdir + "/ai-keys");
        std::string ktext2((std::istreambuf_iterator<char>(kin2)), std::istreambuf_iterator<char>());
        CHECK(ktext2.find("ANTHROPIC_API_KEY") == std::string::npos);
        std::filesystem::remove_all(sdir);
    }

    // Sharing a channel with a linked box: mirror and copy, and the operator taking it back.
    {
        char tmpl[] = "/tmp/pp-share-XXXXXX";
        CHECK(mkdtemp(tmpl) != nullptr);
        const std::string sdir = tmpl;
        {
            LinkBook book(sdir + "/links.secret");
            LinkTarget t;
            t.name = "Studio B";
            t.address = "127.0.0.1:1"; // nobody answers there
            t.secret = std::string(64, 'a');
            CHECK(book.put_target(t));
        }
        core::FrameDesc video{128, 72, core::PixelFormat::UYVY};
        video.rate = core::rates::ntsc_29_97;
        CameraSource src("playout", video);
        DesktopConfig dc;
        dc.web = false;
        dc.state_dir = sdir;
        Desktop dk(dc);
        auto call = [&](const std::string& name, const json::Value& args) {
            return dk.actions().call(name, args, "operator");
        };
        json::Value mb = json::Value::object();
        mb["box"] = "Studio B";
        CHECK(!call("playout.mirror", mb).ok); // no channel yet
        dk.attach_playout(&src, video);
        mb["box"] = "Nowhere";
        CHECK(!call("playout.mirror", mb).ok);
        mb["box"] = "Studio B";
        const ActionResult m1 = call("playout.mirror", mb);
        CHECK(m1.ok);
        CHECK(m1.value["mirroring"].str() == "Studio B");
        CHECK(ConsoleSettings::load(sdir + "/console.conf").playout_mirror == "Studio B");
        CHECK(!ConsoleSettings::load(sdir + "/console.conf").playout_follow);
        // It can't read Studio B: it says so and carries on.
        for (int n = 0; n < 100; ++n) {
            dk.tick(sw.state());
            if (call("playout.status", json::Value::object()).value["sharing"]["state"].str().rfind("can't", 0) == 0)
                break;
            ::usleep(10000);
        }
        const ActionResult st1 = call("playout.status", json::Value::object());
        CHECK(st1.value["sharing"]["mirroring"].str() == "Studio B");
        CHECK(st1.value["sharing"]["state"].str().rfind("can't read Studio B", 0) == 0);
        // The operator taking the channel stops the mirror.
        call("playout.take", json::Value::object());
        CHECK(call("playout.status", json::Value::object()).value["sharing"]["mirroring"].str().empty());
        CHECK(ConsoleSettings::load(sdir + "/console.conf").playout_mirror.empty());
        // The On Air window's MIRROR button: Studio B, then off.
        std::vector<std::byte> px(std::size_t(1280) * 720 * 4);
        Frame canvas;
        canvas.desc = {1280, 720, core::PixelFormat::BGRA8};
        canvas.data = px.data();
        canvas.stride = 1280 * 4;
        dk.open(App::OnAir);
        dk.draw(canvas, sw, sw.state());
        CHECK(click(dk, "on air.mirror"));
        CHECK(call("playout.status", json::Value::object()).value["sharing"]["mirroring"].str() == "Studio B");
        dk.draw(canvas, sw, sw.state());
        CHECK(click(dk, "on air.mirror"));
        CHECK(call("playout.status", json::Value::object()).value["sharing"]["mirroring"].str().empty());
        // Copy: queued in the background; it fails here, and says so.
        json::Value cb = json::Value::object();
        cb["box"] = "Nowhere";
        CHECK(!call("playout.copy", cb).ok);
        cb["box"] = "Studio B";
        const ActionResult c1 = call("playout.copy", cb);
        CHECK(c1.ok && c1.value["job"].as_int(0) > 0);
        for (int n = 0; n < 100; ++n) {
            dk.tick(sw.state());
            if (call("playout.status", json::Value::object()).value["sharing"]["last_copy"].str().rfind("couldn't", 0) == 0)
                break;
            ::usleep(10000);
        }
        CHECK(call("playout.status", json::Value::object()).value["sharing"]["last_copy"].str().rfind(
                  "couldn't copy Studio B", 0) == 0);
        // A mirror is picked up again after a restart.
        CHECK(call("playout.mirror", mb).ok);
        {
            CameraSource src2("playout", video);
            Desktop dk2(dc);
            dk2.attach_playout(&src2, video);
            CHECK(dk2.actions().call("playout.status", json::Value::object(), "operator")
                      .value["sharing"]["mirroring"].str() == "Studio B");
        }
        mb["box"] = "";
        CHECK(call("playout.mirror", mb).ok);
        CHECK(ConsoleSettings::load(sdir + "/console.conf").playout_mirror.empty());
        std::filesystem::remove_all(sdir);
    }

    // The show's audio buses (docs/nhtv.md): play, gain, bleed, live with a
    // stand-in pw-cat, and a take of stems, all through the actions.
    {
        char tmpl[] = "/tmp/pp-show-XXXXXX";
        CHECK(mkdtemp(tmpl) != nullptr);
        const std::string sdir = tmpl;
        {
            show::WavWriter w;
            CHECK(w.open(sdir + "/tone.wav", 48000, 2, 0, "test tone"));
            std::vector<float> s(48000 * 2);
            for (std::size_t k = 0; k < s.size(); ++k)
                s[k] = float(std::sin(double(k / 2) * 0.05) * 0.25);
            CHECK(w.write(s.data(), 48000));
            CHECK(w.close());
            std::ofstream(sdir + "/pw-cat") << "#!/bin/sh\nexec cat >/dev/null\n";
            ::chmod((sdir + "/pw-cat").c_str(), 0755);
        }
        DesktopConfig dc;
        dc.web = false;
        dc.show_archive = sdir + "/archive";
        dc.pw_cat = sdir + "/pw-cat";
        // A made-up box running hot, for the ledger's sensor poller.
        for (const auto& [f, text] : std::vector<std::pair<std::string, std::string>>{
                 {"/sensors/sys/class/thermal/thermal_zone0/type", "x86_pkg_temp\n"},
                 {"/sensors/sys/class/thermal/thermal_zone0/temp", "88000\n"},
                 {"/sensors/proc/loadavg", "0.50 0.40 0.30 1/50 7\n"},
                 {"/sensors/proc/stat", "cpu 1\ncpu0 1\ncpu1 1\n"}}) {
            std::filesystem::create_directories(std::filesystem::path(sdir + f).parent_path());
            std::ofstream(sdir + f) << text;
        }
        dc.show_sensors = sdir + "/sensors";
        Desktop dk(dc);
        auto call = [&](const std::string& name, const json::Value& args) {
            return dk.actions().call(name, args, "operator");
        };
        const ActionResult bs = call("bus.status", json::Value::object());
        CHECK(bs.ok);
        CHECK_EQ(bs.value["channels"].size(), 5u);
        CHECK(bs.value["buses"].items()[3].str() == "BUS_RADIO_DOWNTHEDIAL");
        CHECK(!bs.value["live"].as_bool());
        json::Value pa = json::Value::object();
        pa["channel"] = "radio";
        pa["file"] = sdir + "/tone.wav";
        pa["loop"] = true;
        CHECK(call("bus.play", pa).ok);
        pa["channel"] = "nobody";
        CHECK(!call("bus.play", pa).ok);
        pa["channel"] = "gary";
        pa["file"] = sdir + "/missing.wav";
        CHECK(!call("bus.play", pa).ok);
        json::Value bl = json::Value::object();
        bl["db"] = 3.0;
        CHECK(!call("bus.bleed", bl).ok); // no louder than the radio itself
        bl["db"] = -6.0;
        bl["ramp_ms"] = 200;
        const ActionResult b1 = call("bus.bleed", bl);
        CHECK(b1.ok);
        CHECK(b1.value["bleed_db"].as_number() == -6.0);
        json::Value ga = json::Value::object();
        ga["channel"] = "caller";
        ga["db"] = -200.0;
        CHECK(call("bus.gain", ga).ok);
        CHECK(call("bus.status", json::Value::object()).value["channels"].items()[2]["gain_db"].as_number() == -96.0);
        // A take starts the live clock; the buses go out through pw-cat.
        json::Value rec = json::Value::object();
        rec["on"] = true;
        rec["buses"] = true;
        const ActionResult r1 = call("bus.record", rec);
        CHECK(r1.ok);
        CHECK(r1.value["live"].as_bool());
        CHECK(r1.value["pipewire"]["sending"].as_bool());
        CHECK_EQ(r1.value["recording"]["stems"].size(), 9u);
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        json::Value mt = json::Value::object();
        mt["meters"] = true;
        const ActionResult r2 = call("bus.status", mt);
        CHECK(r2.value["meters"].items()[0]["peak_db"].as_number() > -30.0); // the bleed reached the program
        CHECK(r2.value["meters"].items()[2]["peak_db"].as_number() == -96.0); // talkback is silent
        rec["on"] = false;
        const ActionResult r3 = call("bus.record", rec);
        CHECK(r3.ok);
        CHECK(!r3.value["recording"]["on"].as_bool());
        const std::string radio_stem = r3.value["recording"]["stems"].items()[4]["path"].str();
        CHECK(radio_stem.find("/stems/radio_iso.wav") != std::string::npos);
        CHECK(r3.value["recording"]["stems"].items()[4]["seconds"].as_number() > 0.1);
        auto clip = show::read_wav(radio_stem);
        CHECK(clip && clip->frames() > 4800u);
        CHECK(!call("bus.record", rec).ok); // not recording
        json::Value off = json::Value::object();
        off["on"] = false;
        CHECK(call("bus.live", off).ok);
        CHECK(!call("bus.status", json::Value::object()).value["live"].as_bool());

        // The operator override (phase 2): while it is on, agents, automations,
        // links and MCP can't change the show; the operator and the command
        // line still can, and anyone can still read it.
        json::Value ov = json::Value::object();
        ov["on"] = true;
        CHECK(!dk.actions().call("show.override", ov, "mcp").ok); // only for people
        CHECK(!dk.actions().call("show.override", ov, "assistant").ok);
        const ActionResult o1 = call("show.override", ov);
        CHECK(o1.ok);
        CHECK(o1.value["override"]["on"].as_bool());
        ga["channel"] = "gary";
        ga["db"] = -3.0;
        for (const char* who : {"mcp", "assistant", "automation:night", "link:box2"}) {
            const ActionResult g = dk.actions().call("bus.gain", ga, who);
            CHECK(!g.ok);
            CHECK(g.error.find("operator has taken over the show") != std::string::npos);
        }
        CHECK(dk.actions().call("bus.status", json::Value::object(), "mcp").ok); // reading is fine
        CHECK(dk.actions().call("bus.gain", ga, "operator").ok);
        CHECK(dk.actions().call("bus.gain", ga, "api:pp").ok);
        ov["on"] = false;
        CHECK(call("show.override", ov).ok);
        CHECK(dk.actions().call("bus.gain", ga, "mcp").ok);
        CHECK(!call("show.status", json::Value::object()).value["override"]["on"].as_bool());

        // A batch render in the background, of a tiny scene.
        {
            CHECK(show::write_demo_stems(sdir + "/stems", 2.0));
            std::ofstream(sdir + "/tiny.json")
                << R"({"name":"Tiny","width":64,"height":36,"fps":30,"frames":20,)"
                   R"("rigs":[{"name":"Gary","stem":"gary"},{"name":"Vixen","stem":"vixen","x":0.7}]})";
            json::Value ra = json::Value::object();
            ra["scene"] = sdir + "/nope.json";
            CHECK(!call("show.render", ra).ok);
            ra["scene"] = sdir + "/tiny.json";
            ra["stems"] = sdir + "/stems";
            ra["name"] = "../escape.mp4";
            CHECK(!call("show.render", ra).ok);
            ra["name"] = "tiny.txt";
            CHECK(!call("show.render", ra).ok);
            ra["name"] = "tiny.mkv";
            const ActionResult rr = call("show.render", ra);
            CHECK(rr.ok);
            CHECK(rr.value["render"]["frames"].as_int() == 20);
            std::string state;
            for (int k = 0; k < 600; ++k) {
                state = call("show.status", json::Value::object()).value["render"]["state"].str();
                if (state != "running")
                    break;
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
            const bool have_ffmpeg = std::system("command -v ffmpeg >/dev/null 2>&1") == 0;
            if (have_ffmpeg) {
                CHECK(state == "done");
                CHECK(std::filesystem::file_size(sdir + "/archive/renders/tiny.mkv") > 0u);
                CHECK(!call("show.render", ra).ok); // never written over
            } else {
                CHECK(state == "failed");
            }
            CHECK(!call("show.render.stop", json::Value::object()).ok); // nothing running
        }

        // The show's control page and its API, as the operator.
        {
            ControlBus sbus;
            WebControl sweb(sbus);
            sweb.set_actions(&dk.actions(), "show-test-token-0123456789");
            CHECK_EQ(status(sweb.handle(req("GET", "/control"))), 200);
            CHECK(sweb.handle(req("GET", "/control")).find("Operator override") != std::string::npos);
            auto post = [&](const std::string& body, bool header = true) {
                std::string r = "POST /api/show HTTP/1.1\r\nHost: localhost\r\nContent-Type: application/json\r\n";
                if (header)
                    r += "X-PlayPlay: 1\r\n";
                r += "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
                return sweb.handle(r);
            };
            CHECK_EQ(status(sweb.handle(req("GET", "/api/show"))), 405);
            CHECK_EQ(status(post(R"({"action":"show.status"})", false)), 403);
            CHECK_EQ(status(post(R"({"action":"playout.status"})")), 400);
            const std::string sst = post(R"({"action":"show.status"})");
            CHECK_EQ(status(sst), 200);
            CHECK(sst.find("\"ok\":true") != std::string::npos);
            CHECK(post(R"({"action":"show.override","args":{"on":true}})").find("\"ok\":true") != std::string::npos);
            CHECK(!dk.actions().call("bus.gain", ga, "mcp").ok);
            CHECK(post(R"({"action":"bus.gain","args":{"channel":"gary","db":-1}})").find("\"ok\":true") !=
                  std::string::npos);
            CHECK(post(R"({"action":"bus.gain","args":{"channel":"gary","db":40}})").find("\"ok\":false") !=
                  std::string::npos);
            CHECK(post(R"({"action":"show.override","args":{"on":false}})").find("\"ok\":true") != std::string::npos);

            // Acceptance test 3 (docs/nhtv.md): a double-booked break and a
            // camera 3 dropout, sent the way the page sends them, come back
            // tagged with their frames from GET /incidents/today.
            const std::string bk1 = post(
                R"({"action":"ledger.ad.book","args":{"break_number":3,"sponsor_name":"Acme Mattress","sales_rep":"Artie","start_frame":4000}})");
            CHECK(bk1.find("\"ok\":true") != std::string::npos);
            CHECK(bk1.find("\"collides_with\":[]") != std::string::npos);
            const std::string bk2 = post(
                R"({"action":"ledger.ad.book","args":{"break_number":3,"sponsor_name":"Zip Loans","sales_rep":"Lena","start_frame":4600,"seconds":15}})");
            CHECK(bk2.find("\"ok\":true") != std::string::npos);
            CHECK(bk2.find("\"collides_with\":[1]") != std::string::npos);
            CHECK(bk2.find("\"booked_by\":\"operator\"") != std::string::npos);
            CHECK(post(R"({"action":"ledger.event","args":{"type":"CAM_DROPOUT","data":{"cam":"CAM_3_WIDE"},"frame":1000}})")
                      .find("\"ok\":true") != std::string::npos);
            CHECK(post(R"({"action":"ledger.event","args":{"type":"CAM_RESTORE","data":{"cam":"CAM_3_WIDE"},"frame":1900}})")
                      .find("\"ok\":true") != std::string::npos);
            CHECK(post(R"({"action":"ledger.event","args":{"type":"cam restore"}})").find("\"ok\":false") !=
                  std::string::npos);
            const std::string today = sweb.handle(req("GET", "/incidents/today"));
            CHECK_EQ(status(today), 200);
            {
                const auto body = json::parse(today.substr(today.find("\r\n\r\n") + 4));
                CHECK(body.has_value());
                if (body) {
                    const auto& list = (*body)["incidents"].items();
                    CHECK_EQ(list.size(), 2u);
                    bool cam = false, slot = false;
                    for (const auto& inc : list) {
                        if (inc["tag"].str() == "CAM_3_ABANDONED")
                            cam = inc["start_frame"].as_int() == 1000 && inc["end_frame"].as_int() == 1900 &&
                                  inc["status"].str() == "PENDING";
                        if (inc["tag"].str() == "SLOT_COLLISION")
                            slot = inc["start_frame"].as_int() == 4600 && inc["end_frame"].as_int() == 4600 + 900 &&
                                   inc["involved_cast"].items().size() == 2;
                    }
                    CHECK(cam);
                    CHECK(slot);
                    CHECK_EQ((*body)["fps"].as_int(), 60);
                }
            }
            const std::string only = sweb.handle(req("GET", "/incidents/today?tag=CAM_3_ABANDONED"));
            CHECK(only.find("CAM_3_ABANDONED") != std::string::npos && only.find("SLOT_COLLISION") == std::string::npos);
            CHECK(sweb.handle(req("GET", "/incidents/2020-01-01")).find("\"incidents\": []") != std::string::npos);
            CHECK_EQ(status(sweb.handle(req("GET", "/incidents/someday"))), 400);
            CHECK_EQ(status(sweb.handle(req("POST", "/incidents/today"))), 405);
            const ActionResult ls = dk.actions().call("ledger.status", json::Value::object(), "mcp");
            CHECK(ls.ok && ls.value["today"]["incidents"].as_int() == 2 && ls.value["today"]["slot_collisions"].as_int() == 1);
            // Agents can log events while the operator has the show, but the
            // ad slots are the operator's.
            json::Value ov_on = json::Value::object();
            ov_on["on"] = true;
            CHECK(call("show.override", ov_on).ok);
            json::Value ad = json::Value::object();
            ad["break_number"] = 4;
            ad["sponsor_name"] = "Gutter Pros";
            ad["sales_rep"] = "Nia";
            CHECK(!dk.actions().call("ledger.ad.book", ad, "agent:nia").ok);
            json::Value ev = json::Value::object();
            ev["type"] = "TAKE";
            CHECK(dk.actions().call("ledger.event", ev, "agent:director").ok);
            json::Value ov_off = json::Value::object();
            ov_off["on"] = false;
            CHECK(call("show.override", ov_off).ok);
            CHECK(dk.actions().call("ledger.ad.book", ad, "agent:nia").ok);
            // Shifts: one intern in two places.
            json::Value sh = json::Value::object();
            sh["worker_id"] = "intern_17";
            sh["location"] = "STUDIO_BOOTH";
            CHECK(call("ledger.shift.in", sh).ok);
            sh["location"] = "DOWN_THE_DIAL_RADIO";
            const ActionResult s2 = call("ledger.shift.in", sh);
            CHECK(s2.ok && s2.value["also_on_shift"].size() == 1);
            // The poller read the made-up sensors: the weather card runs hot.
            std::string forecast;
            for (int k = 0; k < 200 && forecast != "THROTTLING"; ++k) {
                forecast = call("ledger.status", json::Value::object()).value["weather"]["forecast"].str();
                if (forecast != "THROTTLING")
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            CHECK(forecast == "THROTTLING");
            json::Value tw = json::Value::object();
            tw["type"] = "THROW_TO_WEATHER";
            CHECK(call("ledger.event", tw).ok);
            const ActionResult ls2 = call("ledger.status", json::Value::object());
            std::ifstream evf(ls2.value["events_file"].str());
            std::string lastline, l;
            int dup = 0;
            while (std::getline(evf, l)) {
                if (l.find("DUPLICATE_PRESENCE") != std::string::npos)
                    ++dup;
                if (!l.empty())
                    lastline = l;
            }
            CHECK_EQ(dup, 1);
            CHECK(lastline.find("WEATHER_TELEMETRY") != std::string::npos && lastline.find("\"cpu_c\":88") != std::string::npos);

            // Phase 4 on the console: with no callin.conf the show takes no
            // calls, and says so; the rig looks are the show's.
            const ActionResult cs = call("caller.status", json::Value::object());
            CHECK(cs.ok && cs.value["bridge"].str().find("off") == 0 && cs.value["rigs"].is_object());
            CHECK(!call("caller.hangup", json::Value::object()).ok);
            json::Value rg = json::Value::object();
            rg["rig"] = "gary";
            rg["state"] = "listening_annoyed";
            CHECK(call("show.rig", rg).ok);
            CHECK(call("caller.status", json::Value::object()).value["rigs"]["gary"].str() == "listening_annoyed");
            rg["state"] = "asleep";
            CHECK(!call("show.rig", rg).ok);
            CHECK(call("show.override", ov_on).ok);
            rg["state"] = "talking";
            const ActionResult blocked = dk.actions().call("show.rig", rg, "agent:director");
            CHECK(!blocked.ok && blocked.error.find("operator has taken over") != std::string::npos);
            json::Value bi = json::Value::object();
            bi["on"] = false;
            CHECK(dk.actions().call("caller.bargein", bi, "mcp").error.find("operator has taken over") !=
                  std::string::npos);
            CHECK(call("show.override", ov_off).ok);
            CHECK(post(R"({"action":"caller.status","args":{}})").find("\"ok\":true") != std::string::npos);
        }
        std::filesystem::remove_all(sdir);
    }

    CHECK_DONE();
}
