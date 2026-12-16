// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/show/render.hpp"

#include "playplay/core/frame.hpp"
#include "playplay/show/buses.hpp"
#include "playplay/show/show_audio.hpp"

#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <numbers>
#include <sstream>

extern char** environ;

namespace playplay::show {

namespace fs = std::filesystem;

Stems load_stems(const Scene& scene, const std::string& dir, std::vector<std::string>* missing) {
    std::vector<std::string> names;
    for (const Rig& r : scene.rigs)
        if (!r.stem.empty())
            names.push_back(r.stem);
    if (scene.monitor.on && !scene.monitor.meter_stem.empty())
        names.push_back(scene.monitor.meter_stem);
    Stems out;
    for (const std::string& n : names) {
        if (out.count(n))
            continue;
        std::optional<WavClip> c;
        for (const std::string& f : {n + "_iso.wav", n + ".wav"}) {
            const fs::path p = fs::path(dir) / f;
            std::error_code ec;
            if (fs::is_regular_file(p, ec) && (c = read_wav(p.string())))
                break;
        }
        if (c && c->rate == kRate)
            out[n] = std::make_shared<const WavClip>(std::move(*c));
        else if (missing)
            missing->push_back(n);
    }
    return out;
}

namespace {

std::string find_on_path(const std::string& name) {
    if (name.find('/') != std::string::npos)
        return ::access(name.c_str(), X_OK) == 0 ? name : std::string();
    const char* path = std::getenv("PATH");
    std::stringstream ss(path ? path : "/usr/bin:/bin");
    std::string d;
    while (std::getline(ss, d, ':')) {
        const std::string p = (d.empty() ? "." : d) + "/" + name;
        if (::access(p.c_str(), X_OK) == 0)
            return p;
    }
    return {};
}

std::string fmt_rate(int num, int den) { return std::to_string(num) + "/" + std::to_string(den); }

// FFmpeg reading raw frames on its standard input.
class Encoder {
  public:
    ~Encoder() { finish(); }
    bool start(const std::string& ffmpeg, const Scene& s, const RenderOptions& o, std::string* error) {
        const std::string ff = find_on_path(ffmpeg.empty() ? "ffmpeg" : ffmpeg);
        if (ff.empty())
            return fail(error, "ffmpeg isn't installed, so only PNGs or a hash can be made");
        std::error_code ec;
        if (fs::exists(o.out, ec))
            return fail(error, o.out + " is there already; renders never write over a file");
        std::vector<std::string> args = {ff,         "-hide_banner", "-nostdin",  "-loglevel", "error",
                                         "-f",       "rawvideo",     "-pix_fmt",  "bgra",      "-s",
                                         std::to_string(s.width) + "x" + std::to_string(s.height),
                                         "-framerate", fmt_rate(s.fps_num, s.fps_den), "-i", "pipe:0"};
        if (!o.audio.empty()) {
            const double at = double(o.start) * s.fps_den / s.fps_num;
            char buf[32];
            std::snprintf(buf, sizeof buf, "%.6f", at);
            args.insert(args.end(), {"-ss", buf, "-i", o.audio, "-map", "0:v", "-map", "1:a", "-c:a", "aac", "-b:a",
                                     "192k", "-shortest"});
        }
        args.insert(args.end(), {"-c:v", "libx264", "-preset", "veryfast", "-crf", "18", "-pix_fmt", "yuv420p",
                                 "-movflags", "+faststart", "-n", o.out});
        std::vector<char*> argv;
        for (auto& a : args)
            argv.push_back(a.data());
        argv.push_back(nullptr);
        int in[2], err[2];
        if (::pipe2(in, O_CLOEXEC) != 0)
            return fail(error, "can't make a pipe");
        if (::pipe2(err, O_CLOEXEC) != 0) {
            ::close(in[0]);
            ::close(in[1]);
            return fail(error, "can't make a pipe");
        }
        posix_spawn_file_actions_t fa;
        posix_spawn_file_actions_init(&fa);
        posix_spawn_file_actions_adddup2(&fa, in[0], 0);
        posix_spawn_file_actions_adddup2(&fa, err[1], 2);
        posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
        const int rc = ::posix_spawn(&pid_, ff.c_str(), &fa, nullptr, argv.data(), environ);
        posix_spawn_file_actions_destroy(&fa);
        ::close(in[0]);
        ::close(err[1]);
        in_ = in[1];
        err_ = err[0];
        ::fcntl(err_, F_SETFL, ::fcntl(err_, F_GETFL) | O_NONBLOCK);
        if (rc != 0) {
            pid_ = -1;
            return fail(error, "ffmpeg wouldn't start");
        }
        return true;
    }
    bool write(const std::uint8_t* p, std::size_t n) {
        drain();
        while (n) {
            const ssize_t w = ::write(in_, p, n);
            if (w < 0 && errno == EINTR)
                continue;
            if (w <= 0)
                return false;
            p += w;
            n -= std::size_t(w);
        }
        return true;
    }
    // Closes the input and waits; true when FFmpeg says it finished.
    bool finish(std::string* error = nullptr) {
        if (in_ >= 0) {
            ::close(in_);
            in_ = -1;
        }
        bool ok = true;
        if (pid_ > 0) {
            int st = 0;
            while (::waitpid(pid_, &st, 0) < 0 && errno == EINTR) {
            }
            pid_ = -1;
            ok = WIFEXITED(st) && WEXITSTATUS(st) == 0;
        }
        drain();
        if (err_ >= 0) {
            ::close(err_);
            err_ = -1;
        }
        if (!ok && error) {
            while (!msg_.empty() && (msg_.back() == '\n' || msg_.back() == '\r'))
                msg_.pop_back();
            *error = "ffmpeg stopped" + (msg_.empty() ? std::string() : ": " + msg_.substr(0, 400));
        }
        return ok;
    }

