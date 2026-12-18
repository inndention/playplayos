// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/console/audio.hpp"

#include "playplay/core/tiers.hpp"

#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <thread>

extern char** environ;

namespace playplay::console {

namespace fs = std::filesystem;

int audio_follow_code(std::string_view s) noexcept {
    if (s == "always")
        return kFollowAlways;
    if (s == "off")
        return kFollowOff;
    if (s.size() > 6 && s.substr(0, 6) == "input:") {
        int n = 0;
        for (char ch : s.substr(6)) {
            if (ch < '0' || ch > '9' || n > 1000)
                return kFollowNone;
            n = n * 10 + (ch - '0');
        }
        if (n >= 1 && n <= 64)
            return n - 1;
    }
    return kFollowNone;
}

bool audio_device_ok(std::string_view s) noexcept {
    if (s.empty() || s.size() > 64 || s.front() == '-')
        return false;
    for (char ch : s)
        if (!std::isalnum(static_cast<unsigned char>(ch)) && ch != ':' && ch != ',' && ch != '=' && ch != '_' &&
            ch != '-' && ch != '.')
            return false;
    return true;
}

bool virtual_sound_ready(const std::string& asound_root) {
    std::error_code ec;
    return fs::exists(fs::path(asound_root) / "PlayPlay", ec);
}

std::string audio_shared_pcm(const std::string& dev) {
    for (const char* pre : {"hw:", "plughw:"}) {
        const std::string_view p(pre);
        if (dev.compare(0, p.size(), p) == 0)
            return "dmix:" + dev.substr(p.size());
    }
    return dev;
}

namespace {
std::string trim_ws(std::string s) {
    const auto b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos)
        return {};
    const auto e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}
} // namespace

std::vector<SoundDevice> sound_devices(const std::string& root) {
    std::vector<SoundDevice> out;
    // cards: " 0 [PCH            ]: HDA-Intel - HDA Intel PCH"
    std::map<int, std::string> card_names;
    {
        std::ifstream f(root + "/cards");
        std::string line;
        while (std::getline(f, line)) {
            int n = -1;
            if (std::sscanf(line.c_str(), "%d [", &n) != 1 || n < 0 || n > 63)
                continue;
            const auto dash = line.find(" - ");
            if (dash != std::string::npos)
                card_names[n] = trim_ws(line.substr(dash + 3));
        }
    }
    // pcm: "00-00: ALC892 Analog : ALC892 Analog : playback 1 : capture 1"
    std::ifstream f(root + "/pcm");
    std::string line;
    while (std::getline(f, line) && out.size() < 64) {
        int c = -1, d = -1;
        if (std::sscanf(line.c_str(), "%d-%d:", &c, &d) != 2 || c < 0 || c > 63 || d < 0 || d > 63)
            continue;
        SoundDevice sd;
        sd.device = "hw:" + std::to_string(c) + "," + std::to_string(d);
        std::vector<std::string> parts;
        std::size_t at = line.find(':') + 1;
        while (at <= line.size()) {
            const auto next = line.find(':', at);
            parts.push_back(trim_ws(line.substr(at, next == std::string::npos ? std::string::npos : next - at)));
            if (next == std::string::npos)
                break;
            at = next + 1;
        }
        for (const auto& part : parts) {
            if (part.rfind("playback", 0) == 0)
                sd.playback = true;
            else if (part.rfind("capture", 0) == 0)
                sd.capture = true;
        }
        const std::string what = parts.size() > 1 ? parts[1] : std::string();
        const auto cn = card_names.find(c);
        sd.label = cn != card_names.end() ? cn->second + (what.empty() ? "" : ": " + what) : what;
        for (char& ch : sd.label)
            if (static_cast<unsigned char>(ch) < 0x20)
                ch = ' ';
        if (sd.label.size() > 80)
            sd.label.resize(80);
        out.push_back(std::move(sd));
    }
    return out;
}

float peak_s16(const std::int16_t* s, std::size_t n) noexcept {
    int top = 0;
    for (std::size_t i = 0; i < n; ++i)
        top = std::max(top, s[i] < 0 ? -int(s[i]) : int(s[i]));
    return float(std::min(top, 32767)) / 32767.0f;
}

void mix_s16(std::int32_t* acc, const std::int16_t* in, std::size_t n, std::int32_t gain) noexcept {
    for (std::size_t i = 0; i < n; ++i)
        acc[i] += static_cast<std::int32_t>((std::int64_t(in[i]) * gain) >> 16);
}

