// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/console/cast_hub.hpp"

#include "playplay/cast/control.hpp"
#include "playplay/cast/discover.hpp"
#include "playplay/cast/stream.hpp"
#ifdef PLAYPLAY_CAST_HAVE_ENCODER
#include "playplay/cast/feed.hpp"
#endif

#include <atomic>
#include <chrono>
#include <map>
#include <mutex>

namespace playplay::console {

namespace {
std::int64_t mono_s() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
} // namespace

struct CastHub::Impl {
    Options o;
    cast::Discovery discovery;
    cast::LiveStream stream;
    cast::StreamServer server{stream};
    std::unique_ptr<cast::Caster> caster;
#ifdef PLAYPLAY_CAST_HAVE_ENCODER
    std::unique_ptr<cast::ProgramFeed> feed;
#endif
    std::string note;
    bool serving = false;
    std::atomic<bool> encoding{false};

    // Screens waiting for the stream's first segment before they are asked to play.
    mutable std::mutex m;
    std::map<std::string, std::int64_t> pending; // id -> when asked
    std::map<std::string, std::string> local_state; // id -> our own note ("starting the stream", failures)

    static cast::Discovery::Options discovery_options(const Options& opt) {
        cast::Discovery::Options d;
        d.listen_ms = opt.listen_ms;
        return d;
    }
    explicit Impl(Options opt) : o(std::move(opt)), discovery(discovery_options(o)) {}
};

CastHub::CastHub(Options o) : impl_(std::make_unique<Impl>(o)) {
    Impl& i = *impl_;
    cast::Caster::Options co;
    co.stream_port = o.port;
    co.stream_host = o.stream_host;
    i.caster = std::make_unique<cast::Caster>(i.discovery, co);
#ifndef PLAYPLAY_CAST_HAVE_ENCODER
    i.note = "Casting is off: this build has no H.264 encoder.";
    return;
#else
    if (!o.network) {
        i.note = "Casting is off on this machine.";
        return;
    }
    std::string err;
    if (i.server.start(o.port, &err)) {
        i.serving = true;
        i.note = "Program is ready to cast on port " + std::to_string(i.server.port()) + ".";
    } else {
        i.note = "Casting is off: the stream server could not start (" + err + ").";
        return;
    }
    i.discovery.start();
#endif
}

CastHub::~CastHub() {
    Impl& i = *impl_;
    i.caster.reset(); // stops every screen first
    i.discovery.stop();
    i.server.stop();
#ifdef PLAYPLAY_CAST_HAVE_ENCODER
    i.feed.reset();
#endif
}

bool CastHub::encoder() const noexcept {
#ifdef PLAYPLAY_CAST_HAVE_ENCODER
    return true;
#else
    return false;
#endif
}

std::uint16_t CastHub::port() const noexcept { return impl_->server.port(); }

bool CastHub::streaming() const noexcept { return impl_->encoding; }

void CastHub::add_screen(const cast::Screen& s) { impl_->discovery.add(s); }

bool CastHub::apply(const Command& c) {
    Impl& i = *impl_;
    switch (c.op) {
    case Op::CastScan:
        if (i.serving)
            i.discovery.scan_now();
        return true;
    case Op::CastStart: {
        std::lock_guard<std::mutex> l(i.m);
        if (!i.serving) {
            i.local_state[c.text] = "failed: " + i.note;
            return true;
        }
        i.pending[c.text] = mono_s();
        i.local_state[c.text] = "starting the stream";
        return true;
    }
    case Op::CastStop: {
        {
            std::lock_guard<std::mutex> l(i.m);
            i.pending.erase(c.text);
            i.local_state.erase(c.text);
        }
        i.caster->stop(c.text);
        return true;
    }
    default:
        return false;
    }
}

void CastHub::offer(const FrameRef& program) noexcept {
    Impl& i = *impl_;
    if (!i.serving)
        return;
    bool want;
    {
        std::lock_guard<std::mutex> l(i.m);
        want = !i.pending.empty();
        // Ask a screen to play once a whole segment is there to fetch.
        if (want) {
            const bool ready = i.stream.ready();
            const std::int64_t now = mono_s();
            for (auto it = i.pending.begin(); it != i.pending.end();) {
                if (ready) {
                    i.caster->cast(it->first);
                    i.local_state.erase(it->first);
                    it = i.pending.erase(it);
                } else if (now - it->second > i.o.start_timeout_s) {
                    i.local_state[it->first] = "failed: the stream did not start";
                    it = i.pending.erase(it);
                } else {
                    ++it;
                }
            }
        }
    }
    want = want || i.caster->active() || i.stream.watched();
    i.encoding = want;
#ifdef PLAYPLAY_CAST_HAVE_ENCODER
    if (!want || !program)
        return;
    if (!i.feed) {
        core::FrameDesc d = program->desc;
        d.fields = core::FieldOrder::Progressive;
        i.feed = std::make_unique<cast::ProgramFeed>(i.stream, d, i.o.bitrate_kbps);
        if (!i.feed->ok()) {
            i.note = "Casting is off: " + i.feed->error();
            i.serving = false;
            return;
        }
    }
    i.feed->offer(program);
#else
    (void)program;
#endif
}

void CastHub::fill(State& st) const {
    const Impl& i = *impl_;
    st.cast = i.note;
    if (i.serving && i.encoding)
        st.cast = "Casting program on port " + std::to_string(i.server.port()) + ".";
    st.cast_scanning = i.discovery.scanning();
    st.screens.clear();
    std::lock_guard<std::mutex> l(i.m);
    for (const cast::ScreenStatus& s : i.caster->statuses()) {
        CastScreen r;
        r.id = s.screen.id;
        r.name = s.screen.name;
        r.kind = s.screen.kind == cast::ScreenKind::Chromecast ? "Chromecast" : "Smart TV";
        r.model = s.screen.model;
        r.address = s.screen.address;
        r.state = s.state;
        r.casting = s.casting;
        if (auto it = i.local_state.find(r.id); it != i.local_state.end()) {
            r.state = it->second;
            r.casting = i.pending.count(r.id) > 0;
        }
        st.screens.push_back(std::move(r));
    }
}

} // namespace playplay::console
