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
//   playplay-nhtv produce EPISODE.json --out DIR [--engine auto|kokoro|espeak]
//                 [--kokoro DIR] [--render] [--frames N]
//                 (voices the episode's lines, lays them out on its set and
//                 writes the stems, the program mix and the scene; --render
//                 makes DIR/<episode_id>.mp4 too)
//   playplay-nhtv phone HOST:PORT [--wav FILE] [--seconds S] [--out FILE]
//                 (a stand-in phone line for the call-in bridge: speaks the
//                 WAV down the line in real time and records what comes back)
//
// SCENE.json can be "sample" for the built-in sample scene.
#include "playplay/core/frame.hpp"
#include "playplay/show/callin.hpp"
#include "playplay/show/episode.hpp"
#include "playplay/spot/spot.hpp"
#include "playplay/show/wav.hpp"
#include "playplay/gfx/image.hpp"
#include "playplay/show/ledger.hpp"
#include "playplay/show/render.hpp"
#include "playplay/show/scene.hpp"

#include <algorithm>
#include <arpa/inet.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <random>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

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
               "  playplay-nhtv telemetry\n"
               "  playplay-nhtv produce EPISODE.json --out DIR [--engine auto|kokoro|espeak] [--kokoro DIR]\n"
               "                [--render] [--frames N]\n"
               "  playplay-nhtv phone HOST:PORT [--wav FILE] [--seconds S] [--out FILE]\n",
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

bool send_all(int fd, const std::vector<std::uint8_t>& b) {
    std::size_t off = 0;
    while (off < b.size()) {
        const ssize_t n = ::send(fd, b.data() + off, b.size() - off, MSG_NOSIGNAL);
        if (n <= 0)
            return false;
        off += std::size_t(n);
    }
    return true;
}

