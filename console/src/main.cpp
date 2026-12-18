// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// playplay-console: the operator console. Runs the switcher on the house
// clock, draws the multiviewer on the machine's screen, takes keys from the
// keyboard and commands from the web control page.
#include "devices.hpp"
#include "playplay/core/airlink.hpp"
#include "playplay/core/tiers.hpp"
#include "playplay/cast/discover.hpp"
#include "playplay/console/audio.hpp"
#include "playplay/console/cast_hub.hpp"
#include "playplay/console/console.hpp"
#include "playplay/console/desktop.hpp"
#include "playplay/console/handover.hpp"
#include "playplay/console/heal.hpp"
#include "playplay/console/io.hpp"
#include "playplay/console/net.hpp"
#include "playplay/console/local_view.hpp"
#include "playplay/console/remote.hpp"
#include "playplay/console/settings.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <memory>
#include <optional>
#include <string>

using namespace playplay;
using namespace playplay::console;

namespace {

volatile std::sig_atomic_t g_stop = 0;
void on_signal(int) { g_stop = 1; }

std::int64_t now_ns() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return std::int64_t(ts.tv_sec) * 1'000'000'000 + ts.tv_nsec;
}

void usage() {
    std::fprintf(stderr,
                 "usage: playplay-console [--format 720|1080] [--rate 29.97|30|25|59.94] [--listen ADDR:PORT|off]\n"
                 "                        [--no-browser] [--browser-url URL] [--browser-backend wpe|test]\n"
                 "                        [--screen WxH] [--no-display] [--selftest-file PATH]\n"
                 "                        [--cast-port PORT|off] [--cast-host ADDR] [--cast-kbps N]\n"
                 "                        [--schedule PATH|off] [--today YYYY-MM-DD]\n"
                 "                        [--edit PROJECT.starproj] [--ai-keys PATH] [--spots DIR]\n"
                 "                        [--media DIR] [--mesh-config PATH] [--no-api]\n"
                 "                        [--cameras N (0-8, 2 by default)]\n"
                 "       playplay-console --snapshot OUT.png [--frames N] [--ops preview:3,auto,l3,crawl]\n"
                 "                        [--open APP,..] [--close APP,..] [--launcher] [--search TEXT]\n"
                 "                        [--click NAME,..] [--call \"ACTION {json}\"] [--pointer X,Y] [--multiviewer-only]\n"
                 "                        [--demo-screens] ...\n"
                 "       apps: multiviewer switcher graphics browser web health cast grid hour recipes edit spot files\n"
                 "             assistant automations settings io cg onair\n");
}

bool parse_size(const char* s, std::uint32_t& w, std::uint32_t& h) {
    unsigned a = 0, b = 0;
    if (std::sscanf(s, "%ux%u", &a, &b) != 2 || a < 320 || b < 240 || a > 7680 || b > 4320)
        return false;
    w = a;
    h = b;
    return true;
}

bool parse_ops(const std::string& s, std::vector<Command>& out) {
    std::size_t at = 0;
    while (at < s.size()) {
        std::size_t comma = s.find(',', at);
        if (comma == std::string::npos)
            comma = s.size();
        const std::string op = s.substr(at, comma - at);
        Command c;
        if (op.rfind("preview:", 0) == 0) {
            c.op = Op::Preview;
            c.value = static_cast<std::uint32_t>(std::atoi(op.c_str() + 8) - 1);
        } else if (op == "cut") {
            c.op = Op::Cut;
        } else if (op == "auto") {
            c.op = Op::Auto;
        } else if (op == "wipe") {
            c.op = Op::Wipe;
        } else if (op == "l3") {
            c.op = Op::LowerThird;
        } else if (op == "crawl") {
            c.op = Op::Crawl;
        } else {
            return false;
        }
        out.push_back(c);
        at = comma + 1;
    }
    return true;
}