void clip_s16(const std::int32_t* acc, std::int16_t* out, std::size_t n) noexcept {
    for (std::size_t i = 0; i < n; ++i)
        out[i] = static_cast<std::int16_t>(std::clamp(acc[i], -32768, 32767));
}

std::int32_t gain_q16(int db) noexcept {
    return static_cast<std::int32_t>(std::lround(65536.0 * std::pow(10.0, double(db) / 20.0)));
}

namespace {

constexpr int kRate = 48000, kChannels = 2;

std::int64_t mono_ns() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return std::int64_t(ts.tv_sec) * 1'000'000'000 + ts.tv_nsec;
}

/// A command whose stdout we read (capture) or whose stdin we write (play).
struct Child {
    pid_t pid = -1;
    int fd = -1, efd = -1;
    std::string tail; // the end of what it said on stderr

    bool spawn(const std::vector<std::string>& args, bool reading, std::string* error) {
        std::vector<char*> argv;
        for (const auto& a : args)
            argv.push_back(const_cast<char*>(a.c_str()));
        argv.push_back(nullptr);
        int io[2], err[2];
        if (::pipe2(io, O_CLOEXEC) != 0)
            return fail(error, "no pipe");
        if (::pipe2(err, O_CLOEXEC) != 0) {
            ::close(io[0]);
            ::close(io[1]);
            return fail(error, "no pipe");
        }
        posix_spawn_file_actions_t fa;
        posix_spawn_file_actions_init(&fa);
        if (reading) {
            posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
            posix_spawn_file_actions_adddup2(&fa, io[1], 1);
        } else {
            posix_spawn_file_actions_adddup2(&fa, io[0], 0);
            posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
        }
        posix_spawn_file_actions_adddup2(&fa, err[1], 2);
        const int rc = ::posix_spawnp(&pid, argv[0], &fa, nullptr, argv.data(), environ);
        posix_spawn_file_actions_destroy(&fa);
        ::close(reading ? io[1] : io[0]);
        ::close(err[1]);
        if (rc != 0) {
            ::close(reading ? io[0] : io[1]);
            ::close(err[0]);
            pid = -1;
            return fail(error, std::string("couldn't start ") + args.front() + ": " + std::strerror(rc));
        }
        fd = reading ? io[0] : io[1];
        efd = err[0];
        ::fcntl(efd, F_SETFL, ::fcntl(efd, F_GETFL) | O_NONBLOCK);
        tail.clear();
        return true;
    }

    static bool fail(std::string* error, std::string why) {
        if (error)
            *error = std::move(why);
        return false;
    }

    void drain_stderr() {
        if (efd < 0)
            return;
        char b[512];
        for (;;) {
            const ssize_t n = ::read(efd, b, sizeof b);
            if (n <= 0)
                break;
            tail.append(b, std::size_t(n));
            if (tail.size() > 400)
                tail.erase(0, tail.size() - 400);
        }
    }

    /// The last line it printed, for a failed state.
    std::string said() {
        drain_stderr();
        std::string t = tail;
        while (!t.empty() && (t.back() == '\n' || t.back() == '\r'))
            t.pop_back();
        const auto nl = t.rfind('\n');
        return nl == std::string::npos ? t : t.substr(nl + 1);
    }

    void end() {
        if (fd >= 0)
            ::close(fd);
        fd = -1;
        if (pid > 0) {
            ::kill(pid, SIGTERM);
            for (int i = 0; i < 100; ++i) {
                if (::waitpid(pid, nullptr, WNOHANG) == pid) {
                    pid = -1;
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            if (pid > 0) {
                ::kill(pid, SIGKILL);
                ::waitpid(pid, nullptr, 0);
            }
        }
        pid = -1;
        if (efd >= 0)
            ::close(efd);
        efd = -1;
    }
    ~Child() { end(); }
};

std::vector<std::string> fill(const std::vector<std::string>& cmd, const std::string& dev) {
    std::vector<std::string> out;
    for (auto a : cmd) {
        for (auto p = a.find("{dev}"); p != std::string::npos; p = a.find("{dev}", p + dev.size()))
            a.replace(p, 5, dev);
        out.push_back(std::move(a));
    }
    return out;
}

} // namespace

struct AudioHub::Impl {
    Options o;
    std::atomic<int>* program = nullptr;
    std::size_t block_samples = 0; // per block, both channels

