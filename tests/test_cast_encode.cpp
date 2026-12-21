// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The cast stream end to end without a screen: program frames through the
// H.264 encoder (x262 in H.264 mode) into the live stream, checked for key
// pictures every two seconds and HLS segments of the right length. Pass a
// path to also write the transport stream for a decoder check.
#include "check.hpp"
#include "playplay/cast/feed.hpp"
#include "playplay/cast/stream.hpp"
#include "playplay/core/frame_pool.hpp"
#include "playplay/encode/h264.hpp"

#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

using namespace playplay;

namespace {

const core::FrameDesc kDesc{640, 360, core::PixelFormat::UYVY, core::ColourSpace::BT709, core::Transfer::SDR,
                            core::FieldOrder::Progressive, core::rates::ntsc_29_97};

// Moving colour bars so the encoder has something to code.
void paint(core::Frame& f, int n) {
    auto* p = reinterpret_cast<std::uint8_t*>(f.data);
    for (std::uint32_t y = 0; y < f.desc.height; ++y)
        for (std::uint32_t x = 0; x < f.desc.width / 2; ++x) {
            std::uint8_t* px = p + y * f.stride + 4 * x;
            const unsigned bar = ((x + static_cast<unsigned>(n) * 2) / 40) % 7;
            px[0] = static_cast<std::uint8_t>(64 + bar * 24);
            px[1] = static_cast<std::uint8_t>(40 + bar * 25);
            px[2] = static_cast<std::uint8_t>(200 - bar * 20);
            px[3] = px[1];
        }
}

} // namespace

int main(int argc, char** argv) {
    // Encoder alone: key pictures every two seconds, Annex B with a delimiter.
    encode::H264Config cfg;
    cfg.input = kDesc;
    cfg.bitrate_kbps = 1500;
    std::string err;
    auto enc = encode::H264Encoder::open(cfg, &err);
    CHECK(enc != nullptr);
    if (!enc) {
        std::fprintf(stderr, "open: %s\n", err.c_str());
        CHECK_DONE();
    }
    core::FramePool pool(kDesc, 4);
    cast::LiveStream ls(2.0, 6);
    const int reader = ls.open_reader();
    std::vector<std::uint8_t> ts, chunk;
    int pictures = 0, keys = 0;
    for (int i = 0; i < 30 * 7; ++i) {
        core::FrameRef f = pool.acquire();
        f->index = i;
        paint(*f, i);
        encode::AccessUnit au;
        if (enc->encode(*f, au)) {
            ++pictures;
            if (au.key) {
                ++keys;
                CHECK(au.bytes.size() > 4);
                CHECK_EQ(au.pts % 60, 0);
            }
            CHECK(au.bytes.size() > 5 && au.bytes[0] == 0 && au.bytes[1] == 0 &&
                  ((au.bytes[2] == 1 && (au.bytes[3] & 0x1F) == 9) ||
                   (au.bytes[2] == 0 && au.bytes[3] == 1 && (au.bytes[4] & 0x1F) == 9)));
            ls.push(au.bytes, au.pts * 90000 * 1001 / 30000 + 90000, au.key);
        }
        while (ls.read(reader, chunk, 0) && !chunk.empty())
            ts.insert(ts.end(), chunk.begin(), chunk.end());
    }
    CHECK(pictures >= 200);
    CHECK(keys >= 3);
    const std::string pl = ls.playlist();
    CHECK(pl.find("#EXTINF:2.002") != std::string::npos);
    CHECK(!ts.empty());
    CHECK_EQ(ts.size() % 188, 0u);
    ls.close_reader(reader);

    // A forced key picture comes next.
    enc->force_key();
    {
        core::FrameRef f = pool.acquire();
        f->index = 1000;
        paint(*f, 1000);
        encode::AccessUnit au;
        bool got = enc->encode(*f, au);
        CHECK(got && au.key);
    }

    // The feed thread, as the console runs it.
    cast::LiveStream fs(2.0, 6);
    {
        cast::ProgramFeed feed(fs, kDesc, 1500);
        CHECK(feed.ok());
        for (int i = 0; i < 30 * 5; ++i) {
            core::FrameRef f = pool.acquire();
            while (!f) {
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                f = pool.acquire();
            }
            f->index = 0; // program frames may carry no clock; the feed numbers them
            paint(*f, i);
            feed.offer(f);
            // Program pictures come at the house rate (30 a second), as on air.
            std::this_thread::sleep_for(std::chrono::milliseconds(33));
        }
        for (int i = 0; i < 200 && fs.pictures() + feed.dropped < 150; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        CHECK(feed.encoded > 100u);
    }
    const std::string fpl = fs.playlist();
    CHECK(!fpl.empty());
    CHECK(fpl.find("#EXTINF:2.002") != std::string::npos); // a key picture every 2 s, not less

    if (argc > 1) {
        if (FILE* out = std::fopen(argv[1], "wb")) {
            std::fwrite(ts.data(), 1, ts.size(), out);
            std::fclose(out);
        }
    }
    CHECK_DONE();
}
