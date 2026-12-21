// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "show_out.hpp"

#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdlib>
#include <sstream>
#include <vector>

extern char** environ;

namespace playplay::console {

std::string find_pw_cat() {
    const char* path = std::getenv("PATH");
    std::stringstream ss(path ? path : "/usr/bin:/bin");
    for (std::string dir; std::getline(ss, dir, ':');) {
        const std::string p = (dir.empty() ? "." : dir) + "/pw-cat";
        if (::access(p.c_str(), X_OK) == 0)
            return p;
    }
    return {};
}

PwBusOut::~PwBusOut() { stop(); }

bool PwBusOut::start(const std::string& program, std::string* error) {
    stop();
    for (int b = 0; b < show::kBusCount; ++b) {
        int p[2];
        if (::pipe2(p, O_CLOEXEC) != 0) {
            if (error)
                *error = "couldn't make a pipe for PipeWire";
            stop();
            return false;
        }
        posix_spawn_file_actions_t fa;
        posix_spawn_file_actions_init(&fa);
        posix_spawn_file_actions_adddup2(&fa, p[0], 0);
        posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
        posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
        std::vector<std::string> args{program,  "--playback", "--raw",   "--target", show::bus_name(show::Bus(b)),
                                      "--rate", "48000",      "--channels", "2",      "--format", "f32", "-"};
        std::vector<char*> argv;
        for (auto& a : args)
            argv.push_back(a.data());
        argv.push_back(nullptr);
        pid_t pid = -1;
        const int rc = ::posix_spawn(&pid, program.c_str(), &fa, nullptr, argv.data(), environ);
        posix_spawn_file_actions_destroy(&fa);
        ::close(p[0]);
        if (rc != 0) {
            ::close(p[1]);
            if (error)
                *error = "couldn't start " + program;
            stop();
            return false;
        }
        ::fcntl(p[1], F_SETFL, ::fcntl(p[1], F_GETFL) | O_NONBLOCK);
        ::fcntl(p[1], F_SETPIPE_SZ, 1 << 18); // about a second and a third of stereo float
        fd_[std::size_t(b)] = p[1];
        pid_[std::size_t(b)] = pid;
    }
    dropped_ = 0;
    return true;
}

void PwBusOut::stop() {
    for (std::size_t b = 0; b < fd_.size(); ++b) {
        if (fd_[b] >= 0)
            ::close(fd_[b]);
        fd_[b] = -1;
        if (pid_[b] > 0) {
            ::kill(pid_[b], SIGTERM);
            ::waitpid(pid_[b], nullptr, 0);
        }
        pid_[b] = -1;
    }
}

void PwBusOut::write(const show::BusMatrix& m) {
    const std::size_t bytes = m.frames() * show::kBusChannels * sizeof(float);
    for (int b = 0; b < show::kBusCount; ++b) {
        const int fd = fd_[std::size_t(b)];
        if (fd < 0)
            continue;
        // A block goes whole or not at all, so the stream never slips by
        // part of a frame.
        const ssize_t n = ::write(fd, m.bus(show::Bus(b)), bytes);
        if (n != ssize_t(bytes)) {
            ++dropped_;
            if (n > 0) { // a part went: pad the rest with silence so frames stay whole
                std::vector<char> zero(bytes - std::size_t(n), 0);
                (void)!::write(fd, zero.data(), zero.size());
            }
        }
    }
}

} // namespace playplay::console
