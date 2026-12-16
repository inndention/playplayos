// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/encode/mpeg2.hpp"
#include "playplay/core/tiers.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <vector>

extern "C" {
#include <x264.h>
}

#if !X264_MPEG2
#error "x262 must be built with --enable-mpeg2 and the PlayPlay OS patches (third_party/x262)"
#endif

namespace playplay::encode {

namespace {

// Room for one picture's user data: A/53 captions (9 + 3*31 bytes) and AFD (6).
constexpr std::size_t kUserDataBytes = 128;

char picture_type(int t) noexcept {
    if (IS_X264_TYPE_I(t))
        return 'I';
    if (IS_X264_TYPE_B(t))
        return 'B';
    if (t == X264_TYPE_P)
        return 'P';
    return '?';
}

} // namespace

struct Mpeg2Encoder::Impl {
    Mpeg2Config cfg{};
    x264_param_t param{};
    x264_t* h = nullptr;
    int max_delay = 0;

    // Planar copy of the current input (x262 copies it into its own frames).
    std::vector<std::uint8_t> y, u, v;
    std::uint32_t chroma_w = 0, chroma_h = 0;

    // User data must stay valid until x262 writes the picture, which can be
    // `max_delay` frames later, so each input gets its own slot in a ring.
    struct Slot {
        std::array<std::uint8_t, kUserDataBytes> bytes{};
        std::array<x264_sei_payload_t, 2> payloads{};
    };
    std::vector<Slot> ring;
    std::size_t next_slot = 0;

    ~Impl() {
        if (h)
            x264_encoder_close(h);
    }

