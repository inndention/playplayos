// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The console's side of the console-in-a-window socket (see local_view.hpp).
#include "playplay/console/local_view.hpp"

#include <fcntl.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>

namespace playplay::console {

namespace {

struct Viewer {
    int fd = -1;
    bool said_hello = false;
    std::uint32_t width = 0, height = 0;
    std::uint8_t* map = nullptr;
    std::size_t bytes = 0;
    bool busy[view::kBuffers] = {};
    std::uint32_t next = 0;
    std::int64_t last_ns = 0;
    bool sent_any = false;
};

void drop(Viewer& v) {
    if (v.map)
        ::munmap(v.map, v.bytes);
    v.map = nullptr;
    if (v.fd >= 0)
        ::close(v.fd);
    v.fd = -1;
}

// The two screens' memory, sealed so the viewer can trust its size.
bool give_memory(Viewer& v, std::uint32_t w, std::uint32_t h) {
    const std::size_t one = std::size_t(w) * 4 * h;
    const std::size_t bytes = one * view::kBuffers;
    const int mem = ::memfd_create("playplay-view", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (mem < 0)
        return false;
    bool ok = ::ftruncate(mem, off_t(bytes)) == 0;
    void* p = ok ? ::mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, mem, 0) : MAP_FAILED;
    ok = ok && p != MAP_FAILED;
    if (ok) {
        (void)::fcntl(mem, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL);
        std::memset(p, 0, bytes);
        view::Hello hi;
        hi.width = w;
        hi.height = h;
        hi.stride = w * 4;
        hi.bytes = bytes;
        iovec iov{&hi, sizeof hi};
        char ctrl[CMSG_SPACE(sizeof(int))] = {};
        msghdr m{};
        m.msg_iov = &iov;
        m.msg_iovlen = 1;
        m.msg_control = ctrl;
        m.msg_controllen = sizeof ctrl;
        cmsghdr* c = CMSG_FIRSTHDR(&m);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(sizeof(int));
        std::memcpy(CMSG_DATA(c), &mem, sizeof mem);
        ok = ::sendmsg(v.fd, &m, MSG_DONTWAIT | MSG_NOSIGNAL) == ssize_t(sizeof hi);
    }
    ::close(mem);
    if (!ok) {
        if (p != MAP_FAILED)
            ::munmap(p, bytes);
        return false;
    }
    v.map = static_cast<std::uint8_t*>(p);
    v.bytes = bytes;
    v.width = w;
    v.height = h;
    v.said_hello = true;
    return true;
}

} // namespace

struct LocalView::Impl {
    std::string path;
    std::int64_t period_ns = 33'333'333;
    int listen_fd = -1;
    std::vector<Viewer> viewers;
    std::vector<ViewInput> input;
    std::uint32_t screen_w = 0, screen_h = 0; ///< from the last offer
};

LocalView::LocalView(std::string socket_path, int fps) : d_(std::make_unique<Impl>()) {
    d_->path = std::move(socket_path);
    d_->period_ns = 1'000'000'000LL / std::clamp(fps, 1, 60);
}

LocalView::~LocalView() { stop(); }

bool LocalView::running() const noexcept { return d_->listen_fd >= 0; }
const std::string& LocalView::path() const noexcept { return d_->path; }
std::size_t LocalView::viewers() const noexcept { return d_->viewers.size(); }

bool LocalView::start(std::string* error) {
    if (running())
        return true;
    auto fail = [&](const std::string& why) {
        if (error)
            *error = why;
        if (d_->listen_fd >= 0)
            ::close(d_->listen_fd);
        d_->listen_fd = -1;
        return false;
    };
    sockaddr_un addr{};
    if (d_->path.empty() || d_->path.size() >= sizeof addr.sun_path)
        return fail("the socket's path is too long");
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, d_->path.data(), d_->path.size());
    d_->listen_fd = ::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (d_->listen_fd < 0)
        return fail("no socket");
    // A socket left by an earlier console (only ever a socket: never
    // remove anything else that happens to be there).
    struct stat st {};
    if (::lstat(d_->path.c_str(), &st) == 0) {
        if (!S_ISSOCK(st.st_mode))
            return fail(d_->path + " is in the way");
        ::unlink(d_->path.c_str());
    }
    if (::bind(d_->listen_fd, reinterpret_cast<const sockaddr*>(&addr), sizeof addr) != 0)
        return fail("can't listen on " + d_->path + ": " + std::strerror(errno));
    if (::chmod(d_->path.c_str(), 0660) != 0 || ::listen(d_->listen_fd, 4) != 0) {
        ::unlink(d_->path.c_str());
        return fail("can't listen on " + d_->path);
    }
    return true;
}

void LocalView::stop() {
    for (Viewer& v : d_->viewers)
        drop(v);
    d_->viewers.clear();
    if (d_->listen_fd >= 0) {
        ::close(d_->listen_fd);
        ::unlink(d_->path.c_str());
    }
    d_->listen_fd = -1;
}

