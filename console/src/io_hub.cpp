// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The I/O hub: keeps the camera sources fed as devices come and go, reads
// the control surfaces, runs the outputs and keeps io.conf.
#include "playplay/console/io.hpp"
#include "playplay/core/tiers.hpp"
#include "playplay/console/net.hpp"
#include "playplay/console/ndi.hpp"
#include "playplay/console/out_shape.hpp"
#include "playplay/edit/json.hpp"

#ifdef PLAYPLAY_CAST_HAVE_ENCODER
#include "playplay/cast/feed.hpp"
#endif
#include "playplay/cast/stream.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <linux/input.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sstream>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

namespace playplay::console {

namespace fs = std::filesystem;

namespace {

std::int64_t mono_ms() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

std::string trim(std::string s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
        s.pop_back();
    std::size_t i = 0;
    while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i])))
        ++i;
    return s.substr(i);
}

std::vector<std::string> split_bar(const std::string& s, std::size_t parts) {
    std::vector<std::string> out;
    std::size_t pos = 0;
    while (out.size() + 1 < parts) {
        const auto bar = s.find('|', pos);
        if (bar == std::string::npos)
            break;
        out.push_back(trim(s.substr(pos, bar - pos)));
        pos = bar + 1;
    }
    out.push_back(trim(s.substr(pos)));
    return out;
}

/// Why an output's shape settings are wrong, or empty when they're fine.
std::string shape_ok(const std::string& size, const std::string& stretch, const std::string& rate,
                     const std::string& retime) {
    std::uint32_t w = 0, h = 0;
    core::Rate r{};
    if (!size.empty() && !parse_out_size(size, w, h))
        return "a size is WIDTHxHEIGHT, like 1920x1080 (an even width, 16 to 7680 by 16 to 4320)";
    if (!known_stretch(stretch))
        return "the stretch filter is nearest, bilinear, bicubic or lanczos";
    if (!rate.empty() && !parse_out_rate(rate, r))
        return "a rate is like 59.94, 50, 29.97, 25, 24 or 60000/1001";
    if (retime != "blend" && retime != "repeat")
        return "a rate changes by blend (smooth) or repeat";
    return {};
}

bool clean_text(const std::string& s, std::size_t max) {
    if (s.empty() || s.size() > max)
        return false;
    for (char c : s)
        if (c == '|' || c == '\n' || c == '\r' || static_cast<unsigned char>(c) < 0x20)
            return false;
    return true;
}

bool parse_hostport(const std::string& t, std::string& host, std::string& port) {
    if (t.empty() || t.size() > 255 || t.find(' ') != std::string::npos)
        return false;
    std::string h, p;
    if (t.front() == '[') {
        const auto close = t.find(']');
        if (close == std::string::npos || close + 2 > t.size() || t[close + 1] != ':')
            return false;
        h = t.substr(1, close - 1);
        p = t.substr(close + 2);
    } else {
        const auto colon = t.rfind(':');
        if (colon == std::string::npos || t.find(':') != colon)
            return false;
        h = t.substr(0, colon);
        p = t.substr(colon + 1);
    }
    if (h.empty() || p.empty() || p.size() > 5 || !std::all_of(p.begin(), p.end(), ::isdigit))
        return false;
    const int n = std::atoi(p.c_str());
    if (n < 1 || n > 65535)
        return false;
    host = h;
    port = p;
    return true;
}

bool reads_as_surface(const InputDevice& d) {
    switch (d.kind) {
    case InputKind::Gamepad:
    case InputKind::Jog:
    case InputKind::Keypad:
    case InputKind::Midi:
    case InputKind::StreamDeck:
        return true;
    default:
        return false;
    }
}

} // namespace

bool output_kind_built(const std::string& kind) {
    if (kind == "ndi")
        return ndi_available();
    if (kind == "display" || kind == "virtual")
        return true; // it needs a spare screen or camera, checked when it starts
#ifdef PLAYPLAY_CAST_HAVE_ENCODER
    return kind == "udp" || kind == "file";
#else
    (void)kind;
    return false;
#endif
}

bool IoHub::encoder() noexcept {
#ifdef PLAYPLAY_CAST_HAVE_ENCODER
    return true;
#else
    return false;
#endif
}

struct IoHub::Impl {
    Options o;
    mutable std::mutex m;
    Devices devs;
    bool scanned = false;

    struct Slot {
        CameraSource* src = nullptr;
        std::string name, want = "auto", device, device_name, state = "no camera";
        std::thread th;
        std::atomic<bool> stop{false}, running{false};
        std::atomic<std::uint64_t> frames{0};
        std::int64_t retry_ms = 0;
        std::string failed_device;
        bool reopen = false;
    };
    std::vector<std::unique_ptr<Slot>> slots;
    std::vector<VideoDevice> network;

    std::vector<std::string> claims;
    std::vector<Binding> binds;
    bool learning = false;
    std::string learned;
    std::deque<TriggerEvent> fired;
    std::map<std::string, int> last_value;
    std::vector<std::pair<std::string, std::string>> alerts;

    std::uint64_t surf_gen = 1;
    std::vector<InputDevice> surf_want;

    std::thread scan_th, surf_th;
    std::atomic<bool> quit{false};
    std::condition_variable cv;
    bool started = false;

    // The newest picture of an output's source, for an NDI or display
    // output's own thread.
    struct PicMail {
        std::mutex m;
        std::condition_variable cv;
        std::vector<std::uint8_t> buf;
        std::uint32_t w = 0, h = 0, stride = 0;
        core::Rate rate{};
        bool fresh = false;
        std::atomic<int> src{kSourceProgram};
    };
    struct Out {
        OutputConfig cfg;
        std::string state = "off";
        std::atomic<std::uint64_t> bytes{0};
        std::thread th;
        std::atomic<bool> stop{false};
        std::shared_ptr<PicMail> mail;
    };
    std::vector<std::unique_ptr<Out>> outs;
    DisplayHeads* displays = nullptr;
    VirtualCams* vcams = nullptr;
    std::mutex pic_m; // the engine only ever try-locks it
    std::vector<std::shared_ptr<PicMail>> pic_mails;
    std::atomic<int> pic_live{0};
    // One encoder per routed source ("program", "preview", "input:N"): every
    // stream and recording of that source reads the same feed.
    struct Feed {
        std::string key; // under feed_m; empty when free
        std::atomic<int> src{kSourceProgram};
        std::unique_ptr<cast::LiveStream> stream;
#ifdef PLAYPLAY_CAST_HAVE_ENCODER
        std::unique_ptr<cast::ProgramFeed> feed;
        std::atomic<cast::ProgramFeed*> ptr{nullptr};
#endif
    };
    static constexpr std::size_t kFeeds = 6;
    std::mutex feed_m; // makes and retires feeds (never the engine)
    std::array<Feed, kFeeds> feeds;
    std::atomic<int> in_offer{0};

    Feed* feed_for(const std::string& key) { // under feed_m
        for (auto& f : feeds)
            if (f.key == key)
                return &f;
        return nullptr;
    }
    cast::LiveStream* stream_for(const std::string& key) {
        std::lock_guard<std::mutex> l(feed_m);
        Feed* f = feed_for(key);
        return f ? f->stream.get() : nullptr;
    }

    // The aircheck. Its thread reads the shared feed like an output does.
    std::mutex air_m; // the ring and its settings
    std::unique_ptr<AircheckRing> ring;
    AircheckConfig air_cfg{};
    std::thread air_th, save_th;
    std::atomic<bool> air_stop{false}, saving{false};
    std::string air_state = "off"; // under m
    std::string save_name;         // under m

    void say(std::string level, std::string text) {
        std::lock_guard<std::mutex> l(m);
        alert(std::move(level), std::move(text));
    }
    void set_air_state(std::string st) {
        std::lock_guard<std::mutex> l(m);
        air_state = std::move(st);
    }

    void alert(std::string level, std::string text) {
        alerts.emplace_back(std::move(level), std::move(text));
        if (alerts.size() > 50)
            alerts.erase(alerts.begin());
    }