/// A stand-in for the phone system's end of an AudioSocket line, for trying
/// the call-in bridge without a real phone call.
int phone(int argc, char** argv) {
    const std::string target = argv[2];
    const auto colon = target.rfind(':');
    if (colon == std::string::npos)
        return usage();
    const std::string host = target.substr(0, colon);
    const long port = std::strtol(target.c_str() + colon + 1, nullptr, 10);
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    if (port <= 0 || port > 65535 || ::inet_pton(AF_INET, host.c_str(), &sa.sin_addr) != 1) {
        std::fprintf(stderr, "playplay-nhtv: phone wants an IPv4 HOST:PORT\n");
        return 2;
    }
    sa.sin_port = htons(static_cast<std::uint16_t>(port));

    // What the caller says, as 8 kHz mono.
    std::vector<float> say;
    if (const char* w = arg(argc, argv, "--wav")) {
        std::string err;
        auto clip = read_wav(w, &err);
        if (!clip || clip->channels < 1) {
            std::fprintf(stderr, "playplay-nhtv: %s\n", err.c_str());
            return 1;
        }
        std::vector<float> mono(clip->frames());
        for (std::size_t i = 0; i < mono.size(); ++i) {
            float v = 0;
            for (int c = 0; c < clip->channels; ++c)
                v += clip->samples[i * std::size_t(clip->channels) + std::size_t(c)];
            mono[i] = v / float(clip->channels);
        }
        if (clip->rate == 8000) {
            say = std::move(mono);
        } else {
            Resampler r(clip->rate, 8000);
            if (!r.ok()) {
                std::fprintf(stderr, "playplay-nhtv: %s is %d Hz; it must be a whole multiple of 8 kHz\n", w,
                             clip->rate);
                return 1;
            }
            r.process(mono.data(), mono.size(), say);
        }
    }
    const char* secs = arg(argc, argv, "--seconds");
    const double total = secs ? std::atof(secs) : double(say.size()) / 8000.0 + 3.0;
    const std::size_t frames = std::max<std::size_t>(1, std::size_t(total * 50.0));

    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0 || ::connect(fd, reinterpret_cast<sockaddr*>(&sa), sizeof sa) != 0) {
        std::fprintf(stderr, "playplay-nhtv: can't reach %s\n", target.c_str());
        if (fd >= 0)
            ::close(fd);
        return 1;
    }
    int one = 1;
    ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    std::uint8_t id[16];
    std::random_device rd;
    for (auto& b : id)
        b = static_cast<std::uint8_t>(rd());
    id[6] = static_cast<std::uint8_t>((id[6] & 0x0f) | 0x40);
    id[8] = static_cast<std::uint8_t>((id[8] & 0x3f) | 0x80);
    std::printf("line %s\n", audiosocket::uuid_text(std::vector<std::uint8_t>(id, id + 16)).c_str());
    send_all(fd, audiosocket::encode(audiosocket::Uuid, id, sizeof id));

    WavWriter rec;
    if (const char* out = arg(argc, argv, "--out")) {
        std::string err;
        if (std::filesystem::exists(out) || !rec.open(out, 8000, 1, 0, "playplay-nhtv phone", &err)) {
            std::fprintf(stderr, "playplay-nhtv: can't write %s %s\n", out, err.c_str());
            ::close(fd);
            return 1;
        }
    }
    audiosocket::Decoder dec;
    bool ended = false;
    std::string why = "time's up";
    const auto t0 = std::chrono::steady_clock::now();
    std::vector<float> chunk(160);
    std::uint8_t buf[4096];
    for (std::size_t f = 0; f < frames && !ended; ++f) {
        for (std::size_t i = 0; i < 160; ++i) {
            const std::size_t at = f * 160 + i;
            chunk[i] = at < say.size() ? say[at] : 0.0f;
        }
        if (!send_all(fd, audiosocket::encode_slin(chunk.data(), 160))) {
            why = "the bridge closed the line";
            break;
        }
        const auto next = t0 + std::chrono::milliseconds(20 * (f + 1));
        for (;;) {
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                                  next - std::chrono::steady_clock::now()).count();
            pollfd p{fd, POLLIN, 0};
            if (::poll(&p, 1, int(std::max<long long>(0, left))) <= 0)
                break;
            const ssize_t n = ::recv(fd, buf, sizeof buf, 0);
            if (n <= 0) {
                ended = true;
                why = "the bridge closed the line";
                break;
            }
            dec.push(buf, std::size_t(n));
            while (auto fr = dec.next()) {
                if (fr->kind == audiosocket::Hangup || fr->kind == audiosocket::Error) {
                    ended = true;
                    why = fr->kind == audiosocket::Hangup ? "the bridge hung up" : "the bridge sent an error";
                } else if (fr->kind == audiosocket::Slin && rec.is_open()) {
                    std::vector<float> got(fr->payload.size() / 2);
                    for (std::size_t i = 0; i < got.size(); ++i) {
                        const auto v = static_cast<std::int16_t>(fr->payload[2 * i] | (fr->payload[2 * i + 1] << 8));
                        got[i] = float(v) / 32768.0f;
                    }
                    rec.write(got.data(), got.size());
                }
            }
            if (dec.bad()) {
                ended = true;
                why = "the bridge sent a bad frame";
            }
        }
    }
    if (!ended)
        send_all(fd, audiosocket::encode(audiosocket::Hangup, nullptr, 0));
    ::close(fd);
    if (rec.is_open()) {
        std::printf("recorded %.1f s of the mix-minus to %s\n", double(rec.frames()) / 8000.0, rec.path().c_str());
        rec.close();
    }
    std::printf("line ended: %s\n", why.c_str());
    return 0;
}

