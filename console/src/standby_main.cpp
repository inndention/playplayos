// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// playplay-standby: keeps the console's network outputs on air with the
// filler slate while the console is down. See standby.hpp.
#include "playplay/cast/feed.hpp"
#include "playplay/cast/stream.hpp"
#include "playplay/console/heal.hpp"
#include "playplay/console/settings.hpp"
#include "playplay/console/standby.hpp"
#include "playplay/core/airlink.hpp"
#include "playplay/core/frame_pool.hpp"
#include "playplay/core/tiers.hpp"

#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <memory>
#include <netdb.h>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace playplay;
using namespace playplay::console;

namespace {

volatile std::sig_atomic_t g_stop = 0;
void on_signal(int) { g_stop = 1; }

void usage() {
    std::fprintf(stderr,
                 "usage: playplay-standby [--air-link PATH] [--state DIR] [--take-ms N] [--give-ms N]\n"
                 "                        [--once-take] [--for-ms N]\n"
                 "  Sends the filler slate to the console's UDP outputs while the console is down.\n"
                 "  --once-take  stop after the first time it gives the outputs back (tests)\n"
                 "  --for-ms N   stop after N milliseconds (tests)\n");
}

void sleep_until(std::int64_t ns) {
    timespec ts{static_cast<time_t>(ns / 1'000'000'000), static_cast<long>(ns % 1'000'000'000)};
    clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr);
}

#ifdef PLAYPLAY_CAST_HAVE_ENCODER
/// Sends a live stream's bytes to one host:port until told to stop.
void send_to(cast::LiveStream* s, std::string target, std::atomic<bool>* stop) {
    const auto colon = target.rfind(':');
    if (colon == std::string::npos)
        return;
    std::string host = target.substr(0, colon), port = target.substr(colon + 1);
    if (host.size() > 2 && host.front() == '[' && host.back() == ']')
        host = host.substr(1, host.size() - 2);
    addrinfo hints{}, *res = nullptr;
    hints.ai_socktype = SOCK_DGRAM;
    if (getaddrinfo(host.c_str(), port.c_str(), &hints, &res) != 0 || !res) {
        std::fprintf(stderr, "playplay-standby: can't find %s\n", host.c_str());
        return;
    }
    sockaddr_storage to{};
    std::memcpy(&to, res->ai_addr, res->ai_addrlen);
    const socklen_t to_len = res->ai_addrlen;
    const int sock = ::socket(res->ai_family, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    freeaddrinfo(res);
    if (sock < 0)
        return;
    const int ttl = 8;
    if (to.ss_family == AF_INET)
        (void)setsockopt(sock, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof ttl);
    else
        (void)setsockopt(sock, IPPROTO_IPV6, IPV6_MULTICAST_HOPS, &ttl, sizeof ttl);
    const int reader = s->open_reader();
    std::vector<std::uint8_t> buf;
    while (!stop->load()) {
        buf.clear();
        if (!s->read(reader, buf, 100))
            break;
        for (std::size_t off = 0; off < buf.size(); off += 1316) {
            const std::size_t len = std::min<std::size_t>(1316, buf.size() - off);
            (void)::sendto(sock, buf.data() + off, len, 0, reinterpret_cast<sockaddr*>(&to), to_len);
        }
    }
    s->close_reader(reader);
    ::close(sock);
}
#endif

/// The filler going out: an encoder and a sender per output.
struct Sending {
    std::unique_ptr<core::FramePool> pool;
    core::FrameRef slate;
    std::unique_ptr<cast::LiveStream> stream;
#ifdef PLAYPLAY_CAST_HAVE_ENCODER
    std::unique_ptr<cast::ProgramFeed> feed;
#endif
    std::atomic<bool> stop{false};
    std::vector<std::thread> senders;
    std::int64_t period_ns = 33'366'667;

    ~Sending() {
        stop = true;
        for (auto& t : senders)
            t.join();
#ifdef PLAYPLAY_CAST_HAVE_ENCODER
        feed.reset();
#endif
    }
};

std::unique_ptr<Sending> start_sending(const core::AirLink& link, const std::vector<StandbyTarget>& targets,
                                       const std::string& text, std::string* why) {
    std::uint32_t w = 1280, h = 720, num = 30000, den = 1001;
    std::uint32_t fw = 0, fh = 0, fn = 0, fd = 0;
    if (link.format(fw, fh, fn, fd)) {
        w = fw & ~1u;
        h = fh;
        num = fn;
        den = fd;
    }
    auto s = std::make_unique<Sending>();
    core::FrameDesc d{w, h, core::PixelFormat::UYVY};
    d.rate = {num, den};
    d.fields = core::FieldOrder::Progressive;
    s->period_ns = 1'000'000'000LL * den / num;
    s->pool = std::make_unique<core::FramePool>(d, 1);
    s->slate = s->pool->acquire();
    if (!s->slate) {
        *why = "no memory for the slate";
        return nullptr;
    }
    draw_filler(*s->slate, text);
#ifdef PLAYPLAY_CAST_HAVE_ENCODER
    int kbps = 1000;
    for (const auto& t : targets)
        kbps = std::max(kbps, t.kbps);
    s->stream = std::make_unique<cast::LiveStream>(1.0, 4);
    s->feed = std::make_unique<cast::ProgramFeed>(*s->stream, d, kbps);
    if (!s->feed->ok()) {
        *why = "the encoder did not start: " + s->feed->error();
        return nullptr;
    }
    for (const auto& t : targets)
        s->senders.emplace_back(send_to, s->stream.get(), t.target, &s->stop);
    return s;
#else
    (void)targets;
    *why = "this build has no H.264 encoder";
    return nullptr;
#endif
}

} // namespace