    mutable std::mutex m;
    std::string program_out = "default", monitor_out = "off", virtual_out = "off";
    std::string state = "idle";
    std::atomic<float> peak{0};

    struct In {
        AudioInConfig cfg;
        std::atomic<int> follow{kFollowAlways};
        std::atomic<std::int32_t> gain{65536};
        std::string state = "off"; // under Impl::m
        std::atomic<float> peak{0};
        std::atomic<bool> heard{false};
        std::atomic<bool> listening{false};
        std::mutex life; // starts and stops its thread (never held with Impl::m wanted)
        std::thread th;
        std::atomic<bool> stop{false};
        std::mutex qm;
        std::deque<std::vector<std::int16_t>> q;
    };
    std::vector<std::unique_ptr<In>> ins;
    std::atomic<std::uint64_t> gen{0}; // bumps when the outputs change

    std::thread mix_th;
    std::atomic<bool> quit{false};
    std::atomic<bool> started{false};

    std::vector<std::string> capture_cmd(const std::string& dev) const {
        if (!o.capture_cmd.empty())
            return fill(o.capture_cmd, dev);
        return {o.ffmpeg, "-nostdin", "-hide_banner", "-loglevel", "error", "-f", "alsa", "-channels", "2",
                "-sample_rate", "48000", "-i", dev, "-f", "s16le", "-ac", "2", "-ar", "48000", "-"};
    }
    std::vector<std::string> play_cmd(const std::string& dev) const {
        if (!o.play_cmd.empty())
            return fill(o.play_cmd, dev);
        return {o.ffmpeg, "-nostdin", "-hide_banner", "-loglevel", "error", "-f", "s16le", "-ar", "48000",
                "-ac", "2", "-i", "-", "-f", "alsa", audio_shared_pcm(dev)};
    }

    In* find(const std::string& dev) {
        for (auto& x : ins)
            if (x->cfg.device == dev)
                return x.get();
        return nullptr;
    }

    void set_in_state(In* x, std::string st) {
        std::lock_guard<std::mutex> l(m);
        x->state = std::move(st);
    }

    void run_capture(In* x) {
        const std::size_t bytes = block_samples * 2;
        std::vector<std::int16_t> buf(block_samples);
        while (!x->stop.load()) {
            Child c;
            std::string err;
            if (!c.spawn(capture_cmd(x->cfg.device), true, &err)) {
                set_in_state(x, "failed: " + err);
                wait_or_stop(x, 2000);
                continue;
            }
            set_in_state(x, "listening");
            std::size_t have = 0;
            bool ended = false;
            float hold = 0;
            while (!x->stop.load()) {
                pollfd p{c.fd, POLLIN, 0};
                const int r = ::poll(&p, 1, 250);
                c.drain_stderr();
                if (r <= 0)
                    continue;
                const ssize_t n = ::read(c.fd, reinterpret_cast<char*>(buf.data()) + have, bytes - have);
                if (n <= 0) {
                    ended = true;
                    break;
                }
                have += std::size_t(n);
                if (have < bytes)
                    continue;
                have = 0;
                hold = std::max(hold * 0.97f, peak_s16(buf.data(), buf.size()));
                x->peak.store(hold);
                std::lock_guard<std::mutex> l(x->qm);
                x->q.push_back(buf);
                while (x->q.size() > 8) // more than 80 ms behind: drop the oldest
                    x->q.pop_front();
            }
            if (ended && !x->stop.load()) {
                const std::string why = c.said();
                set_in_state(x, "failed: " + (why.empty() ? std::string("the device stopped sending sound") : why));
                x->peak.store(0);
                c.end();
                wait_or_stop(x, 2000);
            }
        }
        x->peak.store(0);
        set_in_state(x, "off");
    }

