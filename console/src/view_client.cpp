// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The viewer's side of the console-in-a-window socket (see view_proto.hpp).
#include "playplay/console/view_proto.hpp"

#include <poll.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>

namespace playplay::console::view {

std::optional<Msg> type_of(const void* data, std::size_t size) noexcept {
    if (size < sizeof(std::uint32_t))
        return std::nullopt;
    std::uint32_t t = 0;
    std::memcpy(&t, data, sizeof t);
    if (t < std::uint32_t(Msg::Hello) || t > std::uint32_t(Msg::Open))
        return std::nullopt;
    return Msg(t);
}

std::string default_socket() {
    if (const char* e = std::getenv("PLAYPLAY_VIEW_SOCKET"); e && *e)
        return e;
    return "/run/playplay-air/view.sock";
}

Client::~Client() { close(); }

void Client::close() {
    if (map_)
        ::munmap(map_, std::size_t(hello_.bytes));
    map_ = nullptr;
    if (mem_ >= 0)
        ::close(mem_);
    mem_ = -1;
    if (fd_ >= 0)
        ::close(fd_);
    fd_ = -1;
    hello_ = {};
}

bool Client::connect(const std::string& path, int timeout_ms, std::string* error) {
    close();
    auto fail = [&](const std::string& why) {
        if (error)
            *error = why;
        close();
        return false;
    };
    sockaddr_un addr{};
    if (path.empty() || path.size() >= sizeof addr.sun_path)
        return fail("the socket's path is too long");
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, path.data(), path.size());
    fd_ = ::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (fd_ < 0)
        return fail("no socket");
    if (::connect(fd_, reinterpret_cast<const sockaddr*>(&addr), sizeof addr) != 0)
        return fail(errno == EACCES ? "not allowed to open the console (the playplay group can)"
                                    : "the PlayPlay console isn't running");
    pollfd p{fd_, POLLIN, 0};
    if (::poll(&p, 1, timeout_ms) <= 0)
        return fail("the console didn't answer");

    Hello h{};
    char ctrl[CMSG_SPACE(sizeof(int))] = {};
    iovec iov{&h, sizeof h};
    msghdr m{};
    m.msg_iov = &iov;
    m.msg_iovlen = 1;
    m.msg_control = ctrl;
    m.msg_controllen = sizeof ctrl;
    const ssize_t n = ::recvmsg(fd_, &m, MSG_CMSG_CLOEXEC);
    int got = -1;
    for (cmsghdr* c = CMSG_FIRSTHDR(&m); c; c = CMSG_NXTHDR(&m, c))
        if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS && c->cmsg_len == CMSG_LEN(sizeof(int)))
            std::memcpy(&got, CMSG_DATA(c), sizeof got);
    mem_ = got;
    if (n != ssize_t(sizeof h) || (m.msg_flags & (MSG_TRUNC | MSG_CTRUNC)) || h.type != std::uint32_t(Msg::Hello) ||
        h.magic != kMagic)
        return fail("the console sent something unexpected");
    if (mem_ < 0)
        return fail("the console sent no picture memory");
    if (h.width == 0 || h.height == 0 || h.width > kMaxSide || h.height > kMaxSide || h.stride != h.width * 4 ||
        h.buffers != kBuffers || h.bytes != std::uint64_t(h.stride) * h.height * h.buffers)
        return fail("the console's screen size makes no sense");
    struct stat st {};
    if (::fstat(mem_, &st) != 0 || std::uint64_t(st.st_size) < h.bytes)
        return fail("the console's picture memory is too small");
    void* p2 = ::mmap(nullptr, std::size_t(h.bytes), PROT_READ, MAP_SHARED, mem_, 0);
    if (p2 == MAP_FAILED)
        return fail("couldn't map the console's picture memory");
    map_ = static_cast<std::uint8_t*>(p2);
    hello_ = h;
    return true;
}

const std::uint8_t* Client::pixels(std::uint32_t i) const noexcept {
    if (!map_ || i >= hello_.buffers)
        return nullptr;
    return map_ + std::size_t(i) * hello_.stride * hello_.height;
}

std::vector<std::uint32_t> Client::read(bool* gone) {
    std::vector<std::uint32_t> out;
    if (gone)
        *gone = false;
    if (fd_ < 0) {
        if (gone)
            *gone = true;
        return out;
    }
    for (;;) {
        std::uint8_t buf[64];
        const ssize_t n = ::recv(fd_, buf, sizeof buf, MSG_DONTWAIT);
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR))
            break;
        Frame f{};
        if (n <= 0 || !decode(buf, std::size_t(n), f) || f.buffer >= hello_.buffers) {
            if (gone)
                *gone = true;
            break;
        }
        out.push_back(f.buffer);
    }
    return out;
}

bool Client::send(const void* msg, std::size_t size) {
    if (fd_ < 0)
        return false;
    return ::send(fd_, msg, size, MSG_DONTWAIT | MSG_NOSIGNAL) == ssize_t(size);
}

bool Client::release(std::uint32_t buffer) {
    Release r;
    r.buffer = buffer;
    return send(&r, sizeof r);
}
bool Client::move(std::int32_t x, std::int32_t y) {
    Move m;
    m.x = x;
    m.y = y;
    return send(&m, sizeof m);
}
bool Client::button(std::uint32_t code, bool down) {
    Button b;
    b.button = code;
    b.down = down ? 1 : 0;
    return send(&b, sizeof b);
}
bool Client::key(std::uint32_t code, std::uint32_t flags) {
    Key k;
    k.code = code;
    k.flags = flags;
    return send(&k, sizeof k);
}
bool Client::open(const std::string& app) {
    Open o;
    if (app.empty() || app.size() >= sizeof o.app)
        return false;
    std::memcpy(o.app, app.data(), app.size());
    return send(&o, sizeof o);
}

} // namespace playplay::console::view
