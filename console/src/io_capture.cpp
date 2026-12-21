// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Camera capture: the graph source, the V4L2 grabber (memory-mapped
// buffers, the size and rate nearest the program's) and a test pattern.
#include "playplay/console/io.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <thread>
#include <unistd.h>

#ifdef PLAYPLAY_CONSOLE_HAVE_MJPEG
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
}
#endif

namespace playplay::console {

namespace {

std::int64_t mono_ms() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

int xioctl(int fd, unsigned long req, void* arg) {
    int r;
    do
        r = ioctl(fd, req, arg);
    while (r < 0 && errno == EINTR);
    return r;
}

std::string err_text(const char* what) { return std::string(what) + ": " + std::strerror(errno); }

} // namespace

bool have_mjpeg() noexcept {
#ifdef PLAYPLAY_CONSOLE_HAVE_MJPEG
    return true;
#else
    return false;
#endif
}

bool convert_planar_to_uyvy(const Planes& p, Frame& dst) noexcept {
    const std::uint32_t sw = p.width, sh = p.height;
    const std::uint32_t dw = dst.desc.width & ~1u, dh = dst.desc.height;
    if (!p.y || !p.u || !p.v || sw < 2 || sh < 1 || dw < 2 || !dst.data || dst.desc.format != core::PixelFormat::UYVY)
        return false;
    std::uint32_t fw = dw, fh = dh;
    if (std::uint64_t(sw) * dh > std::uint64_t(dw) * sh)
        fh = std::uint32_t(std::uint64_t(dw) * sh / sw);
    else
        fw = std::uint32_t(std::uint64_t(dh) * sw / sh) & ~1u;
    fw = std::max(2u, fw);
    fh = std::max(1u, fh);
    const std::uint32_t x0 = ((dw - fw) / 2) & ~1u, y0 = (dh - fh) / 2;
    auto* out = reinterpret_cast<std::uint8_t*>(dst.data);
    if (fw != dw || fh != dh)
        for (std::uint32_t y = 0; y < dh; ++y) {
            std::uint8_t* row = out + std::size_t(y) * dst.stride;
            for (std::uint32_t x = 0; x < dw; x += 2) {
                row[x * 2 + 0] = 128;
                row[x * 2 + 1] = 16;
                row[x * 2 + 2] = 128;
                row[x * 2 + 3] = 16;
            }
        }
    for (std::uint32_t y = 0; y < fh; ++y) {
        const std::uint32_t sy = std::uint32_t(std::uint64_t(y) * sh / fh);
        const std::uint32_t cy = p.chroma_half_height ? sy / 2 : sy;
        const std::uint8_t* yr = p.y + std::size_t(sy) * p.ys;
        const std::uint8_t* ur = p.u + std::size_t(cy) * p.us;
        const std::uint8_t* vr = p.v + std::size_t(cy) * p.vs;
        std::uint8_t* o = out + std::size_t(y + y0) * dst.stride + std::size_t(x0) * 2;
        for (std::uint32_t x = 0; x < fw; x += 2) {
            const std::uint32_t sx0 = std::uint32_t(std::uint64_t(x) * sw / fw);
            const std::uint32_t sx1 = std::min(sw - 1, std::uint32_t(std::uint64_t(x + 1) * sw / fw));
            o[x * 2 + 0] = ur[sx0 / 2];
            o[x * 2 + 1] = yr[sx0];
            o[x * 2 + 2] = vr[sx0 / 2];
            o[x * 2 + 3] = yr[sx1];
        }
    }
    return true;
}

// ------------------------------------------------------------ the source

CameraSource::CameraSource(std::string name, const core::FrameDesc& video)
    : Node(std::move(name), 0), pool_(std::make_unique<core::FramePool>(video, 6)), q_(4) {}

void CameraSource::process(const core::Tick&, const FrameRef*, std::size_t, FrameRef& out) noexcept {
    FrameRef f;
    bool got = false;
    while (q_.try_pop(f)) {
        last_ = std::move(f);
        got = true;
    }
    if (clear_.exchange(false, std::memory_order_acq_rel)) {
        last_ = FrameRef{};
        while (q_.try_pop(f)) {
        }
        got = false;
    }
    const std::int64_t now = mono_ms();
    if (got) {
        last_ms_ = now;
        taken_.fetch_add(1, std::memory_order_relaxed);
    }
    // Nothing new for a second: the camera stopped, show the slate.
    if (last_ && now - last_ms_ > 1000)
        last_ = FrameRef{};
    out = last_;
}

void CameraSource::publish(FrameRef f) noexcept {
    if (!f)
        return;
    pushed_ms_.store(mono_ms(), std::memory_order_relaxed);
    (void)q_.try_push(std::move(f));
}

// ------------------------------------------------------------- V4L2

namespace {

#ifdef PLAYPLAY_CONSOLE_HAVE_MJPEG
class Mjpeg {
  public:
    Mjpeg() {
        const AVCodec* c = avcodec_find_decoder(AV_CODEC_ID_MJPEG);
        if (!c)
            return;
        ctx_ = avcodec_alloc_context3(c);
        if (!ctx_)
            return;
        ctx_->thread_count = 2;
        if (avcodec_open2(ctx_, c, nullptr) < 0) {
            avcodec_free_context(&ctx_);
            return;
        }
        pkt_ = av_packet_alloc();
        fr_ = av_frame_alloc();
    }
    ~Mjpeg() {
        av_frame_free(&fr_);
        av_packet_free(&pkt_);
        avcodec_free_context(&ctx_);
    }
    bool ok() const { return ctx_ && pkt_ && fr_; }
    bool decode(const std::uint8_t* p, std::size_t n, Frame& dst) {
        if (!ok() || n == 0)
            return false;
        pkt_->data = const_cast<std::uint8_t*>(p);
        pkt_->size = int(n);
        if (avcodec_send_packet(ctx_, pkt_) < 0)
            return false;
        if (avcodec_receive_frame(ctx_, fr_) < 0)
            return false;
        Planes pl;
        pl.y = fr_->data[0];
        pl.u = fr_->data[1];
        pl.v = fr_->data[2];
        pl.ys = std::uint32_t(fr_->linesize[0]);
        pl.us = std::uint32_t(fr_->linesize[1]);
        pl.vs = std::uint32_t(fr_->linesize[2]);
        pl.width = std::uint32_t(fr_->width);
        pl.height = std::uint32_t(fr_->height);
        const auto f = AVPixelFormat(fr_->format);
        if (f == AV_PIX_FMT_YUVJ420P || f == AV_PIX_FMT_YUV420P)
            pl.chroma_half_height = true;
        else if (f != AV_PIX_FMT_YUVJ422P && f != AV_PIX_FMT_YUV422P) {
            av_frame_unref(fr_);
            return false;
        }
        const bool ok_ = convert_planar_to_uyvy(pl, dst);
        av_frame_unref(fr_);
        return ok_;
    }

