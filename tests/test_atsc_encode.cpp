// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// A real ATSC stream end to end: moving bars through x262 (MPEG-2, 480i 16:9)
// and a 1 kHz tone through the AC-3 encoder, both into the 19.39 Mb/s mux.
// Checks the AC-3 frames themselves and that the mux sends everything on
// time. Pass a path to also write the stream, which CI decodes with ffmpeg
// and analyses with TSDuck.
//
// Audio goes in as the encoder gives back each picture, the way the air path
// holds audio back to match the video encoder's delay.
#include "check.hpp"
#include "playplay/atsc/ac3.hpp"
#include "playplay/atsc/mux.hpp"
#include "playplay/core/frame_pool.hpp"
#include "playplay/encode/mpeg2.hpp"

#include <cmath>
#include <ctime>
#include <numbers>
#include <cstdio>
#include <vector>

using namespace playplay;

namespace {

const core::FrameDesc kDesc{704, 480, core::PixelFormat::UYVY, core::ColourSpace::BT601, core::Transfer::SDR,
                            core::FieldOrder::TopFieldFirst, core::rates::ntsc_29_97};
constexpr std::int64_t kFrame90k = 3003;
constexpr std::int64_t kBase90k = 90000;

void paint(core::Frame& f, int n) {
    auto* p = reinterpret_cast<std::uint8_t*>(f.data);
    for (std::uint32_t y = 0; y < f.desc.height; ++y)
        for (std::uint32_t x = 0; x < f.desc.width / 2; ++x) {
            std::uint8_t* px = p + y * f.stride + 4 * x;
            const unsigned bar = ((x + static_cast<unsigned>(n) * 3) / 50) % 7;
            px[0] = static_cast<std::uint8_t>(64 + bar * 24);
            px[1] = static_cast<std::uint8_t>(40 + bar * 25 + (y & 1) * 4);
            px[2] = static_cast<std::uint8_t>(200 - bar * 20);
            px[3] = px[1];
        }
}

struct MuxSink final : encode::EsSink {
    atsc::AtscMux* mux = nullptr;
    atsc::Ac3Encoder* ac3 = nullptr;
    std::int64_t audio_frames = 0;
    std::int64_t latest_index = -1;
    std::size_t bad_audio = 0;
    std::vector<float> pcm;
    void on_picture(std::span<const std::uint8_t> es, const encode::PictureInfo& info) noexcept override {
        mux->push_video(0, es, kBase90k + info.index * kFrame90k, kBase90k + info.dts * kFrame90k);
        if (info.index > latest_index)
            latest_index = info.index;
        // Audio up to the end of the newest picture.
        const std::int64_t until = (latest_index + 1) * kFrame90k;
        pcm.resize(std::size_t(atsc::Ac3Encoder::kFrameSamples) * 2);
        while (audio_frames * atsc::Ac3Encoder::kFrame90k < until) {
            for (int i = 0; i < atsc::Ac3Encoder::kFrameSamples; ++i) {
                const double t = double(audio_frames * atsc::Ac3Encoder::kFrameSamples + i) / 48000.0;
                const float s = static_cast<float>(0.1 * std::sin(2.0 * std::numbers::pi * 1000.0 * t));
                pcm[std::size_t(i) * 2] = s;
                pcm[std::size_t(i) * 2 + 1] = s;
            }
            const auto frame = ac3->encode(pcm);
            if (!frame.empty()) {
                if (frame.size() != ac3->frame_bytes() || frame[0] != 0x0B || frame[1] != 0x77)
                    ++bad_audio;
                mux->push_audio(0, 0, frame, kBase90k + audio_frames * atsc::Ac3Encoder::kFrame90k);
            }
            ++audio_frames;
        }
    }
};

} // namespace

int main(int argc, char** argv) {
    std::string err;
    auto ac3 = atsc::Ac3Encoder::open({}, &err);
    CHECK(ac3 != nullptr);
    encode::Mpeg2Config cfg;
    cfg.input = kDesc;
    cfg.aspect = encode::Aspect::Dar16x9;
    cfg.bitrate_kbps = 6000;
    cfg.vbv_maxrate_kbps = 8000;
    cfg.vbv_bufsize_kbit = 1835; // main level
    auto enc = encode::Mpeg2Encoder::open(cfg, &err);
    CHECK(enc != nullptr);
    if (!ac3 || !enc) {
        std::fprintf(stderr, "open: %s\n", err.c_str());
        CHECK_DONE();
    }

    atsc::Channel ch;
    ch.program_number = 1;
    ch.source_id = 1;
    ch.major = 30;
    ch.minor = 1;
    ch.short_name = "PLAYSD";
    ch.audio.push_back({0x34, "eng", 2, 192});
    atsc::MuxOptions o;
    o.channels = {ch};
    atsc::AtscMux mux(o);
    const std::int64_t now = std::time(nullptr);
    mux.set_events(0, {{1, now - 300, 1800, "Test Pattern"}, {2, now + 1500, 3600, "Afternoon Movie"}});

    MuxSink sink;
    sink.mux = &mux;
    sink.ac3 = ac3.get();
    core::FramePool pool(kDesc, 4);
    std::vector<std::uint8_t> ts;
    const std::size_t per_frame = mux.packets_for(1001.0 / 30000.0);
    const int frames = 30 * 6;
    for (int i = 0; i < frames; ++i) {
        core::FrameRef f = pool.acquire();
        paint(*f, i);
        f->index = i;
        CHECK(enc->encode(*f, sink) >= 0);
        mux.produce(per_frame, ts);
    }
    CHECK(enc->flush(sink) >= 0);
    mux.produce(mux.packets_for(1.5), ts);

    const auto& st = mux.stats();
    std::printf("%llu packets, %llu pictures, %llu audio frames, %.1f%% null, %llu late\n",
                static_cast<unsigned long long>(st.packets), static_cast<unsigned long long>(st.video_pictures),
                static_cast<unsigned long long>(st.audio_frames), 100.0 * double(st.null_packets) / double(st.packets),
                static_cast<unsigned long long>(st.late_packets));
    CHECK_EQ(st.video_pictures, std::uint64_t(frames));
    CHECK(st.audio_frames >= std::uint64_t(frames * 3003 / 2880 - 2));
    CHECK_EQ(sink.bad_audio, 0u);
    CHECK_EQ(st.late_packets, 0u);
    CHECK_EQ(st.dropped_packets, 0u);
    CHECK_EQ(ts.size(), std::size_t(st.packets) * 188);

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
