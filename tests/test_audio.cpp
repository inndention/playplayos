// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Sound inputs and outputs: mixing, gain and meters, inputs that follow the
// picture, program and monitor outputs, failures, and audio.conf. Shell
// commands stand in for the sound cards.
#include "check.hpp"
#include "playplay/console/audio.hpp"

#include <unistd.h>

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <thread>

using namespace playplay::console;
namespace fs = std::filesystem;

namespace {

template <class F> bool wait_for(F f, int ms = 5000) {
    for (int i = 0; i < ms / 10; ++i) {
        if (f())
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return f();
}

std::string read_all(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), {}};
}

constexpr std::size_t kBlock = 1920; // 10 ms of 48 kHz 16-bit stereo

/// Some recent 10 ms block of a player's file is all about `want` (+-tol).
bool heard(const fs::path& p, int want, int tol = 40) {
    const std::string s = read_all(p);
    const std::size_t blocks = s.size() / kBlock;
    for (std::size_t b = blocks > 30 ? blocks - 30 : 0; b < blocks; ++b) {
        bool all = true;
        for (std::size_t i = 0; i < kBlock && all; i += 2) {
            std::int16_t v;
            std::memcpy(&v, s.data() + b * kBlock + i, 2);
            all = std::abs(int(v) - want) <= tol;
        }
        if (all)
            return true;
    }
    return false;
}

const AudioInInfo* input(const AudioStatus& s, const std::string& dev) {
    for (const auto& x : s.inputs)
        if (x.cfg.device == dev)
            return &x;
    return nullptr;
}

} // namespace

