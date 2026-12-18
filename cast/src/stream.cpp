// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/cast/stream.hpp"
#include "playplay/core/tiers.hpp"

#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>

namespace playplay::cast {

namespace {
std::int64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}
} // namespace

LiveStream::LiveStream(double target_seconds, std::size_t keep)
    : target_(target_seconds), keep_(keep < 3 ? 3 : keep) {}

void LiveStream::touch() const { touched_ms_ = now_ms(); }

bool LiveStream::ready() const {
    std::lock_guard<std::mutex> l(m_);
    return !done_.empty();
}

bool LiveStream::watched(std::chrono::seconds within) const {
    if (readers() > 0)
        return true;
    return now_ms() - touched_ms_.load() < within.count() * 1000;
}

void LiveStream::reset() {
    std::lock_guard<std::mutex> l(m_);
    done_.clear();
    open_ = {};
    open_started_ = false;
    for (auto& [id, r] : readers_) {
        r.started = false;
        r.pending.clear();
    }
}

void LiveStream::push(std::span<const std::uint8_t> au, std::int64_t pts90k, bool key) {
    std::lock_guard<std::mutex> l(m_);
    packets_.clear();
    mux_.write(au, pts90k, key, packets_);
    ++pictures_;

    if (key) {
        if (open_started_ && double(pts90k - open_pts_) / 90000.0 >= target_) {
            open_.seconds = double(pts90k - open_pts_) / 90000.0;
            done_.push_back(std::move(open_));
            while (done_.size() > keep_ + 2) // a little past the list, for slow fetchers
                done_.pop_front();
            open_ = {};
            open_started_ = false;
        }
        if (!open_started_) {
            open_started_ = true;
            open_.seq = next_seq_++;
            open_pts_ = pts90k;
        }
    }
    if (open_started_)
        open_.bytes.append(reinterpret_cast<const char*>(packets_.data()), packets_.size());
    last_pts_ = pts90k;

    bool any = false;
    for (auto& [id, r] : readers_) {
        if (!r.started && key)
            r.started = true;
        if (!r.started)
            continue;
        if (r.pending.size() > (16u << 20)) { // fell 16 MB behind: wait for a key picture
            r.pending.clear();
            r.started = key;
            if (!key)
                continue;
        }
        r.pending.insert(r.pending.end(), packets_.begin(), packets_.end());
        any = true;
    }
    if (any)
        cv_.notify_all();
}

std::string LiveStream::playlist() const {
    touch();
    std::lock_guard<std::mutex> l(m_);
    if (done_.empty())
        return {};
    const std::size_t n = std::min(keep_, done_.size());
    const std::size_t first = done_.size() - n;
    double longest = 0;
    for (std::size_t i = first; i < done_.size(); ++i)
        longest = std::max(longest, done_[i].seconds);
    char buf[160];
    std::string s = "#EXTM3U\n#EXT-X-VERSION:3\n";
    std::snprintf(buf, sizeof buf, "#EXT-X-TARGETDURATION:%d\n#EXT-X-MEDIA-SEQUENCE:%llu\n",
                  static_cast<int>(longest + 0.999), static_cast<unsigned long long>(done_[first].seq));
    s += buf;
    for (std::size_t i = first; i < done_.size(); ++i) {
        std::snprintf(buf, sizeof buf, "#EXTINF:%.3f,\nseg/%llu.ts\n", done_[i].seconds,
                      static_cast<unsigned long long>(done_[i].seq));
        s += buf;
    }
    return s;
}

bool LiveStream::segment(std::uint64_t seq, std::string& out) const {
    touch();
    std::lock_guard<std::mutex> l(m_);
    for (const Segment& s : done_)
        if (s.seq == seq) {
            out = s.bytes;
            return true;
        }
    return false;
}

int LiveStream::open_reader() {
    std::lock_guard<std::mutex> l(m_);
    const int id = next_reader_++;
    readers_[id];
    return id;
}

bool LiveStream::read(int id, std::vector<std::uint8_t>& out, int timeout_ms) {
    std::unique_lock<std::mutex> l(m_);
    auto it = readers_.find(id);
    if (it == readers_.end())
        return false;
    cv_.wait_for(l, std::chrono::milliseconds(timeout_ms), [&] {
        auto i = readers_.find(id);
        return i == readers_.end() || i->second.closed || !i->second.pending.empty();
    });
    it = readers_.find(id);
    if (it == readers_.end() || it->second.closed)
        return false;
    out.swap(it->second.pending);
    it->second.pending.clear();
    return true;
}

void LiveStream::close_reader(int id) {
    std::lock_guard<std::mutex> l(m_);
    readers_.erase(id);
    cv_.notify_all();
}

std::size_t LiveStream::readers() const {
    std::lock_guard<std::mutex> l(m_);
    return readers_.size();
}

// --- HTTP ---------------------------------------------------------------

StreamServer::~StreamServer() { stop(); }

bool StreamServer::start(std::uint16_t port, std::string* error) {
    fd_ = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd_ < 0) {
        if (error)
            *error = std::strerror(errno);
        return false;
    }
    int one = 1;
    ::setsockopt(fd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons(port);
    if (::bind(fd_, reinterpret_cast<sockaddr*>(&a), sizeof a) < 0 || ::listen(fd_, 16) < 0) {
        if (error)
            *error = std::string("cast stream port: ") + std::strerror(errno);
        ::close(fd_);
        fd_ = -1;
        return false;
    }
    socklen_t len = sizeof a;
    ::getsockname(fd_, reinterpret_cast<sockaddr*>(&a), &len);
    port_ = ntohs(a.sin_port);
    stop_ = false;
    th_ = std::thread([this] { playplay::core::set_thread_tier(playplay::core::Tier::Ui); accept_loop(); });
    return true;
}

