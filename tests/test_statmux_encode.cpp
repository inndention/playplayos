// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Statmux end to end: three SD channels through x262 into one 19.39 Mb/s
// ATSC mux, the statmux moving each encoder's rate twice a second. One
// channel is a still picture, one moving bars, one fast-panning fine texture with grain (hard).
// Halfway the bars channel cuts to the hard pictures as well. The statmux
// must see the cut, move bits to it at once, share the pool between the two
// hard channels, keep the still one at its floor, send everything on time
// and never give out more than the pool. Pass a path to also write the stream for TSDuck.
#include "check.hpp"
#include "playplay/atsc/mux.hpp"
#include "playplay/atsc/statmux.hpp"
#include "playplay/core/frame_pool.hpp"
#include "playplay/encode/mpeg2.hpp"

#include <cstdio>
#include <ctime>
#include <memory>
#include <vector>

using namespace playplay;

namespace {

const core::FrameDesc kDesc{704, 480, core::PixelFormat::UYVY, core::ColourSpace::BT601, core::Transfer::SDR,
                            core::FieldOrder::TopFieldFirst, core::rates::ntsc_29_97};
constexpr std::int64_t kFrame90k = 3003;
constexpr std::int64_t kBase90k = 90000;
constexpr int kChannels = 3;

void paint(core::Frame& f, int kind, int n) {
    auto* p = reinterpret_cast<std::uint8_t*>(f.data);
    std::uint32_t seed = 0x9E3779B9u * static_cast<std::uint32_t>(n + 1);
    for (std::uint32_t y = 0; y < f.desc.height; ++y)
        for (std::uint32_t x = 0; x < f.desc.width / 2; ++x) {
            std::uint8_t* px = p + y * f.stride + 4 * x;
            if (kind == 0) { // still gradient
                px[0] = 128;
                px[1] = static_cast<std::uint8_t>(40 + y / 3);
                px[2] = 128;
                px[3] = px[1];
            } else if (kind == 1) { // moving bars
                const unsigned bar = ((x + static_cast<unsigned>(n) * 4) / 40) % 7;
                px[0] = static_cast<std::uint8_t>(64 + bar * 24);
                px[1] = static_cast<std::uint8_t>(40 + bar * 25);
                px[2] = static_cast<std::uint8_t>(200 - bar * 20);
                px[3] = px[1];
            } else { // fine texture panning fast, with grain: hard
                seed = seed * 1664525u + 1013904223u;
                const unsigned xx = x * 2 + static_cast<unsigned>(n) * 7, yy = y + static_cast<unsigned>(n) * 3;
                const int tex = ((xx * 13 + yy * 7) % 23) * 6 + ((xx ^ yy) & 7) * 4;
                const int grain = static_cast<int>((seed >> 27) & 15) - 8;
                px[0] = static_cast<std::uint8_t>(110 + ((xx / 9) % 5) * 8);
                px[1] = static_cast<std::uint8_t>(40 + tex + grain);
                px[2] = static_cast<std::uint8_t>(150 - ((yy / 7) % 5) * 8);
                px[3] = static_cast<std::uint8_t>(40 + tex - grain);
            }
        }
}

struct Sink final : encode::EsSink {
    atsc::AtscMux* mux = nullptr;
    atsc::Statmux* sm = nullptr;
    std::size_t ch = 0;
    std::uint64_t bytes = 0;
    std::uint64_t pictures = 0;
    void on_picture(std::span<const std::uint8_t> es, const encode::PictureInfo& info) noexcept override {
        mux->push_video(ch, es, kBase90k + info.index * kFrame90k, kBase90k + info.dts * kFrame90k);
        sm->picture(ch, info.type, info.bytes, info.qscale);
        bytes += info.bytes;
        ++pictures;
    }
};

} // namespace