    // ------------------------------------------------------------- conf
    void load() {
        if (o.conf.empty())
            return;
        std::ifstream f(o.conf);
        std::string line;
        while (std::getline(f, line)) {
            line = trim(line);
            if (line.empty() || line[0] == '#')
                continue;
            const auto eq = line.find('=');
            if (eq == std::string::npos)
                continue;
            const std::string k = trim(line.substr(0, eq)), v = trim(line.substr(eq + 1));
            if (k.rfind("camera.", 0) == 0) {
                const int n = std::atoi(k.c_str() + 7);
                if (n >= 1 && std::size_t(n) <= slots.size() && !v.empty())
                    slots[std::size_t(n - 1)]->want = v;
            } else if (k == "claim") {
                if (!v.empty() && std::find(claims.begin(), claims.end(), v) == claims.end())
                    claims.push_back(v);
            } else if (k == "bind") {
                const auto p = split_bar(v, 4);
                if (p.size() == 4 && !p[0].empty() && !p[1].empty()) {
                    Binding b{p[0], p[1], p[3].empty() ? "{}" : p[3], p[2]};
                    binds.push_back(std::move(b));
                }
            } else if (k == "output") {
                const auto p = split_bar(v, 10);
                if (p.size() >= 5 && !p[0].empty()) {
                    auto out = std::make_unique<Out>();
                    out->cfg.name = p[0];
                    out->cfg.kind = p[1];
                    out->cfg.target = p[2];
                    out->cfg.kbps = std::max(500, std::atoi(p[3].c_str()));
                    out->cfg.on = p[4] == "on";
                    if (p.size() >= 6 && output_source_code(p[5]) != kSourceNone)
                        out->cfg.source = p[5];
                    if (p.size() == 10 && shape_ok(p[6], p[7], p[8], p[9]).empty()) {
                        out->cfg.size = p[6];
                        out->cfg.stretch = p[7];
                        out->cfg.rate = p[8];
                        out->cfg.retime = p[9];
                    }
                    outs.push_back(std::move(out));
                }
            }
        }
    }

    void save() { // under m
        if (o.conf.empty())
            return;
        std::ostringstream s;
        s << "# PlayPlay OS inputs and outputs. The I/O window writes this file.\n";
        for (std::size_t i = 0; i < slots.size(); ++i)
            s << "camera." << i + 1 << " = " << slots[i]->want << "\n";
        for (const auto& c : claims)
            s << "claim = " << c << "\n";
        for (const auto& b : binds)
            s << "bind = " << b.trigger << " | " << b.action << " | " << b.label << " | " << b.args << "\n";
        for (const auto& out : outs)
            s << "output = " << out->cfg.name << " | " << out->cfg.kind << " | " << out->cfg.target << " | "
              << out->cfg.kbps << " | " << (out->cfg.on ? "on" : "off") << " | " << out->cfg.source << " | "
              << out->cfg.size << " | " << out->cfg.stretch << " | " << out->cfg.rate << " | " << out->cfg.retime
              << "\n";
        std::error_code ec;
        fs::create_directories(fs::path(o.conf).parent_path(), ec);
        const std::string tmp = o.conf + ".tmp";
        {
            std::ofstream f(tmp, std::ios::trunc);
            if (!f)
                return;
            f << s.str();
        }
        fs::rename(tmp, o.conf, ec);
    }

    // ---------------------------------------------------------- cameras
    void run_capture(Slot* s, std::unique_ptr<Grabber> g) {
        std::string err;
        const core::FrameDesc& pd = s->src->pool().desc();
        if (pd.width != o.video.width || pd.height != o.video.height || pd.format != o.video.format)
            err = "the camera source and the hub disagree on the picture size";
        if (!err.empty() || !g->open(&err)) {
            std::lock_guard<std::mutex> l(m);
            s->state = "failed: " + err;
            s->retry_ms = mono_ms() + 5000;
            s->failed_device = s->device;
            s->running = false;
            return;
        }
        {
            std::lock_guard<std::mutex> l(m);
            s->state = "live " + g->describe();
        }
        while (!s->stop.load()) {
            FrameRef f = s->src->pool().acquire();
            if (!f) {
                std::this_thread::sleep_for(std::chrono::milliseconds(3));
                continue;
            }
            std::string e;
            if (g->grab(*f, 200, &e)) {
                s->frames.fetch_add(1);
                s->src->publish(std::move(f));
            } else if (!e.empty()) {
                std::lock_guard<std::mutex> l(m);
                s->state = "failed: " + e;
                s->retry_ms = mono_ms() + 5000;
                s->failed_device = s->device;
                break;
            }
        }
        g.reset();
        s->running = false;
    }

    void stop_capture(Slot& s) {
        s.stop = true;
        if (s.th.joinable())
            s.th.join();
        s.stop = false;
        s.running = false;
        if (s.src)
            s.src->clear();
    }

    void reconcile() {
        struct Plan {
            Slot* s;
            bool stop;
            std::optional<VideoDevice> start;
        };
        std::vector<Plan> plans;
        {
            std::lock_guard<std::mutex> l(m);
            const std::int64_t now = mono_ms();
            std::vector<const VideoDevice*> cams;
            for (const auto& d : devs.video)
                if (d.capture)
                    cams.push_back(&d);
            auto find = [&](const std::string& id) -> const VideoDevice* {
                for (auto* d : cams)
                    if (d->id == id)
                        return d;
                return nullptr;
            };
            std::vector<std::string> pinned, used;
            for (const auto& s : slots)
                if (s->want != "auto" && s->want != "none")
                    pinned.push_back(s->want);
            auto taken = [&](const std::string& id) {
                return std::find(pinned.begin(), pinned.end(), id) != pinned.end() ||
                       std::find(used.begin(), used.end(), id) != used.end();
            };
            // Slots that keep what they have go first, so a new camera never
            // moves one that is live.
            std::vector<std::string> target(slots.size());
            for (std::size_t i = 0; i < slots.size(); ++i) {
                Slot& s = *slots[i];
                if (s.want == "none")
                    continue;
                if (s.want != "auto") {
                    if (find(s.want))
                        target[i] = s.want;
                    continue;
                }
                if (!s.device.empty() && find(s.device) &&
                    std::find(pinned.begin(), pinned.end(), s.device) == pinned.end()) {
                    target[i] = s.device;
                    used.push_back(s.device);
                }
            }
            for (std::size_t i = 0; i < slots.size(); ++i) {
                Slot& s = *slots[i];
                if (s.want != "auto" || !target[i].empty())
                    continue;
                for (auto* d : cams)
                    if (d->driver != "network" && !taken(d->id)) {
                        target[i] = d->id;
                        used.push_back(d->id);
                        break;
                    }
            }
            for (std::size_t i = 0; i < slots.size(); ++i) {
                Slot& s = *slots[i];
                const std::string& t = target[i];
                const bool failed_wait = !t.empty() && t == s.failed_device && now < s.retry_ms;
                if (t == s.device && !s.reopen && (t.empty() || s.running || failed_wait))
                    continue;
                s.reopen = false;
                Plan p{&s, s.running || s.th.joinable(), std::nullopt};
                if (t != s.device && !s.device.empty() && !t.empty() && scanned)
                    alert("info", s.name + ": " + find(t)->name + " is on it now");
                else if (t.empty() && !s.device.empty() && scanned)
                    alert("warning", s.name + ": " + (s.device_name.empty() ? s.device : s.device_name) +
                                         " was unplugged");
                else if (!t.empty() && s.device.empty() && scanned)
                    alert("info", s.name + ": " + find(t)->name + " plugged in");
                if (t.empty()) {
                    s.device.clear();
                    s.device_name.clear();
                    s.state = s.want == "none" ? "off" : s.want == "auto" ? "no camera" : "waiting for " + s.want;
                } else {
                    const VideoDevice* d = find(t);
                    s.device = t;
                    s.device_name = d->name;
                    s.state = "starting";
                    if (t != s.failed_device)
                        s.retry_ms = 0;
                    p.start = *d;
                }
                plans.push_back(std::move(p));
            }
            scanned = true;
        }
        for (auto& p : plans) {
            if (p.stop)
                stop_capture(*p.s);
            if (p.start && p.s->src) {
                std::unique_ptr<Grabber> g;
                if (o.grabber)
                    g = o.grabber(*p.start, o.video);
                else if (p.start->driver == "network")
                    g = is_ndi_node(p.start->node) ? ndi_grabber(ndi_name_of(p.start->node), o.video)
                                                   : stream_grabber(o.stream_url ? o.stream_url(*p.start) : p.start->node,
                                                                    o.video);
                else
                    g = v4l2_grabber(*p.start, o.video);
                if (!g)
                    continue;
                p.s->running = true;
                p.s->th = std::thread([this, s = p.s, gr = std::move(g)]() mutable { playplay::core::set_thread_tier(playplay::core::Tier::Air); run_capture(s, std::move(gr)); });
            }
        }
    }

    // --------------------------------------------------------- scanning
    void rescan() {
        Devices d = scan_devices(o.roots, o.query);
        {
            std::lock_guard<std::mutex> l(m);
            d.video.insert(d.video.end(), network.begin(), network.end());
            devs = std::move(d);
            update_surfaces();
        }
        reconcile();
    }