    static void wait_or_stop(In* x, int ms) {
        for (int i = 0; i < ms / 50 && !x->stop.load(); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }

    // Called without m held.
    void start_capture(In* x) {
        std::lock_guard<std::mutex> lk(x->life);
        if (!started.load() || x->th.joinable() || x->follow.load() == kFollowOff)
            return;
        x->stop = false;
        x->listening = true;
        x->th = std::thread([this, x] {
            playplay::core::set_thread_tier(playplay::core::Tier::Air);
            run_capture(x);
        });
    }
    void stop_capture(In* x) {
        std::lock_guard<std::mutex> lk(x->life);
        x->stop = true;
        if (x->th.joinable())
            x->th.join();
        x->listening = false;
        std::lock_guard<std::mutex> l(x->qm);
        x->q.clear();
    }

    void set_state(std::string st) {
        std::lock_guard<std::mutex> l(m);
        state = std::move(st);
    }

    void run_mixer() {
        // A player that has gone away must not end the console.
        sigset_t pipe_set;
        sigemptyset(&pipe_set);
        sigaddset(&pipe_set, SIGPIPE);
        pthread_sigmask(SIG_BLOCK, &pipe_set, nullptr);
        std::vector<std::int32_t> acc(block_samples);
        std::vector<std::int16_t> out(block_samples), blk;
        Child players[3]; // program, monitor, the virtual microphone
        std::string devs[3];
        std::uint64_t seen_gen = ~0ull;
        std::int64_t retry_at = 0;
        const std::int64_t period = std::int64_t(o.block_ms) * 1'000'000;
        std::int64_t next = mono_ns();
        float hold = 0;
        while (!quit.load()) {
            std::string want[3];
            std::size_t n_ins = 0;
            {
                std::lock_guard<std::mutex> l(m);
                want[0] = program_out;
                want[1] = monitor_out == program_out ? "off" : monitor_out;
                want[2] = virtual_out == program_out || virtual_out == monitor_out ? "off" : virtual_out;
                n_ins = ins.size();
            }
            const bool idle = n_ins == 0 || (want[0] == "off" && want[1] == "off" && want[2] == "off");
            if (idle) {
                // Nothing to mix: leave the cards to the playout.
                for (auto& p : players)
                    p.end();
                for (auto& d : devs)
                    d.clear();
                set_state("idle");
                peak.store(0);
                for (int i = 0; i < 10 && !quit.load(); ++i)
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                next = mono_ns();
                continue;
            }
            const std::uint64_t g = gen.load();
            const std::int64_t now = mono_ns();
            if (g != seen_gen || (retry_at && now >= retry_at)) {
                seen_gen = g;
                retry_at = 0;
                std::string why;
                for (int k = 0; k < 3; ++k) {
                    if (players[k].pid > 0 && devs[k] == want[k])
                        continue;
                    players[k].end();
                    devs[k] = want[k];
                    if (want[k] == "off")
                        continue;
                    std::string err;
                    if (!players[k].spawn(play_cmd(want[k]), false, &err))
                        why = err;
                }
                set_state(why.empty() ? "playing" : "failed: " + why);
                if (!why.empty())
                    retry_at = now + 2'000'000'000;
            }
            // Mix one block: every input heard now, at its gain.
            std::fill(acc.begin(), acc.end(), 0);
            const int on_air = program ? program->load() : 0;
            {
                std::lock_guard<std::mutex> l(m);
                for (auto& x : ins) {
                    const int f = x->follow.load();
                    const bool heard = f == kFollowAlways || (f >= 0 && f == on_air);
                    blk.clear();
                    {
                        std::lock_guard<std::mutex> ql(x->qm);
                        if (!x->q.empty()) {
                            blk.swap(x->q.front());
                            x->q.pop_front();
                        }
                    }
                    x->heard.store(heard && x->listening.load());
                    if (heard && blk.size() == block_samples)
                        mix_s16(acc.data(), blk.data(), block_samples, x->gain.load());
                }
            }
            clip_s16(acc.data(), out.data(), block_samples);
            hold = std::max(hold * 0.97f, peak_s16(out.data(), out.size()));
            peak.store(hold);
            for (int k = 0; k < 3; ++k) {
                if (players[k].fd < 0)
                    continue;
                players[k].drain_stderr();
                const char* p = reinterpret_cast<const char*>(out.data());
                std::size_t left = out.size() * 2;
                bool broke = false;
                while (left) {
                    const ssize_t w = ::write(players[k].fd, p, left);
                    if (w <= 0) {
                        if (w < 0 && errno == EINTR)
                            continue;
                        broke = true;
                        break;
                    }
                    p += w;
                    left -= std::size_t(w);
                }
                if (broke) {
                    timespec zero{};
                    sigtimedwait(&pipe_set, nullptr, &zero); // the SIGPIPE it left
                    const std::string why = players[k].said();
                    players[k].end();
                    set_state("failed: " + devs[k] + ": " + (why.empty() ? std::string("the sound card stopped") : why));
                    retry_at = mono_ns() + 2'000'000'000;
                    seen_gen = ~0ull - 1;
                    devs[k].clear();
                }
            }
            next += period;
            const std::int64_t late = mono_ns() - next;
            if (late > 20 * period)
                next = mono_ns(); // fell far behind: start the clock again
            timespec ts{static_cast<time_t>(next / 1'000'000'000), static_cast<long>(next % 1'000'000'000)};
            clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr);
        }
        for (auto& p : players)
            p.end();
    }

