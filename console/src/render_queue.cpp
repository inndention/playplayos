// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The render queue's thread: plan a job, run ffmpeg (fed by vspipe when a
// VapourSynth script is asked for), read its progress, and give the result
// its name. See render_queue.hpp.
#include "render_queue.hpp"

#include "playplay/gfx/image.hpp"
#include "playplay/core/tiers.hpp"
#include "playplay/gfx/pixels.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <system_error>
#include <unistd.h>

extern char** environ;

namespace playplay::console::detail {

namespace fs = std::filesystem;
namespace R = edit::render;

namespace {

std::int64_t wall_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::string find_program(const std::string& name) {
    const char* p = std::getenv("PATH");
    const std::string path = p && *p ? p : "/usr/local/bin:/usr/bin:/bin";
    std::size_t a = 0;
    while (a <= path.size()) {
        const std::size_t b = path.find(':', a);
        const std::string dir = path.substr(a, b == std::string::npos ? std::string::npos : b - a);
        if (!dir.empty()) {
            const std::string f = dir + "/" + name;
            if (::access(f.c_str(), X_OK) == 0)
                return f;
        }
        if (b == std::string::npos)
            break;
        a = b + 1;
    }
    return {};
}

/// Runs `argv` with stdin and stderr on /dev/null and returns what it
/// wrote to stdout (at most 64 KB), or nullopt if it couldn't start.
std::optional<std::string> capture(const std::vector<std::string>& argv) {
    int out[2];
    if (::pipe2(out, O_CLOEXEC) != 0)
        return std::nullopt;
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_adddup2(&fa, out[1], 1);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    std::vector<char*> a;
    for (const auto& s : argv)
        a.push_back(const_cast<char*>(s.c_str()));
    a.push_back(nullptr);
    pid_t pid = 0;
    const int rc = posix_spawn(&pid, a[0], &fa, nullptr, a.data(), environ);
    posix_spawn_file_actions_destroy(&fa);
    ::close(out[1]);
    if (rc != 0) {
        ::close(out[0]);
        return std::nullopt;
    }
    std::string s;
    char buf[4096];
    for (;;) {
        const ssize_t n = ::read(out[0], buf, sizeof buf);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        if (s.size() < 65536)
            s.append(buf, std::size_t(n));
    }
    ::close(out[0]);
    int st = 0;
    while (::waitpid(pid, &st, 0) < 0 && errno == EINTR) {
    }
    return s;
}

bool probe_has_audio(const std::string& ffprobe, const std::string& path) {
    if (ffprobe.empty())
        return false;
    const auto s = capture({ffprobe, "-v", "error", "-select_streams", "a", "-show_entries", "stream=index", "-of",
                            "csv=p=0", "--", path});
    return s && s->find_first_of("0123456789") != std::string::npos;
}

edit::Us probe_length(const std::string& ffprobe, const std::string& path) {
    if (ffprobe.empty())
        return 0;
    const auto s = capture({ffprobe, "-v", "error", "-show_entries", "format=duration", "-of", "csv=p=0", "--", path});
    if (!s)
        return 0;
    const double d = std::atof(s->c_str());
    return d > 0 && std::isfinite(d) ? edit::Us(d * double(edit::kSecond)) : 0;
}

std::string last_line(const std::string& path) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f)
        return {};
    std::fseek(f, 0, SEEK_END);
    const long size = std::ftell(f);
    const long from = size > 4096 ? size - 4096 : 0;
    std::fseek(f, from, SEEK_SET);
    std::string s(std::size_t(size - from), '\0');
    const std::size_t got = std::fread(s.data(), 1, s.size(), f);
    std::fclose(f);
    s.resize(got);
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' '))
        s.pop_back();
    const std::size_t nl = s.find_last_of('\n');
    std::string line = nl == std::string::npos ? s : s.substr(nl + 1);
    if (line.size() > 160)
        line = line.substr(0, 157) + "...";
    return line;
}

std::string base_name(const std::string& path) {
    std::string b = fs::path(path).stem().string();
    return b.empty() ? "render" : b;
}

} // namespace