bool parse_apps(const std::string& s, std::vector<App>& out) {
    std::size_t at = 0;
    while (at < s.size()) {
        std::size_t comma = s.find(',', at);
        if (comma == std::string::npos)
            comma = s.size();
        const std::string a = s.substr(at, comma - at);
        if (a == "multiviewer")
            out.push_back(App::Multiviewer);
        else if (a == "switcher")
            out.push_back(App::Switcher);
        else if (a == "graphics")
            out.push_back(App::Graphics);
        else if (a == "browser")
            out.push_back(App::BrowserInputs);
        else if (a == "web")
            out.push_back(App::WebPage);
        else if (a == "health")
            out.push_back(App::Health);
        else if (a == "cast")
            out.push_back(App::Cast);
        else if (a == "grid")
            out.push_back(App::Grid);
        else if (a == "hour")
            out.push_back(App::HourLog);
        else if (a == "recipes")
            out.push_back(App::Recipes);
        else if (a == "edit")
            out.push_back(App::StarEdit);
        else if (a == "spot")
            out.push_back(App::SpotLab);
        else if (a == "files")
            out.push_back(App::Files);
        else if (a == "assistant")
            out.push_back(App::Assistant);
        else if (a == "automations")
            out.push_back(App::Automations);
        else if (a == "settings")
            out.push_back(App::Settings);
        else if (a == "io")
            out.push_back(App::IO);
        else if (a == "cg")
            out.push_back(App::CG);
        else if (a == "onair")
            out.push_back(App::OnAir);
        else
            return false;
        at = comma + 1;
    }
    return true;
}

std::vector<std::string> split(const std::string& s) {
    std::vector<std::string> out;
    std::size_t at = 0;
    while (at <= s.size()) {
        std::size_t comma = s.find(',', at);
        if (comma == std::string::npos)
            comma = s.size();
        if (comma > at)
            out.push_back(s.substr(at, comma - at));
        at = comma + 1;
    }
    return out;
}

std::string read_selftest(const std::string& path) {
    std::ifstream f(path);
    std::string s;
    std::getline(f, s);
    return s == "passed" || s == "FAILED" ? s : std::string();
}

} // namespace