  private:
    static bool fail(std::string* e, std::string why) {
        if (e)
            *e = std::move(why);
        return false;
    }
    void drain() {
        if (err_ < 0)
            return;
        char buf[1024];
        ssize_t r;
        while ((r = ::read(err_, buf, sizeof buf)) > 0)
            if (msg_.size() < 4096)
                msg_.append(buf, std::size_t(r));
    }
    pid_t pid_ = -1;
    int in_ = -1, err_ = -1;
    std::string msg_;
};

// Holds SIGPIPE back on this thread while frames go down the pipe, so an
// encoder that quits gives a write error instead of ending the program.
class PipeGuard {
  public:
    PipeGuard() {
        sigemptyset(&set_);
        sigaddset(&set_, SIGPIPE);
        ::pthread_sigmask(SIG_BLOCK, &set_, &old_);
    }
    ~PipeGuard() {
        timespec zero{};
        while (::sigtimedwait(&set_, nullptr, &zero) > 0) {
        }
        ::pthread_sigmask(SIG_SETMASK, &old_, nullptr);
    }

  private:
    sigset_t set_{}, old_{};
};

} // namespace

RenderResult render(const Scene& scene, const Stems& stems, const RenderOptions& opts) {
    RenderResult r;
    const auto t0 = std::chrono::steady_clock::now();
    if (opts.start >= scene.frames) {
        r.error = "the scene has " + std::to_string(scene.frames) + " frames";
        return r;
    }
    const std::uint64_t total = opts.count ? std::min(opts.count, scene.frames - opts.start) : scene.frames - opts.start;
    const bool pngs = !opts.out.empty() && opts.out.back() == '/';
    PipeGuard guard;
    Encoder enc;
    if (pngs) {
        std::error_code ec;
        fs::create_directories(opts.out, ec);
        if (ec) {
            r.error = "can't make " + opts.out;
            return r;
        }
    } else if (!opts.out.empty() && !enc.start(opts.ffmpeg, scene, opts, &r.error)) {
        return r;
    }
    Compositor comp(scene, stems);
    gfx::Image img;
    r.hash = 0xcbf29ce484222325ull;
    for (std::uint64_t i = 0; i < total; ++i) {
        const std::uint64_t f = opts.start + i;
        comp.render(f, img);
        r.hash = image_hash(img, r.hash);
        if (pngs) {
            char name[32];
            std::snprintf(name, sizeof name, "frame_%06llu.png", static_cast<unsigned long long>(f));
            const fs::path p = fs::path(opts.out) / name;
            std::error_code ec;
            if (fs::exists(p, ec)) {
                r.error = p.string() + " is there already; renders never write over a file";
                return r;
            }
            core::Frame view;
            img.view(view);
            if (!gfx::save_png(p.string(), view, &r.error))
                return r;
        } else if (!opts.out.empty() && !enc.write(img.px.data(), img.px.size())) {
            enc.finish(&r.error);
            if (r.error.empty())
                r.error = "ffmpeg stopped taking frames";
            return r;
        }
        ++r.frames;
        if (opts.progress && !opts.progress(r.frames, total)) {
            r.error = "stopped";
            enc.finish();
            return r;
        }
    }
    if (!opts.out.empty() && !pngs && !enc.finish(&r.error))
        return r;
    r.ok = true;
    r.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    return r;
}

namespace {

// A made-up voice: a buzz through two vowel resonances, in syllables.
struct Voice {
    double pitch, f1a, f1b, f2a, f2b;
    std::uint32_t seed;
};

std::uint32_t step_rand(std::uint32_t& s) {
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return s;
}

void speak(std::vector<float>& out, double from_s, double to_s, const Voice& v) {
    const double rate = kRate;
    std::uint32_t rng = v.seed | 1u;
    double t = from_s, phase = 0;
    double r1a = 0, r1b = 0, r2a = 0, r2b = 0;
    while (t < to_s) {
        const double syl = 0.12 + double(step_rand(rng) % 1000) / 1000.0 * 0.18;
        const double gap = (step_rand(rng) % 5 == 0) ? 0.25 : 0.04;
        const bool bright = step_rand(rng) % 3 == 0;
        const double f1 = bright ? v.f1b : v.f1a, f2 = bright ? v.f2b : v.f2a;
        const std::size_t a = std::size_t(t * rate), b = std::min(out.size(), std::size_t(std::min(to_s, t + syl) * rate));
        for (std::size_t i = a; i < b; ++i) {
            const double k = double(i - a) / double(std::max<std::size_t>(1, b - a));
            const double env = std::sin(std::numbers::pi * k);
            phase += v.pitch * (1.0 + 0.05 * std::sin(k * 6)) / rate;
            phase -= std::floor(phase);
            const double src = phase * 2 - 1;
            // Two resonators (simple two-pole filters).
            auto res = [&](double x, double f, double& y1, double& y2) {
                const double w = 2 * std::numbers::pi * f / rate, rr = 0.97;
                const double y = x + 2 * rr * std::cos(w) * y1 - rr * rr * y2;
                y2 = y1;
                y1 = y;
                return y * (1 - rr) * 0.5;
            };
            const double y = res(src, f1, r1a, r1b) + res(src, f2, r2a, r2b);
            out[i] += float(std::clamp(y * env * 3.0, -0.9, 0.9));
        }
        t += syl + gap;
    }
}

bool write_clip(const fs::path& p, const std::vector<float>& mono, std::string* error) {
    std::error_code ec;
    if (fs::exists(p, ec))
        return true;
    WavWriter w;
    if (!w.open(p.string(), kRate, 1, 0, "No Humans TV demo stem", error))
        return false;
    return w.write(mono.data(), mono.size()) && w.close();
}

} // namespace

bool write_demo_stems(const std::string& dir, double seconds, std::string* error) {
    seconds = std::clamp(seconds, 1.0, 600.0);
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec) {
        if (error)
            *error = "can't make " + dir;
        return false;
    }
    const std::size_t n = std::size_t(seconds * kRate);
    std::vector<float> gary(n), vixen(n), radio(n), tx(n);
    // They take turns of a few seconds each.
    const Voice g{110, 600, 320, 1100, 2300, 11}, v{210, 750, 380, 1300, 2700, 23}, r{140, 500, 300, 900, 2100, 37};
    std::uint32_t turn = 5;
    double t = 0.3;
    bool gary_turn = true;
    while (t < seconds) {
        const double len = 2.0 + double(step_rand(turn) % 1000) / 1000.0 * 2.5;
        speak(gary_turn ? gary : vixen, t, std::min(seconds, t + len), gary_turn ? g : v);
        t += len + 0.35;
        gary_turn = !gary_turn;
    }
    speak(radio, 0.0, seconds, r);
    for (std::size_t i = 0; i < n; ++i) {
        radio[i] *= 0.25f;
        tx[i] = std::clamp(gary[i] + vixen[i] + radio[i] * 0.5f, -1.0f, 1.0f);
    }
    const fs::path d(dir);
    return write_clip(d / "gary_iso.wav", gary, error) && write_clip(d / "vixen_iso.wav", vixen, error) &&
           write_clip(d / "radio_iso.wav", radio, error) && write_clip(d / "bus_tx_main.wav", tx, error);
}

} // namespace playplay::show