int main(int argc, char** argv) {
    atsc::MuxOptions o;
    const char* names[kChannels] = {"STILL", "BARS", "DETAIL"};
    for (int c = 0; c < kChannels; ++c) {
        atsc::Channel ch;
        ch.program_number = static_cast<std::uint16_t>(c + 1);
        ch.source_id = static_cast<std::uint16_t>(c + 1);
        ch.major = 30;
        ch.minor = static_cast<std::uint16_t>(c + 1);
        ch.short_name = names[c];
        ch.pmt_pid = static_cast<std::uint16_t>(0x30 + 0x10 * c);
        ch.pcr_pid = ch.video_pid = static_cast<std::uint16_t>(0x31 + 0x10 * c);
        o.channels.push_back(ch);
    }
    atsc::AtscMux mux(o);
    const std::int64_t now = std::time(nullptr);
    for (int c = 0; c < kChannels; ++c)
        mux.set_events(std::size_t(c), {{1, now - 300, 1800, "Test Pattern"}});

    atsc::StatmuxConfig sc;
    sc.pool_kbps = atsc::statmux_pool_kbps(o.rate_bps, 0);
    // Encoders in constant-rate mode (rate = maxrate) follow a new rate
    // within a picture or two; x262's average-rate mode remembers the whole
    // run and takes seconds to catch up.
    sc.maxrate_headroom = 1.0;
    for (int c = 0; c < kChannels; ++c)
        sc.channels.push_back({names[c], 1500, 9000, 1.0, 0});
    CHECK(atsc::Statmux::check(sc).empty());
    atsc::Statmux sm(sc);

    std::vector<std::unique_ptr<encode::Mpeg2Encoder>> enc;
    std::vector<Sink> sinks(kChannels);
    std::string err;
    for (int c = 0; c < kChannels; ++c) {
        encode::Mpeg2Config cfg;
        cfg.input = kDesc;
        cfg.aspect = encode::Aspect::Dar16x9;
        cfg.bitrate_kbps = sm.rates()[std::size_t(c)].bitrate_kbps;
        cfg.vbv_maxrate_kbps = sm.rates()[std::size_t(c)].vbv_maxrate_kbps;
        cfg.peak_kbps = 9000;
        cfg.vbv_bufsize_kbit = 1835; // main level
        cfg.preset = "ultrafast";
        cfg.lookahead = 0;
        auto e = encode::Mpeg2Encoder::open(cfg, &err);
        CHECK(e != nullptr);
        if (!e) {
            std::fprintf(stderr, "open: %s\n", err.c_str());
            CHECK_DONE();
        }
        enc.push_back(std::move(e));
        sinks[std::size_t(c)].mux = &mux;
        sinks[std::size_t(c)].sm = &sm;
        sinks[std::size_t(c)].ch = std::size_t(c);
    }

    core::FramePool pool(kDesc, 4);
    std::vector<std::uint8_t> ts;
    const std::size_t per_frame = mux.packets_for(1001.0 / 30000.0);
    const int frames = 30 * 10;
    atsc::MuxStats last = mux.stats();
    int changes = 0;
    long long worst_total = 0;
    std::vector<std::uint64_t> tail_bytes(kChannels, 0);
    std::vector<int> rate_at_cut(kChannels, 0);
    for (int i = 0; i < frames; ++i) {
        for (int c = 0; c < kChannels; ++c) {
            core::FrameRef f = pool.acquire();
            // Halfway the bars channel cuts to hard pictures too.
            paint(*f, c == 1 && i >= frames / 2 ? 2 : c, i);
            f->index = i;
            CHECK(enc[std::size_t(c)]->encode(*f, sinks[std::size_t(c)]) >= 0);
        }
        mux.produce(per_frame, ts);
        if (i % 15 == 14) {
            const auto& st = mux.stats();
            sm.mux_report(st.packets - last.packets, st.null_packets - last.null_packets,
                          st.late_packets - last.late_packets);
            last = st;
            if (sm.step(15.0 * 1001.0 / 30000.0)) {
                ++changes;
                for (int c = 0; c < kChannels; ++c) {
                    const auto& r = sm.rates()[std::size_t(c)];
                    CHECK(enc[std::size_t(c)]->set_rate(r.bitrate_kbps, r.vbv_maxrate_kbps));
                }
            }
            worst_total = std::max<long long>(worst_total, sm.total_kbps());
        }
        if (i == frames / 2 - 1)
            for (int c = 0; c < kChannels; ++c)
                rate_at_cut[std::size_t(c)] = sm.rates()[std::size_t(c)].bitrate_kbps;
        if (i == frames - 61)
            for (int c = 0; c < kChannels; ++c)
                tail_bytes[std::size_t(c)] = sinks[std::size_t(c)].bytes;
    }
    for (int c = 0; c < kChannels; ++c)
        CHECK(enc[std::size_t(c)]->flush(sinks[std::size_t(c)]) >= 0);
    mux.produce(mux.packets_for(1.5), ts);

    const auto& st = mux.stats();
    std::printf("%s", sm.describe().c_str());
    std::printf("%llu packets, %.1f%% null, %llu late, %d rate changes\n", static_cast<unsigned long long>(st.packets),
                100.0 * double(st.null_packets) / double(st.packets), static_cast<unsigned long long>(st.late_packets),
                changes);
    for (int c = 0; c < kChannels; ++c) {
        const auto& s = sinks[std::size_t(c)];
        const double kbps = double(s.bytes - tail_bytes[std::size_t(c)]) * 8.0 / 2.0 / 1000.0;
        std::printf("%s: last two seconds %.0f kb/s against %d kb/s\n", names[c], kbps,
                    sm.rates()[std::size_t(c)].bitrate_kbps);
        CHECK_EQ(s.pictures, std::uint64_t(frames));
    }
    const auto& r = sm.rates();
    CHECK(rate_at_cut[2] > rate_at_cut[1]);
    CHECK(rate_at_cut[2] > rate_at_cut[0]);
    CHECK(sm.stats(1).scene_cuts >= 1);
    CHECK(r[1].bitrate_kbps > 2 * r[0].bitrate_kbps);
    CHECK(r[2].bitrate_kbps > 2 * r[0].bitrate_kbps);
    CHECK_EQ(r[0].bitrate_kbps, 1500);
    CHECK(sm.total_kbps() > sc.pool_kbps * 9 / 10); // both hard channels want more than there is
    CHECK(changes >= 2);
    CHECK(worst_total <= sc.pool_kbps);
    CHECK_EQ(st.video_pictures, std::uint64_t(frames * kChannels));
    CHECK_EQ(st.late_packets, 0u);
    CHECK_EQ(st.dropped_packets, 0u);
    // The hard channel's encoder keeps to what it was given, and uses most of it.
    const double hard_kbps = double(sinks[2].bytes - tail_bytes[2]) * 8.0 / 2.0 / 1000.0;
    CHECK(hard_kbps < 1.3 * r[2].bitrate_kbps);
    CHECK(hard_kbps > 0.6 * r[2].bitrate_kbps);

    if (argc > 1) {
        if (std::FILE* fp = std::fopen(argv[1], "wb")) {
            CHECK_EQ(std::fwrite(ts.data(), 1, ts.size(), fp), ts.size());
            std::fclose(fp);
        } else {
            std::fprintf(stderr, "cannot write %s\n", argv[1]);
            CHECK(false);
        }
    }
    CHECK_DONE();
}
