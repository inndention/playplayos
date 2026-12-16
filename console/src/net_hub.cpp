// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Network cameras, part 2: PTZ heads (ONVIF, VISCA, UVC), the stream
// reader and the net hub that searches, keeps the camera list and runs PTZ
// commands on its own thread.
#include "playplay/cast/discover.hpp"
#include "playplay/core/tiers.hpp"
#include "playplay/console/net.hpp"
#include "playplay/console/ndi.hpp"
#include "playplay/console/settings.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <set>
#include <sstream>

extern char** environ;

namespace playplay::console {

bool soap_call(const std::string& url, const std::string& action, const std::string& body, const OnvifAuth* auth,
               std::string& reply, std::string* error, int timeout_ms);

namespace {

std::int64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

void set_err(std::string* e, std::string s) {
    if (e)
        *e = std::move(s);
}

bool resolve4(const std::string& host, std::uint16_t port, sockaddr_in& out) {
    out = {};
    out.sin_family = AF_INET;
    out.sin_port = htons(port);
    if (::inet_pton(AF_INET, host.c_str(), &out.sin_addr) == 1)
        return true;
    addrinfo hints{};
    hints.ai_family = AF_INET;
    addrinfo* res = nullptr;
    if (::getaddrinfo(host.c_str(), nullptr, &hints, &res) != 0 || !res)
        return false;
    out.sin_addr = reinterpret_cast<sockaddr_in*>(res->ai_addr)->sin_addr;
    ::freeaddrinfo(res);
    return true;
}

// ------------------------------------------------------------------ VISCA

class ViscaPtz final : public Ptz {
  public:
    ViscaPtz(std::string kind, std::string host, std::uint16_t port)
        : kind_(std::move(kind)), host_(std::move(host)),
          port_(port ? port : kind_ == "visca-ip" ? 52381 : kind_ == "visca-tcp" ? 5678 : 1259) {}
    ~ViscaPtz() override {
        if (fd_ >= 0)
            ::close(fd_);
    }
    bool move(double pan, double tilt, double zoom, std::string* e) override {
        return send(visca_pan_tilt(pan, tilt), e) && send(visca_zoom(zoom), e);
    }
    bool preset(int n, bool save, std::string* e) override { return send(visca_preset(n, save), e); }
    bool home(std::string* e) override { return send(visca_home(), e); }
    std::string describe() const override { return kind_ + " " + host_ + ":" + std::to_string(port_); }

  private:
    bool connect(std::string* e) {
        if (fd_ >= 0)
            return true;
        sockaddr_in a{};
        if (!resolve4(host_, port_, a)) {
            set_err(e, "can't find " + host_);
            return false;
        }
        const bool tcp = kind_ == "visca-tcp";
        fd_ = ::socket(AF_INET, (tcp ? SOCK_STREAM : SOCK_DGRAM) | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        if (fd_ < 0) {
            set_err(e, "no socket");
            return false;
        }
        const int r = ::connect(fd_, reinterpret_cast<sockaddr*>(&a), sizeof a);
        if (r != 0 && errno == EINPROGRESS) {
            pollfd p{fd_, POLLOUT, 0};
            int soerr = 0;
            socklen_t sl = sizeof soerr;
            if (::poll(&p, 1, 2000) != 1 || ::getsockopt(fd_, SOL_SOCKET, SO_ERROR, &soerr, &sl) != 0 || soerr) {
                ::close(fd_);
                fd_ = -1;
                set_err(e, "the camera at " + host_ + " didn't answer");
                return false;
            }
        } else if (r != 0) {
            ::close(fd_);
            fd_ = -1;
            set_err(e, "can't reach " + host_);
            return false;
        }
        if (kind_ == "visca-ip") { // reset the camera's sequence count
            const std::uint8_t reset[] = {0x02, 0x00, 0x00, 0x01, 0, 0, 0, 0, 0x01};
            (void)::send(fd_, reset, sizeof reset, MSG_NOSIGNAL);
            seq_ = 1;
        }
        return true;
    }
    bool send(const std::vector<std::uint8_t>& cmd, std::string* e) {
        if (!connect(e))
            return false;
        drain();
        const std::vector<std::uint8_t> pkt = kind_ == "visca-ip" ? visca_over_ip(cmd, seq_++) : cmd;
        if (::send(fd_, pkt.data(), pkt.size(), MSG_NOSIGNAL) != ssize_t(pkt.size())) {
            ::close(fd_);
            fd_ = -1;
            set_err(e, "the camera at " + host_ + " closed the connection");
            return false;
        }
        return true;
    }
    void drain() { // replies (ACK, completion) are not needed
        std::uint8_t buf[256];
        while (::recv(fd_, buf, sizeof buf, MSG_DONTWAIT) > 0) {
        }
    }
    std::string kind_, host_;
    std::uint16_t port_;
    int fd_ = -1;
    std::uint32_t seq_ = 1;
};

// ------------------------------------------------------------------ ONVIF

class OnvifPtz final : public Ptz {
  public:
    OnvifPtz(std::string url, std::string profile, OnvifAuth a)
        : url_(std::move(url)), profile_(std::move(profile)), auth_(std::move(a)) {}
    bool move(double pan, double tilt, double zoom, std::string* e) override {
        if (pan == 0 && tilt == 0 && zoom == 0)
            return call("Stop", "<Stop xmlns=\"http://www.onvif.org/ver20/ptz/wsdl\"><ProfileToken>" + tok() +
                                    "</ProfileToken><PanTilt>true</PanTilt><Zoom>true</Zoom></Stop>",
                        e);
        char v[200];
        std::snprintf(v, sizeof v,
                      "<PanTilt xmlns=\"http://www.onvif.org/ver10/schema\" x=\"%.3f\" y=\"%.3f\"/>"
                      "<Zoom xmlns=\"http://www.onvif.org/ver10/schema\" x=\"%.3f\"/>",
                      std::clamp(pan, -1.0, 1.0), std::clamp(tilt, -1.0, 1.0), std::clamp(zoom, -1.0, 1.0));
        return call("ContinuousMove", "<ContinuousMove xmlns=\"http://www.onvif.org/ver20/ptz/wsdl\"><ProfileToken>" +
                                          tok() + "</ProfileToken><Velocity>" + v + "</Velocity></ContinuousMove>",
                    e);
    }
    bool preset(int n, bool save, std::string* e) override {
        std::string x;
        if (!soap_call(url_, std::string(kNs) + "/GetPresets",
                       "<GetPresets xmlns=\"http://www.onvif.org/ver20/ptz/wsdl\"><ProfileToken>" + tok() +
                           "</ProfileToken></GetPresets>",
                       a(), x, e, 3000))
            return false;
        const std::string t = preset_token(x, n);
        if (save)
            return call("SetPreset", "<SetPreset xmlns=\"http://www.onvif.org/ver20/ptz/wsdl\"><ProfileToken>" + tok() +
                                         "</ProfileToken><PresetName>" + std::to_string(n) + "</PresetName>" +
                                         (t.empty() ? std::string() : "<PresetToken>" + xml_escape(t) + "</PresetToken>") +
                                         "</SetPreset>",
                        e);
        if (t.empty()) {
            set_err(e, "the camera has no preset " + std::to_string(n));
            return false;
        }
        return call("GotoPreset", "<GotoPreset xmlns=\"http://www.onvif.org/ver20/ptz/wsdl\"><ProfileToken>" + tok() +
                                      "</ProfileToken><PresetToken>" + xml_escape(t) + "</PresetToken></GotoPreset>",
                    e);
    }
    bool home(std::string* e) override {
        return call("GotoHomePosition", "<GotoHomePosition xmlns=\"http://www.onvif.org/ver20/ptz/wsdl\"><ProfileToken>" +
                                            tok() + "</ProfileToken></GotoHomePosition>",
                    e);
    }
    std::string describe() const override { return "onvif " + url_; }

