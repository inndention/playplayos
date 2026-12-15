// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The operator console without a screen: switching, tally, scaling, keys and
// the web control's request handling.
#include "check.hpp"
#include "playplay/console/console.hpp"

#include <cstring>
#include <linux/input-event-codes.h>
#include <string>

using namespace playplay;
using namespace playplay::console;

namespace {

std::string req(const std::string& method, const std::string& target, bool header = true) {
    std::string r = method + " " + target + " HTTP/1.1\r\nHost: localhost\r\n";
    if (header)
        r += "X-PlayPlay: 1\r\n";
    return r + "\r\n";
}

int status(const std::string& resp) { return std::atoi(resp.c_str() + 9); }

void run(Switcher& sw, std::int64_t& i, int n) {
    for (int k = 0; k < n; ++k)
        sw.tick(i++);
}

} // namespace

int main() {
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

    CHECK_DONE();
}