    void update_surfaces() { // under m
        std::vector<InputDevice> want;
        for (const auto& d : devs.inputs)
            if (reads_as_surface(d) || std::find(claims.begin(), claims.end(), d.id) != claims.end())
                want.push_back(d);
        auto sig = [](const std::vector<InputDevice>& v) {
            std::string s;
            for (const auto& d : v)
                s += d.id + "@" + d.node + ";";
            return s;
        };
        if (sig(want) != sig(surf_want) || claims_changed) {
            surf_want = std::move(want);
            ++surf_gen;
            claims_changed = false;
        }
    }
    bool claims_changed = false;

    void scan_loop(IoHub* hub) {
        while (!quit.load()) {
            rescan();
            hub->scans_.fetch_add(1);
            std::unique_lock<std::mutex> l(m);
            cv.wait_for(l, std::chrono::milliseconds(o.scan_ms), [&] { return quit.load(); });
        }
    }

    // ------------------------------------------------- control surfaces
    void fire(TriggerEvent e) {
        std::lock_guard<std::mutex> l(m);
        const auto prev = last_value.find(e.trigger);
        if (e.trigger.find(":cc:") != std::string::npos) {
            const int before = prev == last_value.end() ? 0 : prev->second;
            e.press = before < 64 && e.value >= 64;
        }
        last_value[e.trigger] = e.value;
        if (learning) {
            if (e.press) {
                learned = e.trigger;
                learning = false;
            }
            return;
        }
        for (const auto& b : binds)
            if (b.trigger == e.trigger) {
                if (e.press || binding_uses_value(b.args)) {
                    fired.push_back(e);
                    if (fired.size() > 256)
                        fired.pop_front();
                }
                break;
            }
    }

