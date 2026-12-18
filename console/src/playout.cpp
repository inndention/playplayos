// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The playout channel: see playout.hpp.
#include "playplay/console/playout.hpp"

#include "playplay/console/io.hpp"
#include "playplay/gfx/pixels.hpp"

#include <algorithm>
#include <cstdlib>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <map>
#include <poll.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace playplay::console {

namespace {

using sched::Ms;

std::int64_t mono_ms() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

std::int64_t wall_ms() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

std::string find_ffmpeg() {
    const char* p = std::getenv("PATH");
    std::string path = p && *p ? p : "/usr/local/bin:/usr/bin:/bin";
    std::size_t a = 0;
    while (a <= path.size()) {
        const std::size_t b = path.find(':', a);
        const std::string dir = path.substr(a, b == std::string::npos ? std::string::npos : b - a);
        if (!dir.empty() && ::access((dir + "/ffmpeg").c_str(), X_OK) == 0)
            return dir + "/ffmpeg";
        if (b == std::string::npos)
            break;
        a = b + 1;
    }
    return {};
}

bool plain_file(const std::string& p) {
    struct stat st{};
    return !p.empty() && p.front() == '/' && ::stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

} // namespace

LocalHour local_hour(std::int64_t epoch_ms) {
    const std::time_t t = std::time_t(epoch_ms / 1000);
    std::tm tm{};
    ::localtime_r(&t, &tm);
    LocalHour h;
    h.date = {tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday};
    h.hour = tm.tm_hour;
    tm.tm_min = 0;
    tm.tm_sec = 0;
    h.start = std::int64_t(std::mktime(&tm)) * 1000;
    return h;
}

// ------------------------------------------------------------------ player

struct Playout::Player {
    CameraSource* src = nullptr;
    core::FrameDesc video{};
    std::string ffmpeg;
    std::uint64_t serial = ~std::uint64_t(0);
    pid_t pid = -1;
    int fd = -1, efd = -1;
    std::vector<std::uint8_t> buf;
    std::size_t have = 0, frame_bytes = 0;
    FrameRef last;             ///< kept on screen while held, at the end, or with no file
    std::int64_t last_push = 0;
    std::int64_t opened_at = 0;
    bool with_audio = false;
    bool audio_broken = false; ///< sound output failed once: video only from then on
    std::string audio;         ///< what PlayoutConfig::audio says
    std::string state = "off";
    std::string path;
    Ms start_ms = 0;
    std::uint64_t frames = 0;

    ~Player() { close(); }

    void close() {
        if (fd >= 0)
            ::close(fd);
        if (efd >= 0)
            ::close(efd);
        fd = efd = -1;
        if (pid > 0) {
            ::kill(pid, SIGTERM);
            for (int i = 0; i < 50; ++i) {
                if (::waitpid(pid, nullptr, WNOHANG) == pid) {
                    pid = -1;
                    break;
                }
                ::usleep(10000);
            }
            if (pid > 0) {
                ::kill(pid, SIGKILL);
                ::waitpid(pid, nullptr, 0);
                pid = -1;
            }
        }
        have = 0;
    }

    std::string err_tail() {
        if (efd < 0)
            return {};
        char b[1024];
        const ssize_t n = ::read(efd, b, sizeof b - 1);
        if (n <= 0)
            return {};
        std::string s(b, std::size_t(n));
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r'))
            s.pop_back();
        if (const auto nl = s.rfind('\n'); nl != std::string::npos)
            s = s.substr(nl + 1);
        return s.substr(0, 140);
    }

