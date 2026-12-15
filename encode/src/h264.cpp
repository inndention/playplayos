// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/encode/h264.hpp"
#include "playplay/encode/mpeg2.hpp"

#include <algorithm>
#include <cstring>
#include <vector>

extern "C" {
#include <x264.h>
}

namespace playplay::encode {

struct H264Encoder::Impl {
    H264Config cfg;
    x264_param_t param{};
    x264_t* h = nullptr;
    std::vector<std::uint8_t> y, u, v, au;
    bool want_key = false;
    ~Impl() {
        if (h)
            x264_encoder_close(h);
    }
};

std::unique_ptr<H264Encoder> H264Encoder::open(const H264Config& cfg, std::string* error) {
    const auto fail = [&](const char* why) -> std::unique_ptr<H264Encoder> {
        if (error)
            *error = why;
        return nullptr;
    };
    const core::FrameDesc& d = cfg.input;
    if (d.format != core::PixelFormat::UYVY)
        return fail("H.264 encoder input must be UYVY (8-bit 4:2:2)");
    if (d.fields != core::FieldOrder::Progressive)
        return fail("H.264 casting takes progressive pictures");
    if (d.width == 0 || d.height == 0 || d.width % 2 || d.height % 2)
        return fail("picture size is not valid");
    if (!d.rate.valid())
        return fail("frame rate is not set");
    if (cfg.bitrate_kbps <= 0 || cfg.keyint_frames <= 0)
        return fail("rate settings are not valid");

    auto impl = std::make_unique<Impl>();
    impl->cfg = cfg;
    x264_param_t& p = impl->param;
    std::memset(&p, 0, sizeof p);
    p.b_mpeg2 = 0; // H.264
    if (x264_param_default_preset(&p, cfg.preset, "zerolatency") < 0)
        return fail("unknown x262 preset");
    p.i_log_level = X264_LOG_WARNING;
    p.i_width = static_cast<int>(d.width);
    p.i_height = static_cast<int>(d.height);
    p.i_csp = X264_CSP_I420;
    p.i_fps_num = static_cast<std::uint32_t>(d.rate.num);
    p.i_fps_den = static_cast<std::uint32_t>(d.rate.den);
    p.i_timebase_num = p.i_fps_den;
    p.i_timebase_den = p.i_fps_num;
    p.b_vfr_input = 0;
    p.vui.i_colorprim = p.vui.i_colmatrix = p.vui.i_transfer = 1; // BT.709
    p.i_keyint_max = cfg.keyint_frames;
    p.i_keyint_min = std::max(1, cfg.keyint_frames / 2);
    p.i_scenecut_threshold = 0; // key pictures only on the beat, so segments line up
    p.i_bframe = 0;
    p.b_repeat_headers = 1;
    p.b_annexb = 1;
    p.b_aud = 1; // access unit delimiters, which some TVs want in TS
    if (cfg.threads > 0)
        p.i_threads = cfg.threads;
    p.rc.i_rc_method = X264_RC_ABR;
    p.rc.i_bitrate = cfg.bitrate_kbps;
    p.rc.i_vbv_max_bitrate = cfg.bitrate_kbps * 3 / 2;
    p.rc.i_vbv_buffer_size = cfg.bitrate_kbps;
    if (x264_param_apply_profile(&p, "main") < 0)
        return fail("x262 refused the H.264 main profile");
    impl->h = x264_encoder_open(&p);
    if (!impl->h)
        return fail("x262 could not open the H.264 encoder with these settings");
    x264_encoder_parameters(impl->h, &impl->param);
    impl->y.resize(static_cast<std::size_t>(d.width) * d.height);
    impl->u.resize(static_cast<std::size_t>(d.width / 2) * (d.height / 2));
    impl->v.resize(impl->u.size());
    return std::unique_ptr<H264Encoder>(new H264Encoder(std::move(impl)));
}

H264Encoder::H264Encoder(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
H264Encoder::~H264Encoder() = default;
const H264Config& H264Encoder::config() const noexcept { return impl_->cfg; }
void H264Encoder::force_key() noexcept { impl_->want_key = true; }

bool H264Encoder::encode(const core::Frame& frame, AccessUnit& out) noexcept {
    Impl& m = *impl_;
    const core::FrameDesc& d = m.cfg.input;
    if (frame.memory != core::MemoryKind::Cpu || !frame.data || frame.desc.format != d.format ||
        frame.desc.width != d.width || frame.desc.height != d.height)
        return false;
    uyvy_to_planar(frame, m.y.data(), m.u.data(), m.v.data(), true);
    x264_picture_t in;
    x264_picture_init(&in);
    in.img.i_csp = X264_CSP_I420;
    in.img.i_plane = 3;
    in.img.plane[0] = m.y.data();
    in.img.plane[1] = m.u.data();
    in.img.plane[2] = m.v.data();
    in.img.i_stride[0] = static_cast<int>(d.width);
    in.img.i_stride[1] = in.img.i_stride[2] = static_cast<int>(d.width / 2);
    in.i_pts = frame.index;
    if (m.want_key) {
        in.i_type = X264_TYPE_IDR;
        m.want_key = false;
    }
    x264_picture_t pic;
    x264_nal_t* nals = nullptr;
    int nn = 0;
    const int size = x264_encoder_encode(m.h, &nals, &nn, &in, &pic);
    if (size <= 0)
        return false;
    // The NAL payloads are one contiguous block in x264, but copy them so
    // the bytes stay valid whatever the library does next.
    m.au.clear();
    for (int i = 0; i < nn; ++i)
        m.au.insert(m.au.end(), nals[i].p_payload, nals[i].p_payload + nals[i].i_payload);
    out.bytes = m.au;
    out.pts = pic.i_pts;
    out.key = pic.b_keyframe != 0;
    return true;
}

} // namespace playplay::encode