    void load() {
        if (o.conf.empty())
            return;
        std::ifstream f(o.conf);
        std::string line;
        auto trim = [](std::string s) {
            while (!s.empty() && (s.back() == ' ' || s.back() == '\r'))
                s.pop_back();
            while (!s.empty() && s.front() == ' ')
                s.erase(0, 1);
            return s;
        };
        while (std::getline(f, line)) {
            if (line.empty() || line[0] == '#')
                continue;
            const auto eq = line.find('=');
            if (eq == std::string::npos)
                continue;
            const std::string k = trim(line.substr(0, eq)), v = trim(line.substr(eq + 1));
            if (k == "program_out" && (v == "off" || audio_device_ok(v)))
                program_out = v;
            else if (k == "monitor_out" && (v == "off" || audio_device_ok(v)))
                monitor_out = v;
            else if (k == "virtual_out" && (v == "off" || audio_device_ok(v)))
                virtual_out = v;
            else if (k == "in") {
                std::vector<std::string> parts;
                std::stringstream ss(v);
                for (std::string p; std::getline(ss, p, '|');)
                    parts.push_back(trim(p));
                if (parts.size() != 3 || !audio_device_ok(parts[0]) || audio_follow_code(parts[1]) == kFollowNone ||
                    find(parts[0]) || ins.size() >= 16)
                    continue;
                auto x = std::make_unique<In>();
                x->cfg.device = parts[0];
                x->cfg.follow = parts[1];
                x->cfg.gain_db = std::clamp(std::atoi(parts[2].c_str()), -60, 20);
                x->follow.store(audio_follow_code(x->cfg.follow));
                x->gain.store(gain_q16(x->cfg.gain_db));
                ins.push_back(std::move(x));
            }
        }
    }