    bool open(const std::string& file, Ms at) {
        close();
        path = file;
        start_ms = at;
        if (ffmpeg.empty()) {
            state = "ffmpeg isn't installed";
            return false;
        }
        const std::uint32_t w = video.width & ~1u, h = video.height;
        char vf[256];
        const auto rn = video.rate.valid() ? video.rate.num : 30000, rd = video.rate.valid() ? video.rate.den : 1001;
        std::snprintf(vf, sizeof vf,
                      "scale=%u:%u:force_original_aspect_ratio=decrease,pad=%u:%u:(ow-iw)/2:(oh-ih)/2:black,"
                      "fps=%lld/%lld,format=uyvy422",
                      w, h, w, h, static_cast<long long>(rn), static_cast<long long>(rd));
        char ss[32];
        std::snprintf(ss, sizeof ss, "%.3f", double(at) / 1000.0);
        std::vector<std::string> args = {"ffmpeg", "-nostdin", "-hide_banner", "-loglevel", "error",
                                         "-ss", ss, "-re", "-i", file,
                                         "-map", "0:v:0", "-an", "-sn", "-dn", "-vf", vf, "-f", "rawvideo", "pipe:1"};
        with_audio = false;
        if (!audio_broken && audio != "off") {
            if (audio.rfind("alsa:", 0) == 0) {
                args.insert(args.end(), {"-map", "0:a:0?", "-vn", "-ac", "2", "-ar", "48000", "-f", "alsa", audio.substr(5)});
                with_audio = true;
            } else if (audio == "pulse") {
                args.insert(args.end(), {"-map", "0:a:0?", "-vn", "-ac", "2", "-f", "pulse", "PlayPlay playout"});
                with_audio = true;
            }
        }
        std::vector<char*> argv;
        for (auto& s : args)
            argv.push_back(s.data());
        argv.push_back(nullptr);
        int out[2], err[2];
        if (::pipe2(out, O_CLOEXEC) != 0) {
            state = "no pipe";
            return false;
        }
        if (::pipe2(err, O_CLOEXEC) != 0) {
            ::close(out[0]);
            ::close(out[1]);
            state = "no pipe";
            return false;
        }
        posix_spawn_file_actions_t fa;
        posix_spawn_file_actions_init(&fa);
        posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
        posix_spawn_file_actions_adddup2(&fa, out[1], 1);
        posix_spawn_file_actions_adddup2(&fa, err[1], 2);
        const int rc = ::posix_spawn(&pid, ffmpeg.c_str(), &fa, nullptr, argv.data(), environ);
        posix_spawn_file_actions_destroy(&fa);
        ::close(out[1]);
        ::close(err[1]);
        if (rc != 0) {
            ::close(out[0]);
            ::close(err[0]);
            pid = -1;
            state = std::string("couldn't start ffmpeg: ") + std::strerror(rc);
            return false;
        }
        fd = out[0];
        efd = err[0];
        ::fcntl(efd, F_SETFL, ::fcntl(efd, F_GETFL) | O_NONBLOCK);
        frame_bytes = std::size_t(w) * 2 * h;
        buf.assign(frame_bytes, 0);
        have = 0;
        opened_at = mono_ms();
        state = "playing";
        return true;
    }

    /// Keeps the last picture up when nothing new comes (the source shows a
    /// slate after a second without one).
    void keep_up() {
        if (last && mono_ms() - last_push > 300) {
            src->publish(last);
            last_push = mono_ms();
        }
    }

    void plate() {
        FrameRef f = src->pool().acquire();
        if (!f)
            return;
        gfx::fill_uyvy(*f, gfx::to_ycbcr709(22, 26, 44));
        last = std::move(f);
        last_push = 0;
        keep_up();
    }