  private:
    static constexpr const char* kNs = "http://www.onvif.org/ver20/ptz/wsdl";
    const OnvifAuth* a() const { return auth_.user.empty() ? nullptr : &auth_; }
    std::string tok() const { return xml_escape(profile_); }
    bool call(const std::string& op, const std::string& body, std::string* e) {
        std::string x;
        return soap_call(url_, std::string(kNs) + "/" + op, body, a(), x, e, 3000);
    }
    std::string url_, profile_;
    OnvifAuth auth_;
};

// -------------------------------------------------------------------- UVC

struct Ctl {
    bool have = false;
    std::int32_t min = 0, max = 0, step = 1, def = 0;
};

Ctl query(int fd, std::uint32_t id) {
    v4l2_queryctrl q{};
    q.id = id;
    Ctl c;
    if (::ioctl(fd, VIDIOC_QUERYCTRL, &q) == 0 && !(q.flags & V4L2_CTRL_FLAG_DISABLED)) {
        c.have = true;
        c.min = q.minimum;
        c.max = q.maximum;
        c.step = q.step > 0 ? q.step : 1;
        c.def = q.default_value;
    }
    return c;
}

class UvcPtz final : public Ptz {
  public:
    explicit UvcPtz(std::string node) : node_(std::move(node)) {}
    ~UvcPtz() override {
        if (fd_ >= 0)
            ::close(fd_);
    }
    bool move(double pan, double tilt, double zoom, std::string* e) override {
        if (!open(e))
            return false;
        bool any = false;
        any |= axis(V4L2_CID_PAN_SPEED, V4L2_CID_PAN_RELATIVE, V4L2_CID_PAN_ABSOLUTE, pan);
        any |= axis(V4L2_CID_TILT_SPEED, V4L2_CID_TILT_RELATIVE, V4L2_CID_TILT_ABSOLUTE, tilt);
        any |= axis(V4L2_CID_ZOOM_CONTINUOUS, V4L2_CID_ZOOM_RELATIVE, V4L2_CID_ZOOM_ABSOLUTE, zoom);
        if (!any && (pan != 0 || tilt != 0 || zoom != 0)) {
            set_err(e, "this camera can't move that way");
            return false;
        }
        return true;
    }
    bool preset(int n, bool save, std::string* e) override {
        if (!open(e))
            return false;
        const std::uint32_t ids[] = {V4L2_CID_PAN_ABSOLUTE, V4L2_CID_TILT_ABSOLUTE, V4L2_CID_ZOOM_ABSOLUTE};
        if (save) {
            std::map<std::uint32_t, std::int32_t> pos;
            for (std::uint32_t id : ids)
                if (query(fd_, id).have) {
                    v4l2_control c{id, 0};
                    if (::ioctl(fd_, VIDIOC_G_CTRL, &c) == 0)
                        pos[id] = c.value;
                }
            if (pos.empty()) {
                set_err(e, "this camera can't say where it points, so it can't keep presets");
                return false;
            }
            presets_[n] = std::move(pos);
            return true;
        }
        auto it = presets_.find(n);
        if (it == presets_.end()) {
            set_err(e, "preset " + std::to_string(n) + " isn't saved yet");
            return false;
        }
        for (const auto& [id, v] : it->second)
            set(id, v);
        return true;
    }
    bool home(std::string* e) override {
        if (!open(e))
            return false;
        bool any = false;
        for (std::uint32_t id : {std::uint32_t(V4L2_CID_PAN_ABSOLUTE), std::uint32_t(V4L2_CID_TILT_ABSOLUTE)}) {
            const Ctl c = query(fd_, id);
            if (c.have)
                any |= set(id, std::clamp(0, c.min, c.max));
        }
        if (const Ctl z = query(fd_, V4L2_CID_ZOOM_ABSOLUTE); z.have)
            any |= set(V4L2_CID_ZOOM_ABSOLUTE, z.min);
        if (!any)
            set_err(e, "this camera has no home position");
        return any;
    }
    std::string describe() const override { return "usb " + node_; }

