// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/atsc/ac3.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
}

#include <vector>

namespace playplay::atsc {

struct Ac3Encoder::Impl {
    Ac3Config cfg;
    AVCodecContext* ctx = nullptr;
    AVFrame* frame = nullptr;
    AVPacket* pkt = nullptr;
    std::vector<std::uint8_t> out;
    ~Impl() {
        av_packet_free(&pkt);
        av_frame_free(&frame);
        avcodec_free_context(&ctx);
    }
};

std::unique_ptr<Ac3Encoder> Ac3Encoder::open(const Ac3Config& cfg, std::string* error) {
    auto fail = [&](const char* why) {
        if (error)
            *error = why;
        return std::unique_ptr<Ac3Encoder>();
    };
    if (cfg.channels != 2 && cfg.channels != 6)
        return fail("AC-3 here is stereo or 5.1");
    if (cfg.dialnorm < -31 || cfg.dialnorm > -1)
        return fail("dialnorm must be -31 .. -1");
    const AVCodec* codec = avcodec_find_encoder_by_name("ac3");
    if (!codec)
        return fail("this libavcodec has no AC-3 encoder");
    auto impl = std::make_unique<Impl>();
    impl->cfg = cfg;
    impl->ctx = avcodec_alloc_context3(codec);
    impl->frame = av_frame_alloc();
    impl->pkt = av_packet_alloc();
    if (!impl->ctx || !impl->frame || !impl->pkt)
        return fail("out of memory");
    AVCodecContext* c = impl->ctx;
    c->sample_rate = kSampleRate;
    c->sample_fmt = AV_SAMPLE_FMT_FLTP;
    c->bit_rate = std::int64_t(cfg.kbps) * 1000;
    if (cfg.channels == 6) {
        const AVChannelLayout l = AV_CHANNEL_LAYOUT_5POINT1;
        av_channel_layout_copy(&c->ch_layout, &l);
    } else {
        const AVChannelLayout l = AV_CHANNEL_LAYOUT_STEREO;
        av_channel_layout_copy(&c->ch_layout, &l);
    }
    av_opt_set_int(c->priv_data, "dialnorm", cfg.dialnorm, 0);
    if (avcodec_open2(c, codec, nullptr) < 0)
        return fail("libavcodec refused the AC-3 settings");
    if (c->frame_size != kFrameSamples)
        return fail("unexpected AC-3 frame size");
    impl->frame->format = c->sample_fmt;
    impl->frame->nb_samples = kFrameSamples;
    av_channel_layout_copy(&impl->frame->ch_layout, &c->ch_layout);
    impl->frame->sample_rate = kSampleRate;
    if (av_frame_get_buffer(impl->frame, 0) < 0)
        return fail("out of memory");
    impl->out.reserve(4096);
    return std::unique_ptr<Ac3Encoder>(new Ac3Encoder(std::move(impl)));
}

Ac3Encoder::Ac3Encoder(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Ac3Encoder::~Ac3Encoder() = default;

const Ac3Config& Ac3Encoder::config() const noexcept { return impl_->cfg; }

std::size_t Ac3Encoder::frame_bytes() const noexcept { return std::size_t(impl_->cfg.kbps) * 4; }

std::span<const std::uint8_t> Ac3Encoder::encode(std::span<const float> in) noexcept {
    Impl& m = *impl_;
    const int ch = m.cfg.channels;
    if (in.size() != std::size_t(kFrameSamples) * std::size_t(ch) || av_frame_make_writable(m.frame) < 0)
        return {};
    for (int c = 0; c < ch; ++c) {
        auto* dst = reinterpret_cast<float*>(m.frame->extended_data[c]);
        for (int i = 0; i < kFrameSamples; ++i)
            dst[i] = in[std::size_t(i) * std::size_t(ch) + std::size_t(c)];
    }
    if (avcodec_send_frame(m.ctx, m.frame) < 0)
        return {};
    m.out.clear();
    while (avcodec_receive_packet(m.ctx, m.pkt) == 0) {
        m.out.insert(m.out.end(), m.pkt->data, m.pkt->data + m.pkt->size);
        av_packet_unref(m.pkt);
    }
    return m.out;
}

} // namespace playplay::atsc
