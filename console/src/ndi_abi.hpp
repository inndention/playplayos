// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The few parts of the NDI runtime's C interface that PlayPlay OS uses,
// written from its public documentation so the console can load a runtime
// that is installed on the box. Nothing of the NDI SDK is shipped or copied:
// these are only the shapes of the calls and their structures.
#pragma once

#include <cstdint>

namespace playplay::console::ndi_abi {

struct Source {
    const char* name = nullptr; ///< "MACHINE (Source)"
    const char* url = nullptr;  ///< the runtime's own address for it, or null
};

struct FindCreate {
    bool show_local_sources = true;
    const char* groups = nullptr;
    const char* extra_ips = nullptr;
};

enum ColorFormat : int {
    BgrxBgra = 0,
    UyvyBgra = 1,
    RgbxRgba = 2,
    UyvyRgba = 3,
};

enum Bandwidth : int {
    MetadataOnly = -10,
    AudioOnly = 10,
    Lowest = 0,
    Highest = 100,
};

struct RecvCreateV3 {
    Source source;
    ColorFormat color_format = UyvyBgra;
    Bandwidth bandwidth = Highest;
    bool allow_video_fields = false;
    const char* recv_name = nullptr;
};

enum FrameFormat : int {
    Interleaved = 0,
    Progressive = 1,
    Field0 = 2,
    Field1 = 3,
};

constexpr std::uint32_t fourcc(char a, char b, char c, char d) noexcept {
    return std::uint32_t(std::uint8_t(a)) | std::uint32_t(std::uint8_t(b)) << 8 |
           std::uint32_t(std::uint8_t(c)) << 16 | std::uint32_t(std::uint8_t(d)) << 24;
}
constexpr std::uint32_t kUYVY = fourcc('U', 'Y', 'V', 'Y');
constexpr std::uint32_t kBGRA = fourcc('B', 'G', 'R', 'A');
constexpr std::uint32_t kBGRX = fourcc('B', 'G', 'R', 'X');
constexpr std::uint32_t kRGBA = fourcc('R', 'G', 'B', 'A');
constexpr std::uint32_t kRGBX = fourcc('R', 'G', 'B', 'X');

struct VideoFrameV2 {
    int xres = 0, yres = 0;
    std::uint32_t fourcc = kUYVY;
    int frame_rate_n = 30000, frame_rate_d = 1001;
    float picture_aspect_ratio = 0; ///< 0: square pixels
    FrameFormat frame_format = Progressive;
    std::int64_t timecode = INT64_MAX; ///< INT64_MAX: the runtime makes one up
    std::uint8_t* data = nullptr;
    int line_stride = 0; ///< bytes per row
    const char* metadata = nullptr;
    std::int64_t timestamp = 0;
};

enum FrameType : int {
    None = 0,
    Video = 1,
    Audio = 2,
    Metadata = 3,
    Error = 4,
    StatusChange = 100,
};

struct SendCreate {
    const char* name = nullptr;
    const char* groups = nullptr;
    bool clock_video = false;
    bool clock_audio = false;
};

// The entry points, by the names the runtime exports.
using initialize_fn = bool (*)();
using destroy_fn = void (*)();
using version_fn = const char* (*)();
using find_create_v2_fn = void* (*)(const FindCreate*);
using find_destroy_fn = void (*)(void*);
using find_wait_fn = bool (*)(void*, std::uint32_t);
using find_sources_fn = const Source* (*)(void*, std::uint32_t*);
using recv_create_v3_fn = void* (*)(const RecvCreateV3*);
using recv_destroy_fn = void (*)(void*);
using recv_capture_v2_fn = FrameType (*)(void*, VideoFrameV2*, void* audio, void* metadata, std::uint32_t timeout_ms);
using recv_free_video_v2_fn = void (*)(void*, const VideoFrameV2*);
using send_create_fn = void* (*)(const SendCreate*);
using send_destroy_fn = void (*)(void*);
using send_video_v2_fn = void (*)(void*, const VideoFrameV2*);

} // namespace playplay::console::ndi_abi