  private:
    bool open(std::string* e) {
        if (fd_ >= 0)
            return true;
        fd_ = ::open(node_.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
        if (fd_ < 0)
            set_err(e, "can't open " + node_ + ": " + std::strerror(errno));
        return fd_ >= 0;
    }
    bool set(std::uint32_t id, std::int32_t v) {
        v4l2_control c{id, v};
        return ::ioctl(fd_, VIDIOC_S_CTRL, &c) == 0;
    }
    /// A speed control if there is one, else one step of a relative or
    /// absolute one (a tenth of the range).
    bool axis(std::uint32_t speed_id, std::uint32_t rel_id, std::uint32_t abs_id, double v) {
        if (const Ctl s = query(fd_, speed_id); s.have) {
            const std::int32_t top = v >= 0 ? s.max : -s.min;
            const auto val = std::int32_t(std::lround(std::clamp(v, -1.0, 1.0) * top));
            return set(speed_id, std::clamp(val, s.min, s.max));
        }
        if (v == 0)
            return false;
        if (const Ctl r = query(fd_, rel_id); r.have) {
            const std::int32_t stepv = std::max(r.step, (r.max - r.min) / 20);
            return set(rel_id, v > 0 ? stepv : -stepv);
        }
        if (const Ctl a = query(fd_, abs_id); a.have) {
            v4l2_control c{abs_id, 0};
            if (::ioctl(fd_, VIDIOC_G_CTRL, &c) != 0)
                return false;
            const std::int32_t stepv = std::max(a.step, (a.max - a.min) / 10);
            return set(abs_id, std::clamp(c.value + (v > 0 ? stepv : -stepv), a.min, a.max));
        }
        return false;
    }
    std::string node_;
    int fd_ = -1;
    std::map<int, std::map<std::uint32_t, std::int32_t>> presets_;
};

// ---------------------------------------------------------------- streams

std::string ffmpeg_path() {
    const char* p = std::getenv("PATH");
    std::string path = p && *p ? p : "/usr/local/bin:/usr/bin:/bin";
    std::size_t a = 0;
    while (a <= path.size()) {
        const std::size_t b = path.find(':', a);
        const std::string dir = path.substr(a, b == std::string::npos ? std::string::npos : b - a);
        if (!dir.empty()) {
            const std::string f = dir + "/ffmpeg";
            if (::access(f.c_str(), X_OK) == 0)
                return f;
        }
        if (b == std::string::npos)
            break;
        a = b + 1;
    }
    return {};
}

class StreamGrabber final : public Grabber {
  public:
    StreamGrabber(std::string url, const core::FrameDesc& want) : url_(std::move(url)), want_(want) {}
    ~StreamGrabber() override { close_proc(); }

    bool open(std::string* error) override {
        if (!stream_url_ok(url_)) {
            set_err(error, "that isn't a stream address PlayPlay reads");
            return false;
        }
        const std::string ff = ffmpeg_path();
        if (ff.empty()) {
            set_err(error, "network cameras need ffmpeg, which isn't installed");
            return false;
        }
        const std::uint32_t w = want_.width & ~1u, h = want_.height;
        if (w == 0 || h == 0) {
            set_err(error, "no picture size");
            return false;
        }
        char vf[256];
        const auto rn = want_.rate.valid() ? want_.rate.num : 30000, rd = want_.rate.valid() ? want_.rate.den : 1001;
        std::snprintf(vf, sizeof vf,
                      "scale=%u:%u:force_original_aspect_ratio=decrease,pad=%u:%u:(ow-iw)/2:(oh-ih)/2:black,"
                      "fps=%lld/%lld,format=uyvy422",
                      w, h, w, h, static_cast<long long>(rn), static_cast<long long>(rd));
        const bool file = url_.front() == '/';
        std::vector<std::string> args = {"ffmpeg", "-nostdin", "-hide_banner", "-loglevel", "error"};
        if (file) {
            args.insert(args.end(), {"-re", "-stream_loop", "-1"});
        } else {
            args.insert(args.end(), {"-fflags", "nobuffer"});
            if (url_.rfind("rtsp", 0) == 0)
                args.insert(args.end(), {"-rtsp_transport", "tcp"});
        }
        args.insert(args.end(), {"-i", url_, "-map", "0:v:0", "-an", "-sn", "-dn", "-vf", vf, "-f", "rawvideo", "pipe:1"});
        std::vector<char*> argv;
        for (auto& s : args)
            argv.push_back(s.data());
        argv.push_back(nullptr);

        int out[2], err[2];
        if (::pipe2(out, O_CLOEXEC) != 0)
            return set_err(error, "no pipe"), false;
        if (::pipe2(err, O_CLOEXEC) != 0) {
            ::close(out[0]);
            ::close(out[1]);
            return set_err(error, "no pipe"), false;
        }
        posix_spawn_file_actions_t fa;
        posix_spawn_file_actions_init(&fa);
        posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
        posix_spawn_file_actions_adddup2(&fa, out[1], 1);
        posix_spawn_file_actions_adddup2(&fa, err[1], 2);
        const int rc = ::posix_spawn(&pid_, ff.c_str(), &fa, nullptr, argv.data(), environ);
        posix_spawn_file_actions_destroy(&fa);
        ::close(out[1]);
        ::close(err[1]);
        if (rc != 0) {
            ::close(out[0]);
            ::close(err[0]);
            pid_ = -1;
            set_err(error, std::string("couldn't start ffmpeg: ") + std::strerror(rc));
            return false;
        }
        fd_ = out[0];
        efd_ = err[0];
        ::fcntl(efd_, F_SETFL, ::fcntl(efd_, F_GETFL) | O_NONBLOCK);
        frame_bytes_ = std::size_t(w) * 2 * h;
        buf_.assign(frame_bytes_, 0);
        have_ = 0;
        last_ms_ = now_ms();
        std::string where = url_;
        if (const auto s = where.find("://"); s != std::string::npos) {
            const auto at = where.find('@', s);
            const auto slash = where.find('/', s + 3);
            if (at != std::string::npos && (slash == std::string::npos || at < slash))
                where = where.substr(0, s + 3) + where.substr(at + 1); // never show a password
        }
        desc_ = std::to_string(w) + "x" + std::to_string(h) + " from " + where;
        return true;
    }

