// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/edit/probe.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <fstream>
#include <vector>

namespace playplay::edit {

namespace {

std::uint32_t be32(const unsigned char* p) {
    return std::uint32_t(p[0]) << 24 | std::uint32_t(p[1]) << 16 | std::uint32_t(p[2]) << 8 | p[3];
}
std::uint64_t be64(const unsigned char* p) { return std::uint64_t(be32(p)) << 32 | be32(p + 4); }
std::uint32_t le32(const unsigned char* p) {
    return std::uint32_t(p[3]) << 24 | std::uint32_t(p[2]) << 16 | std::uint32_t(p[1]) << 8 | p[0];
}

std::string lower_ext(const std::string& name) {
    auto dot = name.rfind('.');
    auto slash = name.find_last_of("/\\");
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash))
        return {};
    std::string e = name.substr(dot + 1);
    for (auto& ch : e)
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return e;
}

/// Finds a box of `type` among the boxes in [from, to); its payload's
/// start and end. Large and to-the-end sizes are handled.
bool find_box(std::ifstream& f, std::uint64_t from, std::uint64_t to, const char* type, std::uint64_t& start,
              std::uint64_t& end) {
    std::uint64_t at = from;
    for (int guard = 0; at + 8 <= to && guard < 100000; ++guard) {
        unsigned char h[16];
        f.clear();
        f.seekg(static_cast<std::streamoff>(at));
        if (!f.read(reinterpret_cast<char*>(h), 8))
            return false;
        std::uint64_t size = be32(h), head = 8;
        if (size == 1) {
            if (!f.read(reinterpret_cast<char*>(h + 8), 8))
                return false;
            size = be64(h + 8);
            head = 16;
        } else if (size == 0) {
            size = to - at;
        }
        if (size < head || at + size > to)
            return false;
        if (std::memcmp(h + 4, type, 4) == 0) {
            start = at + head;
            end = at + size;
            return true;
        }
        at += size;
    }
    return false;
}

Probe probe_mp4(std::ifstream& f, std::uint64_t size) {
    Probe p;
    std::uint64_t ms = 0, me = 0, hs = 0, he = 0;
    if (!find_box(f, 0, size, "moov", ms, me) || !find_box(f, ms, me, "mvhd", hs, he) || he - hs < 20)
        return p;
    unsigned char b[32] = {};
    f.clear();
    f.seekg(static_cast<std::streamoff>(hs));
    if (!f.read(reinterpret_cast<char*>(b), static_cast<std::streamsize>(std::min<std::uint64_t>(32, he - hs))))
        return p;
    std::uint64_t scale = 0, dur = 0;
    if (b[0] == 1) {
        scale = be32(b + 20);
        dur = be64(b + 24);
    } else {
        scale = be32(b + 12);
        dur = be32(b + 16);
    }
    if (scale == 0 || dur == 0 || dur == 0xffffffffULL || dur == ~0ULL)
        return p;
    p.container = "mp4";
    p.length_ms = static_cast<std::int64_t>(dur * 1000 / scale);
    return p;
}

Probe probe_wav(std::ifstream& f, std::uint64_t size) {
    Probe p;
    std::uint64_t at = 12;
    std::uint32_t rate = 0;
    for (int guard = 0; at + 8 <= size && guard < 1000; ++guard) {
        unsigned char h[8];
        f.clear();
        f.seekg(static_cast<std::streamoff>(at));
        if (!f.read(reinterpret_cast<char*>(h), 8))
            return p;
        std::uint64_t len = le32(h + 4);
        if (std::memcmp(h, "fmt ", 4) == 0 && len >= 16) {
            unsigned char fmt[16];
            if (!f.read(reinterpret_cast<char*>(fmt), 16))
                return p;
            rate = le32(fmt + 8);
        } else if (std::memcmp(h, "data", 4) == 0) {
            if (rate == 0)
                return p;
            // A streamed file may say 0 or too much: use what is really there.
            std::uint64_t have = size - (at + 8);
            if (len == 0 || len > have)
                len = have;
            p.container = "wav";
            p.length_ms = static_cast<std::int64_t>(len * 1000 / rate);
            return p;
        }
        at += 8 + len + (len & 1);
    }
    return p;
}

