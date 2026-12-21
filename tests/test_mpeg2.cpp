// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// MPEG-2 encode on x262: 1080i bars with captions and AFD. Checks the coded
// stream itself (sequence header rate held across a rate move, user data in
// the place A/53 requires, quantiser step exported), that steady-state
// encoding makes no heap allocations, and the chroma conversion keeps fields
// apart. Pass a path to also write the elementary stream for a decoder check.
#include "../testing/alloc_counter.hpp"
#include "check.hpp"
#include "playplay/core/frame_pool.hpp"
#include "playplay/encode/mpeg2.hpp"
#include "playplay/gfx/pixels.hpp"

#include <cstdio>
#include <cstring>
#include <vector>

using namespace playplay;
using namespace playplay::encode;

namespace {

struct CollectSink final : EsSink {
    std::vector<std::uint8_t> es;
    std::vector<PictureInfo> pics;
    CollectSink() {
        es.reserve(32u << 20);
        pics.reserve(1024);
    }
    void on_picture(std::span<const std::uint8_t> b, const PictureInfo& info) noexcept override {
        es.insert(es.end(), b.begin(), b.end());
        pics.push_back(info);
    }
};

// Start codes in an MPEG-2 video elementary stream.
struct StartCode {
    std::size_t at; // offset of the byte after 00 00 01
    std::uint8_t code;
};

std::vector<StartCode> start_codes(const std::vector<std::uint8_t>& es) {
    std::vector<StartCode> out;
    for (std::size_t i = 0; i + 3 < es.size(); ++i)
        if (es[i] == 0 && es[i + 1] == 0 && es[i + 2] == 1)
            out.push_back({i + 3, es[i + 3]});
    return out;
}

void test_user_data_bytes() {
    core::Ancillary anc{};
    anc.cc_count = 2;
    const std::uint8_t cc[6] = {0xFC, 0x94, 0x20, 0xFD, 0x80, 0x80};
    std::memcpy(anc.cc.data(), cc, 6);
    anc.afd = 8;
    std::uint8_t buf[128];
    CHECK_EQ(a53_cc_user_data(anc, buf), std::size_t{14});
    CHECK(std::memcmp(buf, "GA94", 4) == 0);
    CHECK_EQ(buf[4], 0x03);
    CHECK_EQ(buf[5], 0xC2);
    CHECK_EQ(buf[6], 0xFF);
    CHECK(std::memcmp(buf + 7, cc, 6) == 0);
    CHECK_EQ(buf[13], 0xFF);
    CHECK_EQ(afd_user_data(anc, buf), std::size_t{6});
    CHECK(std::memcmp(buf, "DTG1", 4) == 0);
    CHECK_EQ(buf[4], 0x41);
    CHECK_EQ(buf[5], 0xF8);
    core::Ancillary none{};
    CHECK_EQ(a53_cc_user_data(none, buf), std::size_t{0});
    CHECK_EQ(afd_user_data(none, buf), std::size_t{0});
    CHECK_EQ(a53_cc_user_data(anc, std::span<std::uint8_t>(buf, 10)), std::size_t{0});
}

// Every row carries its own chroma value, so averaging across fields shows.
void test_field_chroma() {
    const core::FrameDesc d{4, 8, core::PixelFormat::UYVY, core::ColourSpace::BT709, core::Transfer::SDR,
                            core::FieldOrder::TopFieldFirst};
    core::FramePool pool(d, 1);
    core::FrameRef f = pool.acquire();
    auto* p = reinterpret_cast<std::uint8_t*>(f->data);
    for (std::uint32_t r = 0; r < d.height; ++r)
        for (std::uint32_t x = 0; x < 2; ++x) {
            std::uint8_t* px = p + r * f->stride + 4 * x;
            px[0] = static_cast<std::uint8_t>(10 * r); // U
            px[1] = 16;
            px[2] = static_cast<std::uint8_t>(100 + r); // V
            px[3] = 16;
        }
    std::uint8_t y[32], u[8], v[8];
    uyvy_to_planar(*f, y, u, v, true);
    // Chroma rows 0..3 come from frame rows (0,2) (1,3) (4,6) (5,7).
    CHECK_EQ(u[0], 10);
    CHECK_EQ(u[2], 20);
    CHECK_EQ(u[4], 50);
    CHECK_EQ(u[6], 60);
    CHECK_EQ(v[0], 101);
    CHECK_EQ(v[6], 106);
    CHECK_EQ(y[0], 16);
    f->desc.fields = core::FieldOrder::Progressive;
    uyvy_to_planar(*f, y, u, v, true);
    // Progressive: rows (0,1) (2,3) ...
    CHECK_EQ(u[0], 5);
    CHECK_EQ(u[2], 25);
}

} // namespace

