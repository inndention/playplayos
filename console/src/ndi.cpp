// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// NDI through the runtime installed on the box, loaded with dlopen.
#include "playplay/console/ndi.hpp"

#include "ndi_abi.hpp"
#include "playplay/core/frame.hpp"

#include <dlfcn.h>

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <mutex>

namespace playplay::console {
namespace {

namespace abi = ndi_abi;

struct Runtime {
    void* lib = nullptr;
    NdiStatus status;
    abi::initialize_fn initialize = nullptr;
    abi::version_fn version = nullptr;
    abi::find_create_v2_fn find_create = nullptr;
    abi::find_destroy_fn find_destroy = nullptr;
    abi::find_wait_fn find_wait = nullptr;
    abi::find_sources_fn find_sources = nullptr;
    abi::recv_create_v3_fn recv_create = nullptr;
    abi::recv_destroy_fn recv_destroy = nullptr;
    abi::recv_capture_v2_fn recv_capture = nullptr;
    abi::recv_free_video_v2_fn recv_free_video = nullptr;
    abi::send_create_fn send_create = nullptr;
    abi::send_destroy_fn send_destroy = nullptr;
    abi::send_video_v2_fn send_video = nullptr;
};

std::mutex g_m;
std::string g_override;
Runtime* g_rt = nullptr; // loaded once, kept for the life of the process

template <class F> bool sym(void* lib, const char* name, F& out) {
    out = reinterpret_cast<F>(::dlsym(lib, name));
    return out != nullptr;
}

std::vector<std::string> candidates() {
    std::vector<std::string> out;
    if (!g_override.empty()) {
        out.push_back(g_override);
        return out;
    }
    if (const char* e = std::getenv("PLAYPLAY_NDI_LIB"); e && *e)
        out.emplace_back(e);
    for (const char* var : {"NDI_RUNTIME_DIR_V6", "NDI_RUNTIME_DIR_V5"})
        if (const char* d = std::getenv(var); d && *d)
            for (const char* so : {"libndi.so.6", "libndi.so.5"})
                out.push_back(std::string(d) + "/" + so);
    for (const char* so : {"libndi.so.6", "libndi.so.5", "libndi.so"})
        out.emplace_back(so);
    return out;
}

Runtime* runtime() {
    std::lock_guard<std::mutex> l(g_m);
    if (g_rt)
        return g_rt;
    auto* rt = new Runtime;
    std::string tried;
    for (const auto& c : candidates()) {
        rt->lib = ::dlopen(c.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (rt->lib) {
            rt->status.library = c;
            break;
        }
    }
    if (!rt->lib) {
        rt->status.why = "the NDI runtime isn't installed on this box (PlayPlay OS doesn't ship it)";
        g_rt = rt;
        return rt;
    }
    void* lib = rt->lib;
    const bool all = sym(lib, "NDIlib_initialize", rt->initialize) && sym(lib, "NDIlib_find_create_v2", rt->find_create) &&
                     sym(lib, "NDIlib_find_destroy", rt->find_destroy) &&
                     sym(lib, "NDIlib_find_wait_for_sources", rt->find_wait) &&
                     sym(lib, "NDIlib_find_get_current_sources", rt->find_sources) &&
                     sym(lib, "NDIlib_recv_create_v3", rt->recv_create) &&
                     sym(lib, "NDIlib_recv_destroy", rt->recv_destroy) &&
                     sym(lib, "NDIlib_recv_capture_v2", rt->recv_capture) &&
                     sym(lib, "NDIlib_recv_free_video_v2", rt->recv_free_video) &&
                     sym(lib, "NDIlib_send_create", rt->send_create) &&
                     sym(lib, "NDIlib_send_destroy", rt->send_destroy) &&
                     sym(lib, "NDIlib_send_send_video_v2", rt->send_video);
    sym(lib, "NDIlib_version", rt->version);
    if (!all) {
        rt->status.why = rt->status.library + " is missing calls PlayPlay OS needs (an NDI 5 or 6 runtime is)";
    } else if (!rt->initialize()) {
        rt->status.why = "the NDI runtime won't start on this processor";
    } else {
        rt->status.ok = true;
        if (rt->version)
            if (const char* v = rt->version())
                rt->status.version = v;
    }
    g_rt = rt;
    return rt;
}

Runtime* ready() {
    Runtime* rt = runtime();
    return rt->status.ok ? rt : nullptr;
}

// BGRA / BGRX / RGBA / RGBX into tightly packed UYVY of the same size (BT.709
// studio range), ready for the letterboxing scaler.
void rgb_to_uyvy(const abi::VideoFrameV2& v, std::vector<std::uint8_t>& out) {
    const bool bgr = v.fourcc == abi::kBGRA || v.fourcc == abi::kBGRX;
    const int w = v.xres & ~1, h = v.yres;
    out.resize(std::size_t(w) * 2 * std::size_t(h));
    for (int y = 0; y < h; ++y) {
        const std::uint8_t* s = v.data + std::size_t(y) * std::size_t(v.line_stride);
        std::uint8_t* d = out.data() + std::size_t(y) * std::size_t(w) * 2;
        for (int x = 0; x < w; x += 2) {
            int yy[2], cb = 0, cr = 0;
            for (int k = 0; k < 2; ++k) {
                const std::uint8_t* p = s + (x + k) * 4;
                const int r = bgr ? p[2] : p[0], g = p[1], b = bgr ? p[0] : p[2];
                yy[k] = 16 + ((47 * r + 157 * g + 16 * b + 128) >> 8);
                cb += 128 + ((-26 * r - 87 * g + 112 * b + 128) >> 8);
                cr += 128 + ((112 * r - 102 * g - 10 * b + 128) >> 8);
            }
            d[x * 2 + 0] = std::uint8_t(cb / 2);
            d[x * 2 + 1] = std::uint8_t(yy[0]);
            d[x * 2 + 2] = std::uint8_t(cr / 2);
            d[x * 2 + 3] = std::uint8_t(yy[1]);
        }
    }
}

class NdiGrabber final : public Grabber {
  public:
    NdiGrabber(std::string name, const core::FrameDesc& want) : name_(std::move(name)), want_(want) {}
    ~NdiGrabber() override {
        if (recv_ && rt_)
            rt_->recv_destroy(recv_);
    }
    bool open(std::string* error) override {
        rt_ = ready();
        if (!rt_) {
            if (error)
                *error = runtime()->status.why;
            return false;
        }
        abi::RecvCreateV3 c;
        c.source.name = name_.c_str();
        c.color_format = abi::UyvyBgra;
        c.bandwidth = abi::Highest;
        c.allow_video_fields = false;
        c.recv_name = "PlayPlay OS";
        recv_ = rt_->recv_create(&c);
        if (!recv_) {
            if (error)
                *error = "the NDI runtime couldn't make a receiver for " + name_;
            return false;
        }
        last_ = now();
        return true;
    }
    bool grab(Frame& dst, int timeout_ms, std::string* error) override {
        const auto until = now() + timeout_ms;
        while (true) {
            const auto left = until - now();
            if (left <= 0)
                break;
            abi::VideoFrameV2 v{};
            const abi::FrameType t = rt_->recv_capture(recv_, &v, nullptr, nullptr, std::uint32_t(left));
            if (t == abi::Video) {
                bool ok = false;
                if (v.data && v.xres > 1 && v.yres > 0) {
                    CaptureFormat f;
                    f.width = std::uint32_t(v.xres);
                    f.height = std::uint32_t(v.yres);
                    if (v.fourcc == abi::kUYVY) {
                        f.fourcc = fourcc("UYVY");
                        f.stride = std::uint32_t(v.line_stride);
                        ok = convert_to_uyvy(v.data, std::size_t(v.line_stride) * std::size_t(v.yres), f, dst);
                    } else if (v.fourcc == abi::kBGRA || v.fourcc == abi::kBGRX || v.fourcc == abi::kRGBA ||
                               v.fourcc == abi::kRGBX) {
                        rgb_to_uyvy(v, tmp_);
                        f.fourcc = fourcc("UYVY");
                        f.width = std::uint32_t(v.xres & ~1);
                        f.stride = f.width * 2;
                        ok = convert_to_uyvy(tmp_.data(), tmp_.size(), f, dst);
                    }
                    w_ = v.xres;
                    h_ = v.yres;
                    if (v.frame_rate_d > 0)
                        fps_ = double(v.frame_rate_n) / v.frame_rate_d;
                }
                rt_->recv_free_video(recv_, &v);
                if (ok) {
                    last_ = now();
                    return true;
                }
                if (error)
                    *error = "the NDI source sends a picture format PlayPlay OS doesn't read";
                return false;
            }
            if (t == abi::Error) {
                if (error)
                    *error = "the NDI connection to " + name_ + " broke";
                return false;
            }
        }
        if (now() - last_ > 10000) {
            if (error)
                *error = "no picture from " + name_ + " for 10 seconds";
            return false;
        }
        return false;
    }
    std::string describe() const override {
        if (!w_)
            return "NDI " + name_ + " (waiting for its first picture)";
        char b[96];
        std::snprintf(b, sizeof b, "NDI %dx%d %.2f fps", w_, h_, fps_);
        return b;
    }

  private:
    static std::int64_t now() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now().time_since_epoch())
            .count();
    }
    std::string name_;
    core::FrameDesc want_;
    Runtime* rt_ = nullptr;
    void* recv_ = nullptr;
    std::vector<std::uint8_t> tmp_;
    std::int64_t last_ = 0;
    int w_ = 0, h_ = 0;
    double fps_ = 0;
};

class Sender final : public NdiSender {
  public:
    Sender(Runtime* rt, void* s) : rt_(rt), s_(s) {}
    ~Sender() override { rt_->send_destroy(s_); }
    bool send(const std::uint8_t* uyvy, std::uint32_t width, std::uint32_t height, std::uint32_t stride,
              core::Rate rate) override {
        if (!uyvy || width < 2 || !height)
            return false;
        abi::VideoFrameV2 v;
        v.xres = int(width);
        v.yres = int(height);
        v.fourcc = abi::kUYVY;
        v.frame_rate_n = rate.valid() ? int(rate.num) : 30000;
        v.frame_rate_d = rate.valid() ? int(rate.den) : 1001;
        v.picture_aspect_ratio = float(width) / float(height);
        v.frame_format = abi::Progressive;
        v.data = const_cast<std::uint8_t*>(uyvy); // the runtime only reads it
        v.line_stride = int(stride);
        rt_->send_video(s_, &v);
        return true;
    }

