// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/link/browser.hpp"

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace playplay::link {

LinkSource::LinkSource(std::string name, Receiver& rx) : Node(std::move(name), 0), rx_(rx) {
    // The longest tick at any supported rate is 23.976 fps: 2002 samples.
    audio_.assign(std::size_t(2048) * rx_.channels(), 0.0f);
}

void LinkSource::process(const core::Tick& t, const core::FrameRef*, std::size_t, core::FrameRef& out) noexcept {
    rx_.take(t, out);
    audio_frames_ = static_cast<std::uint32_t>(
        std::min<std::int64_t>(2048, core::samples_in_frame(t.index, t.rate, core::rates::audio_48k)));
    rx_.pull_audio(audio_.data(), audio_frames_);
}

namespace {
constexpr int kLinkFd = 3, kCtrlFd = 4;
constexpr std::int64_t kSecond = 1'000'000'000;
// A browser that has drawn nothing for this long is treated as hung. Pages
// that never change still get a heartbeat from the host, so this is safe.
constexpr std::int64_t kHungAfter = 10 * kSecond;
} // namespace

BrowserInput::BrowserInput(BrowserConfig cfg) : cfg_(std::move(cfg)) {
    if (cfg_.host_path.empty())
        cfg_.host_path = default_host_path();
}

BrowserInput::~BrowserInput() { stop(); }

std::string BrowserInput::default_host_path() {
    if (const char* env = std::getenv("PLAYPLAY_BROWSER_HOST"))
        return env;
    return PLAYPLAY_LIBEXEC_DIR "/playplay-browser-host";
}

bool BrowserInput::start(std::string* error) {
    if (!rx_) {
        rx_ = std::make_unique<Receiver>(cfg_.format);
        if (!rx_->ok()) {
            if (error)
                *error = rx_->error();
            return false;
        }
    }
    return spawn(error);
}

bool BrowserInput::spawn(std::string* error) {
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) != 0) {
        if (error)
            *error = std::string("socketpair: ") + std::strerror(errno);
        return false;
    }
    const std::string w = std::to_string(cfg_.format.width), h = std::to_string(cfg_.format.height);
    std::vector<std::string> args = {cfg_.host_path, "--link-fd", std::to_string(kLinkFd), "--control-fd",
                                     std::to_string(kCtrlFd), "--backend", cfg_.backend, "--url", cfg_.url};
    if (!cfg_.transparent)
        args.push_back("--opaque");
    if (!cfg_.user_agent.empty()) {
        args.push_back("--user-agent");
        args.push_back(cfg_.user_agent);
    }
    std::vector<char*> argv;
    for (auto& a : args)
        argv.push_back(a.data());
    argv.push_back(nullptr);

    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    // dup2 clears close-on-exec on the copies, so only these two reach the browser.
    posix_spawn_file_actions_adddup2(&fa, rx_->fd(), kLinkFd);
    posix_spawn_file_actions_adddup2(&fa, sv[1], kCtrlFd);
    posix_spawnattr_t at;
    posix_spawnattr_init(&at);
    posix_spawnattr_setflags(&at, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETPGROUP);
    sigset_t none, dflt;
    sigemptyset(&none);
    sigemptyset(&dflt);
    for (int sig : {SIGPIPE, SIGINT, SIGTERM, SIGHUP, SIGQUIT, SIGCHLD, SIGUSR1, SIGUSR2})
        sigaddset(&dflt, sig);
    posix_spawnattr_setsigmask(&at, &none);
    posix_spawnattr_setsigdefault(&at, &dflt);
    posix_spawnattr_setpgroup(&at, 0); // its own process group, so we can stop all its children
    pid_t pid = -1;
    const int rc = posix_spawn(&pid, cfg_.host_path.c_str(), &fa, &at, argv.data(), environ);
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&at);
    close(sv[1]);
    if (rc != 0) {
        close(sv[0]);
        if (error)
            *error = "cannot start " + cfg_.host_path + ": " + std::strerror(rc);
        return false;
    }
    pid_ = pid;
    if (ctrl_ >= 0)
        close(ctrl_);
    ctrl_ = sv[0];
    fcntl(ctrl_, F_SETFL, fcntl(ctrl_, F_GETFL) | O_NONBLOCK);
    started_ns_ = now_ns();
    return true;
}

void BrowserInput::reap(bool force) {
    if (pid_ <= 0)
        return;
    if (force) {
        rx_->request_stop();
        for (int i = 0; i < 20; ++i) { // two seconds to leave on its own
            if (waitpid(pid_, nullptr, WNOHANG) == pid_) {
                pid_ = -1;
                return;
            }
            usleep(100'000);
        }
        kill(-pid_, SIGTERM);
        for (int i = 0; i < 10; ++i) {
            if (waitpid(pid_, nullptr, WNOHANG) == pid_) {
                pid_ = -1;
                return;
            }
            usleep(100'000);
        }
        kill(-pid_, SIGKILL);
        waitpid(pid_, nullptr, 0);
        pid_ = -1;
    }
}

void BrowserInput::stop() {
    reap(true);
    if (ctrl_ >= 0) {
        close(ctrl_);
        ctrl_ = -1;
    }
}

void BrowserInput::poll() {
    const std::int64_t now = now_ns();
    if (pid_ > 0) {
        int status = 0;
        const bool exited = waitpid(pid_, &status, WNOHANG) == pid_;
        const bool hung = !exited && now - started_ns_ > kHungAfter && !rx_->alive(now, kHungAfter);
        if (!exited && !hung) {
            if (now - started_ns_ > 60 * kSecond)
                backoff_ns_ = 0; // ran a minute: it's healthy again
            return;
        }
        if (exited)
            pid_ = -1;
        else
            reap(true);
        backoff_ns_ = std::clamp<std::int64_t>(backoff_ns_ ? backoff_ns_ * 2 : kSecond, kSecond, 30 * kSecond);
        next_try_ns_ = now + backoff_ns_;
        return;
    }
    if (rx_ && now >= next_try_ns_ && next_try_ns_ != 0) {
        next_try_ns_ = 0;
        if (spawn(nullptr))
            ++restarts_;
        else
            next_try_ns_ = now + std::max(backoff_ns_, kSecond);
    }
}

bool BrowserInput::send_line(const std::string& line) {
    if (ctrl_ < 0 || line.find('\n') != std::string::npos)
        return false;
    const std::string msg = line + "\n";
    return send(ctrl_, msg.data(), msg.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(msg.size());
}

bool BrowserInput::navigate(const std::string& url) {
    if (url.empty() || url.find_first_of("\r\n") != std::string::npos)
        return false;
    cfg_.url = url; // a restarted browser opens the new page too
    return send_line("load " + url);
}

bool BrowserInput::reload() { return send_line("reload"); }

} // namespace playplay::link
