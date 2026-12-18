// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "devices.hpp"

#include "playplay/console/console.hpp"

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
#include <dirent.h>
#include <algorithm>

namespace playplay::console {

struct DrmDisplay::Head {
    std::string name;
    std::uint32_t conn = 0, crtc = 0, fb = 0, handle = 0, pitch = 0;
    std::uint64_t size = 0;
    std::uint8_t* map = nullptr;
    drmModeModeInfo mode{};
    drmModeCrtc* saved = nullptr;
    core::Frame view;
};

void DrmDisplay::free_head(Head& h) noexcept {
    if (h.saved && h.saved->mode_valid && h.saved->buffer_id)
        drmModeSetCrtc(fd_, h.saved->crtc_id, h.saved->buffer_id, h.saved->x, h.saved->y, &h.conn, 1, &h.saved->mode);
    else if (h.crtc && !released_.load())
        drmModeSetCrtc(fd_, h.crtc, 0, 0, 0, nullptr, 0, nullptr); // dark
    if (h.saved)
        drmModeFreeCrtc(h.saved);
    if (h.map)
        munmap(h.map, h.size);
    if (h.fb)
        drmModeRmFB(fd_, h.fb);
    if (h.handle)
        drmModeDestroyDumbBuffer(fd_, h.handle);
    h.saved = nullptr;
    h.map = nullptr;
    h.fb = h.handle = h.crtc = 0;
    h.view.data = nullptr;
}

DrmDisplay::DrmDisplay() = default;

std::vector<std::string> DrmDisplay::spare() {
    std::vector<std::string> out;
    if (fd_ < 0)
        return out;
    drmModeRes* res = drmModeGetResources(fd_);
    if (!res)
        return out;
    for (int i = 0; i < res->count_connectors; ++i) {
        if (res->connectors[i] == conn_)
            continue;
        // The kernel's last look (it polls for plugging): no slow EDID read here.
        drmModeConnector* c = drmModeGetConnectorCurrent(fd_, res->connectors[i]);
        if (!c)
            continue;
        if (c->connection == DRM_MODE_CONNECTED && c->count_modes > 0)
            out.push_back(drm_connector_name(c->connector_type, c->connector_type_id));
        drmModeFreeConnector(c);
    }
    drmModeFreeResources(res);
    return out;
}

bool DrmDisplay::open_head(const std::string& name, std::string* error) {
    auto fail = [&](std::string why) {
        if (error)
            *error = std::move(why);
        return false;
    };
    if (fd_ < 0)
        return fail("there is no screen card open");
    std::lock_guard<std::mutex> l(heads_m_);
    for (const auto& h : heads_)
        if (h->name == name)
            return fail(name + " is showing another output already");
    drmModeRes* res = drmModeGetResources(fd_);
    if (!res)
        return fail("cannot read the screen card");
    drmModeConnector* conn = nullptr;
    for (int i = 0; i < res->count_connectors && !conn; ++i) {
        if (res->connectors[i] == conn_)
            continue;
        drmModeConnector* c = drmModeGetConnector(fd_, res->connectors[i]);
        if (c && drm_connector_name(c->connector_type, c->connector_type_id) == name &&
            c->connection == DRM_MODE_CONNECTED && c->count_modes > 0)
            conn = c;
        else if (c)
            drmModeFreeConnector(c);
    }
    if (!conn) {
        drmModeFreeResources(res);
        return fail("there is no spare screen called " + name + " plugged in");
    }
    // Controllers taken: the console's own and every other head's.
    std::uint32_t used = 0;
    for (int c = 0; c < res->count_crtcs && c < 32; ++c) {
        if (res->crtcs[c] == crtc_)
            used |= 1u << c;
        for (const auto& h : heads_)
            if (res->crtcs[c] == h->crtc)
                used |= 1u << c;
    }
    std::vector<std::uint32_t> possible;
    for (int e = 0; e < conn->count_encoders; ++e)
        if (drmModeEncoder* enc = drmModeGetEncoder(fd_, conn->encoders[e])) {
            possible.push_back(enc->possible_crtcs);
            drmModeFreeEncoder(enc);
        }
    const int pick = pick_crtc(possible, used);
    auto h = std::make_unique<Head>();
    h->name = name;
    h->conn = conn->connector_id;
    h->crtc = pick < 0 ? 0 : res->crtcs[pick];
    // The screen's own preferred mode: a display output shows at its native size.
    int m = 0;
    for (int i = 0; i < conn->count_modes; ++i)
        if (conn->modes[i].type & DRM_MODE_TYPE_PREFERRED) {
            m = i;
            break;
        }
    h->mode = conn->modes[m];
    drmModeFreeConnector(conn);
    drmModeFreeResources(res);
    if (pick < 0)
        return fail("every display controller on this card is in use, so " + name + " can't show a picture");
    const std::uint32_t W = h->mode.hdisplay, H = h->mode.vdisplay;
    if (drmModeCreateDumbBuffer(fd_, W, H, 32, 0, &h->handle, &h->pitch, &h->size) != 0) {
        free_head(*h);
        return fail(name + ": cannot make a screen buffer: " + std::strerror(errno));
    }
    if (drmModeAddFB(fd_, W, H, 24, 32, h->pitch, h->handle, &h->fb) != 0) {
        free_head(*h);
        return fail(name + ": cannot add a framebuffer: " + std::strerror(errno));
    }
    std::uint64_t off = 0;
    void* p = MAP_FAILED;
    if (drmModeMapDumbBuffer(fd_, h->handle, &off) == 0)
        p = mmap(nullptr, h->size, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, static_cast<off_t>(off));
    if (p == MAP_FAILED) {
        free_head(*h);
        return fail(name + ": cannot map the screen buffer");
    }
    h->map = static_cast<std::uint8_t*>(p);
    std::memset(h->map, 0, h->size);
    h->view.desc = {W, H, core::PixelFormat::BGRA8};
    h->view.data = reinterpret_cast<std::byte*>(h->map);
    h->view.stride = h->pitch;
    h->saved = drmModeGetCrtc(fd_, h->crtc);
    // While the desktop has the screens the mode is set on retake().
    if (!released_.load() && drmModeSetCrtc(fd_, h->crtc, h->fb, 0, 0, &h->conn, 1, &h->mode) != 0) {
        const std::string why = std::strerror(errno);
        free_head(*h);
        return fail(name + ": cannot show a picture (" + why + ")");
    }
    heads_.push_back(std::move(h));
    return true;
}

bool DrmDisplay::show_head(const std::string& name, const core::Frame& picture) {
    if (released_.load())
        return false;
    std::lock_guard<std::mutex> l(heads_m_);
    for (auto& h : heads_)
        if (h->name == name) {
            blit_scaled(picture, h->view, {0, 0, h->view.desc.width, h->view.desc.height});
            drmModeDirtyFB(fd_, h->fb, nullptr, 0);
            return true;
        }
    return false;
}

void DrmDisplay::close_head(const std::string& name) {
    std::lock_guard<std::mutex> l(heads_m_);
    for (auto it = heads_.begin(); it != heads_.end(); ++it)
        if ((*it)->name == name) {
            free_head(**it);
            heads_.erase(it);
            return;
        }
}

DrmDisplay::~DrmDisplay() {
    if (fd_ < 0)
        return;
    {
        std::lock_guard<std::mutex> l(heads_m_);
        for (auto& h : heads_)
            free_head(*h);
        heads_.clear();
    }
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
        mode_.assign(reinterpret_cast<const unsigned char*>(&md), reinterpret_cast<const unsigned char*>(&md) + sizeof md);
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
    if (fd_ < 0 || released_)
        return;
    const std::size_t row = std::size_t(canvas_.desc.width) * 4;
    for (std::uint32_t y = 0; y < canvas_.desc.height; ++y)
        std::memcpy(map_ + std::size_t(y) * pitch_, shadow_.data() + y * row, row);
    // Virtual and some USB displays only update when told which part changed.
    drmModeDirtyFB(fd_, fb_, nullptr, 0);
}

std::string DrmDisplay::describe() const { return card_ + " " + mode_name_; }

void DrmDisplay::release() noexcept {
    if (fd_ < 0 || released_)
        return;
    drmDropMaster(fd_);
    released_ = true;
}

bool DrmDisplay::retake(std::string* error) {
    if (fd_ < 0)
        return false;
    // The kernel lets the program that first opened the card become master
    // again without any special rights, once nobody else is.
    if (drmSetMaster(fd_) != 0) {
        if (error)
            *error = std::string("the screen is still in use (") + std::strerror(errno) + ")";
        return false;
    }
    released_ = false;
    if (mode_.size() != sizeof(drmModeModeInfo))
        return false;
    drmModeModeInfo md;
    std::memcpy(&md, mode_.data(), sizeof md);
    // The desktop may have left another mode or its own picture up.
    if (drmModeSetCrtc(fd_, crtc_, fb_, 0, 0, &conn_, 1, &md) != 0) {
        if (error)
            *error = std::string("cannot show the picture again (") + std::strerror(errno) + ")";
        return false;
    }
    present();
    // The display outputs' screens too (one the desktop unplugged stays dark).
    std::lock_guard<std::mutex> l(heads_m_);
    for (auto& h : heads_)
        drmModeSetCrtc(fd_, h->crtc, h->fb, 0, 0, &h->conn, 1, &h->mode);
    return true;
}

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

void Keyboard::close_all() {
    for (int fd : fds_)
        close(fd);
    fds_.clear();
    lshift_ = rshift_ = lctrl_ = rctrl_ = lalt_ = ralt_ = false;
}

std::vector<KeyPress> Keyboard::read() {
    std::vector<KeyPress> out;
    input_event ev[64];
    for (int fd : fds_) {
        for (;;) {
            const ssize_t n = ::read(fd, ev, sizeof ev);
            if (n <= 0)
                break;
            for (std::size_t i = 0; i < static_cast<std::size_t>(n) / sizeof(input_event); ++i) {
                const input_event& e = ev[i];
                if (e.type != EV_KEY)
                    continue;
                const bool held = e.value != 0;
                switch (e.code) {
                case KEY_LEFTSHIFT: lshift_ = held; continue;
                case KEY_RIGHTSHIFT: rshift_ = held; continue;
                case KEY_LEFTCTRL: lctrl_ = held; continue;
                case KEY_RIGHTCTRL: rctrl_ = held; continue;
                case KEY_LEFTALT: lalt_ = held; continue;
                case KEY_RIGHTALT: ralt_ = held; continue;
                default: break;
                }
                if (e.value == 0 || e.code >= BTN_MISC)
                    continue; // releases, and mouse buttons on combined devices
                KeyPress k;
                k.code = e.code;
                k.shift = lshift_ || rshift_;
                k.ctrl = lctrl_ || rctrl_;
                k.alt = lalt_ || ralt_;
                k.repeat = e.value == 2;
                out.push_back(k);
            }
        }
    }
    return out;
}

std::string input_devices_signature() {
    std::string sig;
    if (DIR* d = opendir("/dev/input")) {
        std::vector<std::string> names;
        while (dirent* e = readdir(d))
            if (std::strncmp(e->d_name, "event", 5) == 0)
                names.emplace_back(e->d_name);
        closedir(d);
        std::sort(names.begin(), names.end());
        for (const auto& n : names)
            sig += n + ",";
    }
    return sig;
}

namespace {

template <std::size_t N>
bool bit(const unsigned long (&bits)[N], int b) {
    constexpr int per = 8 * sizeof(unsigned long);
    return std::size_t(b / per) < N && ((bits[b / per] >> (b % per)) & 1ul);
}

} // namespace

Pointer::~Pointer() {
    for (const Dev& d : devs_)
        close(d.fd);
}

void Pointer::close_all() {
    for (const Dev& d : devs_)
        close(d.fd);
    devs_.clear();
}

int Pointer::open() {
    for (const Dev& d : devs_)
        close(d.fd);
    devs_.clear();
    for (int n = 0; n < 32; ++n) {
        const std::string path = "/dev/input/event" + std::to_string(n);
        const int fd = ::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0)
            continue;
        unsigned long types[1] = {}, rel[(REL_MAX + 1) / (8 * sizeof(unsigned long)) + 1] = {},
                      abs[(ABS_MAX + 1) / (8 * sizeof(unsigned long)) + 1] = {};
        ioctl(fd, EVIOCGBIT(0, sizeof types), types);
        ioctl(fd, EVIOCGBIT(EV_REL, sizeof rel), rel);
        ioctl(fd, EVIOCGBIT(EV_ABS, sizeof abs), abs);
        Dev d;
        d.fd = fd;
        const bool has_rel = bit(types, EV_REL) && bit(rel, REL_X) && bit(rel, REL_Y);
        const bool has_abs = bit(types, EV_ABS) && bit(abs, ABS_X) && bit(abs, ABS_Y);
        if (has_abs) {
            input_absinfo ax{}, ay{};
            if (ioctl(fd, EVIOCGABS(ABS_X), &ax) == 0 && ioctl(fd, EVIOCGABS(ABS_Y), &ay) == 0 &&
                ax.maximum > ax.minimum && ay.maximum > ay.minimum) {
                d.abs = true;
                d.min_x = ax.minimum;
                d.max_x = ax.maximum;
                d.min_y = ay.minimum;
                d.max_y = ay.maximum;
            }
        }
        if (d.abs || has_rel)
            devs_.push_back(d);
        else
            close(fd);
    }
    return static_cast<int>(devs_.size());
}