    /// Reads for up to `ms`; publishes each whole picture.
    void pump(int ms) {
        if (fd < 0) {
            keep_up();
            ::usleep(useconds_t(ms) * 1000);
            return;
        }
        const std::int64_t until = mono_ms() + ms;
        while (true) {
            const std::int64_t left = until - mono_ms();
            if (left <= 0)
                break;
            pollfd p{fd, POLLIN, 0};
            const int r = ::poll(&p, 1, int(left));
            if (r <= 0)
                break;
            const ssize_t n = ::read(fd, buf.data() + have, frame_bytes - have);
            if (n == 0) {
                const std::string why = err_tail();
                const bool early = mono_ms() - opened_at < 2500 && frames_since_open == 0;
                close();
                if (early && with_audio) { // the sound output, most likely: go on without it
                    audio_broken = true;
                    audio_note = why.empty() ? "the sound output didn't open" : why;
                    open(path, start_ms + (mono_ms() - opened_at));
                    return;
                }
                state = early ? (why.empty() ? "the file didn't play" : why) : "ended";
                keep_up();
                return;
            }
            if (n < 0) {
                if (errno == EINTR || errno == EAGAIN)
                    continue;
                close();
                state = std::string("reading failed: ") + std::strerror(errno);
                return;
            }
            have += std::size_t(n);
            if (have < frame_bytes)
                continue;
            have = 0;
            FrameRef f = src->pool().acquire();
            if (!f)
                continue; // the engine is behind: drop this one
            const std::size_t row = std::size_t(video.width & ~1u) * 2;
            auto* d = reinterpret_cast<std::uint8_t*>(f->data);
            for (std::uint32_t y = 0; y < video.height; ++y)
                std::memcpy(d + std::size_t(y) * f->stride, buf.data() + std::size_t(y) * row, row);
            last = f;
            src->publish(std::move(f));
            last_push = mono_ms();
            ++frames;
            ++frames_since_open;
        }
        keep_up();
    }

