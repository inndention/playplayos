// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/console/aircheck.hpp"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <ctime>
#include <filesystem>

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

namespace fs = std::filesystem;

namespace playplay::console {

namespace {

constexpr std::size_t kPacket = 188;

bool is_pat(const std::uint8_t* p) {
    return p[0] == 0x47 && (p[1] & 0x40) && ((p[1] & 0x1F) << 8 | p[2]) == 0;
}

bool write_all(int fd, const std::uint8_t* p, std::size_t n, std::string* error) {
    while (n > 0) {
        const ssize_t w = ::write(fd, p, n);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            if (error)
                *error = errno == ENOSPC ? "the disk is full" : std::string(std::strerror(errno));
            return false;
        }
        p += w;
        n -= static_cast<std::size_t>(w);
    }
    return true;
}

} // namespace

std::string aircheck_name(std::int64_t start) {
    const std::time_t t = static_cast<std::time_t>(start);
    std::tm tm{};
    gmtime_r(&t, &tm);
    char b[40];
    std::strftime(b, sizeof b, "aircheck-%Y%m%dT%H%M%SZ.ts", &tm);
    return b;
}

bool aircheck_parse(const std::string& name, std::int64_t* start) {
    // aircheck-YYYYMMDDTHHMMSSZ.ts
    static constexpr std::string_view head = "aircheck-", tail = "Z.ts";
    if (name.size() != head.size() + 15 + tail.size() || name.compare(0, head.size(), head) != 0 ||
        name.compare(name.size() - tail.size(), tail.size(), tail) != 0 || name[head.size() + 8] != 'T')
        return false;
    const char* d = name.c_str() + head.size();
    for (int i = 0; i < 15; ++i)
        if (i != 8 && (d[i] < '0' || d[i] > '9'))
            return false;
    auto num = [&](int at, int len) {
        int v = 0;
        for (int i = 0; i < len; ++i)
            v = v * 10 + (d[at + i] - '0');
        return v;
    };
    std::tm tm{};
    tm.tm_year = num(0, 4) - 1900;
    tm.tm_mon = num(4, 2) - 1;
    tm.tm_mday = num(6, 2);
    tm.tm_hour = num(9, 2);
    tm.tm_min = num(11, 2);
    tm.tm_sec = num(13, 2);
    if (tm.tm_mon > 11 || tm.tm_mday < 1 || tm.tm_mday > 31 || tm.tm_hour > 23 || tm.tm_min > 59 || tm.tm_sec > 60)
        return false;
    if (start)
        *start = static_cast<std::int64_t>(timegm(&tm));
    return true;
}

AircheckRing::AircheckRing(std::string dir) : dir_(std::move(dir)) {}

AircheckRing::~AircheckRing() { close(); }

void AircheckRing::configure(int segment_s, int keep_h, std::uint64_t max_bytes, std::uint64_t min_free_bytes) {
    segment_s_ = std::clamp(segment_s, 10, 600);
    keep_h_ = std::clamp(keep_h, 1, 2160);
    max_bytes_ = max_bytes;
    min_free_ = min_free_bytes;
}

bool AircheckRing::open_piece(std::int64_t now, std::string* error) {
    std::error_code ec;
    fs::create_directories(dir_, ec);
    for (int bump = 0; bump < 30; ++bump) {
        const std::string path = (fs::path(dir_) / aircheck_name(now + bump)).string();
        const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0640);
        if (fd >= 0) {
            fd_ = fd;
            open_path_ = path;
            open_start_ = now + bump;
            return true;
        }
        if (errno != EEXIST) {
            if (error)
                *error = "can't make " + aircheck_name(now) + ": " + std::strerror(errno);
            return false;
        }
    }
    if (error)
        *error = "can't find a free name for a new piece";
    return false;
}

void AircheckRing::close() {
    if (fd_ >= 0) {
        (void)::fdatasync(fd_);
        ::close(fd_);
    }
    fd_ = -1;
    open_path_.clear();
    started_ = false;
}

bool AircheckRing::write(std::span<const std::uint8_t> ts, std::int64_t now, std::string* error) {
    const std::size_t whole = ts.size() / kPacket * kPacket;
    std::size_t from = 0; // start of bytes not yet written
    for (std::size_t at = 0; at < whole; at += kPacket) {
        const bool pat = is_pat(ts.data() + at);
        const bool due = fd_ < 0 || !started_ || now - open_start_ >= segment_s_;
        if (!pat || !due)
            continue;
        // Write what belongs to the open piece, then start the next one here.
        if (fd_ >= 0 && started_ && at > from && !write_all(fd_, ts.data() + from, at - from, error)) {
            close();
            return false;
        }
        close();
        if (!open_piece(now, error))
            return false;
        started_ = true;
        from = at;
    }
    if (fd_ < 0 || !started_)
        return true; // waiting for a PAT
    if (whole > from && !write_all(fd_, ts.data() + from, whole - from, error)) {
        close();
        return false;
    }
    return true;
}

