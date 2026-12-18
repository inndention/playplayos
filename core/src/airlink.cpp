// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/core/airlink.hpp"

#include <cerrno>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

namespace playplay::core {

std::int64_t monotonic_ns() noexcept {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return std::int64_t(ts.tv_sec) * 1'000'000'000 + ts.tv_nsec;
}

std::string default_air_link_path() {
    if (const char* p = std::getenv("PLAYPLAY_AIR_LINK"); p && *p)
        return p;
    return "/run/playplay-air/air";
}

AirLink::~AirLink() {
    if (page_)
        ::munmap(page_, sizeof(AirPage));
}

bool AirLink::open(const std::string& path, std::string* error) {
    auto fail = [&](const std::string& why) {
        if (error)
            *error = why;
        return false;
    };
    if (page_)
        return true;
    const int fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0660);
    if (fd < 0)
        return fail("can't open " + path + ": " + std::strerror(errno));
    struct stat st {};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        ::close(fd);
        return fail(path + " isn't a plain file");
    }
    if (st.st_size < static_cast<off_t>(sizeof(AirPage)) && ::ftruncate(fd, sizeof(AirPage)) != 0) {
        const std::string why = std::strerror(errno);
        ::close(fd);
        return fail("can't size " + path + ": " + why);
    }
    void* p = ::mmap(nullptr, sizeof(AirPage), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    ::close(fd);
    if (p == MAP_FAILED)
        return fail("can't map " + path + ": " + std::strerror(errno));
    page_ = static_cast<AirPage*>(p);
    // A new page is all zeros. Stamp it; an old page from another version is
    // cleared (both sides restart together after an upgrade).
    if (page_->magic.load() != AirPage::kMagic || page_->version.load() != AirPage::kVersion) {
        std::memset(static_cast<void*>(page_), 0, sizeof(AirPage));
        page_->version.store(AirPage::kVersion);
        page_->magic.store(AirPage::kMagic);
    }
    path_ = path;
    return true;
}

void AirLink::console_beat(std::uint32_t outputs, std::int64_t now_ns) noexcept {
    if (!page_)
        return;
    page_->console_pid.store(static_cast<std::int32_t>(::getpid()), std::memory_order_relaxed);
    page_->console_outputs.store(outputs, std::memory_order_relaxed);
    page_->console_ns.store(now_ns, std::memory_order_relaxed);
    page_->console_seq.fetch_add(1, std::memory_order_release);
}

void AirLink::console_format(std::uint32_t width, std::uint32_t height, std::uint32_t rate_num,
                             std::uint32_t rate_den) noexcept {
    if (!page_)
        return;
    page_->width.store(width);
    page_->height.store(height);
    page_->rate_num.store(rate_num);
    page_->rate_den.store(rate_den);
}

bool AirLink::format(std::uint32_t& width, std::uint32_t& height, std::uint32_t& rate_num,
                     std::uint32_t& rate_den) const noexcept {
    if (!page_)
        return false;
    width = page_->width.load();
    height = page_->height.load();
    rate_num = page_->rate_num.load();
    rate_den = page_->rate_den.load();
    return width >= 64 && height >= 64 && width <= 7680 && height <= 4320 && rate_num > 0 && rate_den > 0 &&
           rate_num / rate_den <= 120;
}

bool AirLink::standby_alive(std::int64_t now_ns) const noexcept {
    if (!page_ || page_->standby_seq.load(std::memory_order_acquire) == 0)
        return false;
    const std::int64_t at = page_->standby_ns.load(std::memory_order_relaxed);
    return now_ns - at >= 0 && now_ns - at < kStandbyStaleNs;
}

bool AirLink::hold_outputs(std::int64_t now_ns) const noexcept {
    return standby_alive(now_ns) && page_->standby_sending.load(std::memory_order_acquire) != 0;
}

std::uint64_t AirLink::standby_takeovers() const noexcept {
    return page_ ? page_->standby_takeovers.load(std::memory_order_relaxed) : 0;
}

void AirLink::standby_beat(bool sending, std::int64_t now_ns) noexcept {
    if (!page_)
        return;
    page_->standby_pid.store(static_cast<std::int32_t>(::getpid()), std::memory_order_relaxed);
    page_->standby_sending.store(sending ? 1u : 0u, std::memory_order_release);
    page_->standby_ns.store(now_ns, std::memory_order_relaxed);
    page_->standby_seq.fetch_add(1, std::memory_order_release);
}

void AirLink::count_takeover() noexcept {
    if (page_)
        page_->standby_takeovers.fetch_add(1, std::memory_order_relaxed);
}

std::int64_t AirLink::console_age(std::int64_t now_ns) const noexcept {
    if (!page_ || page_->console_seq.load(std::memory_order_acquire) == 0)
        return -1;
    const std::int64_t age = now_ns - page_->console_ns.load(std::memory_order_relaxed);
    return age < 0 ? 0 : age;
}

std::uint64_t AirLink::console_seq() const noexcept {
    return page_ ? page_->console_seq.load(std::memory_order_acquire) : 0;
}

std::uint32_t AirLink::console_outputs() const noexcept {
    return page_ ? page_->console_outputs.load(std::memory_order_relaxed) : 0;
}

bool systemd_notify(const std::string& message) noexcept {
    const char* where = std::getenv("NOTIFY_SOCKET");
    if (!where || !*where || message.empty())
        return false;
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    const std::size_t len = std::strlen(where);
    if (len >= sizeof addr.sun_path)
        return false;
    std::memcpy(addr.sun_path, where, len);
    if (addr.sun_path[0] == '@') // an abstract socket
        addr.sun_path[0] = '\0';
    const int fd = ::socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0)
        return false;
    const auto alen = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + len);
    const ssize_t n = ::sendto(fd, message.data(), message.size(), MSG_NOSIGNAL,
                               reinterpret_cast<const sockaddr*>(&addr), alen);
    ::close(fd);
    return n == static_cast<ssize_t>(message.size());
}

} // namespace playplay::core
