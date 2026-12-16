// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// playplay-nhtv: batch renders of No Humans TV scenes (docs/nhtv.md).
//
//   playplay-nhtv render SCENE.json --stems DIR [--out FILE|DIR/] [--audio WAV]
//                 [--start N] [--frames N] [--hash]
//   playplay-nhtv frame SCENE.json --stems DIR --frame N --out FILE.png
//   playplay-nhtv demo-stems DIR [--seconds S]
//   playplay-nhtv sample-scene            (prints the sample scene's JSON)
//   playplay-nhtv incidents ARCHIVE [--date YYYY-MM-DD] [--tag TAG] [--fps N]
//   playplay-nhtv retag ARCHIVE --date YYYY-MM-DD [--fps N]
//   playplay-nhtv telemetry               (the box's temperatures and load)
//
// SCENE.json can be "sample" for the built-in sample scene.
#include "playplay/core/frame.hpp"
#include "playplay/gfx/image.hpp"
#include "playplay/show/ledger.hpp"
#include "playplay/show/render.hpp"
#include "playplay/show/scene.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>

using namespace playplay;
using namespace playplay::show;

namespace {

int usage() {
    std::fputs("usage:\n"
               "  playplay-nhtv render SCENE.json --stems DIR [--out FILE|DIR/] [--audio WAV]\n"
               "                [--start N] [--frames N] [--hash]\n"
               "  playplay-nhtv frame SCENE.json --stems DIR --frame N --out FILE.png\n"
               "  playplay-nhtv demo-stems DIR [--seconds S]\n"
               "  playplay-nhtv sample-scene\n"
               "  playplay-nhtv incidents ARCHIVE [--date YYYY-MM-DD] [--tag TAG] [--fps N]\n"
               "  playplay-nhtv retag ARCHIVE --date YYYY-MM-DD [--fps N]\n"
               "  playplay-nhtv telemetry\n",
               stderr);
    return 2;
}

const char* arg(int argc, char** argv, const char* name) {
    for (int i = 1; i + 1 < argc; ++i)
        if (std::strcmp(argv[i], name) == 0)
            return argv[i + 1];
    return nullptr;
}

bool flag(int argc, char** argv, const char* name) {
    for (int i = 1; i < argc; ++i)
        if (std::strcmp(argv[i], name) == 0)
            return true;
    return false;
}

std::uint64_t num(const char* s, std::uint64_t def) { return s ? std::strtoull(s, nullptr, 10) : def; }

std::string hex(std::uint64_t h) {
    char b[20];
    std::snprintf(b, sizeof b, "%016llx", static_cast<unsigned long long>(h));
    return b;
}

std::optional<Scene> scene_arg(const char* path) {
    if (std::strcmp(path, "sample") == 0)
        return sample_scene();
    std::string err;
    auto s = load_scene(path, &err);
    if (!s)
        std::fprintf(stderr, "playplay-nhtv: %s\n", err.c_str());
    return s;
}

Stems stems_arg(const Scene& s, const char* dir) {
    std::vector<std::string> missing;
    Stems st = dir ? load_stems(s, dir, &missing) : Stems{};
    for (const auto& m : missing)
        std::fprintf(stderr, "playplay-nhtv: no 48 kHz stem for %s in %s; that mouth stays shut\n", m.c_str(), dir);
    return st;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2)
        return usage();
    const std::string cmd = argv[1];
    if (cmd == "sample-scene") {
        std::puts(json::dump(scene_to_json(sample_scene()), 2).c_str());
        return 0;
    }
    if (cmd == "demo-stems") {
        if (argc < 3)
            return usage();
        const char* secs = arg(argc, argv, "--seconds");
        std::string err;
        if (!write_demo_stems(argv[2], secs ? std::atof(secs) : 30.0, &err)) {
            std::fprintf(stderr, "playplay-nhtv: %s\n", err.c_str());
            return 1;
        }
        std::printf("demo stems in %s\n", argv[2]);
        return 0;
    }
    if ((cmd == "render" || cmd == "frame") && argc >= 3) {
        auto scene = scene_arg(argv[2]);
        if (!scene)
            return 1;
        const Stems stems = stems_arg(*scene, arg(argc, argv, "--stems"));
        if (cmd == "frame") {
            const char* out = arg(argc, argv, "--out");
            if (!out)
                return usage();
            Compositor c(*scene, stems);
            gfx::Image img;
            c.render(num(arg(argc, argv, "--frame"), 0), img);
            core::Frame v;
            img.view(v);
            std::string err;
            if (std::filesystem::exists(out) || !gfx::save_png(out, v, &err)) {
                std::fprintf(stderr, "playplay-nhtv: can't write %s %s\n", out, err.c_str());
                return 1;
            }
            std::printf("%s\n", hex(image_hash(img)).c_str());
            return 0;
        }
        RenderOptions o;
        o.start = num(arg(argc, argv, "--start"), 0);
        o.count = num(arg(argc, argv, "--frames"), 0);
        if (const char* out = arg(argc, argv, "--out"))
            o.out = out;
        if (const char* a = arg(argc, argv, "--audio"))
            o.audio = a;
        if (o.out.empty() && !flag(argc, argv, "--hash"))
            return usage();
        const RenderResult r = render(*scene, stems, o);
        if (!r.ok) {
            std::fprintf(stderr, "playplay-nhtv: %s (after %llu frames)\n", r.error.c_str(),
                         static_cast<unsigned long long>(r.frames));
            return 1;
        }
        std::printf("frames %llu  hash %s  %.2f s  %.1f fps\n", static_cast<unsigned long long>(r.frames),
                    hex(r.hash).c_str(), r.seconds, r.seconds > 0 ? double(r.frames) / r.seconds : 0.0);
        return 0;
    }
    if (cmd == "telemetry") {
        const Telemetry t = read_telemetry("/sys", "/proc", "/usr/bin/nvidia-smi");
        std::printf("cpu %s  gpu %s  load %.2f on %d cpus  forecast %s\n",
                    t.cpu_c < 0 ? "-" : (std::to_string(int(t.cpu_c)) + " C").c_str(),
                    t.gpu_c < 0 ? "-" : (std::to_string(int(t.gpu_c)) + " C").c_str(), t.load1, t.cpus,
                    forecast_for(std::max(t.cpu_c, t.gpu_c)).c_str());
        return 0;
    }
    if ((cmd == "incidents" || cmd == "retag") && argc >= 3) {
        Ledger led;
        Ledger::Options lo;
        lo.archive = argv[2];
        lo.fps = int(num(arg(argc, argv, "--fps"), 60));
        std::string err;
        if (!led.open(lo, &err)) {
            std::fprintf(stderr, "playplay-nhtv: %s\n", err.c_str());
            return 1;
        }
        const char* d = arg(argc, argv, "--date");
        const std::string date = d ? d : led.date();
        if (cmd == "retag") {
            if (!d)
                return usage();
            std::printf("%d events read\n", led.retag(date));
            return 0;
        }
        const char* tag = arg(argc, argv, "--tag");
        json::Value a = json::Value::array();
        for (const Incident& i : led.incidents(date, tag ? tag : ""))
            a.push(incident_to_json(i, led.fps()));
        std::printf("%s\n", json::dump(a, 2).c_str());
        return 0;
    }
    return usage();
}