void StreamServer::stop() {
    stop_ = true;
    if (th_.joinable())
        th_.join();
    std::list<std::thread> conns;
    {
        std::lock_guard<std::mutex> l(cm_);
        conns.swap(conns_);
    }
    for (auto& t : conns)
        if (t.joinable())
            t.join();
    if (fd_ >= 0)
        ::close(fd_);
    fd_ = -1;
}

void StreamServer::accept_loop() {
    while (!stop_) {
        pollfd p{fd_, POLLIN, 0};
        if (::poll(&p, 1, 200) <= 0)
            continue;
        const int c = ::accept4(fd_, nullptr, nullptr, SOCK_CLOEXEC);
        if (c < 0)
            continue;
        if (active_ >= 32) { // a handful of screens, not the internet
            ::close(c);
            continue;
        }
        ++active_;
        std::lock_guard<std::mutex> l(cm_);
        conns_.emplace_back([this, c] {
            playplay::core::set_thread_tier(playplay::core::Tier::Ui);
            serve(c);
            ::close(c);
            --active_;
        });
    }
}

namespace {

bool send_all(int fd, const void* data, std::size_t n) {
    const char* p = static_cast<const char*>(data);
    while (n) {
        const ssize_t w = ::send(fd, p, n, MSG_NOSIGNAL);
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0)
            return false;
        p += w;
        n -= std::size_t(w);
    }
    return true;
}

void respond(int fd, const char* status, const char* type, const std::string& body, bool head_only) {
    char h[400];
    const int n = std::snprintf(h, sizeof h,
                                "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
                                "Access-Control-Allow-Origin: *\r\nCache-Control: no-cache\r\n"
                                "Connection: close\r\n\r\n",
                                status, type, body.size());
    send_all(fd, h, std::size_t(n));
    if (!head_only)
        send_all(fd, body.data(), body.size());
}

} // namespace

void StreamServer::serve(int fd) {
    timeval tv{5, 0};
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    std::string req;
    char buf[2048];
    while (req.find("\r\n\r\n") == std::string::npos && req.size() < 16384) {
        const ssize_t r = ::recv(fd, buf, sizeof buf, 0);
        if (r <= 0)
            return;
        req.append(buf, std::size_t(r));
    }
    const std::size_t sp1 = req.find(' ');
    const std::size_t sp2 = req.find(' ', sp1 + 1);
    if (sp1 == std::string::npos || sp2 == std::string::npos)
        return;
    const std::string method = req.substr(0, sp1);
    std::string path = req.substr(sp1 + 1, sp2 - sp1 - 1);
    if (const std::size_t q = path.find('?'); q != std::string::npos)
        path.resize(q);
    const bool head = method == "HEAD";
    if (method == "OPTIONS") {
        const char* r = "HTTP/1.1 204 No Content\r\nAccess-Control-Allow-Origin: *\r\n"
                        "Access-Control-Allow-Methods: GET, HEAD\r\nAccess-Control-Allow-Headers: *\r\n"
                        "Connection: close\r\n\r\n";
        send_all(fd, r, std::strlen(r));
        return;
    }
    if (method != "GET" && !head) {
        respond(fd, "405 Method Not Allowed", "text/plain", "GET only\n", false);
        return;
    }

    if (path == "/program.m3u8") {
        const std::string pl = s_.playlist();
        if (pl.empty())
            respond(fd, "503 Service Unavailable", "text/plain", "starting\n", head);
        else
            respond(fd, "200 OK", "application/vnd.apple.mpegurl", pl, head);
        return;
    }
    unsigned long long seq = 0;
    char tail = 0;
    if (std::sscanf(path.c_str(), "/seg/%llu.t%c", &seq, &tail) == 2 && tail == 's') {
        std::string bytes;
        if (s_.segment(seq, bytes))
            respond(fd, "200 OK", "video/mp2t", bytes, head);
        else
            respond(fd, "404 Not Found", "text/plain", "gone\n", head);
        return;
    }
    if (path == "/program.ts") {
        // DLNA renderers read the header first; a live stream has no length.
        const char* h = "HTTP/1.1 200 OK\r\nContent-Type: video/mp2t\r\n"
                        "Access-Control-Allow-Origin: *\r\nCache-Control: no-cache\r\n"
                        "transferMode.dlna.org: Streaming\r\n"
                        "contentFeatures.dlna.org: DLNA.ORG_OP=00;DLNA.ORG_CI=0;DLNA.ORG_FLAGS=01700000000000000000000000000000\r\n"
                        "Connection: close\r\n\r\n";
        if (!send_all(fd, h, std::strlen(h)) || head)
            return;
        int one = 1;
        ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
        const int id = s_.open_reader();
        std::vector<std::uint8_t> chunk;
        while (!stop_) {
            if (!s_.read(id, chunk, 250))
                break;
            if (!chunk.empty() && !send_all(fd, chunk.data(), chunk.size()))
                break;
            chunk.clear();
        }
        s_.close_reader(id);
        return;
    }
    if (path == "/" || path == "/index.html") {
        respond(fd, "200 OK", "text/html; charset=utf-8",
                "<!doctype html><meta charset=utf-8><title>PlayPlay program</title>"
                "<p>PlayPlay program stream: <a href=program.m3u8>HLS</a> or "
                "<a href=program.ts>MPEG-TS</a>.</p>\n",
                head);
        return;
    }
    respond(fd, "404 Not Found", "text/plain", "not here\n", head);
}

} // namespace playplay::cast
