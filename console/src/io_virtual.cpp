// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Virtual cameras: pictures written to v4l2loopback devices, which every
// other program on the box (a browser, OBS, a video call) opens as a webcam.
#include "playplay/console/io.hpp"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <linux/videodev2.h>
#include <map>
#include <mutex>
#include <sys/ioctl.h>
#include <unistd.h>

namespace playplay::console {

namespace {

constexpr const char* kLabel = "PlayPlay Out";

std::string first_line(const std::string& path) {
    std::ifstream f(path);
    std::string s;
    std::getline(f, s);
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' '))
        s.pop_back();
    return s;
}

struct Cam {
    int fd = -1;
    std::uint32_t w = 0, h = 0;
    std::vector<std::uint8_t> rows; // the picture packed tight, when its rows have padding
};

} // namespace

struct V4l2Loopback::Impl {
    std::string sys, dev;
    std::mutex m;
    std::map<std::string, Cam> open;

    /// Label -> device path, PlayPlay's loopback cameras only.
    std::map<std::string, std::string> scan() const {
        std::map<std::string, std::string> found;
        DIR* d = opendir(sys.c_str());
        if (!d)
            return found;
        while (dirent* e = readdir(d)) {
            const std::string n = e->d_name;
            if (n.rfind("video", 0) != 0 || n.size() == 5 ||
                !std::all_of(n.begin() + 5, n.end(), [](char c) { return c >= '0' && c <= '9'; }))
                continue;
            const std::string label = first_line(sys + "/" + n + "/name");
            if (label.rfind(kLabel, 0) == 0 && label.size() <= 32)
                found.emplace(label, dev + "/" + n);
        }
        closedir(d);
        return found;
    }
};

V4l2Loopback::V4l2Loopback(std::string sys_root, std::string dev_root) : impl_(std::make_unique<Impl>()) {
    impl_->sys = std::move(sys_root);
    impl_->dev = std::move(dev_root);
}

V4l2Loopback::~V4l2Loopback() {
    std::lock_guard<std::mutex> l(impl_->m);
    for (auto& [name, c] : impl_->open)
        if (c.fd >= 0)
            ::close(c.fd);
}

std::vector<std::string> V4l2Loopback::all() {
    std::vector<std::string> out;
    for (const auto& [label, path] : impl_->scan())
        out.push_back(label);
    return out;
}

std::vector<std::string> V4l2Loopback::spare() {
    std::vector<std::string> out;
    std::lock_guard<std::mutex> l(impl_->m);
    for (const auto& [label, path] : impl_->scan())
        if (!impl_->open.count(label))
            out.push_back(label);
    return out;
}

bool V4l2Loopback::open_head(const std::string& name, std::string* error) {
    const auto cams = impl_->scan();
    const auto it = cams.find(name);
    if (it == cams.end()) {
        if (error)
            *error = "there is no virtual camera called " + name;
        return false;
    }
    std::lock_guard<std::mutex> l(impl_->m);
    if (impl_->open.count(name)) {
        if (error)
            *error = name + " is taking another output already";
        return false;
    }
    const int fd = ::open(it->second.c_str(), O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        if (error)
            *error = "can't open " + name + ": " + std::strerror(errno);
        return false;
    }
    Cam c;
    c.fd = fd;
    impl_->open.emplace(name, std::move(c));
    return true;
}

bool V4l2Loopback::show_head(const std::string& name, const core::Frame& f) {
    if (f.memory != core::MemoryKind::Cpu || !f.data || f.desc.format != core::PixelFormat::UYVY || !f.desc.width ||
        !f.desc.height)
        return false;
    std::lock_guard<std::mutex> l(impl_->m);
    auto it = impl_->open.find(name);
    if (it == impl_->open.end() || it->second.fd < 0)
        return false;
    Cam& c = it->second;
    const std::uint32_t row = f.desc.width * 2;
    if (c.w != f.desc.width || c.h != f.desc.height) {
        v4l2_format fmt{};
        fmt.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
        fmt.fmt.pix.width = f.desc.width;
        fmt.fmt.pix.height = f.desc.height;
        fmt.fmt.pix.pixelformat = V4L2_PIX_FMT_UYVY;
        fmt.fmt.pix.field = V4L2_FIELD_NONE;
        fmt.fmt.pix.bytesperline = row;
        fmt.fmt.pix.sizeimage = row * f.desc.height;
        fmt.fmt.pix.colorspace = f.desc.colour == core::ColourSpace::BT601 ? V4L2_COLORSPACE_SMPTE170M
                                                                            : V4L2_COLORSPACE_REC709;
        int r;
        do
            r = ioctl(c.fd, VIDIOC_S_FMT, &fmt);
        while (r < 0 && errno == EINTR);
        if (r < 0)
            return false; // a program is reading the old size; try again next picture
        c.w = f.desc.width;
        c.h = f.desc.height;
    }
    const std::size_t bytes = std::size_t(row) * f.desc.height;
    const std::uint8_t* src = reinterpret_cast<const std::uint8_t*>(f.data);
    if (f.stride != row) {
        if (f.stride < row)
            return false;
        c.rows.resize(bytes);
        for (std::uint32_t y = 0; y < f.desc.height; ++y)
            std::memcpy(c.rows.data() + std::size_t(y) * row, src + std::size_t(y) * f.stride, row);
        src = c.rows.data();
    }
    std::size_t done = 0;
    while (done < bytes) {
        const ssize_t n = ::write(c.fd, src + done, bytes - done);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        if (n == 0)
            return false;
        done += std::size_t(n);
    }
    return true;
}

void V4l2Loopback::close_head(const std::string& name) {
    std::lock_guard<std::mutex> l(impl_->m);
    auto it = impl_->open.find(name);
    if (it == impl_->open.end())
        return;
    if (it->second.fd >= 0)
        ::close(it->second.fd);
    impl_->open.erase(it);
}

} // namespace playplay::console