const char* to_string(RenderJob::State s) noexcept {
    switch (s) {
    case RenderJob::State::Queued: return "queued";
    case RenderJob::State::Running: return "running";
    case RenderJob::State::Done: return "done";
    case RenderJob::State::Failed: return "failed";
    case RenderJob::State::Cancelled: return "cancelled";
    }
    return "?";
}

std::string safe_name(const std::string& s) {
    std::string out;
    for (unsigned char c : s) {
        if (c < 0x20 || c == 0x7f || c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' ||
            c == '<' || c == '>' || c == '|')
            out += ' ';
        else
            out += char(c);
    }
    const std::size_t a = out.find_first_not_of(" .");
    if (a == std::string::npos)
        return "render";
    out = out.substr(a);
    while (!out.empty() && (out.back() == ' ' || out.back() == '.'))
        out.pop_back();
    if (out.size() > 120)
        out.resize(120);
    return out.empty() ? "render" : out;
}

std::string free_name(const std::string& dir, const std::string& name, const std::string& ext) {
    for (int i = 1; i < 10000; ++i) {
        const std::string n = i == 1 ? name : name + " (" + std::to_string(i) + ")";
        const std::string p = dir + "/" + n + ext;
        struct stat st {};
        if (::lstat(p.c_str(), &st) != 0 && errno == ENOENT)
            return p;
    }
    return {};
}

bool draw_card_png(const edit::Card& c, const edit::Format& f, const std::string& path) {
    const std::uint32_t W = std::uint32_t(std::clamp(f.width, 16, 8192));
    const std::uint32_t H = std::uint32_t(std::clamp(f.height, 16, 8192));
    gfx::Image img(W, H);
    gfx::Frame fr;
    img.view(fr);
    const gfx::Colour bg{std::uint8_t(c.colour >> 16), std::uint8_t(c.colour >> 8), std::uint8_t(c.colour), 255};
    const gfx::Colour text{240, 242, 246, 255}, dim{190, 196, 210, 255}, accent{255, 115, 0, 255};
    const std::string font = gfx::default_font_path();
    gfx::TextRenderer big(font, std::max(12u, H / 14)), small(font, std::max(10u, H / 28));
    auto fits = [](gfx::TextRenderer& t, std::string s, std::uint32_t w) {
        while (!s.empty() && t.measure(s) > w) {
            s.pop_back();
            while (!s.empty() && (static_cast<unsigned char>(s.back()) & 0xC0) == 0x80)
                s.pop_back(); // whole UTF-8 characters
        }
        return s;
    };
    if (c.style == "lower-third" || c.style == "caption") {
        const std::uint32_t bh = H / 5;
        const gfx::Rect bar{W / 20, H - bh - H / 12, W * 7 / 10, bh};
        gfx::fill_rect_bgra(fr, bar, c.style == "caption" ? gfx::Colour{0, 0, 0, 255} : bg);
        gfx::fill_rect_bgra(fr, {bar.x, bar.y, std::max(4u, W / 160), bar.h}, accent);
        const std::uint32_t tw = bar.w - W / 20;
        if (big.ok())
            big.draw(fr, std::int32_t(bar.x + W / 40), std::int32_t(bar.y + bar.h / 2), fits(big, c.text, tw), text);
        if (small.ok() && !c.sub.empty())
            small.draw(fr, std::int32_t(bar.x + W / 40), std::int32_t(bar.y + bar.h / 2 + small.line_height()),
                       fits(small, c.sub, tw), dim);
    } else {
        gfx::fill_rect_bgra(fr, {0, 0, W, H}, bg);
        if (c.style != "colour") {
            const std::uint32_t tw = W - W / 10;
            if (big.ok()) {
                const std::string t1 = fits(big, c.text, tw);
                big.draw(fr, std::int32_t((W - big.measure(t1)) / 2), std::int32_t(H / 2), t1, text);
            }
            if (small.ok() && !c.sub.empty()) {
                const std::string t2 = fits(small, c.sub, tw);
                small.draw(fr, std::int32_t((W - small.measure(t2)) / 2), std::int32_t(H / 2 + small.line_height() * 3 / 2),
                           t2, dim);
            }
        }
    }
    return gfx::save_png(path, fr);
}

RenderQueue::RenderQueue(std::string log_dir) : log_dir_(std::move(log_dir)) {
    thread_ = std::thread([this] { playplay::core::set_thread_tier(playplay::core::Tier::Work); worker(); });
}