    bool grab(Frame& dst, int timeout_ms, std::string* error) override {
        if (fd_ < 0) {
            set_err(error, "not open");
            return false;
        }
        const std::int64_t until = now_ms() + timeout_ms;
        while (have_ < frame_bytes_) {
            const std::int64_t left = until - now_ms();
            if (left <= 0)
                break;
            pollfd p{fd_, POLLIN, 0};
            const int r = ::poll(&p, 1, int(left));
            if (r <= 0)
                break;
            const ssize_t n = ::read(fd_, buf_.data() + have_, frame_bytes_ - have_);
            if (n == 0) {
                set_err(error, "the stream ended" + last_error());
                return false;
            }
            if (n < 0) {
                if (errno == EINTR || errno == EAGAIN)
                    continue;
                set_err(error, std::string("reading the stream failed: ") + std::strerror(errno));
                return false;
            }
            have_ += std::size_t(n);
        }
        if (have_ < frame_bytes_) {
            if (now_ms() - last_ms_ > 10000) {
                set_err(error, "no pictures from the stream for 10 seconds" + last_error());
                return false;
            }
            return false;
        }
        const std::size_t row = std::size_t(want_.width & ~1u) * 2;
        auto* d = reinterpret_cast<std::uint8_t*>(dst.data);
        for (std::uint32_t y = 0; y < want_.height; ++y)
            std::memcpy(d + std::size_t(y) * dst.stride, buf_.data() + std::size_t(y) * row, row);
        have_ = 0;
        last_ms_ = now_ms();
        return true;
    }

    std::string describe() const override { return desc_; }