    std::uint64_t frames_since_open = 0;
    std::string audio_note;
};

// ------------------------------------------------------------------ playout

Playout::Playout(PlayoutConfig cfg) : cfg_(std::move(cfg)) {}

Playout::~Playout() { stop(); }

std::int64_t Playout::now() const { return cfg_.clock ? cfg_.clock() : wall_ms(); }

void Playout::start(CameraSource* source, const core::FrameDesc& video) {
    stop();
    if (!source)
        return;
    p_ = std::make_unique<Player>();
    p_->src = source;
    p_->video = video;
    p_->ffmpeg = find_ffmpeg();
    {
        std::lock_guard lk(m_);
        p_->audio = cfg_.audio;
    }
    run_thread_ = true;
    t_ = std::thread([this] {
        while (run_thread_.load()) {
            step();
            sched::RunItem cur;
            bool have = false;
            sched::RunState st;
            std::uint64_t serial;
            Ms pos = 0;
            std::string want_audio;
            {
                std::lock_guard lk(m_);
                want_audio = cfg_.audio;
                st = run_.state();
                serial = run_.serial();
                if (const auto* c = run_.current()) {
                    cur = *c;
                    have = true;
                    pos = run_.position(now());
                }
            }
            Player& p = *p_;
            if (want_audio != p.audio) { // the sound output moved: open the item again with it
                p.audio = want_audio;
                p.audio_broken = false;
                p.audio_note.clear();
                p.serial = serial + 1;
            }
            if (serial != p.serial) {
                p.serial = serial;
                p.close();
                p.frames_since_open = 0;
                if (st == sched::RunState::Stopped || !have) {
                    p.last = FrameRef{};
                    p.src->clear();
                    p.state = "off";
                } else if (st == sched::RunState::Held) {
                    p.state = "held";
                } else {
                    std::optional<std::string> where;
                    if (cfg_.resolve)
                        where = cfg_.resolve(cur);
                    else if (!cur.file.empty())
                        where = cur.file;
                    if (where && plain_file(*where)) {
                        p.open(*where, cur.in + pos);
                    } else {
                        p.plate();
                        p.state = cur.file.empty() ? "no file for this item" : "the file isn't on this box yet";
                    }
                }
            }
            p.pump(40);
            {
                std::lock_guard lk(m_);
                player_ = p.state;
                if (p.audio_broken && !p.audio_note.empty())
                    player_ += " (no sound: " + p.audio_note + ")";
                frames_ = p.frames;
            }
        }
    });
}

void Playout::stop() {
    run_thread_ = false;
    if (t_.joinable())
        t_.join();
    p_.reset();
}

void Playout::set_schedule(const sched::Schedule& s) {
    auto copy = std::make_shared<const sched::Schedule>(s);
    std::lock_guard lk(m_);
    sched_ = std::move(copy);
    ++sched_version_;
}

void Playout::set_audio(std::string where) {
    std::lock_guard lk(m_);
    cfg_.audio = std::move(where);
}

std::string Playout::audio() const {
    std::lock_guard lk(m_);
    return cfg_.audio;
}

void Playout::set_follow(bool on) {
    std::lock_guard lk(m_);
    if (on && !follow_)
        planned_version_ = 0; // plan again now
    follow_ = on;
}

bool Playout::follow() const {
    std::lock_guard lk(m_);
    return follow_;
}

bool Playout::take() {
    std::lock_guard lk(m_);
    return run_.take(now());
}
bool Playout::skip() {
    std::lock_guard lk(m_);
    return run_.skip(now());
}
bool Playout::skip_next() {
    std::lock_guard lk(m_);
    return run_.skip_next(now());
}
bool Playout::hold() {
    std::lock_guard lk(m_);
    return run_.hold(now());
}
bool Playout::resume() {
    std::lock_guard lk(m_);
    return run_.resume(now());
}
void Playout::halt() {
    std::lock_guard lk(m_);
    follow_ = false; // or the schedule would start it again
    run_.stop(now());
}

bool Playout::add(const sched::Asset& a, bool next) {
    sched::RunItem it;
    it.id = a.id;
    it.title = a.title;
    it.category = a.category;
    it.file = a.file;
    it.length = a.length;
    it.manual = true;
    std::lock_guard lk(m_);
    return next ? run_.insert_next(std::move(it)) : run_.append(std::move(it));
}

bool Playout::mirror(const MirrorState& m, sched::Ms slack_ms) {
    std::lock_guard lk(m_);
    follow_ = false;
    const std::int64_t t = now();
    run_.set_upcoming(m.next);
    if (m.state == sched::RunState::Stopped || !m.on_air) {
        if (run_.current())
            run_.stop(t);
        return false;
    }
    const bool held = m.state == sched::RunState::Held;
    const sched::Ms want = held ? m.position : m.position + (t - m.at);
    const sched::RunItem* cur = run_.current();
    bool restarted = false;
    if (!cur || cur->id != m.on_air->id || std::llabs(run_.position(t) - want) > slack_ms) {
        if (!run_.join(*m.on_air, t - want, t))
            return false; // it ends before we could join it
        restarted = true;
    }
    if (held && run_.state() == sched::RunState::Playing)
        run_.hold(t);
    else if (!held && run_.state() == sched::RunState::Held)
        run_.resume(t);
    return restarted;
}

std::size_t Playout::copy_in(std::vector<sched::RunItem> items, bool replace) {
    std::lock_guard lk(m_);
    if (replace)
        run_.clear_upcoming();
    std::size_t n = 0;
    for (auto& it : items)
        if (run_.append(std::move(it)))
            ++n;
    return n;
}

bool Playout::remove(std::size_t i) {
    std::lock_guard lk(m_);
    return run_.remove(i);
}

bool Playout::move(std::size_t from, std::size_t to) {
    std::lock_guard lk(m_);
    return run_.move(from, to);
}

void Playout::refill(std::int64_t t) {
    if (!follow_ || !sched_)
        return;
    const bool changed = planned_version_ != sched_version_;
    const Ms ahead = run_.remaining(t) + run_.queued();
    if (!changed && (ahead > 10 * 60'000 || t < refill_at_))
        return;
    const std::int64_t from = run_.current() ? t + run_.remaining(t) : t;
    const LocalHour h0 = local_hour(from);
    const LocalHour h1 = local_hour(h0.start + sched::kHourMs + 1000);
    // Each week is planned from its Monday, as the week grid and the media
    // cache plan it, so On Air plays exactly what the hour log shows.
    std::map<sched::Date, std::vector<sched::Hour>> weeks;
    auto hour_of = [&](const LocalHour& lh) -> const sched::Hour* {
        const int dow = sched::weekday(lh.date);
        const sched::Date monday = sched::civil_from_days(sched::days_from_civil(lh.date) - dow);
        auto it = weeks.find(monday);
        if (it == weeks.end()) {
            sched::Rotation rot;
            it = weeks.emplace(monday, sched::plan_days(*sched_, rot, monday, 7)).first;
        }
        const std::size_t i = std::size_t(dow) * 24 + std::size_t(lh.hour);
        return lh.hour >= 0 && i < it->second.size() ? &it->second[i] : nullptr;
    };
    std::vector<sched::RunItem> items;
    if (const auto* h = hour_of(h0))
        items = sched::run_items(*h, h0.start, from);
    if (const auto* h = hour_of(h1)) {
        auto more = sched::run_items(*h, h1.start, std::max(from, h1.start));
        items.insert(items.end(), std::make_move_iterator(more.begin()), std::make_move_iterator(more.end()));
    }
    run_.load_schedule(std::move(items));
    planned_version_ = sched_version_;
    refill_at_ = t + 30'000;
    if (run_.state() == sched::RunState::Stopped && !run_.upcoming().empty())
        run_.take(t);
}

void Playout::step() {
    std::vector<sched::AsRun> lines;
    {
        std::lock_guard lk(m_);
        const std::int64_t t = now();
        run_.tick(t);
        refill(t);
        lines = run_.take_asrun();
        for (const auto& a : lines)
            recent_.insert(recent_.begin(), a);
        if (recent_.size() > 20)
            recent_.resize(20);
    }
    if (!lines.empty())
        write_asrun(lines);
}

void Playout::write_asrun(const std::vector<sched::AsRun>& lines) {
    if (cfg_.asrun_dir.empty())
        return;
    ::mkdir(cfg_.asrun_dir.c_str(), 0750);
    for (const auto& a : lines) {
        const LocalHour h = local_hour(a.start);
        const std::string path = cfg_.asrun_dir + "/" + sched::to_string(h.date) + ".csv";
        struct stat st{};
        const bool fresh = ::stat(path.c_str(), &st) != 0;
        const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC | O_NOFOLLOW, 0640);
        if (fd < 0)
            continue;
        std::string text = fresh ? std::string(sched::kAsRunHeader) + "\n" : std::string();
        text += sched::asrun_csv(a) + "\n";
        const ssize_t n = ::write(fd, text.data(), text.size());
        (void)n;
        ::close(fd);
    }
}

PlayoutRow Playout::row(const sched::RunItem& it, std::int64_t due) const {
    PlayoutRow r;
    r.id = it.id;
    r.title = it.title;
    r.category = it.category;
    r.length = it.length;
    r.due = due;
    r.manual = it.manual;
    std::optional<std::string> where;
    if (cfg_.resolve)
        where = cfg_.resolve(it);
    else if (!it.file.empty())
        where = it.file;
    r.ready = where && plain_file(*where);
    return r;
}

PlayoutView Playout::view() const {
    std::lock_guard lk(m_);
    PlayoutView v;
    v.now = now();
    v.state = run_.state();
    v.follow = follow_;
    if (const auto* c = run_.current()) {
        v.current = row(*c, run_.started());
        v.position = run_.position(v.now);
        v.remaining = run_.remaining(v.now);
    }
    const auto due = run_.due(v.now);
    const auto& up = run_.upcoming();
    for (std::size_t i = 0; i < up.size() && i < 60; ++i)
        v.next.push_back(row(up[i], due[i]));
    v.queued = run_.queued();
    v.player = player_;
    v.recent = recent_;
    v.frames = frames_;
    return v;
}

} // namespace playplay::console