int main(int argc, char** argv) {
    SwitcherConfig cfg;
    cfg.cameras = 2;
    std::string listen = "127.0.0.1:8080", snapshot, selftest_file = "/run/playplay/selftest-result";
    std::uint32_t screen_w = 0, screen_h = 0;
    std::int64_t frames = 120;
    bool display = true, api = true, launcher = false, mv_only = false, demo_screens = false;
    CastHub::Options cast_opt;
    std::vector<Command> ops;
    std::vector<App> open_apps, close_apps;
    std::vector<std::string> clicks;
    std::vector<std::pair<std::string, std::string>> calls; // --call "ACTION {json}"
    std::string search, schedule, edit_project, ai_keys, spots, media, mesh_config;
    std::optional<playplay::sched::Date> today;
    std::int32_t pointer_x = -1, pointer_y = -1;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        const char* v = i + 1 < argc ? argv[i + 1] : nullptr;
        auto need = [&]() {
            if (!v) {
                usage();
                std::exit(2);
            }
            ++i;
            return std::string(v);
        };
        if (a == "--format") {
            const std::string f = need();
            if (f == "720") {
                cfg.width = 1280;
                cfg.height = 720;
            } else if (f == "1080") {
                cfg.width = 1920;
                cfg.height = 1080;
            } else {
                usage();
                return 2;
            }
        } else if (a == "--rate") {
            const std::string r = need();
            cfg.rate = r == "30" ? core::rates::p30 : r == "25" ? core::rates::pal_25
                     : r == "59.94" ? core::rates::ntsc_59_94 : core::rates::ntsc_29_97;
        } else if (a == "--listen") {
            listen = need();
        } else if (a == "--cameras") {
            const int n = std::atoi(need().c_str());
            if (n < 0 || n > 8) {
                usage();
                return 2;
            }
            cfg.cameras = std::uint32_t(n);
        } else if (a == "--no-api") {
            api = false;
        } else if (a == "--no-browser") {
            cfg.browser = false;
        } else if (a == "--browser-url") {
            cfg.browser_url = need();
        } else if (a == "--browser-backend") {
            cfg.browser_backend = need();
        } else if (a == "--browser-host") {
            cfg.browser_host = need();
        } else if (a == "--screen") {
            if (!parse_size(need().c_str(), screen_w, screen_h)) {
                usage();
                return 2;
            }
        } else if (a == "--no-display") {
            display = false;
        } else if (a == "--selftest-file") {
            selftest_file = need();
        } else if (a == "--schedule") {
            schedule = need();
        } else if (a == "--edit") {
            edit_project = need();
        } else if (a == "--ai-keys") {
            ai_keys = need();
        } else if (a == "--spots") {
            spots = need();
        } else if (a == "--media") {
            media = need();
        } else if (a == "--mesh-config") {
            mesh_config = need();
        } else if (a == "--today") {
            today = sched::parse_date(need());
            if (!today) {
                usage();
                return 2;
            }
        } else if (a == "--snapshot") {
            snapshot = need();
        } else if (a == "--frames") {
            frames = std::atoll(need().c_str());
        } else if (a == "--open" || a == "--close") {
            if (!parse_apps(need(), a == "--open" ? open_apps : close_apps)) {
                usage();
                return 2;
            }
        } else if (a == "--launcher") {
            launcher = true;
        } else if (a == "--search") {
            search = need();
        } else if (a == "--call") {
            const std::string what = need();
            const auto sp = what.find(' ');
            calls.push_back({what.substr(0, sp), sp == std::string::npos ? std::string("{}") : what.substr(sp + 1)});
        } else if (a == "--click") {
            clicks = split(need());
        } else if (a == "--pointer") {
            if (std::sscanf(need().c_str(), "%d,%d", &pointer_x, &pointer_y) != 2) {
                usage();
                return 2;
            }
        } else if (a == "--cast-port") {
            const std::string p = need();
            const long n = std::atol(p.c_str());
            if (p == "off")
                cast_opt.network = false;
            else if (n > 0 && n < 65536)
                cast_opt.port = static_cast<std::uint16_t>(n);
            else {
                usage();
                return 2;
            }
        } else if (a == "--cast-host") {
            cast_opt.stream_host = need();
        } else if (a == "--cast-kbps") {
            cast_opt.bitrate_kbps = std::max(500, std::min(40000, std::atoi(need().c_str())));
        } else if (a == "--demo-screens") {
            demo_screens = true;
        } else if (a == "--multiviewer-only") {
            mv_only = true;
        } else if (a == "--ops") {
            if (!parse_ops(need(), ops)) {
                usage();
                return 2;
            }
        } else {
            usage();
            return 2;
        }
    }

    cfg.playout = true; // the On Air channel's source, after the cameras
    Switcher sw(cfg);
    std::string err;
    if (!sw.build(&err)) {
        std::fprintf(stderr, "playplay-console: cannot build the switcher: %s\n", err.c_str());
        return 1;
    }
    Multiviewer mv;
    DesktopConfig dcfg;
    dcfg.browser_backend = cfg.browser_backend;
    dcfg.browser_host = cfg.browser_host;
    dcfg.web = cfg.browser;
    // The schedule lives in the service's state folder unless told otherwise.
    if (schedule.empty()) {
        if (const char* dir = std::getenv("STATE_DIRECTORY"); dir && *dir && snapshot.empty())
            schedule = std::string(dir) + "/schedule.txt";
    }
    dcfg.schedule_path = schedule == "off" ? std::string() : schedule;
    dcfg.edit_project = edit_project;
    dcfg.ai_key_file = ai_keys;
    dcfg.spot_folder = spots;
    dcfg.media_folder = media;
    dcfg.mesh_config = mesh_config;
    dcfg.today = today;
    // Settings, keys, the API token and automations live in the state folder
    // (never in snapshot mode, which must not leave anything behind).
    if (snapshot.empty())
        dcfg.state_dir = state_dir();
    Desktop desk(dcfg);

    // Cameras, control surfaces and outputs.
    IoHub::Options io_opt;
    io_opt.cameras = cfg.cameras;
    io_opt.video = sw.video_desc();
    if (!dcfg.state_dir.empty()) {
        io_opt.conf = dcfg.state_dir + "/io.conf";
        io_opt.recordings = (media.empty() ? dcfg.state_dir : media) + "/Recordings";
        // Kept out of the media library, so library sync never copies it.
        io_opt.aircheck = dcfg.state_dir + "/aircheck";
    }
    if (!snapshot.empty()) {
        // A picture must not depend on what is plugged in, or open anything.
        io_opt.hardware = false;
        io_opt.query = false;
        io_opt.roots = {"/nonexistent", "/nonexistent", "/nonexistent"};
    }
    // Network cameras: ONVIF, NDI and RTSP discovery, stream addresses and
    // PTZ heads. Passwords live in net.secret, readable by this user only.
    NetHub::Options net_opt;
    if (!dcfg.state_dir.empty()) {
        net_opt.conf = dcfg.state_dir + "/netcams.conf";
        net_opt.secret = dcfg.state_dir + "/net.secret";
    }
    net_opt.network = snapshot.empty();
    NetHub net(net_opt);
    io_opt.stream_url = [&net](const VideoDevice& d) { return net.stream_url(d); };
    V4l2Loopback cams; // before io, so it outlives the outputs that use it
    IoHub io(io_opt);
    io.attach(sw.cameras());
    // Sound cards and microphones; the playout's sound goes to the program card.
    AudioHub::Options audio_opt;
    if (!dcfg.state_dir.empty())
        audio_opt.conf = dcfg.state_dir + "/audio.conf";
    AudioHub audio(audio_opt);
    desk.attach_io(&io);
    desk.attach_net(&net);
    desk.attach_audio(&audio);
    desk.attach_playout(sw.playout(), sw.video_desc());
    net.start();
    {
        const core::CpuPlan& plan = core::process_plan();
        desk.cpu_plan_line = plan.air.empty() ? "all " + core::format_cpu_list(plan.all) + " shared"
                                              : "air " + core::format_cpu_list(plan.air) + ", others " +
                                                    core::format_cpu_list(plan.shared);
    }

    if (!snapshot.empty()) {
        CastHub::Options off = cast_opt;
        off.network = false;
        CastHub hub(off);
        if (demo_screens) {
            // Made-up screens, so a picture of the Cast window has rows to show.
            cast::Screen a;
            a.kind = cast::ScreenKind::Dlna;
            a.id = "demo:tv";
            a.name = "Lobby TV";
            a.model = "Smart TV 55";
            a.address = "192.0.2.20";
            hub.add_screen(a);
            cast::Screen b;
            b.kind = cast::ScreenKind::Chromecast;
            b.id = "demo:cc";
            b.name = "Studio monitor";
            b.model = "Chromecast";
            b.address = "192.0.2.21";
            b.port = 8009;
            hub.add_screen(b);
        }
        auto state = [&]() {
            State s = sw.state();
            hub.fill(s);
            return s;
        };
        // Offline: run the graph as fast as it goes, apply the ops spread out,
        // then draw one multiviewer picture.
        const std::uint32_t w = screen_w ? screen_w : 1920, h = screen_h ? screen_h : 1080;
        std::vector<std::byte> px(std::size_t(w) * h * 4);
        core::Frame canvas;
        canvas.desc = {w, h, core::PixelFormat::BGRA8};
        canvas.data = px.data();
        canvas.stride = w * 4;
        const std::int64_t gap = ops.empty() ? 0 : std::max<std::int64_t>(1, frames / std::int64_t(ops.size() + 1));
        std::size_t next_op = 0;
        for (std::int64_t i = 0; i < frames; ++i) {
            if (next_op < ops.size() && i == gap * std::int64_t(next_op + 1))
                sw.apply(ops[next_op++]);
            if (cfg.browser && i % 10 == 0)
                sw.poll();
            sw.tick(i);
            if (cfg.browser) { // give the browser time to draw
                const timespec ts{0, 5'000'000};
                nanosleep(&ts, nullptr);
            }
        }
        sw.selftest = read_selftest(selftest_file);
        if (mv_only) {
            mv.draw(canvas, sw, state());
        } else {
            for (App a : close_apps)
                desk.close(a);
            for (App a : open_apps)
                desk.open(a);
            desk.show_pointer = pointer_x >= 0;
            desk.tick(state());
            for (const auto& [action, text] : calls) {
                const auto args = json::parse(text);
                if (!args) {
                    std::fprintf(stderr, "playplay-console: --call %s: the arguments aren't JSON\n", action.c_str());
                    return 2;
                }
                const ActionResult r = desk.call_to_chat(action, *args);
                if (!r.ok) {
                    std::fprintf(stderr, "playplay-console: --call %s: %s\n", action.c_str(), r.error.c_str());
                    return 1;
                }
                for (const Command& c : desk.take_commands())
                    if (!hub.apply(c))
                        sw.apply(c);
                for (int k = 0; k < 40; ++k)
                    sw.tick(frames + k);
            }
            desk.draw(canvas, sw, state());
            // Click through the named places, letting the engine catch up.
            std::int64_t at = frames;
            for (const std::string& name : clicks) {
                const auto r = desk.find(name);
                if (!r) {
                    std::fprintf(stderr, "playplay-console: nothing called %s on the desktop\n", name.c_str());
                    return 1;
                }
                desk.pointer_move(std::int32_t(r->x + r->w / 2), std::int32_t(r->y + r->h / 2));
                desk.pointer_button(true);
                desk.pointer_button(false);
                for (const Command& c : desk.take_commands())
                    if (!hub.apply(c))
                        sw.apply(c);
                for (int k = 0; k < 40; ++k)
                    sw.tick(at++);
                desk.tick(state());
                desk.draw(canvas, sw, state());
            }
            if (launcher && !desk.launcher_open())
                desk.toggle_launcher();
            if (!search.empty())
                desk.set_search(search);
            if (pointer_x >= 0)
                desk.pointer_move(pointer_x, pointer_y);
            desk.draw(canvas, sw, state());
        }
        if (!gfx::save_png(snapshot, canvas, &err)) {
            std::fprintf(stderr, "playplay-console: %s\n", err.c_str());
            return 1;
        }
        std::printf("wrote %s\n", snapshot.c_str());
        return 0;
    }

    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
    std::signal(SIGPIPE, SIG_IGN);

    DrmDisplay screen;
    if (display) {
        if (screen.open(screen_w, screen_h, &err))
            std::fprintf(stderr, "playplay-console: screen %s\n", screen.describe().c_str());
        else
            std::fprintf(stderr, "playplay-console: no screen (%s); running with the web page only\n", err.c_str());
    }
    Keyboard keys;
    Pointer mouse;
    std::string inputs_seen;
    auto open_inputs = [&]() {
        inputs_seen = input_devices_signature();
        const int k = keys.open(), p = mouse.open();
        std::fprintf(stderr, "playplay-console: %d keyboard(s), %d pointer device(s)\n", k, p);
        desk.show_pointer = p > 0;
    };
    if (screen.ok()) {
        desk.config().screen = screen.describe();
        open_inputs();
        mouse.x = std::int32_t(screen.canvas().desc.width / 2);
        mouse.y = std::int32_t(screen.canvas().desc.height / 2);
        desk.pointer_move(mouse.x, mouse.y);
    } else {
        desk.show_pointer = false;
    }

    // The Plasma desktop beside the console (where it is installed): the
    // console lets go of the screen, then asks the system to start Plasma
    // by touching this file (a root path unit watches it).
    ScreenHandover handover;
    std::string plasma_request = "/run/playplay-air/desktop-open";
    if (const char* e = std::getenv("PLAYPLAY_DESKTOP_REQUEST"))
        plasma_request = e;
    auto plasma_here = [&] {
        const std::string dir = plasma_request.substr(0, plasma_request.rfind('/') + 1);
        return screen.ok() && !plasma_request.empty() && !dir.empty() &&
               ::access("/usr/bin/startplasma-wayland", X_OK) == 0 && ::access(dir.c_str(), W_OK) == 0;
    };
    desk.plasma.available = plasma_here();
    auto ask_for_plasma = [&] {
        const int fd = ::open(plasma_request.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0660);
        if (fd < 0) {
            desk.alert("warning", std::string("Couldn't ask for the desktop: ") + std::strerror(errno), "desktop");
            return;
        }
        const std::string stamp = std::to_string(std::time(nullptr)) + "\n";
        (void)!::write(fd, stamp.data(), stamp.size());
        ::close(fd);
    };
    auto release_screen = [&] {
        screen.release();
        keys.close_all();
        mouse.close_all();
        std::fprintf(stderr, "playplay-console: screen handed to the desktop\n");
    };
    // Plasma may not have let go yet when tty1 comes back: keep trying.
    bool retake_due = false;
    std::int64_t retake_tries = 0;
    auto retake_screen = [&] {
        std::string why;
        if (!screen.retake(&why)) {
            if (retake_tries++ == 20) {
                desk.alert("warning", "Couldn't take the screen back: " + why, "desktop");
                std::fprintf(stderr, "playplay-console: couldn't take the screen back: %s\n", why.c_str());
            }
            retake_due = true;
            return;
        }
        retake_due = false;
        retake_tries = 0;
        std::fprintf(stderr, "playplay-console: screen back from the desktop\n");
        open_inputs();
    };

    // Other screens on the card can be display outputs.
    if (screen.ok())
        io.attach_displays(&screen);
    // PlayPlay's loopback cameras (v4l2loopback) can be virtual outputs:
    // other programs on this box see them as webcams.
    if (!cams.all().empty())
        io.attach_virtual(&cams);
    io.start();
    audio.start();
    desk.start_aircheck();
    CastHub hub(cast_opt);
    std::fprintf(stderr, "playplay-console: %s\n", [&] {
        State s;
        hub.fill(s);
        return s.cast;
    }().c_str());

    ControlBus bus;
    WebControl web(bus);
    if (listen != "off" && api && !dcfg.state_dir.empty()) {
        // The API token is made the first time, mode 600, in the state folder.
        const std::string token = api_token(dcfg.state_dir + "/api-token");
        if (token.empty())
            std::fprintf(stderr, "playplay-console: no API token, so the API is off\n");
        else {
            web.set_actions(&desk.actions(), token);
            desk.on_new_api_token = [&web](const std::string& t) { web.set_token(t); };
        }
    }
    if (listen != "off") {
        if (web.start(listen, &err))
            std::fprintf(stderr, "playplay-console: control page on http://%s/\n", listen.c_str());
        else
            std::fprintf(stderr, "playplay-console: %s\n", err.c_str());
    }

    // Remote desktop: on when Settings says so and a password is set.
    // PlayPlay and Star Edit in windows on the Plasma desktop (playplay-view).
    LocalView local_view(view::default_socket());
    if (display) {
        std::string why;
        if (!local_view.start(&why))
            std::fprintf(stderr, "playplay-console: no desktop windows (%s)\n", why.c_str());
    }
    std::unique_ptr<RemoteDesktop> remote;
    bool remote_failed = false;
    auto remote_check = [&](bool look_up_addresses) {
        const ConsoleSettings& s = desk.settings();
        const std::string pwf = desk.remote_password_file();
        const bool want = s.remote && !pwf.empty() && !read_private(pwf).empty();
        if (remote && (!want || remote->config().listen != s.remote_listen)) {
            remote->stop();
            remote.reset();
            desk.remote_view = {};
            std::fprintf(stderr, "playplay-console: remote desktop off\n");
        }
        if (!want) {
            remote_failed = false;
            desk.remote_view.error.clear();
            return;
        }
        if (!remote && !remote_failed) {
            RemoteConfig rc;
            rc.listen = s.remote_listen;
            rc.password_file = pwf;
            rc.fps = s.remote_fps;
            auto r = std::make_unique<RemoteDesktop>(rc);
            std::string why;
            if (r->start(&why)) {
                remote = std::move(r);
                desk.remote_view.error.clear();
                look_up_addresses = true;
                std::fprintf(stderr, "playplay-console: remote desktop on %s\n", rc.listen.c_str());
            } else {
                remote_failed = true;
                desk.remote_view.error = why;
                desk.alert("warning", "Remote desktop couldn't start: " + why, "remote");
            }
        }
        if (remote) {
            remote->set_fps(s.remote_fps);
            desk.remote_view.running = true;
            desk.remote_view.viewers = remote->viewers();
            if (look_up_addresses)
                desk.remote_view.addresses = remote->addresses();
        }
    };

    // The web page's picture of the screen, a quarter of 1080p.
    std::vector<std::byte> small_px(std::size_t(960) * 540 * 4), head_px;
    core::Frame small;
    small.desc = {960, 540, core::PixelFormat::BGRA8};
    small.data = small_px.data();
    small.stride = 960 * 4;
    core::Frame headless; // drawn only for the web page when there is no screen
    if (!screen.ok()) {
        head_px.resize(std::size_t(1920) * 1080 * 4);
        headless.desc = {1920, 1080, core::PixelFormat::BGRA8};
        headless.data = head_px.data();
        headless.stride = 1920 * 4;
    }

    // The frame clock is the air path: the air cores and real-time priority.
    // Threads it starts from here on say their own tier and leave those cores.
    {
        const core::TierResult air = core::set_thread_tier(core::Tier::Air);
        desk.cpu_plan_line += air.realtime ? ", real-time" : air.nice < 0 ? ", raised priority" : ", ordinary priority";
        std::fprintf(stderr, "playplay-console: CPUs %s%s%s\n", desk.cpu_plan_line.c_str(),
                     air.note.empty() ? "" : " (", air.note.empty() ? "" : (air.note + ")").c_str());
    }
    // Self-healing: filler in program's place when it goes dead, and the
    // air link the standby engine watches in case this program stops.
    Healer healer(sw.video_desc());
    core::AirLink air;
    {
        std::string why;
        if (!air.open(core::default_air_link_path(), &why))
            std::fprintf(stderr, "playplay-console: no standby engine link (%s)\n", why.c_str());
    }
    desk.attach_heal(&healer, air.ok() ? &air : nullptr);
    air.console_format(sw.video_desc().width, sw.video_desc().height, std::uint32_t(cfg.rate.num),
                       std::uint32_t(cfg.rate.den));
    std::uint32_t net_outputs = 0; // network outputs on air, for the standby engine
    bool held = false;
    core::systemd_notify("READY=1");

    const std::int64_t period = 1'000'000'000LL * cfg.rate.den / cfg.rate.num;
    const std::int64_t start = now_ns();
    std::int64_t index = 0;
    while (!g_stop) {
        if (screen.ok()) {
            const std::int64_t ms = now_ns() / 1'000'000;
            ScreenHandover::Step step = ScreenHandover::Step::None;
            if (desk.take_plasma_request()) {
                step = handover.request(ms);
                if (step == ScreenHandover::Step::Release)
                    release_screen();
                step = ScreenHandover::Step::None;
                ask_for_plasma();
            }
            if (index % 15 == 0) {
                step = handover.tick(active_vt(), ms);
                if (step == ScreenHandover::Step::Release)
                    retake_due = false;
                else if (step == ScreenHandover::Step::None && retake_due && handover.owned())
                    step = ScreenHandover::Step::Retake;
            }
            if (step == ScreenHandover::Step::Release)
                release_screen();
            else if (step == ScreenHandover::Step::Retake)
                retake_screen();
            if (handover.take_gave_up())
                desk.alert("warning", "The desktop didn't start, so the console has the screen back.", "desktop");
            desk.plasma.starting = handover.waiting();
            desk.plasma.showing = !handover.owned() && !handover.waiting();
        }
        for (const KeyPress& k : keys.read())
            desk.key(k);
        if (screen.ok())
            for (const Pointer::Event& e : mouse.read(screen.canvas().desc.width, screen.canvas().desc.height)) {
                desk.pointer_move(e.x, e.y);
                if (e.button && e.secondary)
                    desk.pointer_secondary(e.down);
                else if (e.button)
                    desk.pointer_button(e.down);
            }
        if (index % 15 == 0)
            remote_check(index % 300 == 0);
        if (remote) {
            for (const RemoteInput& in : remote->take_input()) {
                if (in.kind == RemoteInput::Kind::Move)
                    desk.pointer_move(in.x, in.y);
                else if (in.kind == RemoteInput::Kind::Button && in.secondary)
                    desk.pointer_secondary(in.down);
                else if (in.kind == RemoteInput::Kind::Button)
                    desk.pointer_button(in.down);
                else
                    desk.key(in.key);
            }
            for (const RemoteDesktop::Note& n : remote->take_notes())
                desk.alert(n.level, n.text, "remote");
        }
        local_view.poll();
        for (const ViewInput& in : local_view.take_input()) {
            if (in.kind == ViewInput::Kind::Move)
                desk.pointer_move(in.x, in.y);
            else if (in.kind == ViewInput::Kind::Button) {
                if (in.button == view::kBtnLeft)
                    desk.pointer_button(in.down);
                else if (in.button == view::kBtnRight)
                    desk.pointer_secondary(in.down);
            } else if (in.kind == ViewInput::Kind::Key)
                desk.key(in.key);
            else {
                std::vector<App> apps;
                if (parse_apps(in.app, apps))
                    for (App a : apps)
                        desk.open(a);
            }
        }
        for (const Command& c : desk.take_commands())
            if (!hub.apply(c))
                sw.apply(c);
        for (const Command& c : bus.take())
            if (!hub.apply(c))
                sw.apply(c);
        // The screen's driver can load after we start: keep looking for it.
        if (display && !screen.ok() && index > 0 && index % 60 == 0 &&
            screen.open(screen_w, screen_h, &err)) {
            std::fprintf(stderr, "playplay-console: screen %s\n", screen.describe().c_str());
            desk.config().screen = screen.describe();
            open_inputs();
            desk.plasma.available = plasma_here();
        }
        // Notice keyboards and mice plugged in later (checked twice a second).
        if (screen.shown() && index % 15 == 0 && input_devices_signature() != inputs_seen)
            open_inputs();

        const std::int64_t t0 = now_ns();
        sw.tick(index);
        sw.tick_us = (now_ns() - t0) / 1000;
        const std::int64_t t1 = now_ns();
        const std::uint32_t pgm = sw.program_index();
        const FrameRef& out = healer.pass(sw.program(), {pgm, sw.source_name(pgm), sw.program_live()}, t1 / 1'000'000);
        hub.offer(out);
        // While the standby engine is still sending filler (this program has
        // just started again), hold the outputs so the two never send at once.
        const bool hold = air.hold_outputs(t1);
        if (hold != held) {
            held = hold;
            std::fprintf(stderr, "playplay-console: %s\n",
                         hold ? "the standby engine has the outputs; holding ours" : "outputs back from the standby engine");
        }
        if (!hold) {
            // Outputs can carry program, preview, any switcher input or a
            // multiviewer layout.
            struct Routed final : ProgramSources {
                const Switcher& sw_;
                const FrameRef& pgm_;
                Desktop& desk_;
                std::int64_t index_;
                Routed(const Switcher& s2, const FrameRef& p, Desktop& d, std::int64_t i)
                    : sw_(s2), pgm_(p), desk_(d), index_(i) {}
                const FrameRef* frame(int code) const noexcept override {
                    if (code == kSourceProgram)
                        return &pgm_;
                    if (code == kSourcePreview)
                        return &sw_.preview();
                    if (code >= 0 && std::size_t(code) < sw_.source_count())
                        return &sw_.source(std::size_t(code));
                    if (code <= kSourceMultiview(1) && code >= kSourceMultiview(16)) {
                        try {
                            return desk_.multiview_frame(std::uint32_t(kSourceMultiview(1) - code + 1), sw_, index_);
                        } catch (...) {
                            return nullptr;
                        }
                    }
                    return nullptr;
                }
            };
            io.offer(Routed(sw, out, desk, index));
        }
        if (index % 30 == 0) {
            net_outputs = 0;
            for (const OutputInfo& o : io.outputs())
                net_outputs += o.cfg.on && o.cfg.kind == "udp";
        }
        air.console_beat(net_outputs, t1);
        if (index % 15 == 0)
            core::systemd_notify("WATCHDOG=1");
        if (index % 15 == 0) {
            sw.poll();
            sw.selftest = read_selftest(selftest_file);
        }
        State st = sw.state();
        st.filler = healer.filler_on();
        hub.fill(st);
        audio.on_air(int(st.program)); // inputs that follow a camera hear it go to air
        // Actions queued by the API, the assistant's turns and automations.
        desk.tick(st);
        const std::int64_t due = start + (index + 1) * period;
        core::Frame& canvas = screen.ok() ? screen.canvas() : headless;
        const bool share = index % 20 == 0;
        const bool remote_due = remote && remote->frame_due(now_ns());
        const bool view_due = local_view.frame_due(now_ns());
        // Draw the screen only when there is time left in this frame.
        // (While the desktop has the screen, draw only for the web page, the
        // remote desktop and windows on the desktop, as without a screen.)
        if ((screen.shown() && now_ns() < due - period / 3) ||
            (!screen.shown() && (share || remote_due || view_due))) {
            desk.draw(canvas, sw, st);
            screen.present();
        }
        if (remote_due)
            remote->offer(canvas, now_ns());
        if (view_due)
            local_view.offer(canvas, now_ns());
        if (share) {
            blit_scaled(canvas, small, {0, 0, 960, 540});
            bus.publish(st, &small);
        }

        ++index;
        std::int64_t next = start + index * period;
        const std::int64_t now = now_ns();
        if (now > next + period) {
            // Fell behind: count it and rejoin the house clock.
            const std::int64_t behind = (now - next) / period;
            sw.late += static_cast<std::uint64_t>(behind);
            index += behind;
            next = start + index * period;
        }
        timespec ts{static_cast<time_t>(next / 1'000'000'000), static_cast<long>(next % 1'000'000'000)};
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr);
    }
    std::fprintf(stderr, "playplay-console: stopping\n");
    audio.stop();
    io.stop(); // display outputs let go of their screens before the screen code goes
    return 0;
}