  private:
    std::string last_error() {
        if (efd_ < 0)
            return {};
        char b[2048];
        const ssize_t n = ::read(efd_, b, sizeof b - 1);
        if (n <= 0)
            return {};
        std::string s(b, std::size_t(n));
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r'))
            s.pop_back();
        if (const auto nl = s.rfind('\n'); nl != std::string::npos)
            s = s.substr(nl + 1);
        // ffmpeg may print the address it was given; keep a password out.
        if (const auto at = s.find('@'); at != std::string::npos)
            if (const auto sch = s.rfind("://", at); sch != std::string::npos)
                s = s.substr(0, sch + 3) + s.substr(at + 1);
        return s.empty() ? std::string() : " (" + s.substr(0, 160) + ")";
    }
    void close_proc() {
        if (fd_ >= 0)
            ::close(fd_);
        if (efd_ >= 0)
            ::close(efd_);
        fd_ = efd_ = -1;
        if (pid_ > 0) {
            ::kill(pid_, SIGTERM);
            for (int i = 0; i < 50; ++i) {
                if (::waitpid(pid_, nullptr, WNOHANG) == pid_) {
                    pid_ = -1;
                    return;
                }
                ::usleep(20000);
            }
            ::kill(pid_, SIGKILL);
            ::waitpid(pid_, nullptr, 0);
            pid_ = -1;
        }
    }
    std::string url_;
    core::FrameDesc want_;
    pid_t pid_ = -1;
    int fd_ = -1, efd_ = -1;
    std::vector<std::uint8_t> buf_;
    std::size_t frame_bytes_ = 0, have_ = 0;
    std::int64_t last_ms_ = 0;
    std::string desc_;
};

std::string pct(std::string_view s) {
    std::string o;
    for (char c : s) {
        const auto u = static_cast<unsigned char>(c);
        if (std::isalnum(u) || c == '-' || c == '.' || c == '_' || c == '~') {
            o += c;
        } else {
            char b[4];
            std::snprintf(b, sizeof b, "%%%02X", u);
            o += b;
        }
    }
    return o;
}

bool clean_field(const std::string& s, std::size_t max) {
    if (s.size() > max)
        return false;
    for (char c : s)
        if (c == '|' || static_cast<unsigned char>(c) < 0x20)
            return false;
    return true;
}

} // namespace

std::unique_ptr<Ptz> visca_ptz(const std::string& kind, const std::string& host, std::uint16_t port) {
    if (kind != "visca-ip" && kind != "visca-udp" && kind != "visca-tcp")
        return nullptr;
    return std::make_unique<ViscaPtz>(kind, host, port);
}

std::unique_ptr<Ptz> onvif_ptz(const std::string& ptz_url, const std::string& profile, OnvifAuth auth) {
    return std::make_unique<OnvifPtz>(ptz_url, profile, std::move(auth));
}

std::unique_ptr<Ptz> uvc_ptz(const std::string& node) { return std::make_unique<UvcPtz>(node); }

bool uvc_has_ptz(const std::string& node) {
    const int fd = ::open(node.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return false;
    bool any = false;
    for (std::uint32_t id : {std::uint32_t(V4L2_CID_PAN_SPEED), std::uint32_t(V4L2_CID_TILT_SPEED),
                             std::uint32_t(V4L2_CID_PAN_ABSOLUTE), std::uint32_t(V4L2_CID_TILT_ABSOLUTE),
                             std::uint32_t(V4L2_CID_PAN_RELATIVE), std::uint32_t(V4L2_CID_TILT_RELATIVE),
                             std::uint32_t(V4L2_CID_ZOOM_ABSOLUTE), std::uint32_t(V4L2_CID_ZOOM_CONTINUOUS)})
        any = any || query(fd, id).have;
    ::close(fd);
    return any;
}

bool stream_url_ok(std::string_view url) {
    if (url.empty() || url.size() > 1024 || url.front() == '-')
        return false;
    if (is_ndi_node(std::string(url))) // NDI names have spaces in them
        return ndi_name_ok(ndi_name_of(std::string(url)));
    for (char c : url)
        if (static_cast<unsigned char>(c) <= 0x20 || c == '|' || c == 0x7F)
            return false;
    if (url.front() == '/')
        return true;
    for (const char* s : {"rtsp://", "rtsps://", "srt://", "rtmp://", "rtmps://", "http://", "https://", "udp://", "rtp://"})
        if (url.rfind(s, 0) == 0 && url.size() > std::strlen(s))
            return true;
    return false;
}

bool have_ffmpeg() { return !ffmpeg_path().empty(); }

std::unique_ptr<Grabber> stream_grabber(const std::string& url, const core::FrameDesc& want) {
    return std::make_unique<StreamGrabber>(url, want);
}

std::string with_credentials(const std::string& url, const std::string& user, const std::string& password) {
    if (user.empty())
        return url;
    const auto s = url.find("://");
    if (s == std::string::npos)
        return url;
    const auto slash = url.find('/', s + 3);
    const auto at = url.find('@', s + 3);
    if (at != std::string::npos && (slash == std::string::npos || at < slash))
        return url; // it has some already
    return url.substr(0, s + 3) + pct(user) + (password.empty() ? "" : ":" + pct(password)) + "@" + url.substr(s + 3);
}

// ------------------------------------------------------------ the net hub

struct NetHub::Impl {
    Options o;
    NetHub* self = nullptr;
    mutable std::mutex m;
    std::condition_variable cv;
    bool quit = false, scan_wanted = false, started = false;
    std::thread th;

    struct Seen {
        NetSource s;
        std::uint64_t last = 0;
    };
    std::map<std::string, Seen> found;
    std::uint64_t scans = 0;
    std::vector<NetCam> cams;
    std::map<std::string, std::string> passwords;
    std::vector<std::pair<std::string, std::string>> alerts;

    // Worker-only state.
    struct Job {
        std::string device;  // camera device id
        NetCam cam;          // a copy, for network heads
        bool network = false;
        VideoDevice dev;
        enum Kind { Move, Preset, Home, Query } kind = Move;
        double pan = 0, tilt = 0, zoom = 0;
        int ms = 0, n = 0;
        bool save = false;
    };
    std::deque<Job> jobs;
    std::map<std::string, std::int64_t> stop_at; // device -> when to stop moving
    std::map<std::string, Job> stop_job;
    std::map<std::string, std::unique_ptr<Ptz>> heads;
    std::set<std::string> drop_heads;
    PtzFactory factory;

    void alert(std::string level, std::string text) { // under m
        alerts.emplace_back(std::move(level), std::move(text));
        if (alerts.size() > 50)
            alerts.erase(alerts.begin());
    }

    // --------------------------------------------------------- the files
    void load() {
        if (!o.conf.empty()) {
            std::ifstream f(o.conf);
            std::string line;
            while (std::getline(f, line)) {
                if (line.rfind("cam=", 0) != 0)
                    continue;
                std::vector<std::string> p;
                std::stringstream ss(line.substr(4));
                std::string part;
                while (std::getline(ss, part, '|'))
                    p.push_back(part);
                p.resize(10);
                NetCam c;
                c.id = p[0];
                c.name = p[1];
                c.url = p[2];
                c.ptz = p[3].empty() ? "none" : p[3];
                c.ptz_host = p[4];
                c.ptz_port = std::uint16_t(std::clamp(std::atoi(p[5].c_str()), 0, 65535));
                c.onvif = p[6];
                c.user = p[7];
                c.profile = p[8];
                c.ptz_url = p[9];
                c.state = "ready";
                if (c.id.rfind("net-", 0) == 0 && !c.name.empty())
                    cams.push_back(std::move(c));
            }
        }
        if (!o.secret.empty()) {
            std::ifstream f(o.secret);
            std::string line;
            while (std::getline(f, line)) {
                const auto eq = line.find('=');
                if (eq != std::string::npos && eq > 0)
                    passwords[line.substr(0, eq)] = line.substr(eq + 1);
            }
        }
    }
    void save() { // under m
        if (!o.conf.empty()) {
            std::string t = "# PlayPlay OS network cameras. Passwords are kept apart, in net.secret.\n";
            for (const auto& c : cams)
                t += "cam=" + c.id + "|" + c.name + "|" + c.url + "|" + c.ptz + "|" + c.ptz_host + "|" +
                     std::to_string(c.ptz_port) + "|" + c.onvif + "|" + c.user + "|" + c.profile + "|" + c.ptz_url + "\n";
            const std::string tmp = o.conf + ".tmp";
            {
                std::ofstream f(tmp, std::ios::trunc);
                f << t;
            }
            ::rename(tmp.c_str(), o.conf.c_str());
        }
        if (!o.secret.empty()) {
            std::string t;
            for (const auto& [id, pw] : passwords)
                t += id + "=" + pw + "\n";
            if (t.empty())
                ::unlink(o.secret.c_str());
            else
                write_private(o.secret, t);
        }
    }

    NetCam* cam(const std::string& id) {
        for (auto& c : cams)
            if (c.id == id)
                return &c;
        return nullptr;
    }

    // ---------------------------------------------------------- search
    void discover() {
        const int fd = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
        if (fd < 0)
            return;
        sockaddr_in any{};
        any.sin_family = AF_INET;
        ::bind(fd, reinterpret_cast<sockaddr*>(&any), sizeof any);
        const int ttl = 1;
        ::setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof ttl);
        sockaddr_in wsd{}, md{};
        const bool have_wsd = resolve4(o.wsd_addr, o.wsd_port, wsd), have_md = resolve4(o.mdns_addr, o.mdns_port, md);
        char idbuf[40];
        std::snprintf(idbuf, sizeof idbuf, "6a3e0d8c-%04x-4e1b-9d2a-%012llx", unsigned(now_ms() & 0xFFFF),
                      static_cast<unsigned long long>(::getpid()) * 7919ULL + std::uint64_t(now_ms()));
        const std::string probe = onvif_probe(idbuf);
        const auto qn = cast::mdns_query("_ndi._tcp.local");
        const auto qr = cast::mdns_query("_rtsp._tcp.local");
        for (int i = 0; i < 2; ++i) { // UDP may drop one
            if (have_wsd)
                ::sendto(fd, probe.data(), probe.size(), 0, reinterpret_cast<sockaddr*>(&wsd), sizeof wsd);
            if (have_md) {
                ::sendto(fd, qn.data(), qn.size(), 0, reinterpret_cast<sockaddr*>(&md), sizeof md);
                ::sendto(fd, qr.data(), qr.size(), 0, reinterpret_cast<sockaddr*>(&md), sizeof md);
            }
        }
        std::vector<NetSource> got;
        const std::int64_t until = now_ms() + o.listen_ms;
        std::vector<std::uint8_t> buf(65536);
        while (true) {
            const std::int64_t left = until - now_ms();
            if (left <= 0)
                break;
            pollfd p{fd, POLLIN, 0};
            if (::poll(&p, 1, int(left)) <= 0)
                break;
            sockaddr_in from{};
            socklen_t fl = sizeof from;
            const ssize_t n = ::recvfrom(fd, buf.data(), buf.size(), 0, reinterpret_cast<sockaddr*>(&from), &fl);
            if (n <= 0)
                continue;
            char ip[INET_ADDRSTRLEN];
            ::inet_ntop(AF_INET, &from.sin_addr, ip, sizeof ip);
            const std::string_view text(reinterpret_cast<const char*>(buf.data()), std::size_t(n));
            if (text.find("ProbeMatch") != std::string_view::npos) {
                for (auto& s : parse_probe_matches(text)) {
                    if (s.address.empty())
                        s.address = ip;
                    got.push_back(std::move(s));
                }
                continue;
            }
            const std::span<const std::uint8_t> pkt(buf.data(), std::size_t(n));
            for (const auto& s : cast::parse_mdns(pkt, ip, "_ndi._tcp.local"))
                got.push_back(ndi_source(s));
            for (const auto& s : cast::parse_mdns(pkt, ip, "_rtsp._tcp.local"))
                got.push_back(rtsp_source(s));
        }
        ::close(fd);
        // The NDI runtime's own finder also sees senders that only answer
        // through a discovery server or in other groups.
        if (o.ndi_find && ndi_available())
            for (auto& s : ndi_find(std::min(o.listen_ms, 1500)))
                got.push_back(std::move(s));

        std::lock_guard<std::mutex> l(m);
        ++scans;
        std::size_t fresh = 0;
        for (auto& s : got) {
            auto it = found.find(s.id);
            if (it == found.end())
                ++fresh;
            const std::string key = s.id; // C++17 evaluates the right side first
            found[key] = Seen{std::move(s), scans};
        }
        for (auto it = found.begin(); it != found.end();)
            it = scans - it->second.last >= 3 ? found.erase(it) : std::next(it);
        if (fresh && scans > 1)
            alert("info", std::to_string(fresh) + (fresh == 1 ? " new source" : " new sources") + " found on the network");
    }

    // ------------------------------------------------------------- PTZ
    Ptz* head(const Job& j, std::string* e) {
        auto it = heads.find(j.device);
        if (it != heads.end())
            return it->second.get();
        std::unique_ptr<Ptz> h;
        if (factory) {
            h = factory(j.network ? &j.cam : nullptr, j.dev);
        } else if (j.network) {
            std::string pw;
            {
                std::lock_guard<std::mutex> l(m);
                if (auto p = passwords.find(j.cam.id); p != passwords.end())
                    pw = p->second;
            }
            if (j.cam.ptz == "onvif")
                h = onvif_ptz(j.cam.ptz_url, j.cam.profile, OnvifAuth{j.cam.user, pw});
            else
                h = visca_ptz(j.cam.ptz, j.cam.ptz_host, j.cam.ptz_port);
        } else {
            h = uvc_ptz(j.dev.node);
        }
        if (!h) {
            set_err(e, "no PTZ head");
            return nullptr;
        }
        return (heads[j.device] = std::move(h)).get();
    }

    void run_job(const Job& j) {
        std::string err;
        bool ok = true;
        std::string what;
        if (j.kind == Job::Query) {
            run_query(j.cam);
            return;
        }
        Ptz* h = head(j, &err);
        if (!h) {
            ok = false;
        } else if (j.kind == Job::Move) {
            ok = h->move(j.pan, j.tilt, j.zoom, &err);
            what = "move";
            if (ok && j.ms > 0 && (j.pan != 0 || j.tilt != 0 || j.zoom != 0)) {
                stop_at[j.device] = now_ms() + j.ms;
                Job s = j;
                s.pan = s.tilt = s.zoom = 0;
                s.ms = 0;
                stop_job[j.device] = s;
            } else {
                stop_at.erase(j.device);
            }
        } else if (j.kind == Job::Preset) {
            ok = h->preset(j.n, j.save, &err);
            what = j.save ? "save preset " + std::to_string(j.n) : "preset " + std::to_string(j.n);
        } else {
            ok = h->home(&err);
            what = "home";
        }
        if (!ok) {
            heads.erase(j.device); // start the connection afresh next time
            std::lock_guard<std::mutex> l(m);
            alert("warning", (j.network ? j.cam.name : j.dev.name) + ": PTZ " + what + " failed: " + err);
        }
        self->ptz_done_.fetch_add(1);
    }

    void run_query(NetCam c) {
        std::string pw;
        {
            std::lock_guard<std::mutex> l(m);
            if (auto p = passwords.find(c.id); p != passwords.end())
                pw = p->second;
        }
        OnvifInfo info;
        std::string err;
        const bool ok = onvif_query(c.onvif, OnvifAuth{c.user, pw}, info, &err);
        std::lock_guard<std::mutex> l(m);
        NetCam* x = cam(c.id);
        if (!x)
            return;
        if (!ok) {
            x->state = "failed: " + err;
            alert("warning", x->name + ": " + err);
            return;
        }
        std::string url = info.stream_url;
        // Keep any user and password out of the saved address.
        if (const auto s = url.find("://"); s != std::string::npos) {
            const auto at = url.find('@', s + 3), slash = url.find('/', s + 3);
            if (at != std::string::npos && (slash == std::string::npos || at < slash))
                url = url.substr(0, s + 3) + url.substr(at + 1);
        }
        if (x->url.empty())
            x->url = url;
        x->profile = info.profile;
        x->ptz_url = info.ptz_url;
        if (info.ptz && x->ptz == "none")
            x->ptz = "onvif";
        if (x->ptz == "onvif" && x->ptz_url.empty())
            x->ptz = "none";
        x->state = "ready";
        heads.erase(x->id);
        save();
        self->gen_.fetch_add(1);
        alert("info", x->name + ": found its stream" + std::string(x->ptz == "onvif" ? " and its PTZ head" : ""));
    }

    void run() {
        // Without the network the worker only runs PTZ test hooks.
        std::int64_t next_scan = o.network && o.every_s > 0 ? now_ms() : INT64_MAX;
        while (true) {
            Job j;
            bool have = false, scan = false;
            std::string stop_dev;
            {
                std::unique_lock<std::mutex> l(m);
                while (true) {
                    if (quit)
                        return;
                    const std::int64_t now = now_ms();
                    if (!jobs.empty()) {
                        j = std::move(jobs.front());
                        jobs.pop_front();
                        have = true;
                        break;
                    }
                    std::int64_t wake = next_scan;
                    bool due = false;
                    for (const auto& [d, t] : stop_at) {
                        if (t <= now) {
                            stop_dev = d;
                            due = true;
                            break;
                        }
                        wake = std::min(wake, t);
                    }
                    if (due)
                        break;
                    for (const auto& d : drop_heads)
                        heads.erase(d);
                    drop_heads.clear();
                    if ((scan_wanted && o.network) || now >= next_scan) {
                        scan_wanted = false;
                        scan = true;
                        break;
                    }
                    if (wake == INT64_MAX)
                        cv.wait(l);
                    else
                        cv.wait_for(l, std::chrono::milliseconds(std::max<std::int64_t>(1, wake - now)));
                }
            }
            if (have) {
                run_job(j);
            } else if (!stop_dev.empty()) {
                Job s = stop_job[stop_dev];
                stop_at.erase(stop_dev);
                stop_job.erase(stop_dev);
                run_job(s);
            } else if (scan) {
                self->searching_ = true;
                discover();
                self->searching_ = false;
                next_scan = o.network && o.every_s > 0 ? now_ms() + std::int64_t(o.every_s) * 1000 : INT64_MAX;
            }
        }
    }

    bool make_job(const VideoDevice& d, Job& j, std::string* error) {
        j.device = d.id;
        j.dev = d;
        if (d.driver == "network") {
            std::lock_guard<std::mutex> l(m);
            const NetCam* c = nullptr;
            for (const auto& x : cams)
                if (x.id == d.id)
                    c = &x;
            if (!c || c->ptz == "none")
                return set_err(error, d.name + " has no PTZ head set up"), false;
            j.network = true;
            j.cam = *c;
        }
        if (!o.network && !factory)
            return set_err(error, "PTZ is off in this mode"), false;
        if (!th.joinable() && !factory)
            return set_err(error, "the network side isn't running"), false;
        return true;
    }

    void post(Job j) {
        {
            std::lock_guard<std::mutex> l(m);
            // A newer move replaces one still waiting for the same camera.
            if (j.kind == Job::Move)
                jobs.erase(std::remove_if(jobs.begin(), jobs.end(),
                                          [&](const Job& x) { return x.kind == Job::Move && x.device == j.device; }),
                           jobs.end());
            jobs.push_back(std::move(j));
        }
        cv.notify_all();
    }
};

NetHub::NetHub(Options o) : impl_(std::make_unique<Impl>()) {
    impl_->o = std::move(o);
    impl_->self = this;
    impl_->load();
}

NetHub::~NetHub() { stop(); }

void NetHub::start() {
    Impl& i = *impl_;
    if (i.started)
        return;
    i.started = true;
    i.quit = false;
    i.th = std::thread([this] { playplay::core::set_thread_tier(playplay::core::Tier::Ui); impl_->run(); });
}

void NetHub::stop() {
    Impl& i = *impl_;
    {
        std::lock_guard<std::mutex> l(i.m);
        i.quit = true;
    }
    i.cv.notify_all();
    if (i.th.joinable())
        i.th.join();
    i.started = false;
}

void NetHub::scan_now() {
    {
        std::lock_guard<std::mutex> l(impl_->m);
        impl_->scan_wanted = true;
    }
    impl_->cv.notify_all();
}

void NetHub::discover_once() {
    searching_ = true;
    impl_->discover();
    searching_ = false;
}

std::vector<NetSource> NetHub::found() const {
    std::lock_guard<std::mutex> l(impl_->m);
    std::vector<NetSource> out;
    for (const auto& [id, s] : impl_->found)
        out.push_back(s.s);
    std::sort(out.begin(), out.end(), [](const NetSource& a, const NetSource& b) {
        return a.kind != b.kind ? a.kind < b.kind : a.name < b.name;
    });
    return out;
}

std::vector<NetCam> NetHub::cams() const {
    std::lock_guard<std::mutex> l(impl_->m);
    return impl_->cams;
}

bool NetHub::has_password(const std::string& id) const {
    std::lock_guard<std::mutex> l(impl_->m);
    return impl_->passwords.count(id) > 0;
}

bool NetHub::add_cam(NetCam c, const std::string& password, std::string* error) {
    auto trimmed = [](std::string s) {
        while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
            s.pop_back();
        while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())))
            s.erase(s.begin());
        return s;
    };
    c.name = trimmed(c.name);
    c.url = trimmed(c.url);
    c.onvif = trimmed(c.onvif);
    c.ptz_host = trimmed(c.ptz_host);
    c.user = trimmed(c.user);
    if (c.ptz.empty())
        c.ptz = "none";
    if (c.name.empty())
        return set_err(error, "give the camera a name"), false;
    if (!clean_field(c.name, 64) || !clean_field(c.url, 1024) || !clean_field(c.onvif, 512) ||
        !clean_field(c.ptz_host, 256) || !clean_field(c.user, 128))
        return set_err(error, "a box has a character that can't be kept (| or a control character), or is too long"), false;
    if (password.size() > 128 || password.find('\n') != std::string::npos || password.find('\r') != std::string::npos)
        return set_err(error, "that password can't be kept"), false;
    if (std::find(ptz_kinds().begin(), ptz_kinds().end(), c.ptz) == ptz_kinds().end())
        return set_err(error, "PTZ is one of none, onvif, visca-ip, visca-udp or visca-tcp"), false;
    if (!c.url.empty()) {
        if (!stream_url_ok(c.url))
            return set_err(error, "the stream address must start with rtsp://, srt://, rtmp://, http(s)://, udp://, "
                                  "rtp://, ndi:// or be a file path"),
                   false;
        const auto s = is_ndi_node(c.url) ? std::string::npos : c.url.find("://");
        const auto slash = s == std::string::npos ? std::string::npos : c.url.find('/', s + 3);
        const auto at = s == std::string::npos ? std::string::npos : c.url.find('@', s + 3);
        if (at != std::string::npos && (slash == std::string::npos || at < slash))
            return set_err(error, "put the user name and password in their own boxes, not in the address"), false;
    }
    if (!c.onvif.empty() && c.onvif.rfind("http://", 0) != 0)
        return set_err(error, c.onvif.rfind("https://", 0) == 0 ? "cameras that only speak https aren't supported yet"
                                                                 : "the ONVIF address must start with http://"),
               false;
    if (c.url.empty() && c.onvif.empty())
        return set_err(error, "give a stream address, or an ONVIF camera to ask for one"), false;
    if (c.ptz == "onvif" && c.onvif.empty())
        return set_err(error, "ONVIF PTZ needs the camera's ONVIF address"), false;
    if (c.ptz.rfind("visca", 0) == 0 && c.ptz_host.empty()) {
        // The stream's host is usually the camera.
        const std::string& from = !c.url.empty() && !is_ndi_node(c.url) ? c.url : c.onvif;
        if (const auto s = from.find("://"); s != std::string::npos) {
            std::string h = from.substr(s + 3);
            h = h.substr(0, h.find_first_of("/:?"));
            c.ptz_host = h;
        }
        if (c.ptz_host.empty())
            return set_err(error, "VISCA needs the camera's address"), false;
    }
    std::string base = device_id(c.name);
    if (base.empty())
        return set_err(error, "the name needs a letter or a digit"), false;
    c.id = "net-" + base;
    const bool ask = !c.onvif.empty() && (c.url.empty() || (c.ptz == "onvif" && (c.profile.empty() || c.ptz_url.empty())));
    c.state = ask ? "asking the camera" : "ready";
    Impl& i = *impl_;
    {
        std::lock_guard<std::mutex> l(i.m);
        if (NetCam* old = i.cam(c.id))
            *old = c;
        else if (i.cams.size() >= 32)
            return set_err(error, "32 network cameras at most"), false;
        else
            i.cams.push_back(c);
        if (!password.empty())
            i.passwords[c.id] = password;
        else if (c.user.empty())
            i.passwords.erase(c.id);
        i.drop_heads.insert(c.id);
        i.save();
    }
    gen_.fetch_add(1);
    if (ask) {
        Impl::Job j;
        j.kind = Impl::Job::Query;
        j.device = c.id;
        j.cam = c;
        if (i.o.network)
            i.post(std::move(j));
        else
            set_err(error, "");
    } else {
        i.cv.notify_all();
    }
    return true;
}