void LocalView::poll() {
    if (!running())
        return;
    for (;;) {
        const int fd = ::accept4(d_->listen_fd, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK);
        if (fd < 0)
            break;
        if (d_->viewers.size() >= kMaxViewers) {
            ::close(fd);
            continue;
        }
        Viewer v;
        v.fd = fd;
        if (d_->screen_w && !give_memory(v, d_->screen_w, d_->screen_h)) {
            drop(v);
            continue;
        }
        d_->viewers.push_back(v);
    }
    for (Viewer& v : d_->viewers) {
        for (int guard = 0; guard < 256 && v.fd >= 0; ++guard) {
            std::uint8_t buf[64];
            const ssize_t n = ::recv(v.fd, buf, sizeof buf, MSG_DONTWAIT);
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR))
                break;
            if (n <= 0) {
                drop(v);
                break;
            }
            const auto t = view::type_of(buf, std::size_t(n));
            bool ok = t.has_value();
            if (ok && *t == view::Msg::Release) {
                view::Release r;
                ok = view::decode(buf, std::size_t(n), r) && r.buffer < view::kBuffers;
                if (ok)
                    v.busy[r.buffer] = false;
            } else if (ok && *t == view::Msg::Move) {
                view::Move m;
                ok = view::decode(buf, std::size_t(n), m);
                if (ok) {
                    ViewInput in;
                    in.kind = ViewInput::Kind::Move;
                    in.x = std::clamp<std::int32_t>(m.x, 0, std::int32_t(std::max(1u, v.width)) - 1);
                    in.y = std::clamp<std::int32_t>(m.y, 0, std::int32_t(std::max(1u, v.height)) - 1);
                    d_->input.push_back(in);
                }
            } else if (ok && *t == view::Msg::Button) {
                view::Button b;
                ok = view::decode(buf, std::size_t(n), b) && b.down <= 1;
                if (ok) {
                    ViewInput in;
                    in.kind = ViewInput::Kind::Button;
                    in.button = b.button;
                    in.down = b.down != 0;
                    d_->input.push_back(in);
                }
            } else if (ok && *t == view::Msg::Key) {
                view::Key k;
                ok = view::decode(buf, std::size_t(n), k) && k.code > 0 && k.code < 0x300 && k.flags < 16;
                if (ok) {
                    ViewInput in;
                    in.kind = ViewInput::Kind::Key;
                    in.key.code = int(k.code);
                    in.key.shift = k.flags & view::kShift;
                    in.key.ctrl = k.flags & view::kCtrl;
                    in.key.alt = k.flags & view::kAlt;
                    in.key.repeat = k.flags & view::kRepeat;
                    d_->input.push_back(in);
                }
            } else if (ok && *t == view::Msg::Open) {
                view::Open o;
                ok = view::decode(buf, std::size_t(n), o);
                if (ok) {
                    ViewInput in;
                    in.kind = ViewInput::Kind::Open;
                    in.app.assign(o.app, strnlen(o.app, sizeof o.app));
                    ok = !in.app.empty() && std::all_of(in.app.begin(), in.app.end(), [](char c) {
                        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
                    });
                    if (ok)
                        d_->input.push_back(in);
                }
            } else {
                ok = false;
            }
            if (!ok) {
                drop(v); // a viewer that sends nonsense is closed
                break;
            }
        }
    }
    d_->viewers.erase(std::remove_if(d_->viewers.begin(), d_->viewers.end(), [](const Viewer& v) { return v.fd < 0; }),
                      d_->viewers.end());
}

bool LocalView::frame_due(std::int64_t now_ns) const noexcept {
    for (const Viewer& v : d_->viewers) {
        if (!v.said_hello)
            return true;
        if (v.sent_any && now_ns - v.last_ns < d_->period_ns)
            continue;
        for (bool b : v.busy)
            if (!b)
                return true;
    }
    return false;
}

void LocalView::offer(const core::Frame& screen, std::int64_t now_ns) {
    if (!running() || screen.desc.format != core::PixelFormat::BGRA8 || !screen.data)
        return;
    const std::uint32_t w = screen.desc.width, h = screen.desc.height;
    if (w == 0 || h == 0 || w > view::kMaxSide || h > view::kMaxSide || screen.stride < w * 4)
        return;
    d_->screen_w = w;
    d_->screen_h = h;
    for (Viewer& v : d_->viewers) {
        if (!v.said_hello && !give_memory(v, w, h)) {
            drop(v);
            continue;
        }
        if (v.width != w || v.height != h) {
            drop(v); // the screen changed size: the viewer reconnects
            continue;
        }
        if (v.sent_any && now_ns - v.last_ns < d_->period_ns)
            continue;
        std::uint32_t pick = view::kBuffers;
        for (std::uint32_t i = 0; i < view::kBuffers; ++i) {
            const std::uint32_t b = (v.next + i) % view::kBuffers;
            if (!v.busy[b]) {
                pick = b;
                break;
            }
        }
        if (pick == view::kBuffers)
            continue;
        std::uint8_t* dst = v.map + std::size_t(pick) * w * 4 * h;
        const auto* src = reinterpret_cast<const std::uint8_t*>(screen.data);
        if (screen.stride == w * 4)
            std::memcpy(dst, src, std::size_t(w) * 4 * h);
        else
            for (std::uint32_t y = 0; y < h; ++y)
                std::memcpy(dst + std::size_t(y) * w * 4, src + std::size_t(y) * screen.stride, std::size_t(w) * 4);
        view::Frame f;
        f.buffer = pick;
        if (::send(v.fd, &f, sizeof f, MSG_DONTWAIT | MSG_NOSIGNAL) != ssize_t(sizeof f)) {
            if (errno != EAGAIN && errno != EWOULDBLOCK)
                drop(v);
            continue;
        }
        v.busy[pick] = true;
        v.next = (pick + 1) % view::kBuffers;
        v.last_ns = now_ns;
        v.sent_any = true;
    }
    d_->viewers.erase(std::remove_if(d_->viewers.begin(), d_->viewers.end(), [](const Viewer& v) { return v.fd < 0; }),
                      d_->viewers.end());
}

std::vector<ViewInput> LocalView::take_input() {
    std::vector<ViewInput> out;
    out.swap(d_->input);
    return out;
}

} // namespace playplay::console