    void surface_loop() {
        struct Open {
            InputDevice d;
            int fd = -1;
            MidiParser midi;
            std::vector<std::uint8_t> deck;
        };
        std::vector<Open> open;
        std::uint64_t gen = 0;
        auto close_all = [&] {
            for (auto& x : open)
                if (x.fd >= 0)
                    ::close(x.fd);
            open.clear();
        };
        while (!quit.load()) {
            {
                std::lock_guard<std::mutex> l(m);
                if (gen != surf_gen) {
                    gen = surf_gen;
                    close_all();
                    for (const auto& d : surf_want) {
                        Open x;
                        x.d = d;
                        x.fd = ::open(d.node.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
                        if (x.fd < 0)
                            continue;
                        const bool claimed = std::find(claims.begin(), claims.end(), d.id) != claims.end();
                        if (claimed && d.node.find("/input/event") != std::string::npos)
                            (void)ioctl(x.fd, EVIOCGRAB, 1); // its keys stop typing
                        open.push_back(std::move(x));
                    }
                }
            }
            std::vector<pollfd> pf;
            for (const auto& x : open)
                pf.push_back({x.fd, POLLIN, 0});
            if (pf.empty()) {
                std::unique_lock<std::mutex> l(m);
                cv.wait_for(l, std::chrono::milliseconds(250), [&] { return quit.load() || gen != surf_gen; });
                continue;
            }
            if (::poll(pf.data(), pf.size(), 250) <= 0)
                continue;
            for (std::size_t i = 0; i < pf.size(); ++i) {
                if (!(pf[i].revents & POLLIN))
                    continue;
                Open& x = open[i];
                const std::string& id = x.d.id;
                if (x.d.kind == InputKind::Midi) {
                    std::uint8_t buf[256];
                    const ssize_t n = ::read(x.fd, buf, sizeof buf);
                    if (n <= 0)
                        continue;
                    for (const auto& ev : x.midi.feed(buf, std::size_t(n))) {
                        TriggerEvent t;
                        t.trigger = "midi:" + id + (ev.note ? ":note:" : ":cc:") + std::to_string(ev.channel) + ":" +
                                    std::to_string(ev.number);
                        t.device = x.d.name;
                        t.value = ev.value;
                        t.press = ev.note;
                        fire(std::move(t));
                    }
                } else if (x.d.kind == InputKind::StreamDeck) {
                    // Untested on hardware. Key reports start with 1; the
                    // newer models put three more header bytes first.
                    std::uint8_t buf[1024];
                    const ssize_t n = ::read(x.fd, buf, sizeof buf);
                    if (n < 2 || buf[0] != 0x01)
                        continue;
                    const bool v1 = x.d.product == 0x0060 || x.d.product == 0x0063;
                    const std::size_t off = v1 ? 1 : 4;
                    if (std::size_t(n) <= off)
                        continue;
                    std::vector<std::uint8_t> keys(buf + off, buf + n);
                    if (x.deck.size() != keys.size())
                        x.deck.assign(keys.size(), 0);
                    for (std::size_t k = 0; k < keys.size() && k < 64; ++k) {
                        if (keys[k] && !x.deck[k]) {
                            TriggerEvent t;
                            t.trigger = "deck:" + id + ":" + std::to_string(k + 1);
                            t.device = x.d.name;
                            fire(std::move(t));
                        }
                    }
                    x.deck = std::move(keys);
                } else {
                    input_event ev[32];
                    const ssize_t n = ::read(x.fd, ev, sizeof ev);
                    if (n <= 0)
                        continue;
                    for (std::size_t k = 0; k < std::size_t(n) / sizeof(input_event); ++k) {
                        const input_event& e = ev[k];
                        TriggerEvent t;
                        t.device = x.d.name;
                        if (e.type == EV_KEY && e.value == 1) {
                            t.trigger = "key:" + id + ":" + std::to_string(e.code);
                        } else if (e.type == EV_ABS && e.code >= ABS_HAT0X && e.code <= ABS_HAT3Y && e.value != 0) {
                            t.trigger = "abs:" + id + ":" + std::to_string(e.code) + (e.value > 0 ? ":+" : ":-");
                        } else if (e.type == EV_REL && e.code != REL_X && e.code != REL_Y && e.value != 0) {
                            t.trigger = "rel:" + id + ":" + std::to_string(e.code) + (e.value > 0 ? ":+" : ":-");
                            t.value = e.value;
                        } else {
                            continue;
                        }
                        fire(std::move(t));
                    }
                }
            }
        }
        close_all();
    }

    // ---------------------------------------------------------- outputs
    Out* find_out(const std::string& name) {
        for (auto& x : outs)
            if (x->cfg.name == name)
                return x.get();
        return nullptr;
    }

    bool ensure_feed(const std::string& key, int kbps, std::string* error) {
#ifdef PLAYPLAY_CAST_HAVE_ENCODER
        std::lock_guard<std::mutex> l(feed_m);
        if (feed_for(key))
            return true;
        if (o.video.width == 0) {
            if (error)
                *error = "the program format is not known yet";
            return false;
        }
        const int code = output_source_code(key);
        if (code == kSourceNone) {
            if (error)
                *error = "no source called " + key;
            return false;
        }
        Feed* f = feed_for({});
        if (!f) {
            if (error)
                *error = "every encoder is busy (" + std::to_string(kFeeds) + " sources can go out at once)";
            return false;
        }
        f->stream = std::make_unique<cast::LiveStream>(1.0, 4);
        core::FrameDesc d = o.video;
        d.fields = core::FieldOrder::Progressive;
        f->feed = std::make_unique<cast::ProgramFeed>(*f->stream, d, kbps);
        if (!f->feed->ok()) {
            if (error)
                *error = "the encoder did not start: " + f->feed->error();
            f->feed.reset();
            f->stream.reset();
            return false;
        }
        f->key = key;
        f->src.store(code);
        f->ptr.store(f->feed.get());
        return true;
#else
        (void)key;
        (void)kbps;
        if (error)
            *error = "this build has no H.264 encoder";
        return false;
#endif
    }

    void retire_feed(const std::string& key) {
#ifdef PLAYPLAY_CAST_HAVE_ENCODER
        std::lock_guard<std::mutex> l(feed_m);
        Feed* f = feed_for(key);
        if (!f || key.empty())
            return;
        f->ptr.store(nullptr);
        while (in_offer.load() > 0)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        f->feed.reset();
        f->stream.reset();
        f->key.clear();
#else
        (void)key;
#endif
    }

    void retire_all_feeds() {
        std::vector<std::string> keys;
        {
            std::lock_guard<std::mutex> l(feed_m);
            for (auto& f : feeds)
                if (!f.key.empty())
                    keys.push_back(f.key);
        }
        for (const auto& k : keys)
            retire_feed(k);
    }

    void run_output(Out* x) {
        cast::LiveStream* s = stream_for(x->cfg.source);
        if (!s)
            return;
        const int reader = s->open_reader();
        int sock = -1;
        sockaddr_storage to{};
        socklen_t to_len = 0;
        std::FILE* file = nullptr;
        std::string where;
        auto set_state = [&](std::string st) {
            std::lock_guard<std::mutex> l(m);
            x->state = std::move(st);
        };
        if (x->cfg.kind == "udp") {
            std::string host, port;
            parse_hostport(x->cfg.target, host, port);
            addrinfo hints{}, *res = nullptr;
            hints.ai_socktype = SOCK_DGRAM;
            if (getaddrinfo(host.c_str(), port.c_str(), &hints, &res) != 0 || !res) {
                set_state("failed: can't find " + host);
                s->close_reader(reader);
                return;
            }
            std::memcpy(&to, res->ai_addr, res->ai_addrlen);
            to_len = res->ai_addrlen;
            sock = ::socket(res->ai_family, SOCK_DGRAM | SOCK_CLOEXEC, 0);
            freeaddrinfo(res);
            if (sock < 0) {
                set_state(std::string("failed: ") + std::strerror(errno));
                s->close_reader(reader);
                return;
            }
            const int ttl = 8;
            if (to.ss_family == AF_INET)
                (void)setsockopt(sock, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof ttl);
            else
                (void)setsockopt(sock, IPPROTO_IPV6, IPV6_MULTICAST_HOPS, &ttl, sizeof ttl);
            set_state("sending to " + x->cfg.target);
        } else {
            std::error_code ec;
            fs::create_directories(o.recordings, ec);
            char stamp[32];
            const std::time_t t = std::time(nullptr);
            std::tm tm{};
            localtime_r(&t, &tm);
            std::strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", &tm);
            where = (fs::path(o.recordings) / (x->cfg.target + "-" + stamp + ".ts")).string();
            file = std::fopen(where.c_str(), "wb");
            if (!file) {
                set_state(std::string("failed: ") + std::strerror(errno));
                s->close_reader(reader);
                return;
            }
            set_state("recording to " + fs::path(where).filename().string());
        }
        std::vector<std::uint8_t> buf;
        while (!x->stop.load()) {
            buf.clear();
            if (!s->read(reader, buf, 250))
                break;
            if (buf.empty())
                continue;
            if (sock >= 0) {
                for (std::size_t off = 0; off < buf.size(); off += 1316) {
                    const std::size_t len = std::min<std::size_t>(1316, buf.size() - off);
                    if (::sendto(sock, buf.data() + off, len, 0, reinterpret_cast<sockaddr*>(&to), to_len) < 0 &&
                        errno != EAGAIN && errno != ENOBUFS) {
                        set_state(std::string("failed: ") + std::strerror(errno));
                        x->stop = true;
                        break;
                    }
                }
            } else if (file) {
                if (std::fwrite(buf.data(), 1, buf.size(), file) != buf.size()) {
                    set_state("failed: the disk is full or gone");
                    break;
                }
            }
            x->bytes.fetch_add(buf.size());
        }
        s->close_reader(reader);
        if (sock >= 0)
            ::close(sock);
        if (file)
            std::fclose(file);
    }

    void run_aircheck() {
        cast::LiveStream* s = stream_for("program");
        if (!s) {
            set_air_state("failed: the encoder isn't running");
            return;
        }
        const int reader = s->open_reader();
        set_air_state("recording");
        std::vector<std::uint8_t> buf;
        std::int64_t next_prune = 0;
        bool failing = false, warned_space = false;
        while (!air_stop.load()) {
            buf.clear();
            if (!s->read(reader, buf, 250))
                break;
            const std::int64_t now = static_cast<std::int64_t>(std::time(nullptr));
            if (!buf.empty()) {
                std::string err;
                bool ok;
                {
                    std::lock_guard<std::mutex> l(air_m);
                    ok = ring->write(buf, now, &err);
                }
                if (!ok && !failing) {
                    failing = true;
                    next_prune = 0; // make room now, if room is the trouble
                    set_air_state("failed: " + err);
                    say("error", "The aircheck stopped writing: " + err);
                } else if (ok && failing) {
                    failing = false;
                    set_air_state("recording");
                    say("info", "The aircheck is recording again");
                }
            }
            if (now >= next_prune) {
                next_prune = now + 30;
                std::size_t space = 0;
                {
                    std::lock_guard<std::mutex> l(air_m);
                    ring->prune(now, &space);
                }
                if (space > 0 && !warned_space) {
                    warned_space = true;
                    say("warning", "The aircheck deleted its oldest recordings early, to stay under its size "
                                   "limit and keep the disk from filling");
                }
            }
        }
        s->close_reader(reader);
        {
            std::lock_guard<std::mutex> l(air_m);
            ring->close();
        }
        if (air_stop.load())
            set_air_state("off");
        else {
            set_air_state("failed: the encoder stopped");
            say("error", "The aircheck stopped: the encoder stopped");
        }
    }

    bool start_aircheck(std::string* error) {
        if (air_th.joinable())
            return true;
        int kbps;
        {
            std::lock_guard<std::mutex> l(air_m);
            kbps = air_cfg.kbps;
        }
        if (!ensure_feed("program", kbps, error))
            return false;
        air_stop = false;
        set_air_state("recording");
        air_th = std::thread([this] {
            playplay::core::set_thread_tier(playplay::core::Tier::Work);
            run_aircheck();
        });
        return true;
    }

    /// Something still reads the feed of `key`.
    bool feed_in_use(const std::string& key) {
        std::lock_guard<std::mutex> l(m);
        for (auto& y : outs)
            if (y->th.joinable() && uses_feed(y->cfg.kind) && y->cfg.source == key)
                return true;
        return key == "program" && air_th.joinable();
    }

    void stop_aircheck() {
        air_stop = true;
        if (air_th.joinable())
            air_th.join();
        set_air_state("off");
        if (!feed_in_use("program"))
            retire_feed("program");
    }

    /// An output's shaping as it runs: the stretch and the rate change.
    struct Shaping {
        std::uint32_t tw = 0, th = 0; // stretch to; 0 = keep
        std::string filter;
        bool retime = false;
        core::Rate rate{};
        Stretcher st;
        std::uint32_t sw = 0, sh = 0; // what the stretcher is set up for
        Retimer rt;
        std::int64_t next = 0;
        std::vector<std::uint8_t> raw, scaled, packed, out;
        explicit Shaping(const OutputConfig& c) : filter(c.stretch) {
            if (!c.size.empty())
                parse_out_size(c.size, tw, th);
            if (!c.rate.empty() && parse_out_rate(c.rate, rate)) {
                retime = true;
                rt.reset(rate, c.retime != "repeat");
            }
        }
    };

    /// The next picture an NDI, display or virtual output sends, stretched
    /// and retimed as it asks. False when the output is stopping.
    bool next_picture(Out* x, PicMail& mail, Shaping& s, const std::uint8_t*& data, std::uint32_t& w,
                      std::uint32_t& h, std::uint32_t& stride, core::Rate& rate) {
        using clock = std::chrono::steady_clock;
        auto now_ns = [] {
            return std::int64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(clock::now().time_since_epoch()).count());
        };
        while (!x->stop.load()) {
            bool took = false;
            {
                std::unique_lock<std::mutex> l(mail.m);
                const auto until = s.retime && s.rt.ready()
                                       ? clock::time_point(std::chrono::nanoseconds(s.next))
                                       : clock::now() + std::chrono::milliseconds(250);
                mail.cv.wait_until(l, until, [&] { return mail.fresh || x->stop.load(); });
                if (x->stop.load())
                    return false;
                if (mail.fresh) {
                    s.raw.swap(mail.buf);
                    w = mail.w;
                    h = mail.h;
                    stride = mail.stride;
                    rate = mail.rate;
                    mail.fresh = false;
                    took = true;
                }
            }
            if (took) {
                data = s.raw.data();
                if (s.tw && (s.tw != w || s.th != h) && w >= 2 && !(w & 1)) {
                    if (s.sw != w || s.sh != h) {
                        if (!s.st.setup(w, h, s.tw, s.th, s.filter))
                            s.tw = 0; // can't: send it as it is
                        s.sw = w;
                        s.sh = h;
                    }
                    if (s.tw) {
                        s.scaled.resize(std::size_t(s.tw) * 2 * s.th);
                        s.st.run(s.raw.data(), stride, s.scaled.data());
                        data = s.scaled.data();
                        w = s.tw;
                        h = s.th;
                        stride = w * 2;
                    }
                }
                if (!s.retime)
                    return true;
                if (stride != w * 2) { // the retimer keeps pictures packed tight
                    s.packed.resize(std::size_t(w) * 2 * h);
                    for (std::uint32_t y = 0; y < h; ++y)
                        std::memcpy(s.packed.data() + std::size_t(y) * w * 2, data + std::size_t(y) * stride, w * 2);
                    data = s.packed.data();
                }
                const std::int64_t t = now_ns();
                s.rt.push(data, w, h, t);
                if (!s.next)
                    s.next = t;
            }
            if (s.retime && s.rt.ready() && now_ns() >= s.next) {
                s.rt.at(s.next, s.out);
                s.next += s.rt.period_ns();
                if (now_ns() - s.next > 5 * s.rt.period_ns())
                    s.next = now_ns() + s.rt.period_ns(); // fell behind: start the clock again
                data = s.out.data();
                w = s.rt.w();
                h = s.rt.h();
                stride = w * 2;
                rate = s.rate;
                return true;
            }
        }
        return false;
    }