RenderQueue::~RenderQueue() {
    {
        std::lock_guard lk(mu_);
        stop_ = true;
        for (Item& it : items_)
            if (it.job.state == RenderJob::State::Running || it.job.state == RenderJob::State::Queued) {
                it.cancel = true;
                if (it.feed_pid > 0)
                    ::kill(it.feed_pid, SIGTERM);
                if (it.pid > 0)
                    ::kill(it.pid, SIGTERM);
            }
    }
    cv_.notify_all();
    if (thread_.joinable())
        thread_.join();
}

bool RenderQueue::have_ffmpeg() { return !find_program("ffmpeg").empty(); }
bool RenderQueue::have_vspipe() { return !find_program("vspipe").empty(); }

std::uint64_t RenderQueue::add_timeline(const edit::Project& p, const std::string& preset, const std::string& out_dir,
                                        const std::string& name, std::string* error) {
    if (!R::find_preset(preset)) {
        if (error)
            *error = "no render preset called " + preset;
        return 0;
    }
    if (p.duration() <= 0) {
        if (error)
            *error = "there is nothing on the timeline to render";
        return 0;
    }
    Item it;
    it.project = p;
    it.out_dir = out_dir;
    it.job.name = safe_name(name.empty() ? p.title : name);
    it.job.preset = preset;
    it.job.source = "timeline";
    it.job.added_ms = wall_ms();
    std::lock_guard lk(mu_);
    it.scaler = scaler_;
    it.rate = rate_;
    it.retime = retime_;
    it.job.id = next_++;
    const std::uint64_t id = it.job.id;
    items_.push_back(std::move(it));
    cv_.notify_all();
    return id;
}

std::uint64_t RenderQueue::add_file(const std::string& path, const std::string& preset, const std::string& out_dir,
                                    const std::string& script, std::string* error) {
    auto fail = [&](const std::string& e) {
        if (error)
            *error = e;
        return std::uint64_t(0);
    };
    const R::Preset* pr = R::find_preset(preset);
    if (!pr)
        return fail("no render preset called " + preset);
    std::error_code ec;
    if (!fs::is_regular_file(path, ec))
        return fail("there is no file at " + path);
    if (!script.empty() && pr->video.empty())
        return fail("a VapourSynth script works on the picture, and " + preset + " has none");
    Item it;
    it.out_dir = out_dir;
    it.job.name = safe_name(base_name(path) + " (" + preset + ")");
    it.job.preset = preset;
    it.job.source = path;
    it.job.script = script;
    it.job.added_ms = wall_ms();
    std::lock_guard lk(mu_);
    it.scaler = scaler_;
    it.rate = rate_;
    it.retime = retime_;
    it.job.id = next_++;
    const std::uint64_t id = it.job.id;
    items_.push_back(std::move(it));
    cv_.notify_all();
    return id;
}

std::uint64_t RenderQueue::add_captions(const std::string& path, const std::string& model, const std::string& out_dir,
                                        std::string* error) {
    auto fail = [&](const std::string& e) {
        if (error)
            *error = e;
        return std::uint64_t(0);
    };
    std::error_code ec;
    if (!fs::is_regular_file(path, ec))
        return fail("there is no file at " + path);
    if (model.empty() || !fs::is_regular_file(model, ec))
        return fail("no Whisper model is installed (Settings, Speech models)");
    Item it;
    it.out_dir = out_dir;
    it.model = model;
    it.job.name = safe_name(base_name(path) + " (captions)");
    it.job.preset = "captions";
    it.job.source = path;
    it.job.added_ms = wall_ms();
    std::lock_guard lk(mu_);
    it.scaler = scaler_;
    it.rate = rate_;
    it.retime = retime_;
    it.job.id = next_++;
    const std::uint64_t id = it.job.id;
    items_.push_back(std::move(it));
    cv_.notify_all();
    return id;
}

void RenderQueue::set_scaler(const std::string& name) {
    std::lock_guard lk(mu_);
    scaler_ = R::known_scaler(name) ? name : "bicubic";
}

