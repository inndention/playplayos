// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/edit/zip.hpp"

#include <zlib.h>

#include <algorithm>

namespace playplay::edit::zip {

namespace {

void put16(std::string& o, std::uint32_t v) {
    o += char(v & 0xFF);
    o += char((v >> 8) & 0xFF);
}
void put32(std::string& o, std::uint32_t v) {
    put16(o, v & 0xFFFF);
    put16(o, v >> 16);
}
std::uint32_t get16(std::string_view s, std::size_t at) {
    return std::uint32_t(std::uint8_t(s[at])) | std::uint32_t(std::uint8_t(s[at + 1])) << 8;
}
std::uint32_t get32(std::string_view s, std::size_t at) { return get16(s, at) | get16(s, at + 2) << 16; }

std::uint32_t crc(std::string_view d) {
    uLong c = crc32(0L, Z_NULL, 0);
    std::size_t at = 0;
    while (at < d.size()) {
        auto n = std::min<std::size_t>(d.size() - at, 1u << 30);
        c = crc32(c, reinterpret_cast<const Bytef*>(d.data() + at), uInt(n));
        at += n;
    }
    return std::uint32_t(c);
}

bool deflate_raw(std::string_view in, std::string& out) {
    z_stream z{};
    if (deflateInit2(&z, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY) != Z_OK) return false;
    out.resize(deflateBound(&z, uLong(in.size())) + 16);
    z.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(in.data()));
    z.avail_in = uInt(in.size());
    z.next_out = reinterpret_cast<Bytef*>(out.data());
    z.avail_out = uInt(out.size());
    int r = deflate(&z, Z_FINISH);
    out.resize(z.total_out);
    deflateEnd(&z);
    return r == Z_STREAM_END;
}

bool inflate_raw(std::string_view in, std::size_t size, std::string& out) {
    z_stream z{};
    if (inflateInit2(&z, -15) != Z_OK) return false;
    out.resize(size);
    z.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(in.data()));
    z.avail_in = uInt(in.size());
    z.next_out = reinterpret_cast<Bytef*>(out.data());
    z.avail_out = uInt(out.size());
    int r = inflate(&z, Z_FINISH);
    bool ok = r == Z_STREAM_END && z.total_out == size;
    inflateEnd(&z);
    return ok;
}

constexpr std::size_t kMaxEntry = std::size_t(1) << 31; // 2 GB, no ZIP64

} // namespace

std::string write(const std::vector<Entry>& entries) {
    std::string o, dir;
    std::uint32_t count = 0;
    for (const auto& e : entries) {
        std::string packed;
        std::uint16_t method = 8;
        if (!deflate_raw(e.data, packed) || packed.size() >= e.data.size()) {
            packed = e.data;
            method = 0;
        }
        std::uint32_t c = crc(e.data);
        auto offset = std::uint32_t(o.size());
        // local header
        put32(o, 0x04034b50);
        put16(o, 20);
        put16(o, 0x0800); // UTF-8 names
        put16(o, method);
        put16(o, 0);      // time
        put16(o, 0x5A21); // 2025-01-01
        put32(o, c);
        put32(o, std::uint32_t(packed.size()));
        put32(o, std::uint32_t(e.data.size()));
        put16(o, std::uint32_t(e.name.size()));
        put16(o, 0);
        o += e.name;
        o += packed;
        // central directory record
        put32(dir, 0x02014b50);
        put16(dir, 0x0314); // made by: unix, 2.0
        put16(dir, 20);
        put16(dir, 0x0800);
        put16(dir, method);
        put16(dir, 0);
        put16(dir, 0x5A21);
        put32(dir, c);
        put32(dir, std::uint32_t(packed.size()));
        put32(dir, std::uint32_t(e.data.size()));
        put16(dir, std::uint32_t(e.name.size()));
        put16(dir, 0);
        put16(dir, 0);
        put16(dir, 0);
        put16(dir, 0);
        put32(dir, 0100644u << 16);
        put32(dir, offset);
        dir += e.name;
        ++count;
    }
    auto dir_at = std::uint32_t(o.size());
    o += dir;
    put32(o, 0x06054b50);
    put16(o, 0);
    put16(o, 0);
    put16(o, count);
    put16(o, count);
    put32(o, std::uint32_t(dir.size()));
    put32(o, dir_at);
    put16(o, 0);
    return o;
}

std::optional<std::vector<Entry>> read(std::string_view z, std::string* error) {
    auto fail = [&](const char* why) -> std::optional<std::vector<Entry>> {
        if (error) *error = why;
        return std::nullopt;
    };
    if (z.size() < 22) return fail("not a ZIP file");
    // find the end of central directory record (the comment is at most 64 KB)
    std::size_t end = std::string_view::npos;
    std::size_t lowest = z.size() > 22 + 65535 ? z.size() - 22 - 65535 : 0;
    for (std::size_t at = z.size() - 22 + 1; at-- > lowest;) {
        if (get32(z, at) == 0x06054b50) {
            end = at;
            break;
        }
    }
    if (end == std::string_view::npos) return fail("not a ZIP file");
    std::uint32_t count = get16(z, end + 10);
    std::uint32_t dir_size = get32(z, end + 12);
    std::uint32_t dir_at = get32(z, end + 16);
    if (std::size_t(dir_at) + dir_size > end) return fail("ZIP directory out of range");
    std::vector<Entry> out;
    std::size_t at = dir_at;
    for (std::uint32_t k = 0; k < count; ++k) {
        if (at + 46 > end || get32(z, at) != 0x02014b50) return fail("ZIP directory damaged");
        std::uint32_t flags = get16(z, at + 8);
        std::uint32_t method = get16(z, at + 10);
        std::uint32_t c = get32(z, at + 16);
        std::uint32_t packed = get32(z, at + 20);
        std::uint32_t size = get32(z, at + 24);
        std::uint32_t nlen = get16(z, at + 28), xlen = get16(z, at + 30), clen = get16(z, at + 32);
        std::uint32_t local = get32(z, at + 42);
        if (at + 46 + nlen > end) return fail("ZIP directory damaged");
        Entry e;
        e.name = std::string(z.substr(at + 46, nlen));
        at += 46 + std::size_t(nlen) + xlen + clen;
        if (flags & 1) return fail("encrypted ZIP entries are not read");
        if (packed == 0xFFFFFFFF || size == 0xFFFFFFFF) return fail("ZIP64 is not read");
        if (size > kMaxEntry) return fail("ZIP entry too large");
        if (std::size_t(local) + 30 > z.size() || get32(z, local) != 0x04034b50) return fail("ZIP entry damaged");
        std::size_t data = std::size_t(local) + 30 + get16(z, local + 26) + get16(z, local + 28);
        if (data + packed > z.size()) return fail("ZIP entry cut short");
        std::string_view raw = z.substr(data, packed);
        if (method == 0) {
            if (packed != size) return fail("ZIP entry damaged");
            e.data = std::string(raw);
        } else if (method == 8) {
            if (!inflate_raw(raw, size, e.data)) return fail("ZIP entry won't unpack");
        } else {
            return fail("ZIP entry packed a way this can't read");
        }
        if (crc(e.data) != c) return fail("ZIP entry checksum wrong");
        out.push_back(std::move(e));
    }
    return out;
}

} // namespace playplay::edit::zip