    void run_ndi_output(Out* x) {
        auto set_state = [&](std::string st) {
            std::lock_guard<std::mutex> l(m);
            x->state = std::move(st);
        };
        std::string err;
        auto sender = ndi_sender(x->cfg.target, &err);
        if (!sender) {
            set_state("failed: " + err);
            return;
        }
        auto mail = std::make_shared<PicMail>();
        mail->src.store(output_source_code(x->cfg.source));
        x->mail = mail;
        {
            std::lock_guard<std::mutex> l(pic_m);
            pic_mails.push_back(mail);
            pic_live.store(int(pic_mails.size()));
        }
        set_state("sending as NDI " + x->cfg.target);
        Shaping shape(x->cfg);
        const std::uint8_t* pic = nullptr;
        std::uint32_t w = 0, h = 0, stride = 0;
        core::Rate rate{};
        while (next_picture(x, *mail, shape, pic, w, h, stride, rate)) {
            if (!sender->send(pic, w, h, stride, rate)) {
                set_state("failed: the NDI runtime refused a picture");
                break;
            }
            x->bytes.fetch_add(std::size_t(stride) * h);
        }
        {
            std::lock_guard<std::mutex> l(pic_m);
            pic_mails.erase(std::remove(pic_mails.begin(), pic_mails.end(), mail), pic_mails.end());
            pic_live.store(int(pic_mails.size()));
        }
        x->mail.reset();
    }

    /// Outputs that read an encoder's feed (the others take pictures by mail).
    static bool uses_feed(const std::string& kind) { return kind != "ndi" && kind != "display" && kind != "virtual"; }

    void run_display_output(Out* x) {
        auto set_state = [&](std::string st) {
            std::lock_guard<std::mutex> l(m);
            x->state = std::move(st);
        };
        const bool cam = x->cfg.kind == "virtual";
        DisplayHeads* heads = cam ? static_cast<DisplayHeads*>(vcams) : displays;
        const std::string verb = cam ? "sending to " : "showing on ";
        std::string screen = x->cfg.target, err;
        if (!heads) {
            set_state(cam ? "failed: this console has no virtual cameras" : "failed: this console has no spare screens");
            return;
        }
        if (screen.empty()) {
            const auto spare = heads->spare();
            if (spare.empty()) {
                set_state(cam ? "failed: every virtual camera is in use" : "failed: no spare screen is plugged in");
                return;
            }
            screen = spare.front();
        }
        if (!heads->open_head(screen, &err)) {
            set_state("failed: " + err);
            return;
        }
        auto mail = std::make_shared<PicMail>();
        mail->src.store(output_source_code(x->cfg.source));
        x->mail = mail;
        {
            std::lock_guard<std::mutex> l(pic_m);
            pic_mails.push_back(mail);
            pic_live.store(int(pic_mails.size()));
        }
        set_state(verb + screen);
        Shaping shape(x->cfg);
        const std::uint8_t* pic = nullptr;
        std::uint32_t pw = 0, ph = 0, pstride = 0;
        core::Rate prate{};
        Frame f;
        bool showing = true;
        while (next_picture(x, *mail, shape, pic, pw, ph, pstride, prate)) {
            f.desc.width = pw;
            f.desc.height = ph;
            f.desc.format = core::PixelFormat::UYVY;
            f.desc.rate = prate;
            f.stride = pstride;
            f.data = reinterpret_cast<std::byte*>(const_cast<std::uint8_t*>(pic));
            const bool ok = heads->show_head(screen, f);
            if (ok != showing) {
                showing = ok;
                set_state(ok    ? verb + screen
                          : cam ? "waiting for " + screen + " (it stopped taking pictures)"
                                : "waiting for " + screen + " (another program has the screens)");
            }
            if (ok)
                x->bytes.fetch_add(std::size_t(pstride) * ph);
        }
        {
            std::lock_guard<std::mutex> l(pic_m);
            pic_mails.erase(std::remove(pic_mails.begin(), pic_mails.end(), mail), pic_mails.end());
            pic_live.store(int(pic_mails.size()));
        }
        x->mail.reset();
        heads->close_head(screen);
    }

    bool start_output(Out* x, std::string* error) {
        if (!output_kind_built(x->cfg.kind)) {
            if (error)
                *error = x->cfg.kind == "ndi" ? ndi_status().why
                                             : x->cfg.kind + " output isn't built yet (UDP and file are)";
            return false;
        }
        if (x->cfg.kind == "ndi") {
            x->stop = false;
            x->bytes = 0;
            x->th = std::thread([this, x] { playplay::core::set_thread_tier(playplay::core::Tier::Air); run_ndi_output(x); });
            return true;
        }
        if (x->cfg.kind == "display" || x->cfg.kind == "virtual") {
            const bool cam = x->cfg.kind == "virtual";
            if (cam ? !vcams : !displays) {
                if (error)
                    *error = cam ? "this console has no virtual cameras (the v4l2loopback module isn't loaded)"
                                 : "this console has no spare screens (display outputs need one)";
                return false;
            }
            {
                std::lock_guard<std::mutex> l(m);
                for (auto& y : outs)
                    if (y.get() != x && y->th.joinable() && y->cfg.kind == x->cfg.kind && y->cfg.target == x->cfg.target) {
                        if (error)
                            *error = y->cfg.name + (cam ? " is already sending to " : " is already showing on ") +
                                     (x->cfg.target.empty() ? std::string(cam ? "the free camera" : "the spare screen")
                                                            : x->cfg.target);
                        return false;
                    }
            }
            x->stop = false;
            x->bytes = 0;
            x->th = std::thread([this, x] { playplay::core::set_thread_tier(playplay::core::Tier::Air); run_display_output(x); });
            return true;
        }
        if (x->cfg.kind == "file" && o.recordings.empty()) {
            if (error)
                *error = "there is no recordings folder";
            return false;
        }
        int kbps = x->cfg.kbps;
        if (!ensure_feed(x->cfg.source, kbps, error))
            return false;
        x->stop = false;
        x->bytes = 0;
        x->th = std::thread([this, x] { playplay::core::set_thread_tier(playplay::core::Tier::Air); run_output(x); });
        return true;
    }

    void stop_output(Out* x) {
        x->stop = true;
        if (x->th.joinable())
            x->th.join();
        {
            std::lock_guard<std::mutex> l(m);
            x->state = "off";
        }
        if (uses_feed(x->cfg.kind) && !feed_in_use(x->cfg.source))
            retire_feed(x->cfg.source);
    }
};

IoHub::IoHub(Options o) : impl_(std::make_unique<Impl>()) {
    impl_->o = std::move(o);
    for (std::uint32_t i = 0; i < impl_->o.cameras; ++i) {
        auto s = std::make_unique<Impl::Slot>();
        s->name = "CAM " + std::to_string(i + 1);
        impl_->slots.push_back(std::move(s));
    }
    impl_->load();
}

IoHub::~IoHub() { stop(); }

void IoHub::attach(std::vector<CameraSource*> srcs) {
    std::lock_guard<std::mutex> l(impl_->m);
    for (std::size_t i = 0; i < impl_->slots.size() && i < srcs.size(); ++i)
        impl_->slots[i]->src = srcs[i];
}

void IoHub::attach_displays(DisplayHeads* heads) noexcept { impl_->displays = heads; }
void IoHub::attach_virtual(VirtualCams* cams) noexcept { impl_->vcams = cams; }

void IoHub::start() {
    Impl& i = *impl_;
    if (i.started)
        return;
    i.started = true;
    i.quit = false;
    i.scan_th = std::thread([this] { playplay::core::set_thread_tier(playplay::core::Tier::Ui); impl_->scan_loop(this); });
    if (i.o.hardware)
        i.surf_th = std::thread([this] { playplay::core::set_thread_tier(playplay::core::Tier::Ui); impl_->surface_loop(); });
    std::vector<Impl::Out*> on;
    for (auto& x : i.outs)
        if (x->cfg.on)
            on.push_back(x.get());
    for (auto* x : on) {
        std::string err;
        if (!i.start_output(x, &err)) {
            std::lock_guard<std::mutex> l(i.m);
            x->state = "failed: " + err;
        }
    }
}