std::vector<AircheckPiece> AircheckRing::pieces() const {
    std::vector<AircheckPiece> out;
    std::error_code ec;
    for (fs::directory_iterator it(dir_, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        AircheckPiece p;
        if (!aircheck_parse(name, &p.start))
            continue;
        struct stat st {};
        if (::lstat(it->path().c_str(), &st) != 0 || !S_ISREG(st.st_mode))
            continue;
        p.path = it->path().string();
        p.end = std::max<std::int64_t>(p.start, static_cast<std::int64_t>(st.st_mtime));
        p.bytes = static_cast<std::uint64_t>(st.st_size);
        p.open = p.path == open_path_;
        out.push_back(std::move(p));
    }
    std::sort(out.begin(), out.end(), [](const AircheckPiece& a, const AircheckPiece& b) { return a.start < b.start; });
    return out;
}

std::uint64_t AircheckRing::disk_free() const {
    struct statvfs v {};
    if (::statvfs(dir_.c_str(), &v) != 0)
        return 0;
    return static_cast<std::uint64_t>(v.f_bavail) * v.f_frsize;
}

std::size_t AircheckRing::prune(std::int64_t now, std::size_t* for_space) {
    std::vector<AircheckPiece> all = pieces();
    std::size_t gone = 0, space = 0;
    std::uint64_t total = 0;
    for (const auto& p : all)
        total += p.bytes;
    const std::int64_t oldest_kept = now - std::int64_t(keep_h_) * 3600;
    auto drop = [&](std::size_t i) {
        std::error_code ec;
        if (fs::remove(all[i].path, ec)) {
            total -= std::min(total, all[i].bytes);
            ++gone;
            return true;
        }
        return false;
    };
    std::size_t i = 0;
    for (; i < all.size(); ++i) {
        if (all[i].open || all[i].end >= oldest_kept)
            break;
        (void)drop(i);
    }
    // Then size and free space, oldest first, never the piece being written.
    const bool watch_free = min_free_ > 0;
    for (; i < all.size(); ++i) {
        if (all[i].open)
            break;
        const bool over = max_bytes_ > 0 && total > max_bytes_;
        const bool short_of_space = watch_free && disk_free() < min_free_;
        if (!over && !short_of_space)
            break;
        if (drop(i))
            ++space;
    }
    if (for_space)
        *for_space = space;
    return gone;
}

bool AircheckRing::save(std::int64_t from, std::int64_t to, const std::string& dest, std::string* error) const {
    return join(pieces(), from, to, dest, error);
}

bool AircheckRing::join(const std::vector<AircheckPiece>& all, std::int64_t from, std::int64_t to,
                        const std::string& dest, std::string* error) {
    if (to <= from) {
        if (error)
            *error = "the end is before the start";
        return false;
    }
    std::vector<AircheckPiece> use;
    for (const auto& p : all)
        if (p.start < to && p.end > from)
            use.push_back(p);
    if (use.empty()) {
        if (error)
            *error = "the aircheck has nothing from that time";
        return false;
    }
    std::error_code ec;
    if (fs::exists(dest, ec)) {
        if (error)
            *error = fs::path(dest).filename().string() + " is already there";
        return false;
    }
    fs::create_directories(fs::path(dest).parent_path(), ec);
    const std::string part = dest + ".part";
    const int out = ::open(part.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0640);
    if (out < 0) {
        if (error)
            *error = std::string("can't write the clip: ") + std::strerror(errno);
        return false;
    }
    std::vector<std::uint8_t> buf(1 << 20);
    bool ok = true;
    for (const auto& p : use) {
        const int in = ::open(p.path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
        if (in < 0)
            continue; // pruned meanwhile
        // Whole packets only: the open piece may end mid-packet.
        std::uint64_t left = p.bytes / kPacket * kPacket;
        while (ok && left > 0) {
            const ssize_t r = ::read(in, buf.data(), std::min<std::uint64_t>(buf.size(), left));
            if (r < 0 && errno == EINTR)
                continue;
            if (r <= 0)
                break;
            left -= static_cast<std::uint64_t>(r);
            ok = write_all(out, buf.data(), static_cast<std::size_t>(r), error);
        }
        ::close(in);
        if (!ok)
            break;
    }
    if (ok && ::fsync(out) != 0) {
        ok = false;
        if (error)
            *error = std::strerror(errno);
    }
    ::close(out);
    if (ok) {
        fs::rename(part, dest, ec);
        if (ec) {
            ok = false;
            if (error)
                *error = ec.message();
        }
    }
    if (!ok)
        fs::remove(part, ec);
    return ok;
}

} // namespace playplay::console
