// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/atsc/psip.hpp"

#include <algorithm>
#include <array>

namespace playplay::atsc {

namespace {

constexpr std::array<std::uint32_t, 256> make_crc_table() {
    std::array<std::uint32_t, 256> t{};
    for (std::uint32_t i = 0; i < 256; ++i) {
        std::uint32_t c = i << 24;
        for (int k = 0; k < 8; ++k)
            c = (c & 0x80000000u) ? (c << 1) ^ 0x04C11DB7u : c << 1;
        t[i] = c;
    }
    return t;
}
constexpr auto kCrc = make_crc_table();

void u8(Bytes& b, unsigned v) { b.push_back(static_cast<std::uint8_t>(v)); }
void u16(Bytes& b, unsigned v) {
    u8(b, v >> 8);
    u8(b, v);
}
void u24(Bytes& b, std::uint32_t v) {
    u8(b, v >> 16);
    u8(b, v >> 8);
    u8(b, v);
}
void u32(Bytes& b, std::uint32_t v) {
    u16(b, v >> 16);
    u16(b, v & 0xFFFF);
}

/// Starts a long-form section; finish() fills in the length and CRC.
Bytes start(std::uint8_t table_id, std::uint16_t ext, std::uint8_t version, bool private_bit) {
    Bytes b;
    u8(b, table_id);
    u16(b, 0); // section_syntax_indicator, private_indicator, reserved, length: set later
    u16(b, ext);
    u8(b, 0xC0u | ((version & 0x1Fu) << 1) | 1u); // reserved, version, current_next
    u8(b, 0);                                     // section_number
    u8(b, 0);                                     // last_section_number
    b[1] = private_bit ? 0xF0 : 0xB0;
    return b;
}

Bytes finish(Bytes b) {
    const std::size_t len = b.size() - 3 + 4; // after the length field, with the CRC
    b[1] = static_cast<std::uint8_t>((b[1] & 0xF0u) | ((len >> 8) & 0x0Fu));
    b[2] = static_cast<std::uint8_t>(len);
    u32(b, crc32_mpeg(b));
    return b;
}

std::uint32_t lang_code(const std::string& lang) {
    std::string l = lang;
    l.resize(3, ' ');
    return (std::uint32_t(std::uint8_t(l[0])) << 16) | (std::uint32_t(std::uint8_t(l[1])) << 8) | std::uint8_t(l[2]);
}

/// A/65 multiple_string_structure: one string, one uncompressed Latin-1 segment.
void mss(Bytes& b, const std::string& utf8, const std::string& lang = "eng", std::size_t max = 240) {
    std::string t = to_latin1(utf8);
    if (t.size() > max)
        t.resize(max);
    u8(b, 1);
    u24(b, lang_code(lang));
    u8(b, 1);    // number_segments
    u8(b, 0x00); // compression_type: none
    u8(b, 0x00); // mode: Latin-1 range of Unicode
    u8(b, static_cast<unsigned>(t.size()));
    b.insert(b.end(), t.begin(), t.end());
}

/// AC-3 bit_rate_code for an exact rate (A/52 Table A4.3).
unsigned ac3_rate_code(unsigned kbps) {
    static constexpr unsigned rates[] = {32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384, 448, 512, 576, 640};
    for (unsigned i = 0; i < std::size(rates); ++i)
        if (rates[i] == kbps)
            return i;
    return 10; // 192
}

/// Caption service descriptor (A/65 6.9.2): one CEA-708 service 1, English.
void caption_descriptor(Bytes& b) {
    u8(b, 0x86);
    u8(b, 7);
    u8(b, 0xE0 | 1);          // reserved, number_of_services
    u24(b, lang_code("eng")); // language
    u8(b, 0x80 | 0x40 | 1);   // digital_cc, reserved, caption_service_number 1
    u16(b, 0x3FFF);           // easy_reader 0, wide_aspect_ratio 0, reserved
}

} // namespace

std::uint32_t crc32_mpeg(std::span<const std::uint8_t> bytes) noexcept {
    std::uint32_t c = 0xFFFFFFFFu;
    for (const std::uint8_t v : bytes)
        c = (c << 8) ^ kCrc[((c >> 24) ^ v) & 0xFFu];
    return c;
}

bool section_crc_ok(std::span<const std::uint8_t> s) noexcept {
    if (s.size() < 3)
        return false;
    const std::size_t len = 3 + (((s[1] & 0x0Fu) << 8) | s[2]);
    return len <= s.size() && len >= 7 && crc32_mpeg(s.first(len)) == 0;
}

std::string to_latin1(const std::string& utf8) {
    std::string out;
    for (std::size_t i = 0; i < utf8.size();) {
        const auto c = static_cast<unsigned char>(utf8[i]);
        unsigned cp = 0;
        std::size_t n = 1;
        if (c < 0x80) {
            cp = c;
        } else if ((c & 0xE0) == 0xC0 && i + 1 < utf8.size()) {
            cp = ((c & 0x1Fu) << 6) | (static_cast<unsigned char>(utf8[i + 1]) & 0x3Fu);
            n = 2;
        } else {
            cp = '?';
            n = (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 1;
        }
        out.push_back(cp <= 0xFF && (cp >= 0x20 || cp == '\n') ? static_cast<char>(cp) : '?');
        i += n;
    }
    return out;
}

Bytes make_pat(std::uint16_t tsid, std::span<const Channel> channels, std::uint8_t version) {
    Bytes b = start(kTidPat, tsid, version, false);
    for (const Channel& ch : channels) {
        u16(b, ch.program_number);
        u16(b, 0xE000u | ch.pmt_pid);
    }
    return finish(std::move(b));
}

Bytes make_pmt(const Channel& ch, std::uint8_t version) {
    Bytes b = start(kTidPmt, ch.program_number, version, false);
    u16(b, 0xE000u | ch.pcr_pid);
    // Program info: the caption service descriptor (A/65 allows it in the PMT).
    Bytes info;
    if (ch.captions)
        caption_descriptor(info);
    u16(b, 0xF000u | static_cast<unsigned>(info.size()));
    b.insert(b.end(), info.begin(), info.end());

    u8(b, kStreamMpeg2Video);
    u16(b, 0xE000u | ch.video_pid);
    u16(b, 0xF000u);

    for (const AudioStream& a : ch.audio) {
        Bytes d;
        // AC-3 audio descriptor (A/52 Annex A): 48 kHz, bsid 8, exact rate.
        u8(d, 0x81);
        u8(d, 4);
        u8(d, (0u << 5) | 8u);                     // sample_rate_code 48 kHz, bsid 8
        u8(d, (ac3_rate_code(a.kbps) << 2) | 0u);  // bit_rate_code, surround_mode
        const unsigned acmod = a.channels >= 6 ? 7u : 2u;
        u8(d, (0u << 5) | ((acmod & 0xFu) << 1) | 1u); // bsmod main, num_channels, full_svc
        u8(d, 0);                                       // langcod (the ISO 639 descriptor names it)
        // ISO 639 language descriptor.
        u8(d, 0x0A);
        u8(d, 4);
        u24(d, lang_code(a.language));
        u8(d, 0); // undefined audio type
        u8(b, kStreamAc3);
        u16(b, 0xE000u | a.pid);
        u16(b, 0xF000u | static_cast<unsigned>(d.size()));
        b.insert(b.end(), d.begin(), d.end());
    }
    return finish(std::move(b));
}

Bytes make_mgt(std::uint32_t tvct_bytes, std::uint8_t tvct_version, std::span<const std::uint32_t> eit_bytes,
               std::uint8_t eit_version, std::uint8_t version) {
    Bytes b = start(kTidMgt, 0x0000, version, true);
    u8(b, 0); // protocol_version
    u16(b, static_cast<unsigned>(1 + eit_bytes.size()));
    auto entry = [&](unsigned type, unsigned pid, std::uint32_t bytes, std::uint8_t ver) {
        u16(b, type);
        u16(b, 0xE000u | pid);
        u8(b, 0xE0u | (ver & 0x1Fu));
        u32(b, bytes);
        u16(b, 0xF000u); // no descriptors
    };
    entry(0x0000, kPsipPid, tvct_bytes, tvct_version); // terrestrial VCT, current
    for (std::size_t k = 0; k < eit_bytes.size(); ++k)
        entry(0x0100u + static_cast<unsigned>(k), kEitPidBase + static_cast<unsigned>(k), eit_bytes[k], eit_version);
    u16(b, 0xF000u);
    return finish(std::move(b));
}

Bytes make_tvct(std::uint16_t tsid, std::span<const Channel> channels, std::uint8_t version) {
    Bytes b = start(kTidTvct, tsid, version, true);
    u8(b, 0); // protocol_version
    u8(b, static_cast<unsigned>(channels.size()));
    for (const Channel& ch : channels) {
        // short_name: seven UTF-16 code units, zero padded.
        const std::string name = to_latin1(ch.short_name);
        for (std::size_t i = 0; i < 7; ++i)
            u16(b, i < name.size() ? static_cast<unsigned char>(name[i]) : 0u);
        u24(b, 0xF00000u | ((ch.major & 0x3FFu) << 10) | (ch.minor & 0x3FFu));
        u8(b, 0x04);       // modulation_mode: 8-VSB
        u32(b, 0);         // carrier_frequency (deprecated, zero)
        u16(b, tsid);      // channel_TSID
        u16(b, ch.program_number);
        // ETM_location 0, access_controlled 0, hidden 0, reserved 11, hide_guide 0, reserved 111, service_type 2 (ATSC TV)
        u16(b, (0u << 14) | (0u << 13) | (0u << 12) | (3u << 10) | (0u << 9) | (7u << 6) | 0x02u);
        u16(b, ch.source_id);
        // Service location descriptor (A/65 6.9.5): what the program carries.
        Bytes d;
        u8(d, 0xA1);
        const std::size_t n = 1 + ch.audio.size();
        u8(d, static_cast<unsigned>(3 + 6 * n));
        u16(d, 0xE000u | ch.pcr_pid);
        u8(d, static_cast<unsigned>(n));
        u8(d, kStreamMpeg2Video);
        u16(d, 0xE000u | ch.video_pid);
        u24(d, 0);
        for (const AudioStream& a : ch.audio) {
            u8(d, kStreamAc3);
            u16(d, 0xE000u | a.pid);
            u24(d, lang_code(a.language));
        }
        u16(b, 0xFC00u | static_cast<unsigned>(d.size()));
        b.insert(b.end(), d.begin(), d.end());
    }
    u16(b, 0xFC00u); // no additional descriptors
    return finish(std::move(b));
}

Bytes make_stt(std::int64_t unix_utc) {
    Bytes b = start(kTidStt, 0x0000, 0, true);
    u8(b, 0); // protocol_version
    u32(b, gps_seconds(unix_utc));
    u8(b, kGpsUtcOffset);
    u16(b, 0x6000u); // DS_status 0, reserved 11, DS_day 0, DS_hour 0
    return finish(std::move(b));
}

Bytes make_eit(const Channel& ch, std::span<const Event> events, std::uint8_t version) {
    Bytes b = start(kTidEit, ch.source_id, version, true);
    u8(b, 0); // protocol_version
    const std::size_t count = std::min<std::size_t>(events.size(), 32);
    u8(b, static_cast<unsigned>(count));
    for (std::size_t i = 0; i < count; ++i) {
        const Event& e = events[i];
        u16(b, 0xC000u | (e.event_id & 0x3FFFu));
        u32(b, gps_seconds(e.start_utc));
        u24(b, 0xC00000u | (0u << 20) | (std::min<std::uint32_t>(e.seconds, 0xFFFFFu)));
        Bytes title;
        mss(title, e.title, "eng", 120);
        u8(b, static_cast<unsigned>(title.size()));
        b.insert(b.end(), title.begin(), title.end());
        Bytes d;
        if (ch.captions)
            caption_descriptor(d);
        u16(b, 0xF000u | static_cast<unsigned>(d.size()));
        b.insert(b.end(), d.begin(), d.end());
    }
    return finish(std::move(b));
}

void packetize_section(std::uint16_t pid, std::span<const std::uint8_t> section, std::uint8_t& cc, Bytes& out) {
    std::size_t at = 0;
    bool first = true;
    while (at < section.size() || first) {
        const std::size_t base = out.size();
        out.resize(base + 188, 0xFF);
        std::uint8_t* p = out.data() + base;
        p[0] = 0x47;
        p[1] = static_cast<std::uint8_t>((first ? 0x40u : 0u) | ((pid >> 8) & 0x1Fu));
        p[2] = static_cast<std::uint8_t>(pid);
        p[3] = static_cast<std::uint8_t>(0x10u | (cc & 0x0Fu));
        cc = static_cast<std::uint8_t>((cc + 1) & 0x0F);
        std::size_t o = 4;
        if (first)
            p[o++] = 0; // pointer_field
        const std::size_t n = std::min(section.size() - at, 188 - o);
        std::copy_n(section.data() + at, n, p + o);
        at += n;
        first = false;
    }
}

} // namespace playplay::atsc