void RenderQueue::set_retime(const std::string& rate, const std::string& retime) {
    std::lock_guard lk(mu_);
    rate_ = R::known_render_rate(rate) ? rate : std::string();
    retime_ = R::known_retimer(retime) ? retime : "motion";
}

std::vector<RenderJob> RenderQueue::jobs() const {
    std::lock_guard lk(mu_);
    std::vector<RenderJob> out;
    for (const Item& it : items_)
        out.push_back(it.job);
    return out;
}

std::optional<RenderJob> RenderQueue::job(std::uint64_t id) const {
    std::lock_guard lk(mu_);
    for (const Item& it : items_)
        if (it.job.id == id)
            return it.job;
    return std::nullopt;
}

bool RenderQueue::cancel(std::uint64_t id) {
    std::lock_guard lk(mu_);
    for (Item& it : items_) {
        if (it.job.id != id)
            continue;
        if (it.job.state == RenderJob::State::Queued) {
            it.job.state = RenderJob::State::Cancelled;
            it.job.note = "cancelled before it started";
            it.job.ended_ms = wall_ms();
            ended_.push_back(it.job);
            idle_.notify_all();
            return true;
        }
        if (it.job.state == RenderJob::State::Running) {
            it.cancel = true;
            if (it.feed_pid > 0)
                ::kill(it.feed_pid, SIGTERM);
            if (it.pid > 0)
                ::kill(it.pid, SIGTERM);
            return true;
        }
        return false;
    }
    return false;
}

int RenderQueue::clear() {
    std::lock_guard lk(mu_);
    int n = 0;
    for (auto i = items_.begin(); i != items_.end();) {
        if (i->job.state != RenderJob::State::Queued && i->job.state != RenderJob::State::Running) {
            i = items_.erase(i);
            ++n;
        } else {
            ++i;
        }
    }
    return n;
}

void RenderQueue::wait() {
    std::unique_lock lk(mu_);
    idle_.wait(lk, [this] {
        if (busy_)
            return false;
        for (const Item& it : items_)
            if (it.job.state == RenderJob::State::Queued)
                return false;
        return true;
    });
}

std::vector<RenderJob> RenderQueue::take_ended() {
    std::lock_guard lk(mu_);
    std::vector<RenderJob> out;
    out.swap(ended_);
    return out;
}

void RenderQueue::worker() {
    std::unique_lock lk(mu_);
    for (;;) {
        Item* next = nullptr;
        cv_.wait(lk, [&] {
            if (stop_)
                return true;
            for (Item& it : items_)
                if (it.job.state == RenderJob::State::Queued) {
                    next = &it;
                    return true;
                }
            return false;
        });
        if (stop_)
            return;
        next->job.state = RenderJob::State::Running;
        next->job.started_ms = wall_ms();
        next->job.note = "starting";
        busy_ = true;
        // The item stays put: items_ is a list and clear() leaves running
        // jobs alone, so the reference holds while the lock is let go.
        Item& it = *next;
        lk.unlock();
        run(it);
        lk.lock();
        busy_ = false;
        it.job.ended_ms = wall_ms();
        ended_.push_back(it.job);
        idle_.notify_all();
    }
}