int produce_cmd(int argc, char** argv) {
    const char* out = arg(argc, argv, "--out");
    if (!out)
        return usage();
    std::string err;
    auto ep = load_episode(argv[2], &err);
    if (!ep) {
        std::fprintf(stderr, "playplay-nhtv: %s\n", err.c_str());
        return 1;
    }
    std::optional<Scene> base = ep->base_scene.empty() ? std::optional<Scene>(sample_scene())
                                                        : load_scene(ep->base_scene, &err);
    if (!base) {
        std::fprintf(stderr, "playplay-nhtv: %s\n", err.c_str());
        return 1;
    }
    const char* kokoro = arg(argc, argv, "--kokoro");
    const std::string kdir = kokoro ? kokoro : std::string(spot::kKokoroDir);
    std::string engine = arg(argc, argv, "--engine") ? arg(argc, argv, "--engine") : "auto";
    if (engine == "auto")
        engine = spot::kokoro_argv(kdir, spot::Voice{}, "x", "x.wav").empty() ? "espeak" : "kokoro";
    if (engine != "kokoro" && engine != "espeak")
        return usage();
    std::fprintf(stderr, "voices: %s\n", engine == "kokoro" ? ("Kokoro in " + kdir).c_str() : "espeak-ng");
    std::map<std::string, int> spoken_by;
    std::size_t n = 0;
    SpeakFn speak = [&](const CastMember& who, const std::string& text, std::string* e) -> std::optional<WavClip> {
        spot::Voice v;
        v.engine = engine;
        v.speed = who.speed;
        v.name = engine == "espeak" ? who.espeak : std::to_string(who.kokoro);
        v.model = engine == "kokoro" ? kdir : "";
        spot::Spoken s = spot::speak(spot::speakable(text), v);
        if (!s.ok) {
            *e = s.error.empty() ? "the voice didn't speak" : s.error;
            return std::nullopt;
        }
        ++spoken_by[s.engine];
        std::fprintf(stderr, "\r%zu lines voiced", ++n);
        WavClip c;
        c.rate = s.audio.rate;
        c.channels = s.audio.channels;
        c.samples.reserve(s.audio.samples.size());
        for (std::int16_t x : s.audio.samples)
            c.samples.push_back(float(x) / 32768.0f);
        return c;
    };
    auto prod = produce(*ep, *base, speak, &err);
    std::fputc('\n', stderr);
    if (!prod) {
        std::fprintf(stderr, "playplay-nhtv: %s\n", err.c_str());
        return 1;
    }
    if (!write_production(*prod, out, &err)) {
        std::fprintf(stderr, "playplay-nhtv: %s\n", err.c_str());
        return 1;
    }
    std::string engines;
    for (const auto& [k, c] : spoken_by)
        engines += (engines.empty() ? "" : ", ") + k + " " + std::to_string(c);
    std::printf("%s: %zu lines (%s), %.1f s, %llu frames, in %s\n", ep->id.c_str(), prod->lines.size(),
                engines.c_str(), prod->seconds, static_cast<unsigned long long>(prod->scene.frames), out);
    if (!flag(argc, argv, "--render"))
        return 0;
    Stems stems;
    for (const auto& [id, pcm] : prod->stems) {
        auto c = std::make_shared<WavClip>();
        c->rate = 48000;
        c->channels = 1;
        c->samples = pcm;
        stems[id] = std::move(c);
    }
    RenderOptions o;
    o.out = (std::filesystem::path(out) / (ep->id + ".mp4")).string();
    o.audio = (std::filesystem::path(out) / "bus_tx_main.wav").string();
    o.count = num(arg(argc, argv, "--frames"), 0);
    o.progress = [](std::uint64_t done, std::uint64_t total) {
        if (done % 600 == 0 || done == total)
            std::fprintf(stderr, "\rrendered %llu of %llu frames", static_cast<unsigned long long>(done),
                         static_cast<unsigned long long>(total));
        return true;
    };
    const RenderResult r = render(prod->scene, stems, o);
    std::fputc('\n', stderr);
    if (!r.ok) {
        std::fprintf(stderr, "playplay-nhtv: %s (after %llu frames)\n", r.error.c_str(),
                     static_cast<unsigned long long>(r.frames));
        return 1;
    }
    std::printf("%s  frames %llu  hash %s  %.1f s (%.1f fps)\n", o.out.c_str(), static_cast<unsigned long long>(r.frames),
                hex(r.hash).c_str(), r.seconds, r.seconds > 0 ? double(r.frames) / r.seconds : 0.0);
    return 0;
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
    if (cmd == "produce" && argc >= 3)
        return produce_cmd(argc, argv);
    if (cmd == "phone" && argc >= 3)
        return phone(argc, argv);
    return usage();
}