  private:
    AVCodecContext* ctx_ = nullptr;
    AVPacket* pkt_ = nullptr;
    AVFrame* fr_ = nullptr;
};
#endif

class V4l2Grabber final : public Grabber {
  public:
    V4l2Grabber(VideoDevice d, core::FrameDesc want) : d_(std::move(d)), want_(want) {}
    ~V4l2Grabber() override { close_all(); }

    bool open(std::string* error) override {
        fd_ = ::open(d_.node.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
        if (fd_ < 0)
            return fail(error, err_text(d_.node.c_str()));
        v4l2_capability cap{};
        if (xioctl(fd_, VIDIOC_QUERYCAP, &cap) < 0)
            return fail(error, err_text("not a video device"));
        const std::uint32_t caps = (cap.capabilities & V4L2_CAP_DEVICE_CAPS) ? cap.device_caps : cap.capabilities;
        if (!(caps & V4L2_CAP_VIDEO_CAPTURE) || !(caps & V4L2_CAP_STREAMING))
            return fail(error, "the device does not capture video");

        // The formats it offers, best first.
        std::vector<std::uint32_t> offered;
        for (std::uint32_t i = 0; i < 64; ++i) {
            v4l2_fmtdesc fd{};
            fd.index = i;
            fd.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            if (xioctl(fd_, VIDIOC_ENUM_FMT, &fd) < 0)
                break;
            offered.push_back(fd.pixelformat);
        }
        std::vector<std::uint32_t> prefer = {fourcc("UYVY"), fourcc("YUYV"), fourcc("NV12")};
        if (have_mjpeg())
            prefer.push_back(fourcc("MJPG"));
        // At the program size or above, an uncompressed format may only run
        // slowly on USB 2; a camera that also offers MJPEG gets MJPEG then.
        std::vector<std::pair<std::uint32_t, std::pair<std::uint32_t, std::uint32_t>>> tries;
        for (std::uint32_t f : prefer)
            if (std::find(offered.begin(), offered.end(), f) != offered.end())
                tries.push_back({f, best_size(f)});
        if (tries.empty())
            return fail(error, "no format this console can read (offers " + list(offered) + ")");
        std::sort(tries.begin(), tries.end(), [&](const auto& a, const auto& b) {
            // Bigger area first (up to the program size), then the preference order.
            const auto area = [&](const auto& t) {
                return std::min<std::uint64_t>(std::uint64_t(t.second.first) * t.second.second,
                                               std::uint64_t(want_.width) * want_.height);
            };
            if (area(a) != area(b))
                return area(a) > area(b);
            return std::find(prefer.begin(), prefer.end(), a.first) < std::find(prefer.begin(), prefer.end(), b.first);
        });
        // A big uncompressed picture where MJPEG also fits: take MJPEG.
        if (have_mjpeg() && tries.size() > 1 && tries[0].first != fourcc("MJPG")) {
            for (const auto& t : tries)
                if (t.first == fourcc("MJPG") && t.second == tries[0].second &&
                    std::uint64_t(t.second.first) * t.second.second >= 1280ull * 720ull) {
                    tries.insert(tries.begin(), t);
                    break;
                }
        }

        v4l2_format fmt{};
        fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        fmt.fmt.pix.pixelformat = tries[0].first;
        fmt.fmt.pix.width = tries[0].second.first;
        fmt.fmt.pix.height = tries[0].second.second;
        fmt.fmt.pix.field = V4L2_FIELD_ANY;
        if (xioctl(fd_, VIDIOC_S_FMT, &fmt) < 0)
            return fail(error, err_text("set format"));
        cf_.fourcc = fmt.fmt.pix.pixelformat;
        cf_.width = fmt.fmt.pix.width;
        cf_.height = fmt.fmt.pix.height;
        cf_.stride = fmt.fmt.pix.bytesperline;

        // The frame rate nearest the program's.
        v4l2_streamparm parm{};
        parm.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        if (xioctl(fd_, VIDIOC_G_PARM, &parm) == 0 && (parm.parm.capture.capability & V4L2_CAP_TIMEPERFRAME)) {
            parm.parm.capture.timeperframe.numerator = std::uint32_t(want_.rate.den);
            parm.parm.capture.timeperframe.denominator = std::uint32_t(want_.rate.num);
            (void)xioctl(fd_, VIDIOC_S_PARM, &parm);
            (void)xioctl(fd_, VIDIOC_G_PARM, &parm);
        }
        if (parm.parm.capture.timeperframe.numerator)
            fps_ = double(parm.parm.capture.timeperframe.denominator) / parm.parm.capture.timeperframe.numerator;

        v4l2_requestbuffers req{};
        req.count = 4;
        req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        req.memory = V4L2_MEMORY_MMAP;
        if (xioctl(fd_, VIDIOC_REQBUFS, &req) < 0 || req.count < 2)
            return fail(error, err_text("buffers"));
        for (std::uint32_t i = 0; i < req.count; ++i) {
            v4l2_buffer b{};
            b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            b.memory = V4L2_MEMORY_MMAP;
            b.index = i;
            if (xioctl(fd_, VIDIOC_QUERYBUF, &b) < 0)
                return fail(error, err_text("query buffer"));
            void* p = mmap(nullptr, b.length, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, b.m.offset);
            if (p == MAP_FAILED)
                return fail(error, err_text("map buffer"));
            bufs_.push_back({p, b.length});
            if (xioctl(fd_, VIDIOC_QBUF, &b) < 0)
                return fail(error, err_text("queue buffer"));
        }
        int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        if (xioctl(fd_, VIDIOC_STREAMON, &type) < 0)
            return fail(error, err_text("start"));
        streaming_ = true;
        return true;
    }

    bool grab(Frame& dst, int timeout_ms, std::string* error) override {
        pollfd p{fd_, POLLIN, 0};
        const int r = ::poll(&p, 1, timeout_ms);
        if (r < 0 && errno != EINTR)
            return fail(error, err_text("wait"));
        if (r <= 0)
            return false;
        if (p.revents & (POLLERR | POLLHUP))
            return fail(error, "the camera was unplugged");
        v4l2_buffer b{};
        b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        b.memory = V4L2_MEMORY_MMAP;
        if (xioctl(fd_, VIDIOC_DQBUF, &b) < 0) {
            if (errno == EAGAIN)
                return false;
            return fail(error, errno == ENODEV ? std::string("the camera was unplugged") : err_text("read"));
        }
        bool ok = false;
        if (b.index < bufs_.size() && !(b.flags & V4L2_BUF_FLAG_ERROR)) {
            const auto* src = static_cast<const std::uint8_t*>(bufs_[b.index].first);
            if (cf_.fourcc == fourcc("MJPG")) {
#ifdef PLAYPLAY_CONSOLE_HAVE_MJPEG
                if (!mjpeg_)
                    mjpeg_ = std::make_unique<Mjpeg>();
                ok = mjpeg_->decode(src, b.bytesused, dst);
#endif
            } else {
                ok = convert_to_uyvy(src, b.bytesused ? b.bytesused : bufs_[b.index].second, cf_, dst);
            }
        }
        if (xioctl(fd_, VIDIOC_QBUF, &b) < 0)
            return fail(error, err_text("requeue"));
        return ok;
    }

    std::string describe() const override {
        char b[96];
        std::snprintf(b, sizeof b, "%ux%u %s %.0f fps", cf_.width, cf_.height, fourcc_text(cf_.fourcc).c_str(), fps_);
        return b;
    }

  private:
    bool fail(std::string* error, std::string why) {
        if (error)
            *error = std::move(why);
        return false;
    }
    static std::string list(const std::vector<std::uint32_t>& f) {
        std::string s;
        for (auto x : f)
            s += (s.empty() ? "" : " ") + fourcc_text(x);
        return s.empty() ? "nothing" : s;
    }
    // The device's size nearest the program's: the smallest at or above it,
    // else the biggest below.
    std::pair<std::uint32_t, std::uint32_t> best_size(std::uint32_t f) {
        std::vector<std::pair<std::uint32_t, std::uint32_t>> sizes;
        for (std::uint32_t i = 0; i < 256; ++i) {
            v4l2_frmsizeenum fs{};
            fs.index = i;
            fs.pixel_format = f;
            if (xioctl(fd_, VIDIOC_ENUM_FRAMESIZES, &fs) < 0)
                break;
            if (fs.type == V4L2_FRMSIZE_TYPE_DISCRETE) {
                sizes.push_back({fs.discrete.width, fs.discrete.height});
            } else {
                const auto& s = fs.stepwise;
                return {std::clamp(want_.width, s.min_width, s.max_width), std::clamp(want_.height, s.min_height, s.max_height)};
            }
        }
        if (sizes.empty())
            return {want_.width, want_.height};
        std::pair<std::uint32_t, std::uint32_t> best{0, 0}, biggest{0, 0};
        for (const auto& s : sizes) {
            if (std::uint64_t(s.first) * s.second > std::uint64_t(biggest.first) * biggest.second)
                biggest = s;
            if (s.first >= want_.width && s.second >= want_.height &&
                (best.first == 0 || std::uint64_t(s.first) * s.second < std::uint64_t(best.first) * best.second))
                best = s;
        }
        return best.first ? best : biggest;
    }
    void close_all() {
        if (fd_ >= 0 && streaming_) {
            int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            (void)xioctl(fd_, VIDIOC_STREAMOFF, &type);
        }
        for (auto& b : bufs_)
            munmap(b.first, b.second);
        bufs_.clear();
        if (fd_ >= 0)
            ::close(fd_);
        fd_ = -1;
    }

    VideoDevice d_;
    core::FrameDesc want_;
    int fd_ = -1;
    bool streaming_ = false;
    CaptureFormat cf_;
    double fps_ = 0;
    std::vector<std::pair<void*, std::size_t>> bufs_;
#ifdef PLAYPLAY_CONSOLE_HAVE_MJPEG
    std::unique_ptr<Mjpeg> mjpeg_;
#endif
};

class PatternGrabber final : public Grabber {
  public:
    PatternGrabber(core::FrameDesc want, int fps) : want_(want), fps_(std::max(1, fps)) {}
    bool open(std::string*) override {
        next_ = std::chrono::steady_clock::now();
        return true;
    }
    bool grab(Frame& dst, int timeout_ms, std::string*) override {
        const auto period = std::chrono::microseconds(1000000 / fps_);
        const auto now = std::chrono::steady_clock::now();
        if (next_ > now) {
            if (next_ - now > std::chrono::milliseconds(timeout_ms)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(timeout_ms));
                return false;
            }
            std::this_thread::sleep_until(next_);
        }
        next_ += period;
        if (next_ < std::chrono::steady_clock::now())
            next_ = std::chrono::steady_clock::now() + period;
        if (!dst.data || dst.desc.format != core::PixelFormat::UYVY)
            return false;
        // A slow colour sweep with a bright bar crossing it.
        const std::uint32_t w = dst.desc.width & ~1u, h = dst.desc.height;
        const std::uint32_t bar = std::uint32_t((n_ * 8) % (w ? w : 1));
        auto* out = reinterpret_cast<std::uint8_t*>(dst.data);
        for (std::uint32_t y = 0; y < h; ++y) {
            std::uint8_t* row = out + std::size_t(y) * dst.stride;
            const std::uint8_t u = std::uint8_t(64 + (y * 128) / (h ? h : 1));
            for (std::uint32_t x = 0; x < w; x += 2) {
                const bool on = x + 32 > bar && x < bar + 32;
                row[x * 2 + 0] = u;
                row[x * 2 + 1] = on ? std::uint8_t(235) : std::uint8_t(40 + (x * 120) / (w ? w : 1));
                row[x * 2 + 2] = std::uint8_t(192 - (n_ % 64));
                row[x * 2 + 3] = on ? std::uint8_t(235) : std::uint8_t(40 + (x * 120) / (w ? w : 1));
            }
        }
        ++n_;
        return true;
    }
    std::string describe() const override {
        return std::to_string(want_.width) + "x" + std::to_string(want_.height) + " test pattern " +
               std::to_string(fps_) + " fps";
    }

  private:
    core::FrameDesc want_;
    int fps_;
    std::uint64_t n_ = 0;
    std::chrono::steady_clock::time_point next_;
};

} // namespace

std::unique_ptr<Grabber> v4l2_grabber(const VideoDevice& d, const core::FrameDesc& want) {
    return std::make_unique<V4l2Grabber>(d, want);
}

std::unique_ptr<Grabber> pattern_grabber(const core::FrameDesc& want, int fps) {
    return std::make_unique<PatternGrabber>(want, fps);
}

} // namespace playplay::console