int main() {
    // --- the pieces
    CHECK(audio_follow_code("always") == kFollowAlways && audio_follow_code("off") == kFollowOff);
    CHECK(audio_follow_code("input:1") == 0 && audio_follow_code("input:64") == 63);
    CHECK(audio_follow_code("input:0") == kFollowNone && audio_follow_code("camera") == kFollowNone);
    CHECK(audio_device_ok("default") && audio_device_ok("hw:1,0") && audio_device_ok("plughw:CARD=USB,DEV=0"));
    CHECK(!audio_device_ok("") && !audio_device_ok("-f") && !audio_device_ok("a b") && !audio_device_ok("hw;rm"));
    CHECK(audio_shared_pcm("hw:1,0") == "dmix:1,0" && audio_shared_pcm("plughw:CARD=USB,DEV=0") == "dmix:CARD=USB,DEV=0");
    CHECK(audio_shared_pcm("default") == "default" && audio_shared_pcm("dmix:1,0") == "dmix:1,0");
    CHECK_EQ(gain_q16(0), 65536);
    CHECK(std::abs(gain_q16(-6) - 32845) < 30 && std::abs(gain_q16(6) - 130762) < 60);
    {
        const std::int16_t a[4] = {1000, -1000, 30000, -30000};
        std::int32_t acc[4] = {};
        mix_s16(acc, a, 4, 65536);
        mix_s16(acc, a, 4, 32768);
        std::int16_t out[4];
        clip_s16(acc, out, 4);
        CHECK(out[0] == 1500 && out[1] == -1500 && out[2] == 32767 && out[3] == -32768);
        CHECK(std::abs(peak_s16(a, 4) - 30000.0f / 32767.0f) < 1e-4f);
        CHECK(peak_s16(a, 0) == 0.0f);
    }

    const fs::path root = fs::temp_directory_path() / ("pp-audio-" + std::to_string(::getpid()));
    fs::remove_all(root);
    fs::create_directories(root / "cards");
    // A capture card: hw:1,0 sends 0x4040 (16448), the others 0x2020 (8224);
    // "gone" says why and stops.
    const fs::path cap = root / "cap.sh";
    std::ofstream(cap) << "case \"$1\" in\n"
                          "  gone) echo 'no such sound card' >&2; exit 1;;\n"
                          "  hw:1,0) b='\\100';;\n"
                          "  *) b='\\040';;\n"
                          "esac\n"
                          "while :; do head -c 1920 /dev/zero | tr '\\000' \"$b\"; sleep 0.01; done\n";
    // A playback card writes what it is sent to cards/NAME; "broken" refuses.
    const fs::path play = root / "play.sh";
    std::ofstream(play) << "[ \"$1\" = broken ] && { echo 'device busy' >&2; exit 1; }\n"
                           "exec cat >> \"$2/$1\"\n";
    // --- the box's sound cards, as /proc/asound lists them
    {
        const fs::path as = root / "asound";
        fs::create_directories(as);
        std::ofstream(as / "cards") << " 0 [PCH            ]: HDA-Intel - HDA Intel PCH\n"
                                       "                      HDA Intel PCH at 0xf7f10000 irq 32\n"
                                       " 1 [Device         ]: USB-Audio - USB Audio Device\n";
        std::ofstream(as / "pcm") << "00-00: ALC892 Analog : ALC892 Analog : playback 1 : capture 1\n"
                                     "00-03: HDMI 0 : HDMI 0 : playback 1\n"
                                     "01-00: USB Audio : USB Audio : capture 1\n"
                                     "garbage line\n";
        const auto devs = sound_devices(as.string());
        CHECK_EQ(devs.size(), 3u);
        if (devs.size() == 3) {
            CHECK(devs[0].device == "hw:0,0" && devs[0].playback && devs[0].capture);
            CHECK(devs[0].label == "HDA Intel PCH: ALC892 Analog");
            CHECK(devs[1].device == "hw:0,3" && devs[1].playback && !devs[1].capture);
            CHECK(devs[2].device == "hw:1,0" && !devs[2].playback && devs[2].capture);
            CHECK(devs[2].label == "USB Audio Device: USB Audio");
        }
        CHECK(sound_devices((root / "none").string()).empty());
    }

    AudioHub::Options o;
    o.conf = (root / "audio.conf").string();
    o.capture_cmd = {"sh", cap.string(), "{dev}"};
    o.play_cmd = {"sh", play.string(), "{dev}", (root / "cards").string()};

    {
        AudioHub hub(o);
        std::string err;
        // With no inputs it leaves the cards alone.
        hub.start();
        CHECK(wait_for([&] { return hub.status().state == "idle"; }));
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        CHECK(!fs::exists(root / "cards/default"));
        CHECK(hub.playout_target() == "alsa:default");

        CHECK(!hub.add_input({"hw 1", "always", 0}, &err));
        CHECK(!hub.add_input({"hw:1,0", "input:99", 0}, &err));
        CHECK(!hub.add_input({"hw:1,0", "always", 30}, &err));
        CHECK(hub.add_input({"hw:1,0", "input:2", 0}, &err));   // a mic on camera 2
        CHECK(hub.add_input({"hw:2,0", "always", -6}, &err));   // a music bed, 6 dB down
        CHECK(!hub.add_input({"hw:2,0", "off", 0}, &err) && err.find("already") != std::string::npos);
        CHECK(!hub.set_out("program", "a b", &err) && !hub.set_out("side", "default", &err));
        CHECK(hub.set_out("program", "card0", &err));
        CHECK(hub.playout_target() == "alsa:card0");
        const fs::path pgm = root / "cards/card0";

        // Input 1 on program: only the bed (8224 at -6 dB = 4122).
        hub.on_air(0);
        CHECK(wait_for([&] { return heard(pgm, 4122); }));
        CHECK(!heard(pgm, 4122 + 16448));
        // Camera 2 on program: the mic joins it.
        hub.on_air(1);
        CHECK(wait_for([&] { return heard(pgm, 4122 + 16448); }));
        {
            const AudioStatus s = hub.status();
            CHECK(s.state == "playing");
            const AudioInInfo* mic = input(s, "hw:1,0");
            CHECK(mic && mic->state == "listening" && mic->heard && mic->peak > 0.45f);
            CHECK(s.peak > 0.55f);
        }
        // Gain moves the bed; off lets go of the mic's card.
        CHECK(!hub.set_gain("hw:2,0", 40, &err) && !hub.set_gain("hw:9,0", 0, &err));
        CHECK(hub.set_gain("hw:2,0", 0, &err));
        CHECK(wait_for([&] { return heard(pgm, 8224 + 16448); }));
        CHECK(!hub.set_follow("hw:1,0", "sometimes", &err));
        CHECK(hub.set_follow("hw:1,0", "off", &err));
        CHECK(wait_for([&] {
            const AudioStatus st = hub.status();
            const AudioInInfo* mic = input(st, "hw:1,0");
            return mic && mic->state == "off" && !mic->heard;
        }));
        CHECK(wait_for([&] { return heard(pgm, 8224); }));
        CHECK(hub.set_follow("hw:1,0", "always", &err));
        CHECK(wait_for([&] { return heard(pgm, 8224 + 16448); }));

        // A monitor hears the same; the same card as program is just program.
        CHECK(hub.set_out("monitor", "card1", &err));
        CHECK(wait_for([&] { return heard(root / "cards/card1", 8224 + 16448); }));
        CHECK(hub.set_out("monitor", "off", &err));

        // A card that won't open says why, and so does a player that refuses.
        CHECK(hub.add_input({"gone", "always", 0}, &err));
        CHECK(wait_for([&] {
            const AudioStatus st = hub.status();
            const AudioInInfo* g = input(st, "gone");
            return g && g->state.find("no such sound card") != std::string::npos;
        }));
        CHECK(hub.set_out("program", "broken", &err));
        CHECK(wait_for([&] { return hub.status().state.find("device busy") != std::string::npos; }));
        CHECK(hub.set_out("program", "card0", &err));
        CHECK(wait_for([&] { return hub.status().state == "playing"; }));
        CHECK(hub.remove_input("gone") && !hub.remove_input("gone"));
        hub.stop();
    }

    // --- audio.conf keeps it
    {
        AudioHub again(o);
        const AudioStatus s = again.status();
        CHECK(s.program_out == "card0" && s.monitor_out == "off" && s.state == "off");
        CHECK(s.inputs.size() == 2);
        const AudioInInfo* mic = input(s, "hw:1,0");
        const AudioInInfo* bed = input(s, "hw:2,0");
        CHECK(mic && mic->cfg.follow == "always");
        CHECK(bed && bed->cfg.gain_db == 0);
        std::string err;
        CHECK(again.set_out("program", "off", &err));
        CHECK(again.playout_target() == "off");
    }
    fs::remove_all(root);
    CHECK_DONE();
}