    void save() { // under m
        if (o.conf.empty())
            return;
        std::ostringstream s;
        s << "# PlayPlay OS sound inputs and outputs. The I/O window writes this file.\n";
        s << "program_out = " << program_out << "\n";
        s << "monitor_out = " << monitor_out << "\n";
        s << "virtual_out = " << virtual_out << "\n";
        for (const auto& x : ins)
            s << "in = " << x->cfg.device << " | " << x->cfg.follow << " | " << x->cfg.gain_db << "\n";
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
};

AudioHub::AudioHub(Options o) : impl_(std::make_unique<Impl>()) {
    impl_->o = std::move(o);
    impl_->o.block_ms = std::clamp(impl_->o.block_ms, 5, 100);
    impl_->block_samples = std::size_t(kRate) * std::size_t(impl_->o.block_ms) / 1000 * kChannels;
    impl_->program = &program_;
    impl_->load();
}

AudioHub::~AudioHub() { stop(); }

void AudioHub::start() {
    Impl& i = *impl_;
    if (i.started)
        return;
    i.started = true;
    i.quit = false;
    std::vector<Impl::In*> all;
    {
        std::lock_guard<std::mutex> l(i.m);
        for (auto& x : i.ins)
            all.push_back(x.get());
    }
    for (auto* x : all)
        i.start_capture(x);
    i.mix_th = std::thread([this] {
        playplay::core::set_thread_tier(playplay::core::Tier::Air);
        impl_->run_mixer();
    });
}

void AudioHub::stop() {
    Impl& i = *impl_;
    if (!i.started)
        return;
    i.quit = true;
    if (i.mix_th.joinable())
        i.mix_th.join();
    std::vector<Impl::In*> all;
    {
        std::lock_guard<std::mutex> l(i.m);
        for (auto& x : i.ins)
            all.push_back(x.get());
    }
    for (auto* x : all)
        i.stop_capture(x);
    i.started = false;
}

AudioStatus AudioHub::status() const {
    const Impl& i = *impl_;
    std::lock_guard<std::mutex> l(i.m);
    AudioStatus s;
    s.program_out = i.program_out;
    s.monitor_out = i.monitor_out;
    s.virtual_out = i.virtual_out;
    s.state = i.started ? i.state : "off";
    s.peak = i.peak.load();
    for (const auto& x : i.ins)
        s.inputs.push_back({x->cfg, x->state, x->peak.load(), x->heard.load()});
    return s;
}

std::string AudioHub::playout_target() const {
    std::lock_guard<std::mutex> l(impl_->m);
    return impl_->program_out == "off" ? "off" : "alsa:" + audio_shared_pcm(impl_->program_out);
}

bool AudioHub::set_out(const std::string& role, const std::string& device, std::string* error) {
    auto bad = [&](std::string why) {
        if (error)
            *error = std::move(why);
        return false;
    };
    if (role != "program" && role != "monitor" && role != "virtual")
        return bad("the role is program, monitor or virtual");
    if (device != "off" && !audio_device_ok(device))
        return bad("give a sound device like default or hw:1,0, or off");
    Impl& i = *impl_;
    std::lock_guard<std::mutex> l(i.m);
    (role == "program" ? i.program_out : role == "monitor" ? i.monitor_out : i.virtual_out) = device;
    i.save();
    i.gen.fetch_add(1);
    return true;
}

bool AudioHub::add_input(AudioInConfig c, std::string* error) {
    auto bad = [&](std::string why) {
        if (error)
            *error = std::move(why);
        return false;
    };
    if (!audio_device_ok(c.device))
        return bad("give a capture device like hw:1,0");
    if (c.follow.empty())
        c.follow = "always";
    const int f = audio_follow_code(c.follow);
    if (f == kFollowNone)
        return bad("an input follows always, off or input:N (N from 1)");
    if (c.gain_db < -60 || c.gain_db > 20)
        return bad("the gain is -60 to +20 dB");
    Impl& i = *impl_;
    std::unique_lock<std::mutex> l(i.m);
    if (i.find(c.device))
        return bad(c.device + " is an input already");
    if (i.ins.size() >= 16)
        return bad("there are 16 sound inputs already");
    auto x = std::make_unique<Impl::In>();
    x->cfg = std::move(c);
    x->follow.store(f);
    x->gain.store(gain_q16(x->cfg.gain_db));
    Impl::In* added = x.get();
    i.ins.push_back(std::move(x));
    i.save();
    l.unlock();
    i.start_capture(added);
    return true;
}

bool AudioHub::remove_input(const std::string& device) {
    Impl& i = *impl_;
    std::unique_ptr<Impl::In> gone;
    {
        std::lock_guard<std::mutex> l(i.m);
        for (auto it = i.ins.begin(); it != i.ins.end(); ++it)
            if ((*it)->cfg.device == device) {
                gone = std::move(*it);
                i.ins.erase(it);
                break;
            }
        if (!gone)
            return false;
        i.save();
    }
    i.stop_capture(gone.get());
    return true;
}

bool AudioHub::set_follow(const std::string& device, const std::string& follow, std::string* error) {
    Impl& i = *impl_;
    const int f = audio_follow_code(follow);
    if (f == kFollowNone) {
        if (error)
            *error = "an input follows always, off or input:N (N from 1)";
        return false;
    }
    Impl::In* x = nullptr;
    {
        std::lock_guard<std::mutex> l(i.m);
        x = i.find(device);
        if (!x) {
            if (error)
                *error = "there is no sound input " + device;
            return false;
        }
        x->cfg.follow = follow;
        x->follow.store(f);
        i.save();
    }
    // Off lets go of the device; anything else listens.
    if (f == kFollowOff)
        i.stop_capture(x);
    else
        i.start_capture(x);
    return true;
}

bool AudioHub::set_gain(const std::string& device, int db, std::string* error) {
    Impl& i = *impl_;
    if (db < -60 || db > 20) {
        if (error)
            *error = "the gain is -60 to +20 dB";
        return false;
    }
    std::lock_guard<std::mutex> l(i.m);
    Impl::In* x = i.find(device);
    if (!x) {
        if (error)
            *error = "there is no sound input " + device;
        return false;
    }
    x->cfg.gain_db = db;
    x->gain.store(gain_q16(db));
    i.save();
    return true;
}

} // namespace playplay::console