    int deliver(int size, x264_nal_t* nals, int n, const x264_picture_t& out, EsSink& sink) noexcept {
        if (size < 0)
            return -1;
        if (size == 0 || n == 0)
            return 0;
        // x262 lays a picture's NAL payloads out back to back in one buffer.
        PictureInfo info;
        info.index = out.i_pts;
        info.dts = out.i_dts;
        info.type = picture_type(out.i_type);
        info.bytes = static_cast<std::uint32_t>(size);
        info.qscale = out.prop.f_mpeg2_qscale;
        sink.on_picture(std::span<const std::uint8_t>(nals[0].p_payload, static_cast<std::size_t>(size)),
                        info);
        return 1;
    }
};

std::size_t a53_cc_user_data(const core::Ancillary& anc, std::span<std::uint8_t> out) noexcept {
    const std::size_t count = std::min<std::size_t>(anc.cc_count, 31);
    const std::size_t need = 4 + 1 + 1 + 1 + 3 * count + 1;
    if (count == 0 || out.size() < need)
        return 0;
    std::size_t i = 0;
    out[i++] = 'G';
    out[i++] = 'A';
    out[i++] = '9';
    out[i++] = '4';
    out[i++] = 0x03; // user_data_type_code: cc_data
    // process_em_data_flag=1, process_cc_data_flag=1, additional_data_flag=0, cc_count
    out[i++] = static_cast<std::uint8_t>(0xC0 | count);
    out[i++] = 0xFF; // em_data
    for (std::size_t k = 0; k < 3 * count; ++k)
        out[i++] = anc.cc[k];
    out[i++] = 0xFF; // marker_bits
    return i;
}

std::size_t afd_user_data(const core::Ancillary& anc, std::span<std::uint8_t> out) noexcept {
    if (anc.afd == 0 || out.size() < 6)
        return 0;
    out[0] = 'D';
    out[1] = 'T';
    out[2] = 'G';
    out[3] = '1';
    out[4] = 0x41;                                               // '0' + active_format_flag + reserved '000001'
    out[5] = static_cast<std::uint8_t>(0xF0 | (anc.afd & 0x0F)); // reserved '1111' + active_format
    return 6;
}

void uyvy_to_planar(const core::Frame& f, std::uint8_t* y, std::uint8_t* u, std::uint8_t* v,
                    bool chroma_420) noexcept {
    const std::uint32_t w = f.desc.width, hgt = f.desc.height, cw = w / 2;
    const auto* base = reinterpret_cast<const std::uint8_t*>(f.data);
    const auto row = [&](std::uint32_t r) { return base + static_cast<std::size_t>(r) * f.stride; };
    for (std::uint32_t r = 0; r < hgt; ++r) {
        const std::uint8_t* s = row(r);
        std::uint8_t* yd = y + static_cast<std::size_t>(r) * w;
        for (std::uint32_t x = 0; x < cw; ++x) {
            yd[2 * x] = s[4 * x + 1];
            yd[2 * x + 1] = s[4 * x + 3];
        }
    }
    if (!chroma_420) {
        for (std::uint32_t r = 0; r < hgt; ++r) {
            const std::uint8_t* s = row(r);
            std::uint8_t* ud = u + static_cast<std::size_t>(r) * cw;
            std::uint8_t* vd = v + static_cast<std::size_t>(r) * cw;
            for (std::uint32_t x = 0; x < cw; ++x) {
                ud[x] = s[4 * x];
                vd[x] = s[4 * x + 2];
            }
        }
        return;
    }
    // 4:2:0. Progressive: average each pair of rows. Interlaced: average the
    // two rows of the same field (r and r+2), so the fields never mix.
    const bool interlaced = f.desc.fields != core::FieldOrder::Progressive;
    for (std::uint32_t cr = 0; cr < hgt / 2; ++cr) {
        std::uint32_t r0, r1;
        if (interlaced) {
            const std::uint32_t group = cr / 2, field = cr % 2; // 4 frame rows give 2 chroma rows
            r0 = group * 4 + field;
            r1 = std::min(r0 + 2, hgt - 1);
        } else {
            r0 = cr * 2;
            r1 = std::min(r0 + 1, hgt - 1);
        }
        const std::uint8_t* a = row(r0);
        const std::uint8_t* b = row(r1);
        std::uint8_t* ud = u + static_cast<std::size_t>(cr) * cw;
        std::uint8_t* vd = v + static_cast<std::size_t>(cr) * cw;
        for (std::uint32_t x = 0; x < cw; ++x) {
            ud[x] = static_cast<std::uint8_t>((a[4 * x] + b[4 * x] + 1) >> 1);
            vd[x] = static_cast<std::uint8_t>((a[4 * x + 2] + b[4 * x + 2] + 1) >> 1);
        }
    }
}

std::unique_ptr<Mpeg2Encoder> Mpeg2Encoder::open(const Mpeg2Config& cfg, std::string* error) {
    const auto fail = [&](const char* why) -> std::unique_ptr<Mpeg2Encoder> {
        if (error)
            *error = why;
        return nullptr;
    };
    const core::FrameDesc& d = cfg.input;
    if (d.format != core::PixelFormat::UYVY)
        return fail("MPEG-2 encoder input must be UYVY (8-bit 4:2:2)");
    if (d.width == 0 || d.height == 0 || d.width % 2 || d.height % 2 || d.width > 4095 || d.height > 4095)
        return fail("picture size is not valid for MPEG-2");
    if (!d.rate.valid())
        return fail("frame rate is not set");
    if (cfg.bitrate_kbps <= 0 || cfg.vbv_maxrate_kbps < cfg.bitrate_kbps || cfg.vbv_bufsize_kbit <= 0)
        return fail("rate settings are not valid (need 0 < bitrate <= vbv maxrate, vbv buffer > 0)");

    auto impl = std::make_unique<Impl>();
    impl->cfg = cfg;
    x264_param_t& p = impl->param;
    std::memset(&p, 0, sizeof p);
    p.b_mpeg2 = 1;
    if (x264_param_default_preset_mpeg2(&p, cfg.preset, nullptr) < 0)
        return fail("unknown x262 preset");

    p.i_log_level = X264_LOG_WARNING;
    p.i_width = static_cast<int>(d.width);
    p.i_height = static_cast<int>(d.height);
    p.i_csp = cfg.chroma_422 ? X264_CSP_I422 : X264_CSP_I420;
    p.i_fps_num = static_cast<std::uint32_t>(d.rate.num);
    p.i_fps_den = static_cast<std::uint32_t>(d.rate.den);
    p.i_timebase_num = p.i_fps_den; // one tick per frame: pts is the house-clock index
    p.i_timebase_den = p.i_fps_num;
    p.b_vfr_input = 0;
    p.b_interlaced = d.fields != core::FieldOrder::Progressive;
    p.b_tff = d.fields == core::FieldOrder::TopFieldFirst;
    p.vui.i_aspect_ratio_information = static_cast<int>(cfg.aspect);
    switch (d.colour) {
    case core::ColourSpace::BT601:
        p.vui.i_colorprim = p.vui.i_colmatrix = 6; // SMPTE 170M
        p.vui.i_transfer = 6;
        break;
    case core::ColourSpace::BT709:
    default:
        p.vui.i_colorprim = p.vui.i_colmatrix = p.vui.i_transfer = 1;
        break;
    }

    p.i_keyint_max = std::max(1, cfg.gop);
    p.i_keyint_min = std::max(1, cfg.gop);
    p.b_open_gop = cfg.closed_gop ? 0 : 1;
    p.i_bframe = std::max(0, cfg.bframes);
    p.b_repeat_headers = 1; // sequence header before every GOP, for channel changes
    p.b_annexb = 1;
    if (cfg.threads > 0)
        p.i_threads = cfg.threads;
    if (cfg.lookahead >= 0)
        p.rc.i_lookahead = cfg.lookahead;

    p.rc.i_rc_method = X264_RC_ABR;
    p.rc.i_bitrate = cfg.bitrate_kbps;
    p.rc.i_vbv_max_bitrate = cfg.vbv_maxrate_kbps;
    p.rc.i_vbv_buffer_size = cfg.vbv_bufsize_kbit;
    p.i_mpeg2_peak_bitrate = cfg.peak_kbps;

    if (x264_param_apply_profile(&p, cfg.chroma_422 ? "422" : "main") < 0)
        return fail("x262 refused the MPEG-2 profile");

    impl->h = x264_encoder_open(&p);
    if (!impl->h)
        return fail("x262 could not open the encoder with these settings");
    x264_encoder_parameters(impl->h, &impl->param);
    impl->max_delay = x264_encoder_maximum_delayed_frames(impl->h);

    impl->chroma_w = d.width / 2;
    impl->chroma_h = cfg.chroma_422 ? d.height : d.height / 2;
    impl->y.resize(static_cast<std::size_t>(d.width) * d.height);
    impl->u.resize(static_cast<std::size_t>(impl->chroma_w) * impl->chroma_h);
    impl->v.resize(impl->u.size());
    impl->ring.resize(static_cast<std::size_t>(impl->max_delay) + 2);

    return std::unique_ptr<Mpeg2Encoder>(new Mpeg2Encoder(std::move(impl)));
}

Mpeg2Encoder::Mpeg2Encoder(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Mpeg2Encoder::~Mpeg2Encoder() = default;

const Mpeg2Config& Mpeg2Encoder::config() const noexcept { return impl_->cfg; }
int Mpeg2Encoder::delay() const noexcept { return impl_->max_delay; }

int Mpeg2Encoder::encode(const core::Frame& frame, EsSink& sink) noexcept {
    Impl& m = *impl_;
    const core::FrameDesc& d = m.cfg.input;
    if (frame.memory != core::MemoryKind::Cpu || !frame.data || frame.desc.format != d.format ||
        frame.desc.width != d.width || frame.desc.height != d.height)
        return -1;

    uyvy_to_planar(frame, m.y.data(), m.u.data(), m.v.data(), !m.cfg.chroma_422);

    x264_picture_t in;
    x264_picture_init(&in);
    in.img.i_csp = m.param.i_csp;
    in.img.i_plane = 3;
    in.img.plane[0] = m.y.data();
    in.img.plane[1] = m.u.data();
    in.img.plane[2] = m.v.data();
    in.img.i_stride[0] = static_cast<int>(d.width);
    in.img.i_stride[1] = in.img.i_stride[2] = static_cast<int>(m.chroma_w);
    in.i_pts = frame.index;
    if (m.param.b_interlaced) {
        in.i_pic_struct = m.param.b_tff ? PIC_STRUCT_TOP_BOTTOM : PIC_STRUCT_BOTTOM_TOP;
        in.b_tff = m.param.b_tff; // x262 writes top_field_first from the picture, not the params
    }

    // Captions first, then AFD (A/53 Part 4 6.2.3).
    Impl::Slot& slot = m.ring[m.next_slot];
    m.next_slot = (m.next_slot + 1) % m.ring.size();
    std::span<std::uint8_t> room(slot.bytes);
    int n = 0;
    if (const std::size_t cc = a53_cc_user_data(frame.anc, room); cc) {
        slot.payloads[n].payload = room.data();
        slot.payloads[n].payload_size = static_cast<int>(cc);
        slot.payloads[n].payload_type = 0;
        room = room.subspan(cc);
        ++n;
    }
    if (const std::size_t afd = afd_user_data(frame.anc, room); afd) {
        slot.payloads[n].payload = room.data();
        slot.payloads[n].payload_size = static_cast<int>(afd);
        slot.payloads[n].payload_type = 0;
        ++n;
    }
    in.extra_sei.num_payloads = n;
    in.extra_sei.payloads = n ? slot.payloads.data() : nullptr;
    in.extra_sei.sei_free = nullptr; // the ring owns the bytes

    x264_picture_t out;
    x264_nal_t* nals = nullptr;
    int nn = 0;
    const int size = x264_encoder_encode(m.h, &nals, &nn, &in, &out);
    return m.deliver(size, nals, nn, out, sink);
}

int Mpeg2Encoder::flush(EsSink& sink) noexcept {
    Impl& m = *impl_;
    int total = 0;
    while (x264_encoder_delayed_frames(m.h) > 0) {
        x264_picture_t out;
        x264_nal_t* nals = nullptr;
        int nn = 0;
        const int size = x264_encoder_encode(m.h, &nals, &nn, nullptr, &out);
        const int r = m.deliver(size, nals, nn, out, sink);
        if (r < 0)
            return -1;
        total += r;
    }
    return total;
}

bool Mpeg2Encoder::set_rate(int bitrate_kbps, int vbv_maxrate_kbps) noexcept {
    Impl& m = *impl_;
    if (bitrate_kbps <= 0 || vbv_maxrate_kbps < bitrate_kbps)
        return false;
    m.param.rc.i_bitrate = bitrate_kbps;
    m.param.rc.i_vbv_max_bitrate = vbv_maxrate_kbps;
    if (x264_encoder_reconfig(m.h, &m.param) < 0)
        return false;
    m.cfg.bitrate_kbps = bitrate_kbps;
    m.cfg.vbv_maxrate_kbps = vbv_maxrate_kbps;
    return true;
}

// --- graph node --------------------------------------------------------------

Mpeg2EncodeNode::Mpeg2EncodeNode(std::string name, std::unique_ptr<Mpeg2Encoder> enc, EsSink& sink,
                                 std::size_t queue_frames)
    : core::Node(std::move(name), 1), enc_(std::move(enc)), sink_(sink), queue_(queue_frames) {
    thread_ = std::thread([this] { playplay::core::set_thread_tier(playplay::core::Tier::Air); run(); });
}

Mpeg2EncodeNode::~Mpeg2EncodeNode() { finish(); }

void Mpeg2EncodeNode::process(const core::Tick&, const core::FrameRef* in, std::size_t n,
                              core::FrameRef& out) noexcept {
    if (n == 0 || !in[0])
        return;
    out = in[0];
    if (queue_.try_push(in[0]))
        queued.fetch_add(1, std::memory_order_relaxed);
    else
        dropped.fetch_add(1, std::memory_order_relaxed);
}

void Mpeg2EncodeNode::run() noexcept {
    core::FrameRef f;
    for (;;) {
        if (queue_.try_pop(f)) {
            const int r = enc_->encode(*f, sink_);
            f.reset();
            if (r < 0)
                errors.fetch_add(1, std::memory_order_relaxed);
            else
                pictures.fetch_add(static_cast<std::uint64_t>(r), std::memory_order_relaxed);
            continue;
        }
        if (stop_.load(std::memory_order_acquire))
            break;
        std::this_thread::sleep_for(std::chrono::microseconds(500));
    }
    const int r = enc_->flush(sink_);
    if (r < 0)
        errors.fetch_add(1, std::memory_order_relaxed);
    else
        pictures.fetch_add(static_cast<std::uint64_t>(r), std::memory_order_relaxed);
}

void Mpeg2EncodeNode::finish() noexcept {
    if (!thread_.joinable())
        return;
    stop_.store(true, std::memory_order_release);
    thread_.join();
}

} // namespace playplay::encode