void IoHub::stop() {
    Impl& i = *impl_;
    // A rescan() without start() can still have started capture threads.
    i.quit = true;
    i.cv.notify_all();
    if (i.scan_th.joinable())
        i.scan_th.join();
    if (i.surf_th.joinable())
        i.surf_th.join();
    for (auto& s : i.slots)
        i.stop_capture(*s);
    for (auto& x : i.outs) {
        x->stop = true;
        if (x->th.joinable())
            x->th.join();
    }
    i.air_stop = true;
    if (i.air_th.joinable())
        i.air_th.join();
    if (i.save_th.joinable())
        i.save_th.join();
    i.retire_all_feeds();
    i.started = false;
}

namespace {
struct ProgramOnly final : ProgramSources {
    explicit ProgramOnly(const FrameRef& p) : p_(p) {}
    const FrameRef* frame(int code) const noexcept override { return code == kSourceProgram ? &p_ : nullptr; }
    const FrameRef& p_;
};
} // namespace

void IoHub::offer(const FrameRef& program) noexcept { offer(ProgramOnly(program)); }

void IoHub::offer(const ProgramSources& src) noexcept {
    Impl& i = *impl_;
    // A routed picture must be the programme's size and kind; anything else is skipped.
    auto usable = [&](const FrameRef* f) {
        return f && *f && (*f)->data && (*f)->desc.format == core::PixelFormat::UYVY;
    };
    if (i.pic_live.load() > 0) {
        std::unique_lock<std::mutex> l(i.pic_m, std::try_to_lock);
        if (l.owns_lock()) {
            for (auto& mail : i.pic_mails) {
                const FrameRef* fr = src.frame(mail->src.load());
                if (!usable(fr))
                    continue;
                std::unique_lock<std::mutex> ml(mail->m, std::try_to_lock);
                if (!ml.owns_lock())
                    continue; // it's sending; it gets the next picture
                const Frame& f = **fr;
                const std::uint32_t row = f.desc.width * 2;
                try {
                    mail->buf.resize(std::size_t(row) * f.desc.height);
                } catch (...) {
                    continue;
                }
                const auto* p = reinterpret_cast<const std::uint8_t*>(f.data);
                for (std::uint32_t y = 0; y < f.desc.height; ++y)
                    std::memcpy(mail->buf.data() + std::size_t(y) * row, p + std::size_t(y) * f.stride, row);
                mail->w = f.desc.width;
                mail->h = f.desc.height;
                mail->stride = row;
                mail->rate = f.desc.rate;
                mail->fresh = true;
                mail->cv.notify_one();
            }
        }
    }
#ifdef PLAYPLAY_CAST_HAVE_ENCODER
    i.in_offer.fetch_add(1);
    for (auto& fd : i.feeds) {
        cast::ProgramFeed* f = fd.ptr.load();
        if (!f)
            continue;
        const int code = fd.src.load();
        const FrameRef* fr = src.frame(code);
        if (!fr || !*fr)
            continue;
        // The encoder was made for the programme's size: other sizes wait.
        if (code != kSourceProgram && ((*fr)->desc.width != i.o.video.width || (*fr)->desc.height != i.o.video.height ||
                                       (*fr)->desc.format != i.o.video.format))
            continue;
        f->offer(*fr);
    }
    i.in_offer.fetch_sub(1);
#else
    (void)src;
    (void)usable;
#endif
}

std::vector<CameraInfo> IoHub::cameras() const {
    std::lock_guard<std::mutex> l(impl_->m);
    std::vector<CameraInfo> out;
    for (const auto& s : impl_->slots)
        out.push_back({s->name, s->want, s->device, s->device_name, s->state, s->frames.load()});
    return out;
}

bool IoHub::assign_camera(std::size_t slot, const std::string& want, std::string* error) {
    Impl& i = *impl_;
    {
        std::lock_guard<std::mutex> l(i.m);
        if (slot >= i.slots.size()) {
            if (error)
                *error = "there is no camera " + std::to_string(slot + 1) + " (there are " +
                         std::to_string(i.slots.size()) + ")";
            return false;
        }
        if (want.empty() || want.size() > 64 || !clean_text(want, 64) || want.find(' ') != std::string::npos) {
            if (error)
                *error = "give auto, none or a device id";
            return false;
        }
        if (want != "auto" && want != "none") {
            bool known = false;
            for (const auto& d : i.devs.video)
                known = known || (d.capture && d.id == want);
            if (!known) {
                if (error)
                    *error = "no camera " + want + " is plugged in";
                return false;
            }
            // A device on two sources: the other one goes back to auto.
            for (auto& s : i.slots)
                if (s.get() != i.slots[slot].get() && s->want == want)
                    s->want = "auto";
        }
        i.slots[slot]->want = want;
        i.slots[slot]->retry_ms = 0;
        i.slots[slot]->failed_device.clear();
        i.save();
    }
    i.reconcile();
    return true;
}

Devices IoHub::devices() const {
    std::lock_guard<std::mutex> l(impl_->m);
    return impl_->devs;
}

void IoHub::set_network(std::vector<VideoDevice> cams) {
    Impl& i = *impl_;
    {
        std::lock_guard<std::mutex> l(i.m);
        for (auto& c : cams)
            c.driver = "network";
        i.network = cams;
        auto& v = i.devs.video;
        v.erase(std::remove_if(v.begin(), v.end(), [](const VideoDevice& d) { return d.driver == "network"; }), v.end());
        v.insert(v.end(), cams.begin(), cams.end());
    }
    i.reconcile();
}

void IoHub::reopen(const std::string& device_id) {
    Impl& i = *impl_;
    {
        std::lock_guard<std::mutex> l(i.m);
        for (auto& s : i.slots)
            if (s->device == device_id) {
                s->reopen = true;
                s->failed_device.clear();
                s->retry_ms = 0;
            }
    }
    i.reconcile();
}

void IoHub::rescan() {
    impl_->rescan();
    scans_.fetch_add(1);
}

bool IoHub::claim(const std::string& id, bool on, std::string* error) {
    Impl& i = *impl_;
    std::lock_guard<std::mutex> l(i.m);
    const auto it = std::find(i.claims.begin(), i.claims.end(), id);
    if (on) {
        bool known = false;
        for (const auto& d : i.devs.inputs)
            known = known || d.id == id;
        if (!known) {
            if (error)
                *error = "no device " + id + " is plugged in";
            return false;
        }
        // The last keyboard can't be claimed: the operator would lose typing.
        std::size_t keyboards = 0, claimed_kb = 0;
        bool is_kb = false;
        for (const auto& d : i.devs.inputs)
            if (d.kind == InputKind::Keyboard) {
                ++keyboards;
                if (d.id == id)
                    is_kb = true;
                else if (std::find(i.claims.begin(), i.claims.end(), d.id) != i.claims.end())
                    ++claimed_kb;
            }
        if (is_kb && keyboards - claimed_kb <= 1) {
            if (error)
                *error = "that is the only keyboard left for typing";
            return false;
        }
        if (it == i.claims.end())
            i.claims.push_back(id);
    } else if (it != i.claims.end()) {
        i.claims.erase(it);
    }
    i.claims_changed = true;
    i.update_surfaces();
    i.save();
    i.cv.notify_all();
    return true;
}

std::vector<std::string> IoHub::claims() const {
    std::lock_guard<std::mutex> l(impl_->m);
    return impl_->claims;
}

std::vector<Binding> IoHub::bindings() const {
    std::lock_guard<std::mutex> l(impl_->m);
    return impl_->binds;
}

bool IoHub::bind(Binding b, std::string* error) {
    Impl& i = *impl_;
    auto bad = [&](const char* why) {
        if (error)
            *error = why;
        return false;
    };
    if (!clean_text(b.trigger, 128) || b.trigger.find(' ') != std::string::npos)
        return bad("the trigger is empty or not one this console makes");
    if (!clean_text(b.action, 64))
        return bad("give an action name");
    if (b.args.empty())
        b.args = "{}";
    if (b.args.find('\n') != std::string::npos || b.args.size() > 1024)
        return bad("the arguments must be one line of JSON");
    auto v = json::parse(bind_args(b.args, 0));
    if (!v || !v->is_object())
        return bad("the arguments must be a JSON object");
    if (!b.label.empty() && !clean_text(b.label, 64))
        return bad("the label is too long or has a | in it");
    std::lock_guard<std::mutex> l(i.m);
    for (auto& x : i.binds)
        if (x.trigger == b.trigger) {
            x = std::move(b);
            i.save();
            return true;
        }
    if (i.binds.size() >= 256)
        return bad("there are 256 bindings already");
    i.binds.push_back(std::move(b));
    i.save();
    return true;
}

