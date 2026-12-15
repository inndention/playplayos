// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "host.hpp"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <fcntl.h>
#include <unistd.h>

namespace playplay::browser_host {

bool Control::poll(std::string& line) {
    if (fd_ < 0)
        return true;
    for (;;) {
        const auto nl = buf_.find('\n');
        if (nl != std::string::npos) {
            line = buf_.substr(0, nl);
            buf_.erase(0, nl + 1);
            return true;
        }
        char tmp[1024];
        const ssize_t n = read(fd_, tmp, sizeof tmp);
        if (n > 0) {
            buf_.append(tmp, static_cast<std::size_t>(n));
            if (buf_.size() > 64 * 1024) // no line is this long; drop it
                buf_.clear();
            continue;
        }
        line.clear();
        if (n == 0)
            return false; // engine went away
        return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
    }
}

} // namespace playplay::browser_host

using namespace playplay;
using namespace playplay::browser_host;

namespace {
void usage() {
    std::fprintf(stderr,
                 "usage: playplay-browser-host (--link-fd N | --socket PATH) [--control-fd N]\n"
                 "         [--backend wpe|test] [--url URL] [--opaque] [--user-agent UA] [--seconds N]\n");
}
} // namespace

int main(int argc, char** argv) {
    Options o;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&]() -> const char* { return i + 1 < argc ? argv[++i] : nullptr; };
        const char* v = nullptr;
        if (a == "--link-fd" && (v = next()))
            o.link_fd = std::atoi(v);
        else if (a == "--control-fd" && (v = next()))
            o.control_fd = std::atoi(v);
        else if (a == "--socket" && (v = next()))
            o.socket = v;
        else if (a == "--backend" && (v = next()))
            o.backend = v;
        else if (a == "--url" && (v = next()))
            o.url = v;
        else if (a == "--user-agent" && (v = next()))
            o.user_agent = v;
        else if (a == "--seconds" && (v = next()))
            o.seconds = std::atoi(v);
        else if (a == "--opaque")
            o.transparent = false;
        else {
            usage();
            return 2;
        }
    }
    std::unique_ptr<link::Sender> tx;
    std::string err;
    if (o.link_fd >= 0)
        tx = std::make_unique<link::Sender>(o.link_fd);
    else if (!o.socket.empty())
        tx = link::Sender::connect(o.socket, &err);
    else {
        usage();
        return 2;
    }
    if (!tx || !tx->ok()) {
        std::fprintf(stderr, "playplay-browser-host: no link: %s\n", tx ? tx->error().c_str() : err.c_str());
        return 1;
    }
    if (o.control_fd >= 0) {
        const int fl = fcntl(o.control_fd, F_GETFL);
        if (fl >= 0)
            fcntl(o.control_fd, F_SETFL, fl | O_NONBLOCK);
    }
    Control ctl(o.control_fd);
    tx->set_status(0, "starting " + o.backend);
    if (o.backend == "test")
        return run_test_backend(*tx, ctl, o);
#if PLAYPLAY_HAVE_WPE
    if (o.backend == "wpe")
        return run_wpe_backend(*tx, ctl, o);
#endif
    tx->set_status(2, "backend not built in: " + o.backend);
    std::fprintf(stderr, "playplay-browser-host: backend '%s' is not built in\n", o.backend.c_str());
    // Keep the heartbeat going so the engine shows the status, not a restart loop.
    std::string line;
    while (!tx->stop_requested() && ctl.poll(line)) {
        tx->heartbeat();
        usleep(200'000);
    }
    return 3;
}