/// The first (or last) clock reference in a stretch of transport stream.
bool find_pcr(const std::vector<unsigned char>& buf, bool last, int& pid, std::uint64_t& pcr) {
    // Line up on the 0x47 sync bytes.
    std::size_t start = 0;
    while (start < 188 && start + 3 * 188 < buf.size() &&
           !(buf[start] == 0x47 && buf[start + 188] == 0x47 && buf[start + 376] == 0x47))
        ++start;
    bool found = false;
    for (std::size_t i = start; i + 188 <= buf.size(); i += 188) {
        const unsigned char* t = buf.data() + i;
        if (t[0] != 0x47)
            break;
        int this_pid = (t[1] & 0x1f) << 8 | t[2];
        bool adapt = (t[3] & 0x20) != 0;
        if (!adapt || t[4] < 7 || (t[5] & 0x10) == 0)
            continue;
        if (pid >= 0 && this_pid != pid)
            continue;
        std::uint64_t base = std::uint64_t(t[6]) << 25 | std::uint64_t(t[7]) << 17 | std::uint64_t(t[8]) << 9 |
                             std::uint64_t(t[9]) << 1 | std::uint64_t(t[10]) >> 7;
        std::uint64_t ext = std::uint64_t(t[10] & 1) << 8 | t[11];
        pcr = base * 300 + ext;
        pid = this_pid;
        found = true;
        if (!last)
            return true;
    }
    return found;
}

Probe probe_ts(std::ifstream& f, std::uint64_t size) {
    Probe p;
    const std::size_t span = 4u << 20;
    std::vector<unsigned char> head(static_cast<std::size_t>(std::min<std::uint64_t>(size, span)));
    f.clear();
    f.seekg(0);
    if (!f.read(reinterpret_cast<char*>(head.data()), static_cast<std::streamsize>(head.size())))
        return p;
    int pid = -1;
    std::uint64_t first = 0, last = 0;
    if (!find_pcr(head, false, pid, first))
        return p;
    std::uint64_t from = size > span ? size - span : 0;
    from -= from % 188;
    std::vector<unsigned char> tail(static_cast<std::size_t>(size - from));
    f.clear();
    f.seekg(static_cast<std::streamoff>(from));
    if (!f.read(reinterpret_cast<char*>(tail.data()), static_cast<std::streamsize>(tail.size())))
        return p;
    if (!find_pcr(tail, true, pid, last) || last <= first)
        return p;
    p.container = "ts";
    p.length_ms = static_cast<std::int64_t>((last - first) / 27000);
    return p;
}

} // namespace

Probe probe_media(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f)
        return {};
    f.seekg(0, std::ios::end);
    auto end = f.tellg();
    if (end <= 0)
        return {};
    auto size = static_cast<std::uint64_t>(end);
    unsigned char h[12] = {};
    f.seekg(0);
    f.read(reinterpret_cast<char*>(h), 12);
    if (size >= 12 && std::memcmp(h, "RIFF", 4) == 0 && std::memcmp(h + 8, "WAVE", 4) == 0)
        return probe_wav(f, size);
    if (size >= 8 && (std::memcmp(h + 4, "ftyp", 4) == 0 || std::memcmp(h + 4, "moov", 4) == 0 ||
                      std::memcmp(h + 4, "mdat", 4) == 0 || std::memcmp(h + 4, "wide", 4) == 0 ||
                      std::memcmp(h + 4, "free", 4) == 0))
        return probe_mp4(f, size);
    if (size >= 188 * 3 && (h[0] == 0x47 || lower_ext(path) == "ts" || lower_ext(path) == "mts" ||
                            lower_ext(path) == "m2ts"))
        return probe_ts(f, size);
    return {};
}

std::string media_kind(const std::string& name) {
    static const std::array<const char*, 14> video = {"mp4", "m4v", "mov", "mkv", "webm", "ts", "mts",
                                                      "m2ts", "mxf", "mpg", "mpeg", "m2v", "avi", "wmv"};
    static const std::array<const char*, 8> audio = {"wav", "mp3", "aac", "m4a", "flac", "ogg", "opus", "ac3"};
    static const std::array<const char*, 8> image = {"png", "jpg", "jpeg", "bmp", "gif", "webp", "tga", "svg"};
    static const std::array<const char*, 7> textual = {"txt", "srt", "vtt", "json", "md", "csv", "xml"};
    const std::string e = lower_ext(name);
    auto in = [&](const auto& list) { return std::any_of(list.begin(), list.end(), [&](const char* x) { return e == x; }); };
    if (in(video))
        return "video";
    if (in(audio))
        return "audio";
    if (in(image))
        return "image";
    if (in(textual))
        return "text";
    if (e == "starproj")
        return "project";
    return "other";
}

} // namespace playplay::edit