bool IoHub::unbind(const std::string& trigger) {
    Impl& i = *impl_;
    std::lock_guard<std::mutex> l(i.m);
    const auto n = i.binds.size();
    i.binds.erase(std::remove_if(i.binds.begin(), i.binds.end(), [&](const Binding& b) { return b.trigger == trigger; }),
                  i.binds.end());
    if (n == i.binds.size())
        return false;
    i.save();
    return true;
}

void IoHub::learn(bool on) {
    std::lock_guard<std::mutex> l(impl_->m);
    impl_->learning = on;
    if (on)
        impl_->learned.clear();
}

bool IoHub::learning() const {
    std::lock_guard<std::mutex> l(impl_->m);
    return impl_->learning;
}

std::string IoHub::learned() const {
    std::lock_guard<std::mutex> l(impl_->m);
    return impl_->learned;
}

void IoHub::clear_learned() {
    std::lock_guard<std::mutex> l(impl_->m);
    impl_->learned.clear();
}

std::vector<TriggerEvent> IoHub::take_fired() {
    std::lock_guard<std::mutex> l(impl_->m);
    std::vector<TriggerEvent> out(impl_->fired.begin(), impl_->fired.end());
    impl_->fired.clear();
    return out;
}

void IoHub::inject(TriggerEvent e) { impl_->fire(std::move(e)); }

std::vector<OutputInfo> IoHub::outputs() const {
    std::lock_guard<std::mutex> l(impl_->m);
    std::vector<OutputInfo> out;
    for (const auto& x : impl_->outs)
        out.push_back({x->cfg, x->state, x->bytes.load()});
    return out;
}

bool IoHub::add_output(OutputConfig c, std::string* error) {
    Impl& i = *impl_;
    auto bad = [&](std::string why) {
        if (error)
            *error = std::move(why);
        return false;
    };
    if (!clean_text(c.name, 32))
        return bad("give the output a name (up to 32 letters)");
    for (char ch : c.name)
        if (!std::isalnum(static_cast<unsigned char>(ch)) && ch != ' ' && ch != '-' && ch != '_')
            return bad("a name has letters, digits, spaces, - and _ only");
    if (std::find(output_kinds().begin(), output_kinds().end(), c.kind) == output_kinds().end())
        return bad("the kind is one of udp, file, srt, rtmp, ndi, display or virtual");
    if (c.kind != "udp" && c.kind != "file" && c.kind != "ndi" && c.kind != "display" && c.kind != "virtual")
        return bad(c.kind + " output isn't built yet (UDP, file, NDI, display and virtual are)");
    if (c.kind == "virtual") {
        if (!i.vcams)
            return bad("this console has no virtual cameras (the v4l2loopback module isn't loaded)");
        if (c.target.size() > 32)
            return bad("a virtual camera's name is up to 32 letters, like PlayPlay Out 1");
        for (char ch : c.target)
            if (!std::isalnum(static_cast<unsigned char>(ch)) && ch != ' ' && ch != '-')
                return bad("a virtual camera's name has letters, digits, spaces and - only");
        if (!c.target.empty()) {
            const auto spare = i.vcams->spare();
            bool in_use = false; // by another output: fine to add, it can't run at the same time
            {
                std::lock_guard<std::mutex> l(i.m);
                for (const auto& y : i.outs)
                    in_use = in_use || (y->cfg.kind == "virtual" && y->cfg.target == c.target);
            }
            if (!in_use && std::find(spare.begin(), spare.end(), c.target) == spare.end()) {
                std::string have;
                for (const auto& n : spare)
                    have += (have.empty() ? "" : ", ") + n;
                return bad("there is no free virtual camera called " + c.target +
                           (have.empty() ? std::string(" (all are in use)") : " (there is " + have + ")"));
            }
        }
    } else if (c.kind == "display") {
        if (!i.displays)
            return bad("this console has no spare screens (display outputs need one)");
        if (c.target.size() > 32)
            return bad("a screen's name is up to 32 letters, like HDMI-A-2");
        for (char ch : c.target)
            if (!std::isalnum(static_cast<unsigned char>(ch)) && ch != '-')
                return bad("a screen's name has letters, digits and - only, like HDMI-A-2");
        if (!c.target.empty()) {
            const auto spare = i.displays->spare();
            if (std::find(spare.begin(), spare.end(), c.target) == spare.end()) {
                std::string have;
                for (const auto& n : spare)
                    have += (have.empty() ? "" : ", ") + n;
                return bad("there is no spare screen called " + c.target +
                           (have.empty() ? std::string(" (none is plugged in)") : " (there is " + have + ")"));
            }
        }
    } else if (c.kind == "ndi") {
        if (!ndi_available())
            return bad("NDI output needs the NDI runtime: " + ndi_status().why);
        if (c.target.empty())
            c.target = "PlayPlay " + c.name;
        if (!ndi_name_ok(c.target))
            return bad("an NDI name is 1 to 120 printable characters, no |");
    } else if (c.kbps < 500 || c.kbps > 40000)
        return bad("the bitrate is 500 to 40000 kb/s");
    std::string host, port;
    if (c.kind == "udp" && !parse_hostport(c.target, host, port))
        return bad("a UDP output goes to host:port, e.g. 239.1.1.1:5000");
    if (c.kind == "file") {
        if (c.target.size() > 3 && c.target.compare(c.target.size() - 3, 3, ".ts") == 0)
            c.target.resize(c.target.size() - 3);
        if (c.target.empty())
            c.target = c.name;
        for (char ch : c.target)
            if (!std::isalnum(static_cast<unsigned char>(ch)) && ch != '-' && ch != '_' && ch != ' ')
                return bad("a recording's name has letters, digits, spaces, - and _ only");
    }
    if (c.source.empty())
        c.source = "program";
    if (output_source_code(c.source) == kSourceNone)
        return bad("the source is program, preview or input:N (N from 1)");
    if (c.stretch.empty())
        c.stretch = "bicubic";
    if (c.retime.empty())
        c.retime = "blend";
    if (const std::string why = shape_ok(c.size, c.stretch, c.rate, c.retime); !why.empty())
        return bad(why);
    if ((!c.size.empty() || !c.rate.empty()) && Impl::uses_feed(c.kind))
        return bad("stretching and rate changes are for NDI, display and virtual outputs (streams and recordings "
                   "go out at the programme's size and rate)");
    if ((c.kind == "srt" || c.kind == "rtmp") && !clean_text(c.target, 255))
        return bad("give the address it sends to");
    const bool on = c.on;
    {
        std::lock_guard<std::mutex> l(i.m);
        if (i.find_out(c.name))
            return bad("there is an output called " + c.name + " already");
        if (i.outs.size() >= 16)
            return bad("there are 16 outputs already");
        auto x = std::make_unique<Impl::Out>();
        x->cfg = std::move(c);
        x->cfg.on = false;
        i.outs.push_back(std::move(x));
        i.save();
    }
    return on ? set_output(i.outs.back()->cfg.name, true, error) : true;
}

std::vector<std::string> IoHub::spare_screens() const {
    return impl_->displays ? impl_->displays->spare() : std::vector<std::string>{};
}

std::vector<std::string> IoHub::spare_virtual() const {
    return impl_->vcams ? impl_->vcams->spare() : std::vector<std::string>{};
}

bool IoHub::set_output(const std::string& name, bool on, std::string* error) {
    Impl& i = *impl_;
    Impl::Out* x;
    {
        std::lock_guard<std::mutex> l(i.m);
        x = i.find_out(name);
        if (!x) {
            if (error)
                *error = "there is no output called " + name;
            return false;
        }
        if (x->cfg.on == on && (on ? x->th.joinable() : !x->th.joinable()))
            return true;
    }
    if (on) {
        if (x->th.joinable())
            i.stop_output(x);
        if (!i.start_output(x, error)) {
            std::lock_guard<std::mutex> l(i.m);
            x->state = "failed: " + (error ? *error : std::string("it did not start"));
            return false;
        }
    } else {
        i.stop_output(x);
    }
    std::lock_guard<std::mutex> l(i.m);
    x->cfg.on = on;
    i.save();
    return true;
}

bool IoHub::remove_output(const std::string& name) {
    Impl& i = *impl_;
    Impl::Out* x;
    {
        std::lock_guard<std::mutex> l(i.m);
        x = i.find_out(name);
        if (!x)
            return false;
    }
    if (x->th.joinable())
        i.stop_output(x);
    std::lock_guard<std::mutex> l(i.m);
    i.outs.erase(std::remove_if(i.outs.begin(), i.outs.end(), [&](const auto& y) { return y.get() == x; }), i.outs.end());
    i.save();
    return true;
}