bool NetHub::remove_cam(const std::string& id) {
    Impl& i = *impl_;
    {
        std::lock_guard<std::mutex> l(i.m);
        const auto it = std::find_if(i.cams.begin(), i.cams.end(), [&](const NetCam& c) { return c.id == id; });
        if (it == i.cams.end())
            return false;
        i.cams.erase(it);
        i.passwords.erase(id);
        i.drop_heads.insert(id);
        i.save();
    }
    i.cv.notify_all();
    gen_.fetch_add(1);
    return true;
}

std::vector<VideoDevice> NetHub::video_devices() const {
    std::lock_guard<std::mutex> l(impl_->m);
    std::vector<VideoDevice> out;
    for (const auto& c : impl_->cams) {
        if (c.url.empty())
            continue;
        VideoDevice d;
        d.node = c.url;
        d.id = c.id;
        d.name = c.name;
        d.driver = "network";
        d.capture = true;
        d.formats = {"stream"};
        out.push_back(std::move(d));
    }
    return out;
}

std::string NetHub::stream_url(const VideoDevice& d) const {
    std::lock_guard<std::mutex> l(impl_->m);
    for (const auto& c : impl_->cams)
        if (c.id == d.id) {
            auto p = impl_->passwords.find(c.id);
            return with_credentials(c.url, c.user, p == impl_->passwords.end() ? std::string() : p->second);
        }
    return d.node;
}