int main(int argc, char** argv) {
    std::string link_path = core::default_air_link_path(), state = state_dir();
    StandbyOptions opt;
    bool once = false;
    std::int64_t for_ms = 0;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto val = [&]() -> const char* {
            if (i + 1 >= argc) {
                usage();
                std::exit(2);
            }
            return argv[++i];
        };
        if (a == "--air-link")
            link_path = val();
        else if (a == "--state")
            state = val();
        else if (a == "--take-ms")
            opt.take_ms = std::atoi(val());
        else if (a == "--give-ms")
            opt.give_ms = std::atoi(val());
        else if (a == "--once-take")
            once = true;
        else if (a == "--for-ms")
            for_ms = std::atoll(val());
        else {
            usage();
            return a == "--help" || a == "-h" ? 0 : 2;
        }
    }
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
    std::signal(SIGPIPE, SIG_IGN);

    core::AirLink link;
    std::string err;
    if (!link.open(link_path, &err)) {
        std::fprintf(stderr, "playplay-standby: %s\n", err.c_str());
        return 1;
    }
    // When it sends, it is on air: the air cores, real-time if allowed.
    const core::TierResult tier = core::set_thread_tier(core::Tier::Air);
    std::fprintf(stderr, "playplay-standby: watching the console on %s (%s)\n", link_path.c_str(),
                 tier.realtime ? "real-time" : "ordinary priority");
    core::systemd_notify("READY=1");

    const std::string io_conf = state + "/io.conf";
    const std::int64_t start = core::monotonic_ns();
    StandbyBrain brain(opt, start);
    std::unique_ptr<Sending> out;
    std::vector<StandbyTarget> targets = standby_targets(io_conf);
    std::int64_t next_targets = start + 2'000'000'000LL;
    std::int64_t next = start;
    std::uint64_t ticks = 0;
    bool gave_back = false;
    while (!g_stop) {
        const std::int64_t now = core::monotonic_ns();
        if (for_ms > 0 && now - start >= for_ms * 1'000'000)
            break;
        if (!out && now >= next_targets) { // the operator may switch outputs on or off
            targets = standby_targets(io_conf);
            next_targets = now + 2'000'000'000LL;
        }
        const bool send = brain.step(link.console_age(now), link.console_seq(), !targets.empty(), now);
        if (brain.take_changed()) {
            std::fprintf(stderr, "playplay-standby: %s\n", brain.state().c_str());
            if (send) {
                link.count_takeover();
                const std::string text = ConsoleSettings::load(state + "/console.conf").heal_text;
                out = start_sending(link, targets, text, &err);
                if (!out)
                    std::fprintf(stderr, "playplay-standby: can't send filler: %s\n", err.c_str());
            } else {
                out.reset();
                gave_back = true;
            }
        }
        // Say "sending" only while filler really goes out, so the console
        // never holds its outputs for nothing.
        link.standby_beat(send && out, now);
        if (ticks++ % 5 == 0)
            core::systemd_notify("WATCHDOG=1");
        if (once && gave_back)
            break;
        if (out) {
#ifdef PLAYPLAY_CAST_HAVE_ENCODER
            out->feed->offer(out->slate);
#endif
            next += out->period_ns;
            if (next < now - out->period_ns)
                next = now; // fell behind: rejoin
        } else {
            next = now + 100'000'000; // ten looks a second
        }
        sleep_until(next);
    }
    out.reset();
    link.standby_beat(false, core::monotonic_ns());
    std::fprintf(stderr, "playplay-standby: stopping\n");
    return 0;
}
