// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The ATSC tables and multiplexer, checked the way a receiver and an analyser
// would read them: section CRCs and fields, then ten seconds of mux output
// for constant rate, continuity, a steady clock, table repetition rates,
// nothing late and every picture and audio frame delivered intact. Pass a
// path to also write the stream, for an analyser such as TSDuck.
#include "check.hpp"
#include "playplay/atsc/mux.hpp"
#include "playplay/atsc/psip.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

using namespace playplay;
using namespace playplay::atsc;

namespace {

unsigned be16(const std::uint8_t* p) { return (unsigned(p[0]) << 8) | p[1]; }
std::uint32_t be32(const std::uint8_t* p) { return (std::uint32_t(be16(p)) << 16) | be16(p + 2); }
unsigned section_length(const Bytes& s) { return ((s[1] & 0x0Fu) << 8) | s[2]; }

Channel sample_channel() {
    Channel ch;
    ch.program_number = 3;
    ch.source_id = 7;
    ch.major = 23;
    ch.minor = 1;
    ch.short_name = "PLAYTV";
    ch.pmt_pid = 0x30;
    ch.pcr_pid = ch.video_pid = 0x31;
    ch.audio.push_back({0x34, "eng", 2, 192});
    ch.audio.push_back({0x35, "spa", 2, 128});
    return ch;
}

void test_crc() {
    const std::string v = "123456789";
    CHECK_EQ(crc32_mpeg({reinterpret_cast<const std::uint8_t*>(v.data()), v.size()}), 0x0376E6E7u);
}

void test_tables() {
    const Channel ch = sample_channel();
    const std::vector<Channel> chs{ch};

    const Bytes pat = make_pat(0x0BAD, chs);
    CHECK(section_crc_ok(pat));
    CHECK_EQ(pat[0], kTidPat);
    CHECK_EQ(be16(&pat[3]), 0x0BADu);
    CHECK_EQ(be16(&pat[8]), 3u);
    CHECK_EQ(be16(&pat[10]) & 0x1FFFu, 0x30u);

    const Bytes pmt = make_pmt(ch);
    CHECK(section_crc_ok(pmt));
    CHECK_EQ(pmt[0], kTidPmt);
    CHECK_EQ(be16(&pmt[8]) & 0x1FFFu, 0x31u);
    {
        const unsigned info = be16(&pmt[10]) & 0x0FFFu;
        CHECK_EQ(info, 9u);          // caption service descriptor
        CHECK_EQ(pmt[12], 0x86);
        std::size_t o = 12 + info;
        const std::size_t end = 3 + section_length(pmt) - 4;
        std::vector<std::pair<unsigned, unsigned>> es;
        while (o + 5 <= end) {
            es.emplace_back(pmt[o], be16(&pmt[o + 1]) & 0x1FFFu);
            o += 5 + (be16(&pmt[o + 3]) & 0x0FFFu);
        }
        CHECK_EQ(o, end);
        CHECK_EQ(es.size(), 3u);
        CHECK(es.size() == 3 && es[0] == std::make_pair(0x02u, 0x31u));
        CHECK(es.size() == 3 && es[1] == std::make_pair(0x81u, 0x34u));
        CHECK(es.size() == 3 && es[2] == std::make_pair(0x81u, 0x35u));
    }

    const Bytes tvct = make_tvct(0x0BAD, chs);
    CHECK(section_crc_ok(tvct));
    CHECK_EQ(tvct[0], kTidTvct);
    CHECK_EQ(tvct[9], 1u); // num_channels_in_section
    {
        const std::uint8_t* c = &tvct[10];
        std::string name;
        for (int i = 0; i < 7; ++i)
            if (const unsigned u = be16(c + 2 * i))
                name.push_back(static_cast<char>(u));
        CHECK(name == "PLAYTV");
        const std::uint32_t mm = (std::uint32_t(c[14]) << 16) | (std::uint32_t(c[15]) << 8) | c[16];
        CHECK_EQ((mm >> 10) & 0x3FFu, 23u);
        CHECK_EQ(mm & 0x3FFu, 1u);
        CHECK_EQ(c[17], 0x04);                 // 8-VSB
        CHECK_EQ(be16(c + 24), 3u);            // program_number
        CHECK_EQ(be16(c + 26) & 0x3Fu, 0x02u); // ATSC digital TV
        CHECK_EQ(be16(c + 28), 7u);            // source_id
        CHECK_EQ(c[32], 0xA1);                 // service location descriptor
    }

    const std::int64_t t = 1797000000; // a fixed UTC time
    const Bytes stt = make_stt(t);
    CHECK(section_crc_ok(stt));
    CHECK_EQ(stt[0], kTidStt);
    CHECK_EQ(be32(&stt[9]), std::uint32_t(t - 315964800 + 18));
    CHECK_EQ(stt[13], 18u);

    std::vector<Event> ev{{1, t, 1800, "Morning News"}, {2, t + 1800, 3600, "Caf\xC3\xA9 Talk"}};
    const Bytes eit = make_eit(ch, ev);
    CHECK(section_crc_ok(eit));
    CHECK_EQ(eit[0], kTidEit);
    CHECK_EQ(be16(&eit[3]), 7u); // source_id
    CHECK_EQ(eit[9], 2u);
    {
        const std::uint8_t* e = &eit[10];
        CHECK_EQ(be16(e) & 0x3FFFu, 1u);
        CHECK_EQ(be32(e + 2), std::uint32_t(t - 315964800 + 18));
        const std::uint32_t len = (std::uint32_t(e[6] & 0x0F) << 16) | be16(e + 7);
        CHECK_EQ(len, 1800u);
        const unsigned tl = e[9];
        const std::string title(reinterpret_cast<const char*>(e + 10 + 8), e[10 + 7]);
        CHECK(title == "Morning News");
        const std::uint8_t* e2 = e + 10 + tl + 2 + (be16(e + 10 + tl) & 0x0FFFu);
        const std::string t2(reinterpret_cast<const char*>(e2 + 10 + 8), e2[10 + 7]);
        CHECK(t2 == "Caf\xE9 Talk"); // Latin-1
    }

    const std::uint32_t eb[4] = {100, 200, 300, 400};
    const Bytes mgt = make_mgt(static_cast<std::uint32_t>(tvct.size()), 0, eb, 3, 3);
    CHECK(section_crc_ok(mgt));
    CHECK_EQ(mgt[0], kTidMgt);
    CHECK_EQ(be16(&mgt[9]), 5u);
    CHECK_EQ(be16(&mgt[11]), 0u);                           // TVCT
    CHECK_EQ(be16(&mgt[11 + 11]), 0x100u);                  // EIT-0
    CHECK_EQ(be16(&mgt[11 + 11 + 2]) & 0x1FFFu, 0x1D00u);
    CHECK_EQ(be32(&mgt[11 + 11 + 5]), 100u);

    // A section longer than one packet splits cleanly.
    std::vector<Event> many;
    for (int i = 0; i < 30; ++i)
        many.push_back({std::uint16_t(i), t + 600 * i, 600, "A longer programme title for the guide"});
    const Bytes big = make_eit(ch, many);
    CHECK(section_crc_ok(big));
    Bytes pk;
    std::uint8_t cc = 5;
    packetize_section(0x1D00, big, cc, pk);
    CHECK_EQ(pk.size() % 188, 0u);
    CHECK(pk.size() / 188 >= 2);
    CHECK_EQ(cc, std::uint8_t((5 + pk.size() / 188) & 15));
    Bytes back(pk.begin() + 5, pk.begin() + 188);
    for (std::size_t i = 188; i < pk.size(); i += 188)
        back.insert(back.end(), pk.begin() + std::ptrdiff_t(i + 4), pk.begin() + std::ptrdiff_t(i + 188));
    back.resize(big.size());
    CHECK(back == big);
}

struct TableSeen {
    std::int64_t last_slot = -1;
    std::int64_t max_gap_slots = 0;
    std::uint64_t count = 0;
};

struct PidInfo {
    int last_cc = -1;
    std::int64_t last_start_slot = -1;
    std::int64_t max_gap_slots = 0;
    std::uint64_t packets = 0;
    Bytes pes; ///< reassembly
    std::vector<Bytes> units;
    std::vector<std::int64_t> dts;
    std::vector<std::int64_t> arrive_27m; ///< PCR-time of the last packet of each unit
};

void test_mux(const char* out_path) {
    const Channel ch = sample_channel();
    MuxOptions o;
    o.tsid = 0x0BAD;
    o.channels = {ch};
    std::int64_t clock = 1797000000;
    o.utc_now = [&] { return clock; };
    AtscMux mux(o);
    const std::int64_t t0 = 1797000000;
    mux.set_events(0, {{1, t0 - 600, 1800, "Morning News"}, {2, t0 + 1200, 3600, "Talk"}, {3, t0 + 4 * 3600, 600, "Later"}});

    // 29.97 pictures a second of about 15 Mb/s video, with a larger key
    // picture every 15, and two AC-3 streams. Input arrives as an encoder
    // would hand it over, a little ahead of the mux.
    const double fps = 30000.0 / 1001.0;
    const int pictures = static_cast<int>(10 * fps);
    std::vector<std::vector<std::uint8_t>> sent_v, sent_a0;
    std::vector<std::uint8_t> ts;
    const std::size_t per_pic = mux.packets_for(1.0 / fps);
    int audio_n = 0;
    for (int i = 0; i < pictures; ++i) {
        const std::size_t sz = i % 15 == 0 ? 160000 : 55000;
        std::vector<std::uint8_t> pic(sz);
        for (std::size_t k = 0; k < sz; ++k)
            pic[k] = static_cast<std::uint8_t>(i * 7 + k * 13);
        pic[0] = pic[1] = 0;
        pic[2] = 1;
        const std::int64_t dts = 1000 + std::int64_t(i * 3003);
        mux.push_video(0, pic, dts + 3003, dts);
        sent_v.push_back(std::move(pic));
        while (audio_n * 2880 <= (i + 1) * 3003) {
            std::vector<std::uint8_t> a0(768), a1(512);
            for (std::size_t k = 0; k < a0.size(); ++k)
                a0[k] = static_cast<std::uint8_t>(audio_n + k);
            a0[0] = 0x0B;
            a0[1] = 0x77;
            mux.push_audio(0, 0, a0, 1000 + std::int64_t(audio_n) * 2880);
            mux.push_audio(0, 1, a1, 1000 + std::int64_t(audio_n) * 2880);
            sent_a0.push_back(std::move(a0));
            ++audio_n;
        }
        mux.produce(per_pic, ts);
        if (i % 30 == 0)
            ++clock;
    }
    mux.produce(mux.packets_for(1.0), ts); // drain
    if (out_path) {
        if (std::FILE* f = std::fopen(out_path, "wb")) {
            CHECK_EQ(std::fwrite(ts.data(), 1, ts.size(), f), ts.size());
            std::fclose(f);
        } else {
            std::fprintf(stderr, "cannot write %s\n", out_path);
            CHECK(false);
        }
    }

    const auto& st = mux.stats();
    CHECK_EQ(ts.size() % 188, 0u);
    CHECK_EQ(st.packets, ts.size() / 188);
    CHECK_EQ(st.late_packets, 0u);
    CHECK_EQ(st.dropped_packets, 0u);
    CHECK(st.null_packets > 0); // room left at this video rate

    // Exact rate: the PCR in each packet matches its position at 19.39 Mb/s.
    std::map<unsigned, PidInfo> pids;
    std::map<std::pair<unsigned, unsigned>, TableSeen> tables; // (pid, table id)
    std::uint32_t stt_gps = 0;
    std::int64_t last_pcr = -1, last_pcr_slot = -1, max_pcr_gap = 0;
    std::uint64_t pcr_errors = 0, cc_errors = 0;
    const std::size_t n = ts.size() / 188;
    for (std::size_t i = 0; i < n; ++i) {
        const std::uint8_t* p = ts.data() + i * 188;
        CHECK_EQ(p[0], 0x47);
        const unsigned pid = be16(p + 1) & 0x1FFFu;
        const bool pusi = p[1] & 0x40;
        const unsigned afc = (p[3] >> 4) & 3u, cc = p[3] & 15u;
        PidInfo& pi = pids[pid];
        ++pi.packets;
        if (pid != kNullPid) {
            if (pi.last_cc >= 0) {
                const unsigned want = (afc & 1) ? ((unsigned(pi.last_cc) + 1) & 15u) : unsigned(pi.last_cc);
                if (cc != want)
                    ++cc_errors;
            }
            pi.last_cc = int(cc);
        }
        std::size_t off = 4;
        if (afc & 2) {
            const unsigned afl = p[4];
            if (afl > 0 && (p[5] & 0x10)) {
                const std::int64_t base = (std::int64_t(be32(p + 6)) << 1) | (p[10] >> 7);
                const std::int64_t pcr = base * 300 + (((p[10] & 1) << 8) | p[11]);
                const std::int64_t want = std::int64_t((std::uint64_t(i) * 1504 * 27000000) / kAtscMuxRate) + 27000000;
                if (pcr != want)
                    ++pcr_errors;
                if (last_pcr >= 0)
                    max_pcr_gap = std::max(max_pcr_gap, pcr - last_pcr);
                last_pcr = pcr;
                last_pcr_slot = std::int64_t(i);
            }
            off = 5 + afl;
        }
        if (pusi)
            pi.max_gap_slots = std::max(pi.max_gap_slots, pi.last_start_slot < 0 ? 0 : std::int64_t(i) - pi.last_start_slot);
        if (pusi && pid >= 0x31 && pid <= 0x35 && !pi.pes.empty()) {
            pi.units.push_back(std::move(pi.pes));
            pi.pes.clear();
        }
        if (pusi)
            pi.last_start_slot = std::int64_t(i);
        if (pusi && (pid == kPsipPid || pid == kPatPid || pid == 0x30 || (pid >= kEitPidBase && pid < kEitPidBase + 4))) {
            const std::size_t at = off + 1 + p[off]; // past the pointer field
            if (at < 188) {
                const unsigned tid = p[at];
                TableSeen& ts_ = tables[{pid, tid}];
                if (ts_.last_slot >= 0)
                    ts_.max_gap_slots = std::max(ts_.max_gap_slots, std::int64_t(i) - ts_.last_slot);
                ts_.last_slot = std::int64_t(i);
                ++ts_.count;
                if (tid == kTidStt && at + 13 < 188)
                    stt_gps = be32(p + at + 9);
            }
        }
        if ((afc & 1) && pid >= 0x31 && pid <= 0x35) {
            pi.pes.insert(pi.pes.end(), p + off, p + 188);
            pi.arrive_27m.resize(pi.units.size() + 1);
            pi.arrive_27m.back() = std::int64_t((std::uint64_t(i) * 1504 * 27000000) / kAtscMuxRate) + 27000000;
        }
    }
    (void)last_pcr_slot;
    CHECK_EQ(cc_errors, 0u);
    CHECK_EQ(pcr_errors, 0u);
    CHECK(last_pcr >= 0);
    CHECK(max_pcr_gap <= 40 * 27000); // A/53: at most 100 ms

    // Table repetition, as a slot gap converted to milliseconds, for each
    // table on its own (MGT, TVCT and STT share a PID).
    auto ms = [](std::int64_t slots) { return double(slots) * 1504.0 * 1000.0 / double(kAtscMuxRate); };
    auto table_ms = [&](unsigned pid, unsigned tid) {
        const auto it = tables.find({pid, tid});
        return it == tables.end() || it->second.count < 2 ? 1e9 : ms(it->second.max_gap_slots);
    };
    CHECK(table_ms(kPatPid, kTidPat) <= 100.0);
    CHECK(table_ms(0x30, kTidPmt) <= 400.0);
    CHECK(table_ms(kPsipPid, kTidMgt) <= 150.0);
    CHECK(table_ms(kPsipPid, kTidTvct) <= 400.0);
    CHECK(table_ms(kPsipPid, kTidStt) <= 1000.0);
    CHECK(table_ms(kEitPidBase, kTidEit) <= 500.0);
    // The STT carries the time the mux was given, in GPS seconds.
    CHECK(stt_gps >= gps_seconds(1797000000) && stt_gps <= gps_seconds(1797000000 + 20));
    std::printf("table gaps ms: PAT %.1f PMT %.1f MGT %.1f TVCT %.1f STT %.1f EIT-0 %.1f\n", table_ms(kPatPid, kTidPat),
                table_ms(0x30, kTidPmt), table_ms(kPsipPid, kTidMgt), table_ms(kPsipPid, kTidTvct),
                table_ms(kPsipPid, kTidStt), table_ms(kEitPidBase, kTidEit));
    auto max_ms = [&](unsigned pid) { return ms(pids[pid].max_gap_slots); };
    CHECK(pids.count(kPatPid) && max_ms(kPatPid) <= 100.0);
    CHECK(pids.count(0x30) && max_ms(0x30) <= 400.0);
    CHECK(pids.count(kPsipPid) && max_ms(kPsipPid) <= 150.0);
    CHECK(pids.count(kEitPidBase) && max_ms(kEitPidBase) <= 500.0);
    for (unsigned k = 1; k < 4; ++k)
        CHECK(pids.count(kEitPidBase + k));
    std::printf("max gaps ms: PAT %.1f PMT %.1f PSIP %.1f EIT-0 %.1f, PCR %.1f ms, nulls %.1f%%\n", max_ms(kPatPid),
                max_ms(0x30), max_ms(kPsipPid), max_ms(kEitPidBase), double(max_pcr_gap) / 27000.0,
                100.0 * double(st.null_packets) / double(st.packets));

    // Video: every picture comes back intact and in time.
    PidInfo& v = pids[0x31];
    if (!v.pes.empty())
        v.units.push_back(std::move(v.pes));
    CHECK_EQ(v.units.size(), sent_v.size());
    std::size_t bad = 0, early = 0;
    for (std::size_t i = 0; i < std::min(v.units.size(), sent_v.size()); ++i) {
        const Bytes& u = v.units[i];
        if (u.size() < 19 || u[0] != 0 || u[1] != 0 || u[2] != 1 || u[3] != 0xE0 || (u[7] & 0xC0) != 0xC0) {
            ++bad;
            continue;
        }
        const std::size_t hl = 9u + u[8];
        if (u.size() - hl != sent_v[i].size() || !std::equal(sent_v[i].begin(), sent_v[i].end(), u.begin() + std::ptrdiff_t(hl)))
            ++bad;
        const std::uint8_t* d = &u[14];
        const std::int64_t dts = (std::int64_t((d[0] >> 1) & 7) << 30) | (std::int64_t(be16(d + 1) >> 1) << 15) | (be16(d + 3) >> 1);
        if (i < v.arrive_27m.size() && v.arrive_27m[i] > dts * 300)
            ++early; // arrived after its decode time
    }
    CHECK_EQ(bad, 0u);
    CHECK_EQ(early, 0u);

    // Audio: the first stream's frames, whole, with a PES length.
    PidInfo& a = pids[0x34];
    if (!a.pes.empty())
        a.units.push_back(std::move(a.pes));
    CHECK_EQ(a.units.size(), sent_a0.size());
    std::size_t abad = 0;
    for (std::size_t i = 0; i < std::min(a.units.size(), sent_a0.size()); ++i) {
        const Bytes& u = a.units[i];
        const std::size_t plen = be16(&u[4]);
        if (u[3] != 0xBD || plen != 3 + 5 + sent_a0[i].size() ||
            !std::equal(sent_a0[i].begin(), sent_a0[i].end(), u.begin() + 14))
            ++abad;
    }
    CHECK_EQ(abad, 0u);
    CHECK(pids[0x35].packets > 0);
}

} // namespace

int main(int argc, char** argv) {
    test_crc();
    test_tables();
    test_mux(argc > 1 ? argv[1] : nullptr);
    CHECK_DONE();
}
