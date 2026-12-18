// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// MPEG-2 video encoding for ATSC (A/53) and other MPEG-2 transmission, built
// on x262 with the PlayPlay OS patches (third_party/x262). Frames come from
// the frame graph as 8-bit 4:2:2 (UYVY); captions (CEA-708 cc_data) and AFD
// ride on each frame's ancillary data and are written as picture user data
// in the places A/53 Part 4 requires.
//
// Everything is allocated in open(). encode() never allocates, so the encoder
// can run on its own thread beside the air path without upsetting it.
#pragma once

#include "playplay/core/frame.hpp"
#include "playplay/core/graph.hpp"
#include "playplay/core/mpmc_queue.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <thread>

namespace playplay::encode {

/// MPEG-2 aspect_ratio_information (display aspect ratio).
enum class Aspect : std::uint8_t { Square = 1, Dar4x3 = 2, Dar16x9 = 3 };

struct Mpeg2Config {
    core::FrameDesc input{};       ///< must be UYVY; size, rate and field order are encoded as is
    Aspect aspect = Aspect::Dar16x9;
    bool chroma_422 = false;       ///< 4:2:2 profile; ATSC transmission is 4:2:0 (false)
    int bitrate_kbps = 15'000;     ///< average rate
    int vbv_maxrate_kbps = 19'000; ///< current ceiling (a statistical multiplexer moves this)
    int vbv_bufsize_kbit = 7'995;  ///< A/53 main profile at high level
    int peak_kbps = 0;             ///< rate signalled in every sequence header; 0 = vbv_maxrate
    int gop = 15;                  ///< pictures between I pictures
    int bframes = 2;
    bool closed_gop = true;
    int threads = 0;               ///< 0 = automatic
    int lookahead = -1;            ///< frames of rate-control lookahead; -1 = x262 default
    const char* preset = "medium"; ///< x262 speed preset
};

/// What happened to one coded picture.
struct PictureInfo {
    std::int64_t index = 0; ///< frame number on the house clock (the input's Frame::index)
    std::int64_t dts = 0;   ///< decode order position, same units as index
    char type = '?';        ///< 'I', 'P' or 'B'
    std::uint32_t bytes = 0;
    double qscale = 0;      ///< effective quantiser step (bits x qscale = complexity)
};

/// Receives the coded elementary stream, one picture at a time, in decode order.
/// The bytes are only valid during the call.
class EsSink {
  public:
    virtual ~EsSink() = default;
    virtual void on_picture(std::span<const std::uint8_t> es, const PictureInfo& info) noexcept = 0;
};

class Mpeg2Encoder {
  public:
    /// Opens an encoder. Returns null and fills `error` if the settings are
    /// not valid MPEG-2 or x262 refuses them.
    static std::unique_ptr<Mpeg2Encoder> open(const Mpeg2Config& cfg, std::string* error = nullptr);
    ~Mpeg2Encoder();
    Mpeg2Encoder(const Mpeg2Encoder&) = delete;
    Mpeg2Encoder& operator=(const Mpeg2Encoder&) = delete;

    /// Encodes one frame. Coded pictures come out through `sink`, later than
    /// their input because of B pictures and lookahead. Returns the number of
    /// pictures written, or -1 on error. Never allocates.
    int encode(const core::Frame& frame, EsSink& sink) noexcept;

    /// Drains the pictures still inside the encoder at the end of a run.
    int flush(EsSink& sink) noexcept;

    /// Moves the rate (statistical multiplexing). The sequence header keeps
    /// signalling the peak rate fixed at open, as ISO 13818-2 requires.
    bool set_rate(int bitrate_kbps, int vbv_maxrate_kbps) noexcept;

    const Mpeg2Config& config() const noexcept;
    /// Largest number of frames between input and output.
    int delay() const noexcept;

    struct Impl;

  private:
    explicit Mpeg2Encoder(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

/// Builds A/53 cc_data user data ("GA94", type 3) from `cc_count` CEA-708
/// triplets. Returns the bytes written to `out` (at most 9 + 3*31), 0 if there
/// are no captions.
std::size_t a53_cc_user_data(const core::Ancillary& anc, std::span<std::uint8_t> out) noexcept;

/// Builds AFD user data ("DTG1") for the active format code. Returns the
/// bytes written, 0 if `anc.afd` is 0 (no AFD).
std::size_t afd_user_data(const core::Ancillary& anc, std::span<std::uint8_t> out) noexcept;

/// 4:2:2 interleaved to planar for the encoder, keeping interlaced chroma in
/// its own field: chroma rows are only ever averaged within one field.
void uyvy_to_planar(const core::Frame& f, std::uint8_t* y, std::uint8_t* u, std::uint8_t* v,
                    bool chroma_420) noexcept;

/// A graph node that encodes its input on its own thread and passes the
/// frame on untouched, so it can sit inline before an output. If the encoder
/// falls behind, frames are counted as dropped; the air path never waits.
class Mpeg2EncodeNode final : public core::Node {
  public:
    Mpeg2EncodeNode(std::string name, std::unique_ptr<Mpeg2Encoder> enc, EsSink& sink,
                    std::size_t queue_frames = 8);
    ~Mpeg2EncodeNode() override;
    void process(const core::Tick& t, const core::FrameRef* in, std::size_t n,
                 core::FrameRef& out) noexcept override;

    /// Stops the thread after encoding what is queued, then flushes.
    void finish() noexcept;

    std::atomic<std::uint64_t> queued{0};
    std::atomic<std::uint64_t> dropped{0};
    std::atomic<std::uint64_t> pictures{0};
    std::atomic<std::uint64_t> errors{0};

  private:
    void run() noexcept;
    std::unique_ptr<Mpeg2Encoder> enc_;
    EsSink& sink_;
    core::MpmcQueue<core::FrameRef> queue_;
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

} // namespace playplay::encode