  private:
    Runtime* rt_;
    void* s_;
};

} // namespace

NdiStatus ndi_status() { return runtime()->status; }

void ndi_use_library(const std::string& path) {
    std::lock_guard<std::mutex> l(g_m);
    if (!g_rt)
        g_override = path;
}

bool ndi_name_ok(const std::string& name) {
    if (name.empty() || name.size() > 120)
        return false;
    for (char c : name)
        if (static_cast<unsigned char>(c) < 0x20 || c == 0x7F || c == '|')
            return false;
    return true;
}

std::string ndi_node(const std::string& source_name) { return "ndi://" + source_name; }
bool is_ndi_node(const std::string& node) { return node.rfind("ndi://", 0) == 0 && node.size() > 6; }
std::string ndi_name_of(const std::string& node) { return is_ndi_node(node) ? node.substr(6) : std::string(); }

std::vector<NetSource> ndi_find(int wait_ms) {
    std::vector<NetSource> out;
    Runtime* rt = ready();
    if (!rt)
        return out;
    abi::FindCreate fc;
    fc.show_local_sources = true;
    void* f = rt->find_create(&fc);
    if (!f)
        return out;
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(wait_ms);
    while (std::chrono::steady_clock::now() < until) {
        const auto left =
            std::chrono::duration_cast<std::chrono::milliseconds>(until - std::chrono::steady_clock::now()).count();
        if (left <= 0 || !rt->find_wait(f, std::uint32_t(left)))
            break;
    }
    std::uint32_t n = 0;
    const abi::Source* s = rt->find_sources(f, &n);
    for (std::uint32_t i = 0; s && i < n && i < 256; ++i) {
        if (!s[i].name || !ndi_name_ok(s[i].name))
            continue;
        NetSource x;
        x.kind = NetKind::Ndi;
        x.name = s[i].name;
        x.service = x.name;
        x.url = ndi_node(x.name);
        if (s[i].url) {
            std::string a = s[i].url;
            x.address = a.substr(0, a.find(':'));
        }
        x.id = "ndi-" + device_id(x.name);
        out.push_back(std::move(x));
    }
    rt->find_destroy(f);
    return out;
}

std::unique_ptr<Grabber> ndi_grabber(const std::string& source_name, const core::FrameDesc& want) {
    return std::make_unique<NdiGrabber>(source_name, want);
}

std::unique_ptr<NdiSender> ndi_sender(const std::string& name, std::string* error) {
    Runtime* rt = ready();
    if (!rt) {
        if (error)
            *error = runtime()->status.why;
        return nullptr;
    }
    if (!ndi_name_ok(name)) {
        if (error)
            *error = "an NDI name is 1 to 120 printable characters";
        return nullptr;
    }
    abi::SendCreate sc;
    sc.name = name.c_str();
    sc.clock_video = false;
    sc.clock_audio = false;
    void* s = rt->send_create(&sc);
    if (!s) {
        if (error)
            *error = "the NDI runtime couldn't make a sender called " + name;
        return nullptr;
    }
    return std::make_unique<Sender>(rt, s);
}

} // namespace playplay::console
