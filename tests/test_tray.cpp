// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The tray: the clock's text, CPU, GPU, memory and disk readings, and the
// alerts list on the taskbar.
#include "check.hpp"
#include "playplay/console/console.hpp"
#include "playplay/console/desktop.hpp"
#include "playplay/console/tray.hpp"

#include <unistd.h>

#include <filesystem>
#include <fstream>

using namespace playplay;
using namespace playplay::console;

namespace {

bool click(Desktop& d, const std::string& name) {
    const auto r = d.find(name);
    if (!r)
        return false;
    d.pointer_move(std::int32_t(r->x + r->w / 2), std::int32_t(r->y + r->h / 2));
    d.pointer_button(true);
    d.pointer_button(false);
    return true;
}

} // namespace

int main() {
    // /proc/stat: busy is everything but idle and iowait.
    const auto a = parse_cpu_times("cpu  100 0 100 700 100 0 0 0 0 0\ncpu0 1 2 3 4\n");
    const auto b = parse_cpu_times("cpu  200 0 150 750 100 0 0 0 0 0\n");
    CHECK(a && b);
    CHECK_EQ(a->total, std::uint64_t{1000});
    CHECK_EQ(a->idle, std::uint64_t{800});
    CHECK_EQ(busy_pct(*a, *b), 75);
    CHECK_EQ(busy_pct(*b, *a), -1);
    CHECK(!parse_cpu_times("intr 1 2 3"));
    CHECK(parse_cpu_times("cpu  1 2 3 4"));
    CHECK(!parse_cpu_times("cpu  1 2"));

    CHECK_EQ(mem_used_pct("MemTotal:       1000 kB\nMemFree: 10 kB\nMemAvailable:    250 kB\n"), 75);
    CHECK_EQ(mem_used_pct("MemFree: 10 kB\n"), -1);
    const int disk = disk_used_pct("/");
    CHECK(disk >= 0 && disk <= 100);
    CHECK_EQ(disk_used_pct("/no/such/place"), -1);

    // A made-up /sys/class/drm: the busiest card that says counts.
    char tmpl[] = "/tmp/pp-tray-XXXXXX";
    CHECK(mkdtemp(tmpl) != nullptr);
    const std::filesystem::path drm = tmpl;
    std::filesystem::create_directories(drm / "card0" / "device");
    std::filesystem::create_directories(drm / "card1" / "device");
    std::filesystem::create_directories(drm / "card1-HDMI-A-1" / "device");
    std::ofstream(drm / "card0" / "device" / "gpu_busy_percent") << "12\n";
    std::ofstream(drm / "card1" / "device" / "gpu_busy_percent") << "64\n";
    std::ofstream(drm / "card1-HDMI-A-1" / "device" / "gpu_busy_percent") << "99\n";
    CHECK_EQ(gpu_busy_pct(drm.string()), 64);
    CHECK_EQ(gpu_busy_pct((drm / "none").string()), -1);
    std::filesystem::remove_all(drm);

    std::tm t{};
    t.tm_hour = 14;
    t.tm_min = 5;
    t.tm_sec = 9;
    t.tm_wday = 3;
    t.tm_mon = 11;
    t.tm_mday = 16;
    CHECK(clock_text(t, true, true) == "14:05:09");
    CHECK(clock_text(t, true, false) == "14:05");
    CHECK(clock_text(t, false, true) == "2:05:09 PM");
    t.tm_hour = 0;
    CHECK(clock_text(t, false, false) == "12:05 AM");
    CHECK(date_text(t) == "Wed Dec 16");

    LoadMeter lm;
    lm.sample();
    usleep(50000);
    lm.sample();
    CHECK(lm.cpu() >= -1 && lm.cpu() <= 100);
    CHECK(lm.mem() >= 0 && lm.mem() <= 100);

    // The taskbar: meters, and the alerts list that opens from it.
    {
        DesktopConfig dc;
        dc.web = false;
        Desktop dk(dc);
        SwitcherConfig sc;
        sc.width = 320;
        sc.height = 180;
        sc.browser = false;
        Switcher sw(sc);
        std::string err;
        CHECK(sw.build(&err));
        std::vector<std::byte> px(std::size_t(1280) * 720 * 4);
        Frame canvas;
        canvas.desc = {1280, 720, core::PixelFormat::BGRA8};
        canvas.data = px.data();
        canvas.stride = 1280 * 4;
        auto draw = [&]() { dk.draw(canvas, sw, sw.state()); };
        dk.tick(sw.state());
        draw();
        CHECK(dk.find("tray.cpu").has_value());
        CHECK(dk.find("tray.alerts").has_value());
        dk.alert("warning", "Disk nearly full");
        dk.alert("error", "Encoder stopped");
        draw();
        CHECK(click(dk, "tray.alerts"));
        CHECK(dk.alerts_open());
        draw();
        CHECK(dk.find("alerts.dismiss.0").has_value());
        CHECK(click(dk, "alerts.dismiss.0")); // the newest
        CHECK_EQ(dk.alerts().size(), std::size_t{1});
        CHECK(dk.alerts()[0].text == "Disk nearly full");
        CHECK(dk.alerts_open());
        draw();
        CHECK(click(dk, "alerts.clear"));
        CHECK(dk.alerts().empty());
        CHECK(!dk.alerts_open());
        draw();
        CHECK(click(dk, "tray.alerts"));
        draw();
        // A click elsewhere puts the list away.
        dk.pointer_move(10, 10);
        dk.pointer_button(true);
        dk.pointer_button(false);
        CHECK(!dk.alerts_open());
        draw();
        CHECK(click(dk, "tray.cpu"));
        bool health = false;
        for (const auto& w : dk.windows())
            health |= w.app == App::Health;
        CHECK(health);
    }

    CHECK_DONE();
}
