// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/cast/ts.hpp"

#include <algorithm>
#include <array>

namespace playplay::cast {

std::uint32_t crc32_mpeg(std::span<const std::uint8_t> bytes) noexcept {
    std::uint32_t crc = 0xFFFFFFFFu;
    for (std::uint8_t b : bytes) {
        crc ^= static_cast<std::uint32_t>(b) << 24;
        for (int i = 0; i < 8; ++i)
            crc = (crc & 0x80000000u) ? (crc << 1) ^ 0x04C11DB7u : crc << 1;
    }
    return crc;
}

namespace {

void put_crc(std::vector<std::uint8_t>& s) {
    const std::uint32_t c = crc32_mpeg(s);
    for (int i = 3; i >= 0; --i)
        s.push_back(static_cast<std::uint8_t>(c >> (8 * i)));
}

void put_timestamp(std::uint8_t* p, std::uint8_t marker, std::int64_t t) {
    const std::uint64_t v = static_cast<std::uint64_t>(t) & 0x1FFFFFFFFull;
    p[0] = static_cast<std::uint8_t>((marker << 4) | (((v >> 30) & 0x07) << 1) | 1);
    p[1] = static_cast<std::uint8_t>(v >> 22);
    p[2] = static_cast<std::uint8_t>((((v >> 15) & 0x7F) << 1) | 1);
    p[3] = static_cast<std::uint8_t>(v >> 7);
    p[4] = static_cast<std::uint8_t>(((v & 0x7F) << 1) | 1);
}

} // namespace

std::uint8_t TsMuxer::cc(std::uint16_t pid) noexcept {
    std::uint8_t& c = pid == 0 ? cc_pat_ : pid == kPmtPid ? cc_pmt_ : cc_vid_;
    const std::uint8_t now = c;
    c = static_cast<std::uint8_t>((c + 1) & 0x0F);
    return now;
}

void TsMuxer::section_packet(std::uint16_t pid, std::span<const std::uint8_t> section,
                             std::vector<std::uint8_t>& out) {
    std::array<std::uint8_t, 188> p;
    p.fill(0xFF);
    p[0] = 0x47;
    p[1] = static_cast<std::uint8_t>(0x40 | (pid >> 8)); // payload unit start
    p[2] = static_cast<std::uint8_t>(pid);
    p[3] = static_cast<std::uint8_t>(0x10 | cc(pid));
    p[4] = 0; // pointer field
    std::copy(section.begin(), section.end(), p.begin() + 5);
    out.insert(out.end(), p.begin(), p.end());
}

void TsMuxer::write_tables(std::vector<std::uint8_t>& out) {
    std::vector<std::uint8_t> pat = {0x00, 0xB0, 0x0D, 0x00, 0x01, 0xC1, 0x00, 0x00,
                                     0x00, 0x01, static_cast<std::uint8_t>(0xE0 | (kPmtPid >> 8)),
                                     static_cast<std::uint8_t>(kPmtPid)};
    put_crc(pat);
    section_packet(0, pat, out);
    std::vector<std::uint8_t> pmt = {0x02, 0xB0, 0x12, 0x00, 0x01, 0xC1, 0x00, 0x00,
                                     static_cast<std::uint8_t>(0xE0 | (kVideoPid >> 8)),
                                     static_cast<std::uint8_t>(kVideoPid), 0xF0, 0x00, type_,
                                     static_cast<std::uint8_t>(0xE0 | (kVideoPid >> 8)),
                                     static_cast<std::uint8_t>(kVideoPid), 0xF0, 0x00};
    put_crc(pmt);
    section_packet(kPmtPid, pmt, out);
}

void TsMuxer::write(std::span<const std::uint8_t> au, std::int64_t pts90k, bool key,
                    std::vector<std::uint8_t>& out) {
    if (key)
        write_tables(out);
    // PES header: video stream 0xE0, unbounded length, PTS only.
    std::array<std::uint8_t, 14> pes{0x00, 0x00, 0x01, 0xE0, 0x00, 0x00, 0x80, 0x80, 0x05};
    put_timestamp(pes.data() + 9, 0x2, pts90k);

    std::size_t pos = 0;
    bool first = true;
    const std::size_t total = pes.size() + au.size();
    while (pos < total) {
        std::array<std::uint8_t, 188> p;
        p[0] = 0x47;
        p[1] = static_cast<std::uint8_t>((first ? 0x40 : 0) | (kVideoPid >> 8));
        p[2] = static_cast<std::uint8_t>(kVideoPid);
        // Adaptation field bytes in all (its length byte included): 8 on the
        // first packet for the PCR, then none until the last packet, which is
        // stuffed so the access unit ends exactly with it.
        const std::size_t min_af = first ? 8 : 0;
        const std::size_t left = total - pos;
        std::size_t n = 184 - min_af;
        std::size_t af = min_af;
        if (left < n) {
            n = left;
            af = 184 - n;
        }
        p[3] = static_cast<std::uint8_t>((af ? 0x30 : 0x10) | cc(kVideoPid));
        if (af) {
            p[4] = static_cast<std::uint8_t>(af - 1);
            std::size_t a = 5;
            if (af > 1) {
                if (first) {
                    p[a++] = static_cast<std::uint8_t>(0x10 | (key ? 0x40 : 0)); // PCR, random access
                    // PCR base (33 bits), 6 reserved, extension 0; a little behind the PTS.
                    const std::uint64_t base =
                        static_cast<std::uint64_t>(std::max<std::int64_t>(0, pts90k - 9000)) & 0x1FFFFFFFFull;
                    p[a++] = static_cast<std::uint8_t>(base >> 25);
                    p[a++] = static_cast<std::uint8_t>(base >> 17);
                    p[a++] = static_cast<std::uint8_t>(base >> 9);
                    p[a++] = static_cast<std::uint8_t>(base >> 1);
                    p[a++] = static_cast<std::uint8_t>(((base & 1) << 7) | 0x7E);
                    p[a++] = 0x00;
                } else {
                    p[a++] = 0x00; // no flags
                }
                while (a < 4 + af)
                    p[a++] = 0xFF;
            }
        }
        const std::size_t head = 4 + af;
        for (std::size_t i = 0; i < n; ++i, ++pos)
            p[head + i] = pos < pes.size() ? pes[pos] : au[pos - pes.size()];
        out.insert(out.end(), p.begin(), p.end());
        first = false;
    }
}

} // namespace playplay::cast