bool IoHub::route_output(const std::string& name, const std::string& source, std::string* error) {
    Impl& i = *impl_;
    if (output_source_code(source) == kSourceNone) {
        if (error)
            *error = "the source is program, preview or input:N (N from 1)";
        return false;
    }
    Impl::Out* x;
    bool running;
    {
        std::lock_guard<std::mutex> l(i.m);
        x = i.find_out(name);
        if (!x) {
            if (error)
                *error = "there is no output called " + name;
            return false;
        }
        if (x->cfg.source == source)
            return true;
        running = x->th.joinable();
    }
    // A running output stops, changes source and starts again.
    if (running)
        i.stop_output(x);
    {
        std::lock_guard<std::mutex> l(i.m);
        x->cfg.source = source;
        i.save();
    }
    if (running && !i.start_output(x, error)) {
        std::lock_guard<std::mutex> l(i.m);
        x->state = "failed: " + (error ? *error : std::string("it did not start"));
        return false;
    }
    return true;
}

bool IoHub::shape_output(const std::string& name, const std::string& size, const std::string& stretch,
                         const std::string& rate, const std::string& retime, std::string* error) {
    Impl& i = *impl_;
    const std::string st = stretch.empty() ? "bicubic" : stretch, rt = retime.empty() ? "blend" : retime;
    if (const std::string why = shape_ok(size, st, rate, rt); !why.empty()) {
        if (error)
            *error = why;
        return false;
    }
    Impl::Out* x;
    bool running;
    {
        std::lock_guard<std::mutex> l(i.m);
        x = i.find_out(name);
        if (!x) {
            if (error)
                *error = "there is no output called " + name;
            return false;
        }
        if ((!size.empty() || !rate.empty()) && Impl::uses_feed(x->cfg.kind)) {
            if (error)
                *error = "stretching and rate changes are for NDI, display and virtual outputs";
            return false;
        }
        if (x->cfg.size == size && x->cfg.stretch == st && x->cfg.rate == rate && x->cfg.retime == rt)
            return true;
        running = x->th.joinable();
    }
    if (running)
        i.stop_output(x);
    {
        std::lock_guard<std::mutex> l(i.m);
        x->cfg.size = size;
        x->cfg.stretch = st;
        x->cfg.rate = rate;
        x->cfg.retime = rt;
        i.save();
    }
    if (running && !i.start_output(x, error)) {
        std::lock_guard<std::mutex> l(i.m);
        x->state = "failed: " + (error ? *error : std::string("it did not start"));
        return false;
    }
    return true;
}

int output_source_code(std::string_view s) noexcept {
    if (s == "program")
        return kSourceProgram;
    if (s == "preview")
        return kSourcePreview;
    if (s.size() > 6 && s.substr(0, 6) == "input:") {
        int n = 0;
        for (char ch : s.substr(6)) {
            if (ch < '0' || ch > '9' || n > 1000)
                return kSourceNone;
            n = n * 10 + (ch - '0');
        }
        if (n >= 1 && n <= 64)
            return n - 1;
    }
    if (s.size() > 10 && s.substr(0, 10) == "multiview:") {
        int n = 0;
        for (char ch : s.substr(10)) {
            if (ch < '0' || ch > '9' || n > 1000)
                return kSourceNone;
            n = n * 10 + (ch - '0');
        }
        if (n >= 1 && n <= 16)
            return kSourceMultiview(static_cast<std::uint32_t>(n));
    }
    return kSourceNone;
}

// ------------------------------------------------------------ aircheck

bool IoHub::set_aircheck(const AircheckConfig& want, std::string* error) {
    Impl& i = *impl_;
    AircheckConfig c = want;
    c.keep_h = std::clamp(c.keep_h, 1, 2160);
    c.segment_s = std::clamp(c.segment_s, 10, 600);
    c.max_gb = std::clamp(c.max_gb, 0.1, 100000.0);
    c.min_free_gb = std::clamp(c.min_free_gb, 0.0, 1000.0);
    c.kbps = std::clamp(c.kbps, 500, 50000);
    if (i.o.aircheck.empty()) {
        {
            std::lock_guard<std::mutex> l(i.air_m);
            i.air_cfg = c;
        }
        if (c.on && error)
            *error = "this box has no aircheck folder";
        return !c.on;
    }
    {
        std::lock_guard<std::mutex> l(i.air_m);
        if (!i.ring)
            i.ring = std::make_unique<AircheckRing>(i.o.aircheck);
        i.ring->configure(c.segment_s, c.keep_h, static_cast<std::uint64_t>(c.max_gb * 1e9),
                          static_cast<std::uint64_t>(c.min_free_gb * 1e9));
        i.air_cfg = c;
    }
    if (!c.on) {
        i.stop_aircheck();
        return true;
    }
    std::string err;
    if (!encoder())
        err = "this build has no H.264 encoder";
    else if (i.start_aircheck(&err))
        return true;
    i.set_air_state("failed: " + err);
    if (error)
        *error = err;
    return false;
}

IoHub::AircheckStatus IoHub::aircheck() const {
    Impl& i = *impl_;
    AircheckStatus st;
    {
        std::lock_guard<std::mutex> l(i.m);
        st.state = i.air_state;
        st.saving = i.save_name;
    }
    std::vector<AircheckPiece> all;
    {
        std::lock_guard<std::mutex> l(i.air_m);
        st.cfg = i.air_cfg;
        st.on = i.air_cfg.on && i.ring != nullptr;
        if (i.ring) {
            all = i.ring->pieces();
            st.disk_free = i.ring->disk_free();
        }
    }
    st.pieces = all.size();
    for (const auto& p : all)
        st.bytes += p.bytes;
    if (!all.empty()) {
        st.from = all.front().start;
        for (const auto& p : all)
            st.to = std::max(st.to, p.end);
    }
    return st;
}

bool IoHub::save_aircheck(std::int64_t from, std::int64_t to, std::string* name, std::string* error) {
    Impl& i = *impl_;
    auto fail = [&](std::string why) {
        if (error)
            *error = std::move(why);
        return false;
    };
    if (i.o.recordings.empty())
        return fail("there is no recordings folder");
    if (to <= from)
        return fail("the end is before the start");
    std::vector<AircheckPiece> all;
    {
        std::lock_guard<std::mutex> l(i.air_m);
        if (!i.ring)
            return fail("the aircheck is off");
        all = i.ring->pieces();
    }
    bool covered = false;
    for (const auto& p : all)
        covered = covered || (p.start < to && p.end > from);
    if (!covered)
        return fail("the aircheck has nothing from that time");
    if (i.saving.exchange(true))
        return fail("a clip is already being saved");
    if (i.save_th.joinable())
        i.save_th.join();

    // aircheck-20261216-0130-0145.ts, in local time.
    auto stamp = [](std::int64_t t, const char* fmt) {
        const std::time_t tt = static_cast<std::time_t>(t);
        std::tm tm{};
        localtime_r(&tt, &tm);
        char b[32];
        std::strftime(b, sizeof b, fmt, &tm);
        return std::string(b);
    };
    const std::string base = "aircheck-" + stamp(from, "%Y%m%d-%H%M") + "-" + stamp(to, "%H%M");
    std::string file = base + ".ts";
    std::error_code ec;
    for (int n = 2; fs::exists(fs::path(i.o.recordings) / file, ec) && n < 100; ++n)
        file = base + "-" + std::to_string(n) + ".ts";
    const std::string dest = (fs::path(i.o.recordings) / file).string();
    {
        std::lock_guard<std::mutex> l(i.m);
        i.save_name = file;
    }
    if (name)
        *name = file;
    i.save_th = std::thread([&i, all = std::move(all), from, to, dest, file] {
        playplay::core::set_thread_tier(playplay::core::Tier::Background);
        std::string why;
        const bool ok = AircheckRing::join(all, from, to, dest, &why);
        {
            std::lock_guard<std::mutex> l(i.m);
            i.save_name.clear();
            if (ok)
                i.alert("info", "The aircheck clip " + file + " is saved in Recordings");
            else
                i.alert("error", "The aircheck clip " + file + " wasn't saved: " + why);
        }
        i.saving = false;
    });
    return true;
}

std::vector<std::pair<std::string, std::string>> IoHub::take_alerts() {
    std::lock_guard<std::mutex> l(impl_->m);
    auto out = std::move(impl_->alerts);
    impl_->alerts.clear();
    return out;
}

} // namespace playplay::console