int main(int argc, char** argv) {
    test_user_data_bytes();
    test_field_chroma();

    const core::FrameDesc d{1920, 1080, core::PixelFormat::UYVY, core::ColourSpace::BT709, core::Transfer::SDR,
                            core::FieldOrder::TopFieldFirst, core::rates::ntsc_29_97};
    Mpeg2Config cfg;
    cfg.input = d;
    cfg.preset = "veryfast";
    std::string err;
    auto enc = Mpeg2Encoder::open(cfg, &err);
    if (!enc) {
        std::fprintf(stderr, "open failed: %s\n", err.c_str());
        return 1;
    }
    CHECK(enc->delay() > 0);

    // Refusals.
    Mpeg2Config bad = cfg;
    bad.input.format = core::PixelFormat::NV12;
    CHECK(!Mpeg2Encoder::open(bad, &err));
    bad = cfg;
    bad.vbv_maxrate_kbps = 1000;
    CHECK(!Mpeg2Encoder::open(bad, &err));

    core::FramePool pool(d, 4);
    CollectSink sink;
    constexpr int kFrames = 60;
    const std::uint8_t cc[6] = {0xFC, 0x94, 0x20, 0xFD, 0x80, 0x80};
    std::uint64_t allocs_before = 0;
    for (int i = 0; i < kFrames; ++i) {
        if (i == 20)
            allocs_before = testing::heap_allocations();
        core::FrameRef f = pool.acquire();
        gfx::draw_bars_uyvy(*f);
        f->index = i;
        f->anc.cc_count = 2;
        std::memcpy(f->anc.cc.data(), cc, 6);
        f->anc.afd = 8;
        if (i == 30)
            CHECK(enc->set_rate(8000, 12000));
        CHECK(enc->encode(*f, sink) >= 0);
    }
    const std::uint64_t steady_allocs = testing::heap_allocations() - allocs_before;
    CHECK(enc->flush(sink) >= 0);
    std::printf("pictures %zu, %zu bytes, steady-state allocations %llu\n", sink.pics.size(), sink.es.size(),
                static_cast<unsigned long long>(steady_allocs));
    CHECK_EQ(sink.pics.size(), std::size_t{kFrames});
    CHECK_EQ(steady_allocs, std::uint64_t{0});

    int intra = 0;
    for (const auto& p : sink.pics) {
        CHECK(p.qscale > 0);
        CHECK(p.bytes > 0);
        intra += p.type == 'I';
    }
    CHECK(intra >= kFrames / cfg.gop);

    // Sequence headers: size, aspect, and the rate fixed at open (19 Mb/s in
    // 400 b/s units) even after the move to 12 Mb/s.
    const auto codes = start_codes(sink.es);
    int seq = 0, pictures = 0, user_ok = 0, user_bad = 0, afd = 0;
    bool in_picture = false, saw_coding_ext = false;
    for (const auto& sc : codes) {
        const std::uint8_t* b = sink.es.data() + sc.at + 1;
        if (sc.code == 0xB3) {
            ++seq;
            const unsigned w = (unsigned(b[0]) << 4) | (b[1] >> 4);
            const unsigned h = ((b[1] & 0x0Fu) << 8) | b[2];
            const unsigned aspect = b[3] >> 4;
            const unsigned rate = (unsigned(b[4]) << 10) | (unsigned(b[5]) << 2) | (b[6] >> 6);
            CHECK_EQ(w, 1920u);
            CHECK_EQ(h, 1080u);
            CHECK_EQ(aspect, 3u);
            CHECK_EQ(rate, 47500u);
            in_picture = false;
        } else if (sc.code == 0x00) {
            ++pictures;
            in_picture = true;
            saw_coding_ext = false;
        } else if (sc.code == 0xB5 && in_picture && (b[0] >> 4) == 8) {
            saw_coding_ext = true;
            // picture_coding_extension: 4 id, 16 f_codes, 2 dc precision,
            // 2 picture_structure, then top_field_first.
            CHECK((b[3] >> 7) & 1);
        } else if (sc.code == 0xB2 && in_picture) {
            if (std::memcmp(b, "GA94", 4) == 0)
                (saw_coding_ext ? user_ok : user_bad)++;
            if (std::memcmp(b, "DTG1", 4) == 0)
                afd += saw_coding_ext;
        } else if (sc.code >= 0x01 && sc.code <= 0xAF) {
            in_picture = false; // slices: user data must come before these
        }
    }
    std::printf("sequence headers %d, pictures %d, captions after coding extension %d (misplaced %d), afd %d\n",
                seq, pictures, user_ok, user_bad, afd);
    CHECK(seq >= kFrames / cfg.gop);
    CHECK_EQ(pictures, kFrames);
    CHECK_EQ(user_ok, kFrames);
    CHECK_EQ(user_bad, 0);
    CHECK_EQ(afd, kFrames);

    // The graph node: frames pass straight through; encoding happens on the
    // node's own thread and every queued frame comes out after finish().
    {
        Mpeg2Config small = cfg;
        small.input.width = 720;
        small.input.height = 480;
        small.aspect = Aspect::Dar4x3;
        small.input.colour = core::ColourSpace::BT601;
        small.bitrate_kbps = 4000;
        small.vbv_maxrate_kbps = 6000;
        small.vbv_bufsize_kbit = 1835;
        auto e2 = Mpeg2Encoder::open(small, &err);
        CHECK(e2 != nullptr);
        if (e2) {
            CollectSink s2;
            core::FramePool p2(small.input, 40);
            Mpeg2EncodeNode node("mpeg2", std::move(e2), s2, 32);
            core::Tick tick{};
            for (int i = 0; i < 30; ++i) {
                core::FrameRef f = p2.acquire();
                gfx::draw_bars_uyvy(*f);
                f->index = i;
                core::FrameRef out;
                node.process(tick, &f, 1, out);
                CHECK(out.get() == f.get());
            }
            node.finish();
            CHECK_EQ(node.queued.load() + node.dropped.load(), std::uint64_t{30});
            CHECK_EQ(node.pictures.load(), node.queued.load());
            CHECK_EQ(node.errors.load(), std::uint64_t{0});
            CHECK_EQ(s2.pics.size(), static_cast<std::size_t>(node.pictures.load()));
        }
    }

    if (argc > 1) {
        if (FILE* out = std::fopen(argv[1], "wb")) {
            std::fwrite(sink.es.data(), 1, sink.es.size(), out);
            std::fclose(out);
        }
    }

    if (playplay::check::failures) {
        std::fprintf(stderr, "%d check(s) failed\n", playplay::check::failures);
        return 1;
    }
    std::puts("mpeg2 ok");
    return 0;
}
