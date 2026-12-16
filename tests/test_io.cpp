// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Inputs and outputs: finding cameras, sound devices and control surfaces
// (against a made-up /sys, /proc and /dev), turning camera pictures into
// UYVY, MIDI, a camera going live and being unplugged, bindings, learning,
// claims, outputs, and the I/O window and its actions.
#include "check.hpp"
#include "playplay/console/audio.hpp"
#include "playplay/console/console.hpp"
#include "playplay/console/desktop.hpp"
#include "playplay/console/io.hpp"
#include "playplay/core/frame_pool.hpp"

#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>

using namespace playplay;
using namespace playplay::console;
namespace fs = std::filesystem;

namespace {

void write(const fs::path& p, const std::string& text) {
    fs::create_directories(p.parent_path());
    std::ofstream(p) << text;
}

json::Value obj(const std::string& text) {
    auto v = json::parse(text);
    return v ? *v : json::Value::object();
}

bool click(Desktop& d, const std::string& name) {
    const auto r = d.find(name);
    if (!r)
        return false;
    d.pointer_move(std::int32_t(r->x + r->w / 2), std::int32_t(r->y + r->h / 2));
    d.pointer_button(true);
    d.pointer_button(false);
    return true;
}

template <class F> bool wait_for(F f, int ms = 4000) {
    for (int i = 0; i < ms / 10; ++i) {
        if (f())
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return f();
}

// Bit masks as /proc/bus/input/devices writes them: 64-bit hex words, the highest first.
std::string bits(std::initializer_list<unsigned> on) {
    unsigned top = 0;
    for (unsigned b : on)
        top = std::max(top, b);
    std::vector<unsigned long long> w(top / 64 + 1, 0);
    for (unsigned b : on)
        w[b / 64] |= 1ull << (b % 64);
    std::string s;
    for (std::size_t i = w.size(); i-- > 0;) {
        char buf[24];
        std::snprintf(buf, sizeof buf, "%llx", w[i]);
        s += (s.empty() ? "" : " ") + std::string(buf);
    }
    return s;
}

std::string input_block(const char* bus, const char* vendor, const char* name, const char* event, const std::string& key,
                        const std::string& rel = "0") {
    return std::string("I: Bus=") + bus + " Vendor=" + vendor + " Product=0001 Version=0001\nN: Name=\"" + name +
           "\"\nP: Phys=usb-0000:00:14.0-1/input0\nH: Handlers=sysrq kbd " + event + " leds\nB: PROP=0\nB: EV=120013\nB: KEY=" +
           key + "\nB: REL=" + rel + "\n\n";
}

// Screens for display outputs, standing in for the console's DRM card
// (and, as FakeCams, the loopback virtual cameras).
template <class Base> struct FakeOut final : Base {
    std::mutex m;
    std::vector<std::string> plugged{"HDMI-A-2", "DP-1"};
    std::vector<std::string> open;
    int shown = 0, closed = 0;
    std::uint32_t w = 0, h = 0;
    std::uint8_t first = 0;
    bool desktop_has_screens = false;
    bool hide_open = false; // spare() leaves out the open ones, as the loopback cameras do
    std::vector<std::string> spare() override {
        std::lock_guard<std::mutex> l(m);
        std::vector<std::string> out;
        for (const auto& n : plugged)
            if (!hide_open || std::find(open.begin(), open.end(), n) == open.end())
                out.push_back(n);
        return out;
    }
    bool open_head(const std::string& name, std::string* error) override {
        std::lock_guard<std::mutex> l(m);
        if (std::find(open.begin(), open.end(), name) != open.end()) {
            if (error)
                *error = name + " is showing another output already";
            return false;
        }
        open.push_back(name);
        return true;
    }
    bool show_head(const std::string& name, const core::Frame& f) override {
        std::lock_guard<std::mutex> l(m);
        if (desktop_has_screens || std::find(open.begin(), open.end(), name) == open.end())
            return false;
        ++shown;
        w = f.desc.width;
        h = f.desc.height;
        first = reinterpret_cast<const std::uint8_t*>(f.data)[0];
        return true;
    }
    void close_head(const std::string& name) override {
        std::lock_guard<std::mutex> l(m);
        open.erase(std::remove(open.begin(), open.end(), name), open.end());
        ++closed;
    }
    int shows() {
        std::lock_guard<std::mutex> l(m);
        return shown;
    }
};
using FakeHeads = FakeOut<DisplayHeads>;
using FakeCams = FakeOut<VirtualCams>;

std::string state_of(const IoHub& hub, const std::string& name) {
    for (const auto& x : hub.outputs())
        if (x.cfg.name == name)
            return x.state;
    return "";
}

} // namespace

int main() {
    const fs::path root = fs::temp_directory_path() / ("playplay-io-" + std::to_string(::getpid()));
    fs::remove_all(root);
    const ScanRoots R{(root / "sys").string(), (root / "proc").string(), (root / "dev").string()};

    // --- a made-up machine: one USB camera (with its metadata node), a
    // keyboard, a mouse, a jog wheel, a media-key remote, the power button,
    // a MIDI pad and a Stream Deck.
    const fs::path usb = root / "sys/devices/pci0000:00/0000:00:14.0/usb1/1-2/1-2:1.0";
    fs::create_directories(usb);
    for (int n : {0, 1}) {
        const fs::path v = root / "sys/class/video4linux" / ("video" + std::to_string(n));
        write(v / "name", "Test Cam\n");
        write(v / "index", std::to_string(n) + "\n");
        fs::create_directory_symlink(usb, v / "device");
        write(root / "dev" / ("video" + std::to_string(n)), "");
    }
    std::string proc_input;
    proc_input += input_block("0003", "046d", "Test Keyboard", "event3", bits({1, 2, 30, 57}));
    proc_input += input_block("0003", "046d", "Test Mouse", "event4", bits({0x110, 0x111}), bits({0, 1, 8}));
    proc_input += input_block("0003", "0b33", "Contour Design ShuttlePRO v2", "event5", bits({0x100, 0x101}), bits({7, 8}));
    proc_input += input_block("0003", "1234", "Media Remote", "event6", bits({113, 114, 115}));
    proc_input += input_block("0019", "0000", "Power Button", "event0", bits({116}));
    write(root / "proc/bus/input/devices", proc_input);
    write(root / "proc/asound/cards",
          " 0 [PCH            ]: HDA-Intel - HDA Intel PCH\n                      HDA Intel PCH at 0x1, irq 1\n"
          " 1 [Pad            ]: USB-Audio - Test MIDI Pad\n                      Test at usb-1, full speed\n");
    write(root / "proc/asound/pcm", "00-00: ALC Analog : ALC Analog : playback 1 : capture 1\n00-03: HDMI 0 : HDMI 0 : playback 1\n");
    write(root / "dev/snd/midiC1D0", "");
    write(root / "sys/class/hidraw/hidraw0/device/uevent", "HID_ID=0003:00000FD9:00000060\nHID_NAME=Elgato Stream Deck\n");
    write(root / "sys/class/hidraw/hidraw1/device/uevent", "HID_ID=0003:0000046D:0000C52B\nHID_NAME=Receiver\n");

    // --- scanning
    {
        const auto v = scan_video(R, false);
        CHECK(v.size() == 2);
        if (v.size() == 2) {
            CHECK(v[0].capture && !v[1].capture);
            CHECK(v[0].id == "usb-1-2" && v[0].name == "Test Cam" && v[0].node == R.dev + "/video0");
        }
        const auto a = scan_audio(R);
        CHECK(a.size() == 2);
        if (a.size() == 2) {
            CHECK(a[0].id == "hw:0,0" && a[0].capture && a[0].playback);
            CHECK(a[0].name == "HDA Intel PCH (ALC Analog)");
            CHECK(a[1].id == "hw:0,3" && a[1].playback && !a[1].capture);
        }
        const auto in = scan_inputs(R);
        auto kind_of = [&](const std::string& id) {
            for (const auto& d : in)
                if (d.id == id)
                    return std::string(to_string(d.kind));
            return std::string("missing");
        };
        CHECK(kind_of("test-keyboard") == "keyboard");
        CHECK(kind_of("test-mouse") == "mouse");
        CHECK(kind_of("contour-design-shuttlepro-v2") == "jog wheel");
        CHECK(kind_of("media-remote") == "other"); // media keys alone are not a keypad
        CHECK(kind_of("power-button") == "missing"); // the machine's own buttons stay out
        CHECK(kind_of("midi-test-midi-pad") == "MIDI controller");
        CHECK(kind_of("deck-elgato-stream-deck") == "Stream Deck");
        CHECK(kind_of("deck-receiver") == "missing");
        for (const auto& d : in)
            if (d.id == "test-keyboard")
                CHECK(d.node == R.dev + "/input/event3");
        CHECK(device_id("  Elgato  Stream-Deck XL ") == "elgato-stream-deck-xl");
    }

    // --- pictures into UYVY
    {
        core::FramePool pool({4, 2, core::PixelFormat::UYVY}, 2);
        FrameRef f = pool.acquire();
        CHECK(bool(f));
        // YUYV, same size: Y0 U Y1 V becomes U Y0 V Y1.
        const std::uint8_t yuyv[16] = {10, 100, 11, 200, 12, 101, 13, 201, 14, 102, 15, 202, 16, 103, 17, 203};
        CHECK(convert_to_uyvy(yuyv, sizeof yuyv, {fourcc("YUYV"), 4, 2, 8}, *f));
        const auto* px = reinterpret_cast<const std::uint8_t*>(f->data);
        CHECK(px[0] == 100 && px[1] == 10 && px[2] == 200 && px[3] == 11);
        CHECK(px[8] == 102 && px[9] == 14);
        // NV12: a Y plane, then U V pairs for every 2x2.
        const std::uint8_t nv12[12] = {20, 21, 22, 23, 24, 25, 26, 27, 110, 210, 111, 211};
        CHECK(convert_to_uyvy(nv12, sizeof nv12, {fourcc("NV12"), 4, 2, 4}, *f));
        CHECK(px[0] == 110 && px[1] == 20 && px[2] == 210 && px[3] == 21 && px[4] == 111 && px[5] == 22);
        CHECK(px[8] == 110 && px[9] == 24);
        // Too short, or a format it doesn't know: refused.
        CHECK(!convert_to_uyvy(yuyv, 4, {fourcc("YUYV"), 4, 2, 8}, *f));
        CHECK(!convert_to_uyvy(yuyv, sizeof yuyv, {fourcc("RGB3"), 4, 2, 12}, *f));
        CHECK(fourcc_text(fourcc("MJPG")) == "MJPG");
        // A wide picture into a square frame: black bars above and below.
        core::FramePool sq({8, 8, core::PixelFormat::UYVY}, 1);
        FrameRef g = sq.acquire();
        std::uint8_t wide[8 * 2 * 2];
        for (std::size_t i = 0; i < sizeof wide; i += 4) {
            wide[i] = 200;
            wide[i + 1] = 128;
            wide[i + 2] = 200;
            wide[i + 3] = 128;
        }
        CHECK(convert_to_uyvy(wide, sizeof wide, {fourcc("YUYV"), 8, 2, 16}, *g));
        const auto* gp = reinterpret_cast<const std::uint8_t*>(g->data);
        CHECK(gp[0] == 128 && gp[1] == 16);                    // top row: black
        CHECK(gp[4 * g->stride + 1] == 200);                    // the middle: the picture
        CHECK(gp[7 * g->stride + 1] == 16);                     // bottom row: black
    }

    // --- MIDI bytes
    {
        MidiParser p;
        const std::uint8_t b[] = {0x90, 60, 100, 0xF8, 62, 0, 0xB1, 7, 80, 7, 20, 0xC0, 5};
        const auto ev = p.feed(b, sizeof b);
        CHECK(ev.size() == 3);
        if (ev.size() == 3) {
            CHECK(ev[0].note && ev[0].channel == 1 && ev[0].number == 60 && ev[0].value == 100);
            CHECK(!ev[1].note && ev[1].channel == 2 && ev[1].number == 7 && ev[1].value == 80);
            CHECK(ev[2].value == 20); // running status
        }
        CHECK(bind_args(R"({"level":"$value","x":"$value"})", 42) == R"({"level":42,"x":42})");
        CHECK(binding_uses_value(R"({"level":"$value"})") && !binding_uses_value("{}"));
    }

    // --- the hub: a camera goes live, then is unplugged
    const core::FrameDesc video{320, 180, core::PixelFormat::UYVY};
    IoHub::Options o;
    o.cameras = 2;
    o.video = video;
    o.roots = R;
    o.query = false;
    o.hardware = false;
    o.conf = (root / "state/io.conf").string();
    o.recordings = (root / "media/Recordings").string();
    o.scan_ms = 100;
    o.grabber = [](const VideoDevice&, const core::FrameDesc& d) { return pattern_grabber(d, 30); };
    fs::create_directories(root / "state");
    {
        CameraSource cam1("CAM 1", video), cam2("CAM 2", video);
        IoHub hub(o);
        hub.attach({&cam1, &cam2});
        hub.start();
        CHECK(wait_for([&] {
            const auto c = hub.cameras();
            return c.size() == 2 && c[0].state.rfind("live", 0) == 0;
        }));
        auto cams = hub.cameras();
        CHECK(cams.size() == 2 && cams[0].device == "usb-1-2" && cams[0].device_name == "Test Cam");
        CHECK(cams.size() == 2 && cams[1].device.empty() && cams[1].state == "no camera");
        FrameRef out;
        CHECK(wait_for([&] {
            cam1.process({}, nullptr, 0, out);
            return bool(out);
        }));
        CHECK(out && out->desc.width == 320 && out->desc.height == 180);
        FrameRef none;
        cam2.process({}, nullptr, 0, none);
        CHECK(!none);
        // The camera moves to CAM 2 when asked, and CAM 1 is then free.
        std::string err;
        CHECK(!hub.assign_camera(1, "usb-9-9", &err) && !err.empty());
        CHECK(hub.assign_camera(1, "usb-1-2", &err));
        CHECK(wait_for([&] {
            const auto c = hub.cameras();
            return c[1].state.rfind("live", 0) == 0 && c[0].device.empty();
        }));
        CHECK(hub.assign_camera(1, "auto", &err));
        hub.take_alerts();
        // Unplugged: the slot empties and the operator hears about it.
        fs::remove_all(root / "sys/class/video4linux/video0");
        fs::remove_all(root / "sys/class/video4linux/video1");
        hub.rescan();
        CHECK(wait_for([&] {
            const auto c = hub.cameras();
            return c[0].device.empty() && c[1].device.empty();
        }));
        bool heard = false;
        for (const auto& [level, text] : hub.take_alerts())
            heard |= level == "warning" && text.find("unplugged") != std::string::npos;
        CHECK(heard);
        // Back in: it comes up on a free camera source again.
        for (int n : {0, 1}) {
            const fs::path v = root / "sys/class/video4linux" / ("video" + std::to_string(n));
            write(v / "name", "Test Cam\n");
            write(v / "index", std::to_string(n) + "\n");
            fs::create_directory_symlink(usb, v / "device");
        }
        hub.rescan();
        CHECK(wait_for([&] { return hub.cameras()[0].state.rfind("live", 0) == 0 || hub.cameras()[1].state.rfind("live", 0) == 0; }));

        // --- bindings, learning, claims
        CHECK(hub.bind({"test:go", "switcher.take", R"({"source":1})", "Take 1"}, &err));
        CHECK(!hub.bind({"", "switcher.take", "{}", ""}, &err));
        hub.inject({"test:go", "t", 1, true});
        hub.inject({"test:other", "t", 1, true}); // not bound: nothing
        auto fired = hub.take_fired();
        CHECK(fired.size() == 1 && fired[0].trigger == "test:go");
        hub.learn(true);
        CHECK(hub.learning());
        hub.inject({"test:go", "t", 1, true});
        CHECK(hub.learned() == "test:go" && !hub.learning());
        CHECK(hub.take_fired().empty()); // caught, not run
        // A fader runs on every move; a plain controller only going up through the middle.
        CHECK(hub.bind({"midi:pad:cc:1:7", "graphics.crawl", R"({"text":"$value"})", "Fader"}, &err));
        CHECK(hub.bind({"midi:pad:cc:1:8", "switcher.take", R"({"source":0})", "Knob"}, &err));
        for (int v : {10, 70, 90, 20, 100}) {
            hub.inject({"midi:pad:cc:1:7", "pad", v, true});
            hub.inject({"midi:pad:cc:1:8", "pad", v, true});
        }
        fired = hub.take_fired();
        int fader = 0, knob = 0;
        for (const auto& e : fired)
            (e.trigger.find(":7") != std::string::npos ? fader : knob)++;
        CHECK_EQ(fader, 5);
        CHECK_EQ(knob, 2);
        CHECK(hub.unbind("midi:pad:cc:1:8") && !hub.unbind("midi:pad:cc:1:8"));
        CHECK(!hub.claim("test-keyboard", true, &err)); // the only keyboard
        CHECK(hub.claim("contour-design-shuttlepro-v2", true, &err));
        CHECK(!hub.claim("no-such-thing", true, &err));
        CHECK(hub.claims().size() == 1);

        // --- outputs
        CHECK(!hub.add_output({"bad", "udp", "192.0.2.10:5000", 100, false}, &err));   // too slow
        CHECK(!hub.add_output({"bad", "udp", "nowhere", 6000, false}, &err));          // no port
        CHECK(!hub.add_output({"srt1", "srt", "192.0.2.10:9000", 6000, false}, &err) &&
              err.find("isn't built") != std::string::npos);
        CHECK(!hub.add_output({"../x", "file", "x.ts", 6000, false}, &err));
        CHECK(hub.add_output({"lan", "udp", "198.51.100.20:5000", 8000, false}, &err));
        CHECK(hub.add_output({"rec", "file", "show", 6000, false}, &err));
        CHECK(!hub.add_output({"rec", "file", "again.ts", 6000, false}, &err)); // the name is taken
        CHECK(hub.outputs().size() == 2);
        if (IoHub::encoder()) {
            core::FramePool prog(video, 4);
            CHECK(hub.set_output("rec", true, &err));
            const bool wrote = wait_for([&] {
                FrameRef p = prog.acquire();
                if (p)
                    std::memset(p->data, 0x80, std::size_t(p->stride) * p->desc.height);
                hub.offer(p);
                for (const auto& x : hub.outputs())
                    if (x.cfg.name == "rec" && x.bytes > 0)
                        return true;
                return false;
            }, 8000);
            CHECK(wrote);
            CHECK(hub.set_output("rec", false, &err));
            bool file = false;
            for (const auto& e : fs::directory_iterator(root / "media/Recordings"))
                file |= e.path().filename().string().rfind("show-", 0) == 0 && e.path().extension() == ".ts";
            CHECK(file);
        }
        // Routing: an output can carry preview or a switcher input.
        {
            OutputConfig bad_src{"pv", "udp", "198.51.100.20:5002", 6000, false};
            bad_src.source = "input:99";
            CHECK(!hub.add_output(bad_src, &err));
            bad_src.source = "camera";
            CHECK(!hub.add_output(bad_src, &err));
        }
        CHECK(output_source_code("program") == kSourceProgram && output_source_code("preview") == kSourcePreview);
        CHECK(output_source_code("input:1") == 0 && output_source_code("input:64") == 63);
        CHECK(output_source_code("input:0") == kSourceNone && output_source_code("input:x") == kSourceNone);
        CHECK(!hub.route_output("rec", "nowhere", &err));
        CHECK(!hub.route_output("nope", "preview", &err));
        CHECK(hub.route_output("rec", "preview", &err));
        if (IoHub::encoder()) {
            struct Two final : ProgramSources {
                FrameRef pgm, pv;
                const FrameRef* frame(int code) const noexcept override {
                    return code == kSourceProgram ? &pgm : code == kSourcePreview ? &pv : nullptr;
                }
            };
            core::FramePool pool(video, 6);
            CHECK(hub.set_output("rec", true, &err));
            // Program alone gives a preview output nothing.
            for (int k = 0; k < 20; ++k) {
                FrameRef p = pool.acquire();
                hub.offer(p);
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            std::uint64_t before = 0;
            for (const auto& x : hub.outputs())
                if (x.cfg.name == "rec")
                    before = x.bytes;
            CHECK_EQ(before, 0u);
            const bool sent = wait_for([&] {
                Two t;
                t.pgm = pool.acquire();
                t.pv = pool.acquire();
                if (t.pv)
                    std::memset(t.pv->data, 0x40, std::size_t(t.pv->stride) * t.pv->desc.height);
                hub.offer(t);
                for (const auto& x : hub.outputs())
                    if (x.cfg.name == "rec" && x.bytes > 0)
                        return true;
                return false;
            }, 8000);
            CHECK(sent);
            // Changing the source restarts it on the new one.
            CHECK(hub.route_output("rec", "input:2", &err));
            bool still_on = false;
            for (const auto& x : hub.outputs())
                if (x.cfg.name == "rec")
                    still_on = x.cfg.on && x.cfg.source == "input:2";
            CHECK(still_on);
            CHECK(hub.set_output("rec", false, &err));
        } else {
            CHECK(hub.route_output("rec", "input:2", &err));
        }
        CHECK(!hub.set_output("nope", true, &err));
        CHECK(hub.remove_output("lan") && !hub.remove_output("lan"));
        hub.stop();
    }

    // --- io.conf keeps it all
    {
        IoHub again(o);
        const auto b = again.bindings();
        CHECK(b.size() == 2);
        CHECK(again.claims().size() == 1);
        CHECK(again.outputs().size() == 1 && !again.outputs()[0].cfg.on);
        CHECK(again.outputs().size() == 1 && again.outputs()[0].cfg.source == "input:2");
    }

    // --- display outputs: a spare screen shows program, preview or an input
    {
        CHECK(drm_connector_name(11, 2) == "HDMI-A-2" && drm_connector_name(10, 1) == "DP-1");
        CHECK(drm_connector_name(15, 1) == "Virtual-1" && drm_connector_name(99, 3) == "Unknown-3");
        CHECK(pick_crtc({0b011}, 0b001) == 1);
        CHECK(pick_crtc({0b001}, 0b001) == -1);
        CHECK(pick_crtc({0b100, 0b010}, 0) == 2);
        CHECK(pick_crtc({}, 0) == -1);

        std::string err;
        IoHub::Options od = o;
        od.conf.clear();
        IoHub hub(od);
        OutputConfig wall{"wall", "display", "HDMI-A-2", 0, false};
        wall.source = "preview";
        CHECK(!hub.add_output(wall, &err) && err.find("spare screens") != std::string::npos);
        CHECK(hub.spare_screens().empty());
        FakeHeads heads;
        hub.attach_displays(&heads);
        CHECK(hub.spare_screens().size() == 2);
        OutputConfig nowhere = wall;
        nowhere.target = "HDMI-A-9";
        CHECK(!hub.add_output(nowhere, &err) && err.find("HDMI-A-2") != std::string::npos);
        nowhere.target = "HDMI A";
        CHECK(!hub.add_output(nowhere, &err));
        CHECK(hub.add_output(wall, &err)); // no bitrate needed
        hub.start();
        CHECK(hub.set_output("wall", true, &err));
        CHECK(wait_for([&] { return state_of(hub, "wall") == "showing on HDMI-A-2"; }));
        struct Two final : ProgramSources {
            FrameRef pgm, pv;
            const FrameRef* frame(int code) const noexcept override {
                return code == kSourceProgram ? &pgm : code == kSourcePreview ? &pv : nullptr;
            }
        };
        core::FramePool pool(video, 6);
        // Program alone gives a preview screen nothing.
        for (int k = 0; k < 10; ++k) {
            FrameRef p = pool.acquire();
            hub.offer(p);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        CHECK_EQ(heads.shows(), 0);
        const bool shown = wait_for([&] {
            Two t;
            t.pgm = pool.acquire();
            t.pv = pool.acquire();
            if (t.pv)
                std::memset(t.pv->data, 0x40, std::size_t(t.pv->stride) * t.pv->desc.height);
            hub.offer(t);
            return heads.shows() > 0;
        });
        CHECK(shown);
        {
            std::lock_guard<std::mutex> l(heads.m);
            CHECK(heads.w == video.width && heads.h == video.height && heads.first == 0x40);
        }
        // A second output can't take the same screen.
        OutputConfig twin = wall;
        twin.name = "twin";
        CHECK(hub.add_output(twin, &err));
        CHECK(!hub.set_output("twin", true, &err) && err.find("wall") != std::string::npos);
        // Empty: the first spare screen, which is taken here.
        OutputConfig side{"side", "display", "", 0, false};
        CHECK(hub.add_output(side, &err));
        CHECK(hub.set_output("side", true, &err));
        CHECK(wait_for([&] { return state_of(hub, "side").find("showing another output") != std::string::npos; }));
        CHECK(hub.set_output("side", false, &err));
        // While the desktop has the screens it waits, then shows again.
        {
            std::lock_guard<std::mutex> l(heads.m);
            heads.desktop_has_screens = true;
        }
        CHECK(wait_for([&] {
            Two t;
            t.pv = pool.acquire();
            hub.offer(t);
            return state_of(hub, "wall").rfind("waiting for HDMI-A-2", 0) == 0;
        }));
        {
            std::lock_guard<std::mutex> l(heads.m);
            heads.desktop_has_screens = false;
        }
        CHECK(wait_for([&] {
            Two t;
            t.pv = pool.acquire();
            hub.offer(t);
            return state_of(hub, "wall") == "showing on HDMI-A-2";
        }));
        // Routing it to an input restarts it there; off lets the screen go.
        CHECK(hub.route_output("wall", "input:1", &err));
        CHECK(wait_for([&] { return state_of(hub, "wall") == "showing on HDMI-A-2"; }));
        CHECK(hub.set_output("wall", false, &err));
        {
            std::lock_guard<std::mutex> l(heads.m);
            CHECK(heads.open.empty() && heads.closed >= 2);
        }
        hub.stop();
    }

    // --- virtual outputs: a picture other programs open as a webcam
    {
        std::string err;
        IoHub::Options od = o;
        od.conf.clear();
        IoHub hub(od);
        OutputConfig cam{"to apps", "virtual", "PlayPlay Out 1", 0, false};
        CHECK(!hub.add_output(cam, &err) && err.find("v4l2loopback") != std::string::npos);
        CHECK(hub.spare_virtual().empty());
        FakeCams cams;
        cams.plugged = {"PlayPlay Out 1", "PlayPlay Out 2"};
        cams.hide_open = true;
        hub.attach_virtual(&cams);
        CHECK(hub.spare_virtual().size() == 2);
        OutputConfig bad = cam;
        bad.target = "PlayPlay Out 9";
        CHECK(!hub.add_output(bad, &err) && err.find("PlayPlay Out 2") != std::string::npos);
        bad.target = "Out/1";
        CHECK(!hub.add_output(bad, &err));
        CHECK(hub.add_output(cam, &err)); // no bitrate needed
        hub.start();
        CHECK(hub.set_output("to apps", true, &err));
        CHECK(wait_for([&] { return state_of(hub, "to apps") == "sending to PlayPlay Out 1"; }));
        core::FramePool pool(video, 6);
        CHECK(wait_for([&] {
            FrameRef p = pool.acquire();
            if (p)
                std::memset(p->data, 0x51, std::size_t(p->stride) * p->desc.height);
            hub.offer(p);
            return cams.shows() > 0;
        }));
        {
            std::lock_guard<std::mutex> l(cams.m);
            CHECK(cams.w == video.width && cams.h == video.height && cams.first == 0x51);
        }
        // The same camera can't take two outputs; empty takes the next free one.
        OutputConfig twin = cam;
        twin.name = "twin";
        CHECK(hub.add_output(twin, &err));
        CHECK(!hub.set_output("twin", true, &err) && err.find("to apps") != std::string::npos);
        OutputConfig any{"any", "virtual", "", 0, false};
        CHECK(hub.add_output(any, &err));
        CHECK(hub.set_output("any", true, &err));
        CHECK(wait_for([&] { return state_of(hub, "any") == "sending to PlayPlay Out 2"; }));
        CHECK(hub.set_output("any", false, &err));
        // Shaping: stretched with Lanczos to 160x90 and converted to 50 a second.
        CHECK(!hub.shape_output("to apps", "161x90", "lanczos", "", "blend", &err) && err.find("WIDTHxHEIGHT") != std::string::npos);
        CHECK(!hub.shape_output("to apps", "160x90", "sharpest", "", "blend", &err));
        CHECK(!hub.shape_output("to apps", "", "bicubic", "fast", "blend", &err));
        CHECK(hub.shape_output("to apps", "160x90", "lanczos", "50", "blend", &err));
        CHECK(hub.outputs()[0].cfg.size == "160x90" && hub.outputs()[0].cfg.rate == "50");
        CHECK(wait_for([&] {
            FrameRef p = pool.acquire();
            if (p)
                std::memset(p->data, 0x51, std::size_t(p->stride) * p->desc.height);
            hub.offer(p);
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            std::lock_guard<std::mutex> l(cams.m);
            return cams.w == 160 && cams.h == 90 && cams.first == 0x51;
        }));
        OutputConfig rec{"rec", "file", "rec.ts", 6000, false};
        rec.size = "640x360";
        CHECK(!hub.add_output(rec, &err) && err.find("NDI, display and virtual") != std::string::npos);
        CHECK(hub.shape_output("to apps", "", "bicubic", "", "blend", &err)); // back to as it comes
        CHECK(hub.set_output("to apps", false, &err));
        {
            std::lock_guard<std::mutex> l(cams.m);
            CHECK(cams.open.empty());
        }
        hub.stop();
    }

    // --- the real loopback cameras, found by their label
    {
        const fs::path sys = root / "v4l", dev = root / "vdev";
        auto cam_dir = [&](const std::string& node, const std::string& label) {
            fs::create_directories(sys / node);
            std::ofstream(sys / node / "name") << label << "\n";
            std::ofstream(dev / node) << "";
        };
        fs::create_directories(dev);
        cam_dir("video40", "PlayPlay Out 1");
        cam_dir("video41", "PlayPlay Out 2");
        cam_dir("video0", "USB Camera");
        cam_dir("videoX", "PlayPlay Out 9");
        V4l2Loopback lb(sys.string(), dev.string());
        CHECK(lb.all() == (std::vector<std::string>{"PlayPlay Out 1", "PlayPlay Out 2"}));
        std::string err;
        CHECK(!lb.open_head("USB Camera", &err) && err.find("no virtual camera") != std::string::npos);
        CHECK(lb.open_head("PlayPlay Out 2", &err));
        CHECK(lb.spare() == std::vector<std::string>{"PlayPlay Out 1"});
        CHECK(!lb.open_head("PlayPlay Out 2", &err) && err.find("already") != std::string::npos);
        core::FramePool pool(video, 1);
        FrameRef p = pool.acquire();
        CHECK(p && !lb.show_head("PlayPlay Out 2", *p)); // a plain file takes no format
        lb.close_head("PlayPlay Out 2");
        CHECK(lb.spare().size() == 2);
        // As cameras: the console's own outputs aren't inputs; shared windows are.
        write(root / "vsys/class/video4linux/video40/name", "PlayPlay Out 1\n");
        write(root / "vsys/class/video4linux/video44/name", "PlayPlay Window 1\n");
        const auto seen = scan_video(ScanRoots{(root / "vsys").string(), R.proc, dev.string()}, false);
        CHECK(seen.size() == 2);
        if (seen.size() == 2)
            CHECK(!seen[0].capture && seen[1].capture && seen[1].name == "PlayPlay Window 1");
    }

    // --- the I/O window and the io.* actions
    {
        CameraSource cam1("CAM 1", video), cam2("CAM 2", video);
        IoHub hub(o);
        hub.attach({&cam1, &cam2});
        hub.rescan();
        DesktopConfig dc;
        dc.web = false;
        dc.state_dir = (root / "desk").string();
        dc.ai_key_file = (root / "no-keys").string();
        dc.asound_root = (root / "asound").string();
        write(root / "asound/cards", " 0 [PCH            ]: HDA-Intel - HDA Intel PCH\n");
        write(root / "asound/pcm", "00-00: ALC892 Analog : ALC892 Analog : playback 1 : capture 1\n"
                                   "00-03: HDMI 0 : HDMI 0 : playback 1\n");
        fs::create_directories(dc.state_dir);
        Desktop d(dc);
        Actions& a = d.actions();
        // Without a hub the actions say so.
        CHECK(!a.call("io.devices", json::Value::object(), "test").ok);
        CHECK(!a.call("io.audio", json::Value::object(), "test").ok);
        d.attach_io(&hub);
        State st;
        st.sources = {"Bars", "Black", "Colour", "CAM 1", "CAM 2"};
        d.tick(st);
        const auto dev = a.call("io.devices", json::Value::object(), "test");
        CHECK(dev.ok && dev.value["video"].size() >= 1 && dev.value["inputs"].size() >= 5);
        CHECK(a.call("io.cameras", json::Value::object(), "test").ok);
        // No spare screens on this hub.
        const auto scr = a.call("io.screens", json::Value::object(), "test");
        CHECK(scr.ok && scr.value.size() == 0);
        // What outputs can carry, and routing through the action.
        const auto srcs = a.call("io.sources", json::Value::object(), "test");
        CHECK(srcs.ok && srcs.value.size() == 7);
        if (srcs.value.size() == 7) {
            CHECK(srcs.value.items()[1]["source"].str() == "preview");
            CHECK(srcs.value.items()[5]["source"].str() == "input:4" && srcs.value.items()[5]["name"].str() == "CAM 1");
        }
        CHECK(a.spec("io.route")->risk == Risk::OnAir);
        CHECK(a.call("io.route", obj(R"({"output":"rec","source":"preview"})"), "test").ok);
        CHECK(!a.call("io.route", obj(R"({"output":"rec","source":"input:0"})"), "test").ok);
        CHECK(!a.call("io.route", obj(R"({"output":"none","source":"program"})"), "test").ok);
        const auto outs = a.call("io.outputs", json::Value::object(), "test");
        CHECK(outs.ok && outs.value.size() == 1 && outs.value.items()[0]["source"].str() == "preview");
        CHECK(a.spec("io.bind")->risk == Risk::OnAir && a.spec("io.output_remove")->risk == Risk::Remove);
        // Bindings go through the same checks as the window.
        CHECK(!a.call("io.bind", obj(R"({"trigger":"test:t","action":"no.such"})"), "test").ok);
        CHECK(!a.call("io.bind", obj(R"({"trigger":"test:t","action":"files.trash"})"), "test").ok);
        CHECK(!a.call("io.bind", obj(R"({"trigger":"test:t","action":"io.claim"})"), "test").ok);
        CHECK(a.call("io.bind", obj(R"({"trigger":"test:take","action":"switcher.take","args":{"source":3},"label":"Cam"})"),
                     "test").ok);
        d.take_commands();
        CHECK(a.call("io.press", obj(R"({"trigger":"test:take"})"), "test").ok);
        d.tick(st); // the press runs on the console thread
        auto cmds = d.take_commands();
        CHECK(cmds.size() == 2 && cmds[0].op == Op::Preview && cmds[0].value == 3 && cmds[1].op == Op::Cut);
        // A binding whose action fails raises an alert.
        CHECK(a.call("io.bind", obj(R"({"trigger":"test:bad","action":"switcher.take","args":{"source":9}})"), "test").ok);
        const std::size_t before = d.alerts().size();
        CHECK(a.call("io.press", obj(R"({"trigger":"test:bad"})"), "test").ok);
        d.tick(st);
        CHECK(d.alerts().size() == before + 1);
        CHECK(a.call("io.unbind", obj(R"({"trigger":"test:bad"})"), "test").ok);
        CHECK(a.call("io.output_add", obj(R"({"name":"lan2","kind":"udp","target":"198.51.100.21:5004"})"), "test").ok);
        CHECK(!a.call("io.output_add", obj(R"({"name":"x","kind":"tape","target":"a:1"})"), "test").ok);
        CHECK(a.call("io.camera_assign", obj(R"({"camera":2,"device":"none"})"), "test").ok);
        CHECK(!a.call("io.camera_assign", obj(R"({"camera":0,"device":"auto"})"), "test").ok);

        // The window: tabs, the camera button, learning and binding by hand.
        core::FramePool canvas_pool({1280, 720, core::PixelFormat::BGRA8}, 1);
        FrameRef canvas = canvas_pool.acquire();
        SwitcherConfig sc;
        sc.width = 320;
        sc.height = 180;
        sc.browser = false;
        sc.cameras = 2;
        Switcher sw(sc);
        std::string err;
        CHECK(sw.build(&err));
        CHECK(sw.source_count() == 5 && sw.cameras().size() == 2);
        d.open(App::IO);
        d.draw(*canvas, sw, st);
        CHECK(click(d, "inputs and outputs.tab.cameras"));
        d.draw(*canvas, sw, st);
        CHECK(d.find("inputs and outputs.camera.2").has_value());
        CHECK(click(d, "inputs and outputs.camera.2")); // none -> auto
        CHECK(hub.cameras()[1].want == "auto");
        CHECK(click(d, "inputs and outputs.tab.controls"));
        d.draw(*canvas, sw, st);
        CHECK(click(d, "inputs and outputs.learn"));
        CHECK(hub.learning());
        hub.inject({"test:pad", "pad", 1, true});
        CHECK(hub.learned() == "test:pad");
        d.draw(*canvas, sw, st);
        CHECK(click(d, "inputs and outputs.bind")); // no action typed: refused
        CHECK(click(d, "inputs and outputs.tab.devices"));
        d.draw(*canvas, sw, st);
        CHECK(d.find("inputs and outputs.claim.test-mouse").has_value());
        CHECK(click(d, "inputs and outputs.tab.outputs"));
        d.draw(*canvas, sw, st);
        CHECK(d.find("inputs and outputs.output.lan2").has_value());
        CHECK(click(d, "inputs and outputs.remove.lan2"));
        CHECK(hub.outputs().size() == 1);
        CHECK(click(d, "inputs and outputs.kind"));
        d.draw(*canvas, sw, st);
        // The From button steps the output's source; the routing grid picks one.
        CHECK(click(d, "inputs and outputs.from.rec"));
        CHECK(hub.outputs().size() == 1 && hub.outputs()[0].cfg.source == "input:1");
        CHECK(click(d, "inputs and outputs.tab.routing"));
        d.draw(*canvas, sw, st);
        CHECK(click(d, "inputs and outputs.route.rec.program"));
        CHECK(hub.outputs()[0].cfg.source == "program");
        d.draw(*canvas, sw, st);
        CHECK(click(d, "inputs and outputs.route.rec.input:3"));
        CHECK(hub.outputs()[0].cfg.source == "input:3");
        d.draw(*canvas, sw, st);
        // Shaping a picture output: the action, then the Shape button's presets.
        CHECK(a.spec("io.output_shape")->risk == Risk::OnAir);
        FakeHeads wall_heads;
        hub.attach_displays(&wall_heads);
        CHECK(a.call("io.output_add", obj(R"({"name":"wall","kind":"display","target":""})"), "test").ok);
        CHECK(!a.call("io.output_shape", obj(R"({"name":"rec","size":"1280x720"})"), "test").ok);
        CHECK(!a.call("io.output_shape", obj(R"({"name":"wall","size":"1280x720","stretch":"blurry"})"), "test").ok);
        CHECK(a.call("io.output_shape", obj(R"({"name":"wall","size":"1920x1080","stretch":"lanczos"})"), "test").ok);
        {
            const auto o2 = a.call("io.outputs", json::Value::object(), "test");
            CHECK(o2.ok && o2.value.size() == 2);
            if (o2.value.size() == 2)
                CHECK(o2.value.items()[1]["size"].str() == "1920x1080" &&
                      o2.value.items()[1]["stretch"].str() == "lanczos" && o2.value.items()[1]["retime"].str() == "blend");
        }
        CHECK(click(d, "inputs and outputs.tab.outputs"));
        d.draw(*canvas, sw, st);
        CHECK(!d.find("inputs and outputs.shape.rec").has_value()); // encoded outputs have no Shape button
        CHECK(click(d, "inputs and outputs.shape.wall"));
        CHECK(hub.outputs()[1].cfg.size == "1280x720" && hub.outputs()[1].cfg.stretch == "bicubic");
        d.draw(*canvas, sw, st);
        for (int k = 0; k < 4; ++k) {
            CHECK(click(d, "inputs and outputs.shape.wall"));
            d.draw(*canvas, sw, st);
        }
        CHECK(hub.outputs()[1].cfg.size == "1280x720" && hub.outputs()[1].cfg.rate == "30" &&
              hub.outputs()[1].cfg.retime == "repeat");
        CHECK(click(d, "inputs and outputs.shape.wall")); // round to as it comes
        CHECK(hub.outputs()[1].cfg.size.empty() && hub.outputs()[1].cfg.rate.empty());
        CHECK(hub.remove_output("wall"));
        hub.attach_displays(nullptr);

        // Sound: the actions, then the Sound tab.
        AudioHub::Options ao;
        ao.conf = (root / "desk/audio.conf").string();
        ao.capture_cmd = {"sh", "-c", "while :; do head -c 1920 /dev/zero; sleep 0.01; done"};
        ao.play_cmd = {"sh", "-c", "cat > /dev/null"};
        AudioHub audio(ao);
        d.attach_audio(&audio);
        CHECK(a.spec("io.audio")->risk == Risk::Read && a.spec("io.audio_out")->risk == Risk::OnAir &&
              a.spec("io.audio_in")->risk == Risk::OnAir && a.spec("io.audio_remove")->risk == Risk::OnAir);
        const auto snd = a.call("io.audio", json::Value::object(), "test");
        CHECK(snd.ok && snd.value["program_out"].str() == "default" && snd.value["devices"].size() == 2);
        CHECK(a.call("io.audio_out", obj(R"({"role":"monitor","device":"hw:0,3"})"), "test").ok);
        CHECK(!a.call("io.audio_out", obj(R"({"role":"monitor","device":"a b"})"), "test").ok);
        CHECK(a.call("io.audio_in", obj(R"({"device":"hw:0,0","follow":"input:4"})"), "test").ok);
        CHECK(a.call("io.audio_in", obj(R"({"device":"hw:0,0","gain_db":-6})"), "test").ok);
        CHECK(!a.call("io.audio_in", obj(R"({"device":"hw:0,0","follow":"sometimes"})"), "test").ok);
        {
            const AudioStatus as = audio.status();
            CHECK(as.monitor_out == "hw:0,3" && as.inputs.size() == 1);
            if (as.inputs.size() == 1)
                CHECK(as.inputs[0].cfg.follow == "input:4" && as.inputs[0].cfg.gain_db == -6);
        }
        fs::create_directories(root / "asound/PlayPlay"); // the loopback card
        CHECK(a.call("io.virtual_cameras", json::Value::object(), "test").ok);
        CHECK(click(d, "inputs and outputs.tab.sound"));
        d.draw(*canvas, sw, st);
        CHECK(click(d, "inputs and outputs.sound.program.hw:0,0"));
        CHECK(audio.status().program_out == "hw:0,0");
        d.draw(*canvas, sw, st);
        CHECK(click(d, "inputs and outputs.sound.louder.hw:0,0"));
        CHECK(audio.status().inputs[0].cfg.gain_db == -3);
        d.draw(*canvas, sw, st);
        CHECK(click(d, "inputs and outputs.sound.follow.hw:0,0")); // input:4 -> input:5
        CHECK(audio.status().inputs[0].cfg.follow == "input:5");
        d.draw(*canvas, sw, st);
        CHECK(click(d, "inputs and outputs.sound.follow.hw:0,0")); // -> off
        CHECK(audio.status().inputs[0].cfg.follow == "off");
        d.draw(*canvas, sw, st);
        CHECK(click(d, "inputs and outputs.sound.remove.hw:0,0"));
        CHECK(audio.status().inputs.empty());
        d.draw(*canvas, sw, st);
        CHECK(click(d, "inputs and outputs.sound.add.hw:0,0")); // a capture card not added yet
        CHECK(audio.status().inputs.size() == 1);
        d.draw(*canvas, sw, st);
        CHECK(click(d, "inputs and outputs.sound.monitor.off"));
        CHECK(audio.status().monitor_out == "off");
        // The loopback card: other programs hear program sound, and theirs comes in.
        d.draw(*canvas, sw, st);
        CHECK(click(d, "inputs and outputs.sound.virtual_mic"));
        CHECK(audio.status().virtual_out == kVirtualMicOut);
        d.draw(*canvas, sw, st);
        CHECK(click(d, "inputs and outputs.sound.app_sound"));
        {
            const AudioStatus as = audio.status();
            CHECK(as.inputs.size() == 2 && as.inputs.back().cfg.device == kAppSoundIn);
        }
        {
            std::ifstream f(ao.conf);
            const std::string conf((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            CHECK(conf.find("virtual_out = hw:PlayPlay,0,0") != std::string::npos);
        }
        d.draw(*canvas, sw, st);
        CHECK(click(d, "inputs and outputs.sound.virtual_mic"));
        CHECK(audio.status().virtual_out == "off");
        CHECK(!a.call("io.audio_out", obj(R"({"role":"studio","device":"hw:0,3"})"), "test").ok);
        CHECK(a.call("io.audio_remove", obj(R"({"device":"hw:PlayPlay,1,1"})"), "test").ok);
        CHECK(a.call("io.audio_remove", obj(R"({"device":"hw:0,0"})"), "test").ok);
        CHECK(!a.call("io.audio_remove", obj(R"({"device":"hw:0,0"})"), "test").ok);
        d.attach_audio(nullptr);
    }

    fs::remove_all(root);
    CHECK_DONE();
}