void RenderQueue::run(Item& it) {
    // Everything here that touches `it.job` does it under the lock; the
    // rest is this thread's own.
    auto set = [&](RenderJob::State s, const std::string& note) {
        std::lock_guard lk(mu_);
        it.job.state = s;
        it.job.note = note;
    };
    const std::string ff = find_program("ffmpeg");
    if (ff.empty()) {
        set(RenderJob::State::Failed, "ffmpeg isn't installed on this box");
        return;
    }
    const std::string probe = find_program("ffprobe");
    const bool captions = it.job.preset == "captions";
    const R::Preset* pr = R::find_preset(captions ? "wav" : it.job.preset);
    const std::string ext = captions ? std::string(".srt") : pr ? pr->ext : std::string();
    if (!pr) {
        set(RenderJob::State::Failed, "no render preset called " + it.job.preset);
        return;
    }
    std::error_code ec;
    fs::create_directories(it.out_dir, ec);
    if (!fs::is_directory(it.out_dir, ec)) {
        set(RenderJob::State::Failed, "can't make the folder " + it.out_dir);
        return;
    }

    char scratch_t[] = "/tmp/pp-render-XXXXXX";
    const bool have_scratch = ::mkdtemp(scratch_t) != nullptr;
    const std::string scratch = have_scratch ? scratch_t : std::string();
    int n_card = 0;

    R::Tools tools;
    tools.ffmpeg = ff;
    tools.scaler = it.scaler;
    tools.rate = it.rate;
    tools.retime = it.retime;
    tools.has_audio = [&](const std::string& p) { return probe_has_audio(probe, p); };
    tools.card_picture = [&](const edit::Card& c, const edit::Format& f) -> std::string {
        if (scratch.empty())
            return {};
        const std::string p = scratch + "/card-" + std::to_string(++n_card) + ".png";
        return draw_card_png(c, f, p) ? p : std::string();
    };

    const std::string temp = it.out_dir + "/.rendering-" + std::to_string(::getpid()) + "-" +
                             std::to_string(it.job.id) + ext;
    R::Plan plan;
    if (captions) {
        plan = R::plan_captions(it.job.source, probe_length(probe, it.job.source), it.model, temp, tools);
    } else if (it.project) {
        plan = R::plan_timeline(*it.project, *pr, temp, tools);
    } else {
        std::string script;
        if (!it.job.script.empty()) {
            tools.vspipe = find_program("vspipe");
            if (tools.vspipe.empty()) {
                set(RenderJob::State::Failed, "VapourSynth (vspipe) isn't installed on this box");
                if (!scratch.empty())
                    fs::remove_all(scratch, ec);
                return;
            }
            script = it.job.script;
        }
        plan = R::plan_file(it.job.source, probe_length(probe, it.job.source), *pr, temp, tools, script);
    }
    {
        std::lock_guard lk(mu_);
        it.job.warnings = plan.warnings;
    }
    if (!plan.ok()) {
        set(RenderJob::State::Failed, plan.error.empty() ? "nothing to run" : plan.error);
        if (!scratch.empty())
            fs::remove_all(scratch, ec);
        return;
    }

    fs::create_directories(log_dir_, ec);
    const std::string log = log_dir_ + "/render-" + std::to_string(it.job.added_ms) + "-" +
                            std::to_string(it.job.id) + ".log";
    const int log_fd = ::open(log.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    {
        std::lock_guard lk(mu_);
        it.job.log = log_fd >= 0 ? log : std::string();
    }
    ::unlink(temp.c_str()); // ours: a render this console started and never finished

    auto argv_of = [](const std::vector<std::string>& v) {
        std::vector<char*> a;
        for (const auto& s : v)
            a.push_back(const_cast<char*>(s.c_str()));
        a.push_back(nullptr);
        return a;
    };
    int prog[2] = {-1, -1}, feed[2] = {-1, -1};
    if (::pipe2(prog, O_CLOEXEC) != 0 || (!plan.feed.empty() && ::pipe2(feed, O_CLOEXEC) != 0)) {
        set(RenderJob::State::Failed, "couldn't start ffmpeg");
        for (int fd : {prog[0], prog[1], feed[0], feed[1], log_fd})
            if (fd >= 0)
                ::close(fd);
        if (!scratch.empty())
            fs::remove_all(scratch, ec);
        return;
    }
    pid_t feed_pid = 0, pid = 0;
    bool started = true;
    if (!plan.feed.empty()) {
        posix_spawn_file_actions_t fa;
        posix_spawn_file_actions_init(&fa);
        posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
        posix_spawn_file_actions_adddup2(&fa, feed[1], 1);
        if (log_fd >= 0)
            posix_spawn_file_actions_adddup2(&fa, log_fd, 2);
        else
            posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
        auto a = argv_of(plan.feed);
        started = posix_spawn(&feed_pid, a[0], &fa, nullptr, a.data(), environ) == 0;
        posix_spawn_file_actions_destroy(&fa);
        ::close(feed[1]);
        feed[1] = -1;
    }
    if (started) {
        posix_spawn_file_actions_t fa;
        posix_spawn_file_actions_init(&fa);
        if (feed[0] >= 0)
            posix_spawn_file_actions_adddup2(&fa, feed[0], 0);
        else
            posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
        posix_spawn_file_actions_adddup2(&fa, prog[1], 1);
        if (log_fd >= 0)
            posix_spawn_file_actions_adddup2(&fa, log_fd, 2);
        else
            posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
        auto a = argv_of(plan.argv);
        started = posix_spawn(&pid, a[0], &fa, nullptr, a.data(), environ) == 0;
        posix_spawn_file_actions_destroy(&fa);
    }
    ::close(prog[1]);
    if (feed[0] >= 0)
        ::close(feed[0]);
    if (log_fd >= 0)
        ::close(log_fd);
    {
        std::lock_guard lk(mu_);
        it.pid = started ? pid : 0;
        it.feed_pid = feed_pid;
        it.job.note = it.cancel ? "stopping" : "rendering";
        if (it.cancel) { // cancelled between the lock and the spawn
            if (feed_pid > 0)
                ::kill(feed_pid, SIGTERM);
            if (pid > 0)
                ::kill(pid, SIGTERM);
        }
    }
    if (!started && feed_pid > 0)
        ::kill(feed_pid, SIGTERM);

    // Progress: key=value lines on ffmpeg's stdout.
    std::string buf;
    char chunk[2048];
    bool ended = false;
    for (;;) {
        const ssize_t n = ::read(prog[0], chunk, sizeof chunk);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        buf.append(chunk, std::size_t(n));
        std::size_t nl;
        while ((nl = buf.find('\n')) != std::string::npos) {
            const std::string line = buf.substr(0, nl);
            buf.erase(0, nl + 1);
            if (const auto t = R::progress_line(line, ended); t && plan.duration > 0) {
                std::lock_guard lk(mu_);
                it.job.progress = std::clamp(double(*t) / double(plan.duration), 0.0, 0.999);
            }
        }
    }
    ::close(prog[0]);
    int st = 0, fst = 0;
    if (pid > 0)
        while (::waitpid(pid, &st, 0) < 0 && errno == EINTR) {
        }
    if (feed_pid > 0)
        while (::waitpid(feed_pid, &fst, 0) < 0 && errno == EINTR) {
        }
    bool cancelled = false;
    {
        std::lock_guard lk(mu_);
        it.pid = it.feed_pid = 0;
        cancelled = it.cancel;
    }
    if (!scratch.empty())
        fs::remove_all(scratch, ec);

    const bool ff_ok = started && WIFEXITED(st) && WEXITSTATUS(st) == 0;
    const bool feed_ok = feed_pid == 0 || (WIFEXITED(fst) && WEXITSTATUS(fst) == 0);
    struct stat ts {};
    const bool made = ::stat(temp.c_str(), &ts) == 0 && ts.st_size > 0;
    if (cancelled || !ff_ok || !feed_ok || !made) {
        ::unlink(temp.c_str());
        if (cancelled) {
            set(RenderJob::State::Cancelled, "cancelled");
        } else {
            std::string why = !started ? "couldn't start ffmpeg" : last_line(log);
            if (captions && ff_ok && feed_ok && why.empty())
                why = "no speech was heard";
            if (why.empty())
                why = !feed_ok ? "the VapourSynth script failed" : "ffmpeg failed";
            set(RenderJob::State::Failed, why);
        }
        return;
    }
    // The finished name: never over a file that is there (link refuses).
    std::string final_path;
    for (int tries = 0; tries < 50 && final_path.empty(); ++tries) {
        const std::string want = free_name(it.out_dir, it.job.name, ext);
        if (want.empty())
            break;
        if (::link(temp.c_str(), want.c_str()) == 0) {
            final_path = want;
        } else if (errno != EEXIST) {
            // Filesystems without hard links: rename, after one more look.
            struct stat x {};
            if (::lstat(want.c_str(), &x) != 0 && ::rename(temp.c_str(), want.c_str()) == 0)
                final_path = want;
            break;
        }
    }
    ::unlink(temp.c_str());
    if (final_path.empty()) {
        set(RenderJob::State::Failed, "rendered, but couldn't name the file in " + it.out_dir);
        return;
    }
    std::lock_guard lk(mu_);
    it.job.out = final_path;
    it.job.progress = 1;
    it.job.state = RenderJob::State::Done;
    it.job.note = fs::path(final_path).filename().string();
}

} // namespace playplay::console::detail
