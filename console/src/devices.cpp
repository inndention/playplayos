// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "devices.hpp"

#include <fcntl.h>
#include <linux/input.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

#include <cerrno>
#include <cstdio>
#include <cstring>

namespace playplay::console {

DrmDisplay::~DrmDisplay() {
    if (fd_ < 0)
        return;
    if (auto* c = static_cast<drmModeCrtc*>(saved_crtc_)) {
        // Hand the screen back as we found it (the text console).
        drmModeSetCrtc(fd_, c->crtc_id, c->buffer_id, c->x, c->y, &conn_, 1, c->mode_valid ? &c->mode : nullptr);
        drmModeFreeCrtc(c);
    }
    if (map_)
        munmap(map_, size_);
    if (fb_)
        drmModeRmFB(fd_, fb_);
    if (handle_)
        drmModeDestroyDumbBuffer(fd_, handle_);
    close(fd_);
}

bool DrmDisplay::open(std::uint32_t want_w, std::uint32_t want_h, std::string* error) {
    auto fail = [&](const std::string& why) {
        if (error)
            *error = why;
        if (fd_ >= 0)
            close(fd_);
        fd_ = -1;
        return false;
    };
    std::string last = "no display device";
    for (int n = 0; n < 8; ++n) {
        const std::string path = "/dev/dri/card" + std::to_string(n);
        const int fd = ::open(path.c_str(), O_RDWR | O_CLOEXEC);
        if (fd < 0) {
            if (errno != ENOENT)
                last = path + ": " + std::strerror(errno);
            continue;
        }
        std::uint64_t dumb = 0;
        drmModeRes* res = drmModeGetResources(fd);
        if (!res || drmGetCap(fd, DRM_CAP_DUMB_BUFFER, &dumb) != 0 || !dumb) {
            if (res)
                drmModeFreeResources(res);
            close(fd);
            last = path + ": no modesetting";
            continue;
        }
        drmModeConnector* conn = nullptr;
        for (int i = 0; i < res->count_connectors; ++i) {
            drmModeConnector* c = drmModeGetConnector(fd, res->connectors[i]);
            if (c && c->connection == DRM_MODE_CONNECTED && c->count_modes > 0) {
                conn = c;
                break;
            }
            if (c)
                drmModeFreeConnector(c);
        }
        if (!conn) {
            drmModeFreeResources(res);
            close(fd);
            last = path + ": no connected screen";
            continue;
        }
        // Pick the mode.
        auto find = [&](std::uint32_t w, std::uint32_t h) {
            for (int i = 0; i < conn->count_modes; ++i)
                if (conn->modes[i].hdisplay == w && conn->modes[i].vdisplay == h)
                    return i;
            return -1;
        };
        int m = want_w ? find(want_w, want_h) : -1;
        if (m < 0)
            m = find(1920, 1080);
        if (m < 0) {
            std::uint32_t best = 0;
            for (int i = 0; i < conn->count_modes; ++i) {
                const auto& md = conn->modes[i];
                if (md.hdisplay <= 1920 && md.hdisplay * 9 == md.vdisplay * 16 && md.hdisplay > best) {
                    best = md.hdisplay;
                    m = i;
                }
            }
        }
        if (m < 0)
            for (int i = 0; i < conn->count_modes; ++i)
                if (conn->modes[i].type & DRM_MODE_TYPE_PREFERRED) {
                    m = i;
                    break;
                }
        const drmModeModeInfo mode = conn->modes[m < 0 ? 0 : m];
        // Find a CRTC that can drive this connector.
        std::uint32_t crtc = 0;
        if (conn->encoder_id) {
            if (drmModeEncoder* e = drmModeGetEncoder(fd, conn->encoder_id)) {
                crtc = e->crtc_id;
                drmModeFreeEncoder(e);
            }
        }
        for (int e = 0; e < conn->count_encoders && !crtc; ++e) {
            drmModeEncoder* enc = drmModeGetEncoder(fd, conn->encoders[e]);
            if (!enc)
                continue;
            for (int c = 0; c < res->count_crtcs; ++c)
                if (enc->possible_crtcs & (1u << c)) {
                    crtc = res->crtcs[c];
                    break;
                }
            drmModeFreeEncoder(enc);
        }
        const std::uint32_t conn_id = conn->connector_id;
        drmModeFreeConnector(conn);
        drmModeFreeResources(res);
        if (!crtc) {
            close(fd);
            last = path + ": no display controller for the screen";
            continue;
        }
        fd_ = fd;
        conn_ = conn_id;
        crtc_ = crtc;
        card_ = path;
        char nm[64];
        std::snprintf(nm, sizeof nm, "%ux%u@%u", mode.hdisplay, mode.vdisplay, mode.vrefresh);
        mode_name_ = nm;
        if (drmModeCreateDumbBuffer(fd_, mode.hdisplay, mode.vdisplay, 32, 0, &handle_, &pitch_, &size_) != 0)
            return fail(path + ": cannot make a screen buffer: " + std::strerror(errno));
        if (drmModeAddFB(fd_, mode.hdisplay, mode.vdisplay, 24, 32, pitch_, handle_, &fb_) != 0)
            return fail(path + ": cannot add a framebuffer: " + std::strerror(errno));
        std::uint64_t off = 0;
        if (drmModeMapDumbBuffer(fd_, handle_, &off) != 0)
            return fail(path + ": cannot map the screen buffer: " + std::strerror(errno));
        void* p = mmap(nullptr, size_, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, static_cast<off_t>(off));
        if (p == MAP_FAILED)
            return fail(path + ": mmap failed: " + std::strerror(errno));
        map_ = static_cast<std::uint8_t*>(p);
        std::memset(map_, 0, size_);
        saved_crtc_ = drmModeGetCrtc(fd_, crtc_);
        drmModeModeInfo md = mode;
        if (drmModeSetCrtc(fd_, crtc_, fb_, 0, 0, &conn_, 1, &md) != 0)
            return fail(path + ": cannot show the picture (" + std::string(std::strerror(errno)) +
                        "); is another program using the screen?");
        shadow_.assign(std::size_t(mode.hdisplay) * mode.vdisplay * 4, std::byte{0});
        canvas_.desc = {mode.hdisplay, mode.vdisplay, core::PixelFormat::BGRA8};
        canvas_.data = shadow_.data();
        canvas_.stride = std::uint32_t(mode.hdisplay) * 4;
        return true;
    }
    return fail(last);
}

void DrmDisplay::present() noexcept {
    if (fd_ < 0)
        return;
    const std::size_t row = std::size_t(canvas_.desc.width) * 4;
    for (std::uint32_t y = 0; y < canvas_.desc.height; ++y)
        std::memcpy(map_ + std::size_t(y) * pitch_, shadow_.data() + y * row, row);
    // Virtual and some USB displays only update when told which part changed.
    drmModeDirtyFB(fd_, fb_, nullptr, 0);
}

std::string DrmDisplay::describe() const { return card_ + " " + mode_name_; }

Keyboard::~Keyboard() {
    for (int fd : fds_)
        close(fd);
}

int Keyboard::open() {
    // Called again now and then, so a keyboard plugged in later is found.
    for (int fd : fds_)
        close(fd);
    fds_.clear();
    for (int n = 0; n < 32; ++n) {
        const std::string path = "/dev/input/event" + std::to_string(n);
        const int fd = ::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0)
            continue;
        unsigned long keys[(KEY_MAX + 1) / (8 * sizeof(unsigned long)) + 1] = {};
        if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof keys), keys) < 0) {
            close(fd);
            continue;
        }
        auto has = [&](int k) { return (keys[k / (8 * sizeof(unsigned long))] >> (k % (8 * sizeof(unsigned long)))) & 1ul; };
        if (has(KEY_SPACE) && has(KEY_A) && has(KEY_1))
            fds_.push_back(fd);
        else
            close(fd);
    }
    return static_cast<int>(fds_.size());
}

std::vector<int> Keyboard::pressed() {
    std::vector<int> out;
    input_event ev[32];
    for (int fd : fds_) {
        for (;;) {
            const ssize_t n = read(fd, ev, sizeof ev);
            if (n <= 0)
                break;
            for (std::size_t i = 0; i < static_cast<std::size_t>(n) / sizeof(input_event); ++i)
                if (ev[i].type == EV_KEY && ev[i].value == 1)
                    out.push_back(ev[i].code);
        }
    }
    return out;
}

} // namespace playplay::console