std::vector<Pointer::Event> Pointer::read(std::uint32_t w, std::uint32_t h) {
    std::vector<Event> out;
    if (!w || !h)
        return out;
    input_event ev[64];
    for (const Dev& d : devs_) {
        for (;;) {
            const ssize_t n = ::read(d.fd, ev, sizeof ev);
            if (n <= 0)
                break;
            bool moved = false;
            for (std::size_t i = 0; i < static_cast<std::size_t>(n) / sizeof(input_event); ++i) {
                const input_event& e = ev[i];
                if (e.type == EV_REL && e.code == REL_X) {
                    x += e.value;
                    moved = true;
                } else if (e.type == EV_REL && e.code == REL_Y) {
                    y += e.value;
                    moved = true;
                } else if (e.type == EV_ABS && d.abs && e.code == ABS_X) {
                    x = static_cast<std::int32_t>(std::int64_t(e.value - d.min_x) * (w - 1) / (d.max_x - d.min_x));
                    moved = true;
                } else if (e.type == EV_ABS && d.abs && e.code == ABS_Y) {
                    y = static_cast<std::int32_t>(std::int64_t(e.value - d.min_y) * (h - 1) / (d.max_y - d.min_y));
                    moved = true;
                } else if (e.type == EV_KEY && (e.code == BTN_LEFT || e.code == BTN_TOUCH) && e.value != 2) {
                    x = std::clamp<std::int32_t>(x, 0, std::int32_t(w) - 1);
                    y = std::clamp<std::int32_t>(y, 0, std::int32_t(h) - 1);
                    if (moved)
                        out.push_back({false, false, x, y});
                    moved = false;
                    out.push_back({true, e.value == 1, x, y});
                    continue;
                } else if (e.type == EV_KEY && e.code == BTN_RIGHT && e.value != 2) {
                    x = std::clamp<std::int32_t>(x, 0, std::int32_t(w) - 1);
                    y = std::clamp<std::int32_t>(y, 0, std::int32_t(h) - 1);
                    if (moved)
                        out.push_back({false, false, x, y});
                    moved = false;
                    out.push_back({true, e.value == 1, x, y, true});
                    continue;
                } else if (e.type == EV_SYN && moved) {
                    x = std::clamp<std::int32_t>(x, 0, std::int32_t(w) - 1);
                    y = std::clamp<std::int32_t>(y, 0, std::int32_t(h) - 1);
                    out.push_back({false, false, x, y});
                    moved = false;
                }
            }
            if (moved) {
                x = std::clamp<std::int32_t>(x, 0, std::int32_t(w) - 1);
                y = std::clamp<std::int32_t>(y, 0, std::int32_t(h) - 1);
                out.push_back({false, false, x, y});
            }
        }
    }
    return out;
}

} // namespace playplay::console