bool NetHub::has_ptz(const VideoDevice& d) const {
    if (d.driver == "network") {
        std::lock_guard<std::mutex> l(impl_->m);
        for (const auto& c : impl_->cams)
            if (c.id == d.id)
                return c.ptz != "none";
        return false;
    }
    if (impl_->factory)
        return impl_->factory(nullptr, d) != nullptr;
    return d.node.rfind("/dev/", 0) == 0 && uvc_has_ptz(d.node);
}


bool NetHub::ptz_move(const VideoDevice& d, double pan, double tilt, double zoom, int ms, std::string* error) {
    if (!std::isfinite(pan) || !std::isfinite(tilt) || !std::isfinite(zoom))
        return set_err(error, "speeds run from -1 to 1"), false;
    Impl::Job j;
    if (!impl_->make_job(d, j, error))
        return false;
    j.kind = Impl::Job::Move;
    j.pan = std::clamp(pan, -1.0, 1.0);
    j.tilt = std::clamp(tilt, -1.0, 1.0);
    j.zoom = std::clamp(zoom, -1.0, 1.0);
    j.ms = std::clamp(ms, 0, 10000);
    impl_->post(std::move(j));
    return true;
}

bool NetHub::ptz_preset(const VideoDevice& d, int n, bool save, std::string* error) {
    if (n < 1 || n > 100)
        return set_err(error, "presets run from 1 to 100"), false;
    Impl::Job j;
    if (!impl_->make_job(d, j, error))
        return false;
    j.kind = Impl::Job::Preset;
    j.n = n;
    j.save = save;
    impl_->post(std::move(j));
    return true;
}

bool NetHub::ptz_home(const VideoDevice& d, std::string* error) {
    Impl::Job j;
    if (!impl_->make_job(d, j, error))
        return false;
    j.kind = Impl::Job::Home;
    impl_->post(std::move(j));
    return true;
}

std::vector<std::pair<std::string, std::string>> NetHub::take_alerts() {
    std::lock_guard<std::mutex> l(impl_->m);
    auto out = std::move(impl_->alerts);
    impl_->alerts.clear();
    return out;
}

void NetHub::set_ptz_factory(PtzFactory f) {
    std::lock_guard<std::mutex> l(impl_->m);
    impl_->factory = std::move(f);
}

} // namespace playplay::console
