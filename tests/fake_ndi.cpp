// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// A made-up NDI runtime for the tests: the same calls the real one exports,
// with two sources that send test pictures, and counters a test can read.
// It is never installed.
#include "../console/src/ndi_abi.hpp"

#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

namespace abi = playplay::console::ndi_abi;

namespace {
std::mutex g_m;
std::atomic<int> g_sent{0}, g_receivers{0};
std::string g_sender;
int g_w = 0, g_h = 0;
std::uint8_t g_first = 0;

const abi::Source kSources[] = {
    {"TEST-BOX (Camera 1)", "127.0.0.1:5961"},
    {"TEST-BOX (Graphics)", "127.0.0.1:5962"},
};

struct Recv {
    std::string name;
    int frame = 0;
};
} // namespace

extern "C" {

__attribute__((visibility("default"))) bool NDIlib_initialize() { return true; }
__attribute__((visibility("default"))) void NDIlib_destroy() {}
__attribute__((visibility("default"))) const char* NDIlib_version() { return "fake NDI 6"; }

__attribute__((visibility("default"))) void* NDIlib_find_create_v2(const abi::FindCreate*) { return new int(0); }
__attribute__((visibility("default"))) void NDIlib_find_destroy(void* f) { delete static_cast<int*>(f); }
__attribute__((visibility("default"))) bool NDIlib_find_wait_for_sources(void* f, std::uint32_t timeout) {
    int& n = *static_cast<int*>(f);
    if (n++ == 0)
        return true; // "something changed" once
    std::this_thread::sleep_for(std::chrono::milliseconds(std::min<std::uint32_t>(timeout, 20)));
    return false;
}
__attribute__((visibility("default"))) const abi::Source* NDIlib_find_get_current_sources(void*, std::uint32_t* n) {
    *n = 2;
    return kSources;
}

__attribute__((visibility("default"))) void* NDIlib_recv_create_v3(const abi::RecvCreateV3* c) {
    if (!c || !c->source.name || std::strstr(c->source.name, "Gone"))
        return nullptr;
    ++g_receivers;
    return new Recv{c->source.name, 0};
}
__attribute__((visibility("default"))) void NDIlib_recv_destroy(void* r) {
    --g_receivers;
    delete static_cast<Recv*>(r);
}
__attribute__((visibility("default"))) abi::FrameType NDIlib_recv_capture_v2(void* rp, abi::VideoFrameV2* v, void*, void*,
                                                                           std::uint32_t timeout) {
    auto* r = static_cast<Recv*>(rp);
    std::this_thread::sleep_for(std::chrono::milliseconds(std::min<std::uint32_t>(timeout, 15)));
    if (r->name.find("Broken") != std::string::npos)
        return abi::Error;
    if (!v)
        return abi::None;
    ++r->frame;
    if (r->name.find("Graphics") != std::string::npos) {
        // 320x180 solid red BGRA.
        v->xres = 320;
        v->yres = 180;
        v->fourcc = abi::kBGRA;
        v->line_stride = 320 * 4;
        v->data = new std::uint8_t[std::size_t(v->line_stride) * 180];
        for (int i = 0; i < 320 * 180; ++i) {
            v->data[i * 4 + 0] = 0;
            v->data[i * 4 + 1] = 0;
            v->data[i * 4 + 2] = 255;
            v->data[i * 4 + 3] = 255;
        }
    } else {
        // 640x360 UYVY: a left half bright, a right half dark.
        v->xres = 640;
        v->yres = 360;
        v->fourcc = abi::kUYVY;
        v->line_stride = 640 * 2;
        v->data = new std::uint8_t[std::size_t(v->line_stride) * 360];
        for (int y = 0; y < 360; ++y)
            for (int x = 0; x < 640; x += 2) {
                std::uint8_t* p = v->data + y * v->line_stride + x * 2;
                const std::uint8_t luma = x < 320 ? 200 : 40;
                p[0] = 128;
                p[1] = luma;
                p[2] = 128;
                p[3] = luma;
            }
    }
    v->frame_rate_n = 30000;
    v->frame_rate_d = 1001;
    v->frame_format = abi::Progressive;
    return abi::Video;
}
__attribute__((visibility("default"))) void NDIlib_recv_free_video_v2(void*, const abi::VideoFrameV2* v) {
    delete[] v->data;
}

__attribute__((visibility("default"))) void* NDIlib_send_create(const abi::SendCreate* c) {
    if (!c || !c->name)
        return nullptr;
    std::lock_guard<std::mutex> l(g_m);
    g_sender = c->name;
    return new int(1);
}
__attribute__((visibility("default"))) void NDIlib_send_destroy(void* s) { delete static_cast<int*>(s); }
__attribute__((visibility("default"))) void NDIlib_send_send_video_v2(void*, const abi::VideoFrameV2* v) {
    std::lock_guard<std::mutex> l(g_m);
    g_w = v->xres;
    g_h = v->yres;
    g_first = v->data ? v->data[1] : 0;
    ++g_sent;
}

// Test hooks.
__attribute__((visibility("default"))) int fakendi_sent() { return g_sent.load(); }
__attribute__((visibility("default"))) int fakendi_receivers() { return g_receivers.load(); }
__attribute__((visibility("default"))) int fakendi_last_w() {
    std::lock_guard<std::mutex> l(g_m);
    return g_w;
}
__attribute__((visibility("default"))) int fakendi_last_h() {
    std::lock_guard<std::mutex> l(g_m);
    return g_h;
}
__attribute__((visibility("default"))) int fakendi_last_luma() {
    std::lock_guard<std::mutex> l(g_m);
    return g_first;
}
__attribute__((visibility("default"))) const char* fakendi_sender() {
    static std::string copy;
    std::lock_guard<std::mutex> l(g_m);
    copy = g_sender;
    return copy.c_str();
}

} // extern "C"
