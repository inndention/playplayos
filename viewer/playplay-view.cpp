// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// playplay-view: the PlayPlay console in a window on the Plasma desktop.
//
//   playplay-view                     the whole console
//   playplay-view --open edit         the console with Star Edit in front
//
// The console keeps running on its own; this only shows its screen and
// passes the window's mouse and keys back (view_proto.hpp). Closing the
// window changes nothing on the console. If the console restarts, the
// window keeps the last picture and picks up again when it is back.
//
// A plain Wayland client: wl_shm buffers that are the console's own memory
// (no copy here), wp_viewporter to scale them to the window, and
// server-side decorations so KWin draws the title bar.
#include "playplay/console/view_proto.hpp"

#include "viewporter-client.h"
#include "xdg-decoration-unstable-v1-client.h"
#include "xdg-shell-client.h"

#include <poll.h>
#include <sys/timerfd.h>
#include <unistd.h>
#include <wayland-client.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>
#include <vector>

namespace view = playplay::console::view;

namespace {

constexpr std::uint32_t kKeyLeftShift = 42, kKeyRightShift = 54, kKeyLeftCtrl = 29, kKeyRightCtrl = 97,
                        kKeyLeftAlt = 56, kKeyRightAlt = 100, kKeyLeftMeta = 125, kKeyRightMeta = 126;

bool is_modifier(std::uint32_t k) {
    return k == kKeyLeftShift || k == kKeyRightShift || k == kKeyLeftCtrl || k == kKeyRightCtrl ||
           k == kKeyLeftAlt || k == kKeyRightAlt || k == kKeyLeftMeta || k == kKeyRightMeta;
}

std::int64_t mono_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// One connection's worth of buffers: the console's memory as wl_shm buffers.
struct Buffers {
    wl_shm_pool* pool = nullptr;
    wl_buffer* buf[view::kBuffers] = {};
    bool held[view::kBuffers] = {}; ///< the compositor still has it
    std::uint32_t width = 0, height = 0;
};

struct Viewer {
    // Wayland
    wl_display* dpy = nullptr;
    wl_registry* reg = nullptr;
    wl_compositor* comp = nullptr;
    wl_shm* shm = nullptr;
    xdg_wm_base* wm = nullptr;
    wl_seat* seat = nullptr;
    wp_viewporter* vp = nullptr;
    zxdg_decoration_manager_v1* deco_mgr = nullptr;
    wl_surface* surf = nullptr;
    xdg_surface* xsurf = nullptr;
    xdg_toplevel* top = nullptr;
    wp_viewport* viewport = nullptr;
    zxdg_toplevel_decoration_v1* deco = nullptr;
    wl_pointer* ptr = nullptr;
    wl_keyboard* kbd = nullptr;

    // The window
    std::string title = "PlayPlay";
    std::string app_id = "playplay";
    std::string open_app;
    std::string socket_path;
    std::int32_t win_w = 0, win_h = 0;     ///< surface size
    std::int32_t want_w = 0, want_h = 0;   ///< from the last configure
    bool configured = false, closed = false;
    bool showing = false;                  ///< a buffer has been committed

    // The console
    view::Client cli;
    Buffers cur;                           ///< this connection's
    Buffers old;                           ///< the last connection's (still on screen)
    std::int64_t retry_at = 0;
    bool told_waiting = false;
    std::vector<std::uint32_t> pending;    ///< frames that came before the window was ready

    // Input
    double px = 0, py = 0;
    std::set<std::uint32_t> mods;
    std::uint32_t repeat_key = 0;
    std::int32_t repeat_rate = 25, repeat_delay = 400;
    int repeat_fd = -1;
};

std::uint32_t mod_flags(const Viewer& v) {
    std::uint32_t f = 0;
    if (v.mods.count(kKeyLeftShift) || v.mods.count(kKeyRightShift))
        f |= view::kShift;
    if (v.mods.count(kKeyLeftCtrl) || v.mods.count(kKeyRightCtrl))
        f |= view::kCtrl;
    if (v.mods.count(kKeyLeftAlt) || v.mods.count(kKeyRightAlt))
        f |= view::kAlt;
    return f;
}

void set_repeat(Viewer& v, std::uint32_t key) {
    v.repeat_key = key;
    itimerspec t{};
    if (key && v.repeat_rate > 0) {
        t.it_value.tv_sec = v.repeat_delay / 1000;
        t.it_value.tv_nsec = long(v.repeat_delay % 1000) * 1'000'000L;
        const long interval = 1'000'000'000L / std::max(1, v.repeat_rate);
        t.it_interval.tv_sec = interval / 1'000'000'000L;
        t.it_interval.tv_nsec = interval % 1'000'000'000L;
    }
    if (v.repeat_fd >= 0)
        timerfd_settime(v.repeat_fd, 0, &t, nullptr);
}

// ---- buffers ----

void buffer_release(void* data, wl_buffer* b);
const wl_buffer_listener kBufferListener = {buffer_release};

void destroy(Buffers& b) {
    for (wl_buffer*& w : b.buf) {
        if (w)
            wl_buffer_destroy(w);
        w = nullptr;
    }
    if (b.pool)
        wl_shm_pool_destroy(b.pool);
    b = {};
}

bool make_buffers(Viewer& v) {
    const view::Hello& h = v.cli.hello();
    if (h.bytes > std::uint64_t(INT32_MAX))
        return false;
    v.cur.pool = wl_shm_create_pool(v.shm, v.cli.memory_fd(), std::int32_t(h.bytes));
    if (!v.cur.pool)
        return false;
    for (std::uint32_t i = 0; i < view::kBuffers; ++i) {
        v.cur.buf[i] = wl_shm_pool_create_buffer(v.cur.pool, std::int32_t(std::uint64_t(i) * h.stride * h.height),
                                                 std::int32_t(h.width), std::int32_t(h.height),
                                                 std::int32_t(h.stride), WL_SHM_FORMAT_XRGB8888);
        wl_buffer_add_listener(v.cur.buf[i], &kBufferListener, &v);
    }
    v.cur.width = h.width;
    v.cur.height = h.height;
    return true;
}

void buffer_release(void* data, wl_buffer* b) {
    auto& v = *static_cast<Viewer*>(data);
    for (std::uint32_t i = 0; i < view::kBuffers; ++i)
        if (v.cur.buf[i] == b) {
            v.cur.held[i] = false;
            v.cli.release(i);
        }
}

// The window's size for the console's screen: the size KWin asked for, or
// at first the screen's own size (two thirds of it for big screens).
void pick_size(Viewer& v) {
    const auto sw = std::int32_t(v.cur.width ? v.cur.width : 1280);
    const auto sh = std::int32_t(v.cur.height ? v.cur.height : 720);
    if (!v.vp) {
        v.win_w = sw; // no scaling: the window is the screen's size
        v.win_h = sh;
        return;
    }
    if (v.want_w > 0 && v.want_h > 0) {
        v.win_w = v.want_w;
        v.win_h = v.want_h;
    } else {
        v.win_w = sw > 1600 ? sw * 2 / 3 : sw;
        v.win_h = sw > 1600 ? sh * 2 / 3 : sh;
    }
}

void show(Viewer& v, std::uint32_t i) {
    if (!v.configured || !v.cur.buf[i]) {
        v.pending.push_back(i);
        return;
    }
    pick_size(v);
    wl_surface_attach(v.surf, v.cur.buf[i], 0, 0);
    if (v.viewport)
        wp_viewport_set_destination(v.viewport, v.win_w, v.win_h);
    wl_surface_damage_buffer(v.surf, 0, 0, INT32_MAX, INT32_MAX);
    wl_surface_commit(v.surf);
    v.cur.held[i] = true;
    v.showing = true;
    if (v.old.pool)
        destroy(v.old); // the last connection's picture is off the screen now
}

void connect_console(Viewer& v) {
    std::string why;
    if (!v.cli.connect(v.socket_path, 2000, &why)) {
        if (!v.told_waiting)
            std::fprintf(stderr, "playplay-view: %s; trying again\n", why.c_str());
        v.told_waiting = true;
        v.retry_at = mono_ms() + 1000;
        return;
    }
    v.told_waiting = false;
    if (v.cur.pool) {
        destroy(v.old);
        v.old = v.cur; // keep showing it until the first new picture
        v.cur = {};
    }
    if (!make_buffers(v)) {
        std::fprintf(stderr, "playplay-view: the compositor refused the console's picture memory\n");
        v.cli.close();
        v.retry_at = mono_ms() + 1000;
        return;
    }
    if (!v.open_app.empty())
        v.cli.open(v.open_app);
    xdg_toplevel_set_title(v.top, v.title.c_str());
}

void console_lost(Viewer& v) {
    v.cli.close();
    // The compositor keeps the last picture; the buffers stay until the next.
    v.pending.clear();
    v.retry_at = mono_ms() + 1000;
    const std::string t = v.title + " (waiting for the console)";
    xdg_toplevel_set_title(v.top, t.c_str());
}

// ---- xdg-shell ----

void wm_ping(void*, xdg_wm_base* wm, std::uint32_t serial) { xdg_wm_base_pong(wm, serial); }
const xdg_wm_base_listener kWmListener = {wm_ping};

void xsurf_configure(void* data, xdg_surface* xs, std::uint32_t serial) {
    auto& v = *static_cast<Viewer*>(data);
    xdg_surface_ack_configure(xs, serial);
    const bool first = !v.configured;
    v.configured = true;
    if (first || v.showing) {
        std::vector<std::uint32_t> p;
        p.swap(v.pending);
        for (std::uint32_t i : p)
            show(v, i);
    }
    if (v.showing && v.viewport) {
        pick_size(v);
        wp_viewport_set_destination(v.viewport, v.win_w, v.win_h);
        wl_surface_commit(v.surf);
    }
}
const xdg_surface_listener kXsurfListener = {xsurf_configure};

void top_configure(void* data, xdg_toplevel*, std::int32_t w, std::int32_t h, wl_array*) {
    auto& v = *static_cast<Viewer*>(data);
    v.want_w = w;
    v.want_h = h;
}
void top_close(void* data, xdg_toplevel*) { static_cast<Viewer*>(data)->closed = true; }
#ifdef XDG_TOPLEVEL_CONFIGURE_BOUNDS_SINCE_VERSION
void top_bounds(void*, xdg_toplevel*, std::int32_t, std::int32_t) {}
#endif
#ifdef XDG_TOPLEVEL_WM_CAPABILITIES_SINCE_VERSION
void top_caps(void*, xdg_toplevel*, wl_array*) {}
#endif
const xdg_toplevel_listener kTopListener = {
    top_configure, top_close,
#ifdef XDG_TOPLEVEL_CONFIGURE_BOUNDS_SINCE_VERSION
    top_bounds,
#endif
#ifdef XDG_TOPLEVEL_WM_CAPABILITIES_SINCE_VERSION
    top_caps,
#endif
};

// ---- pointer: surface position to console pixels ----

void to_console(const Viewer& v, std::int32_t* x, std::int32_t* y) {
    const double sx = v.win_w > 0 ? double(v.cur.width) / v.win_w : 1.0;
    const double sy = v.win_h > 0 ? double(v.cur.height) / v.win_h : 1.0;
    *x = std::int32_t(v.px * sx);
    *y = std::int32_t(v.py * sy);
}

void ptr_enter(void* data, wl_pointer* p, std::uint32_t serial, wl_surface*, wl_fixed_t x, wl_fixed_t y) {
    auto& v = *static_cast<Viewer*>(data);
    // The console draws its own pointer into the picture.
    wl_pointer_set_cursor(p, serial, nullptr, 0, 0);
    v.px = wl_fixed_to_double(x);
    v.py = wl_fixed_to_double(y);
}
void ptr_leave(void*, wl_pointer*, std::uint32_t, wl_surface*) {}
void ptr_motion(void* data, wl_pointer*, std::uint32_t, wl_fixed_t x, wl_fixed_t y) {
    auto& v = *static_cast<Viewer*>(data);
    v.px = wl_fixed_to_double(x);
    v.py = wl_fixed_to_double(y);
    std::int32_t cx = 0, cy = 0;
    to_console(v, &cx, &cy);
    v.cli.move(cx, cy);
}
void ptr_button(void* data, wl_pointer*, std::uint32_t, std::uint32_t, std::uint32_t button, std::uint32_t state) {
    auto& v = *static_cast<Viewer*>(data);
    v.cli.button(button, state == WL_POINTER_BUTTON_STATE_PRESSED);
}
void ptr_axis(void*, wl_pointer*, std::uint32_t, std::uint32_t, wl_fixed_t) {}
void ptr_frame(void*, wl_pointer*) {}
void ptr_axis_source(void*, wl_pointer*, std::uint32_t) {}
void ptr_axis_stop(void*, wl_pointer*, std::uint32_t, std::uint32_t) {}
void ptr_axis_discrete(void*, wl_pointer*, std::uint32_t, std::int32_t) {}
#ifdef WL_POINTER_AXIS_VALUE120_SINCE_VERSION
void ptr_axis_value120(void*, wl_pointer*, std::uint32_t, std::int32_t) {}
#endif
#ifdef WL_POINTER_AXIS_RELATIVE_DIRECTION_SINCE_VERSION
void ptr_axis_relative_direction(void*, wl_pointer*, std::uint32_t, std::uint32_t) {}
#endif
const wl_pointer_listener kPtrListener = {
    ptr_enter, ptr_leave, ptr_motion, ptr_button, ptr_axis, ptr_frame, ptr_axis_source, ptr_axis_stop,
    ptr_axis_discrete,
#ifdef WL_POINTER_AXIS_VALUE120_SINCE_VERSION
    ptr_axis_value120,
#endif
#ifdef WL_POINTER_AXIS_RELATIVE_DIRECTION_SINCE_VERSION
    ptr_axis_relative_direction,
#endif
};

// ---- keyboard: Linux key codes straight through (the console has its
// own key map, as on its own screen) ----

void kbd_keymap(void*, wl_keyboard*, std::uint32_t, std::int32_t fd, std::uint32_t) { close(fd); }
void kbd_enter(void* data, wl_keyboard*, std::uint32_t, wl_surface*, wl_array* keys) {
    auto& v = *static_cast<Viewer*>(data);
    v.mods.clear();
    const auto* k = static_cast<const std::uint32_t*>(keys->data);
    for (std::size_t i = 0; i < keys->size / sizeof(std::uint32_t); ++i)
        if (is_modifier(k[i]))
            v.mods.insert(k[i]);
}
void kbd_leave(void* data, wl_keyboard*, std::uint32_t, wl_surface*) {
    auto& v = *static_cast<Viewer*>(data);
    v.mods.clear();
    set_repeat(v, 0);
}
void kbd_key(void* data, wl_keyboard*, std::uint32_t, std::uint32_t, std::uint32_t key, std::uint32_t state) {
    auto& v = *static_cast<Viewer*>(data);
    const bool down = state == WL_KEYBOARD_KEY_STATE_PRESSED;
    if (is_modifier(key)) {
        if (down)
            v.mods.insert(key);
        else
            v.mods.erase(key);
        return;
    }
    if (down) {
        v.cli.key(key, mod_flags(v));
        set_repeat(v, key);
    } else if (key == v.repeat_key) {
        set_repeat(v, 0);
    }
}
void kbd_modifiers(void*, wl_keyboard*, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t) {}
void kbd_repeat_info(void* data, wl_keyboard*, std::int32_t rate, std::int32_t delay) {
    auto& v = *static_cast<Viewer*>(data);
    v.repeat_rate = rate;
    v.repeat_delay = std::max(50, delay);
}
const wl_keyboard_listener kKbdListener = {kbd_keymap, kbd_enter, kbd_leave, kbd_key, kbd_modifiers, kbd_repeat_info};

void seat_caps(void* data, wl_seat* seat, std::uint32_t caps) {
    auto& v = *static_cast<Viewer*>(data);
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !v.ptr) {
        v.ptr = wl_seat_get_pointer(seat);
        wl_pointer_add_listener(v.ptr, &kPtrListener, &v);
    }
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !v.kbd) {
        v.kbd = wl_seat_get_keyboard(seat);
        wl_keyboard_add_listener(v.kbd, &kKbdListener, &v);
    }
}
void seat_name(void*, wl_seat*, const char*) {}
const wl_seat_listener kSeatListener = {seat_caps, seat_name};

// ---- globals ----

void reg_global(void* data, wl_registry* r, std::uint32_t name, const char* iface, std::uint32_t version) {
    auto& v = *static_cast<Viewer*>(data);
    const std::string i = iface;
    if (i == wl_compositor_interface.name)
        v.comp = static_cast<wl_compositor*>(wl_registry_bind(r, name, &wl_compositor_interface, std::min(version, 4u)));
    else if (i == wl_shm_interface.name)
        v.shm = static_cast<wl_shm*>(wl_registry_bind(r, name, &wl_shm_interface, 1));
    else if (i == xdg_wm_base_interface.name) {
        v.wm = static_cast<xdg_wm_base*>(wl_registry_bind(r, name, &xdg_wm_base_interface, std::min(version, 2u)));
        xdg_wm_base_add_listener(v.wm, &kWmListener, &v);
    } else if (i == wl_seat_interface.name && !v.seat) {
        v.seat = static_cast<wl_seat*>(wl_registry_bind(r, name, &wl_seat_interface, std::min(version, 5u)));
        wl_seat_add_listener(v.seat, &kSeatListener, &v);
    } else if (i == wp_viewporter_interface.name)
        v.vp = static_cast<wp_viewporter*>(wl_registry_bind(r, name, &wp_viewporter_interface, 1));
    else if (i == zxdg_decoration_manager_v1_interface.name)
        v.deco_mgr = static_cast<zxdg_decoration_manager_v1*>(
            wl_registry_bind(r, name, &zxdg_decoration_manager_v1_interface, 1));
}
void reg_remove(void*, wl_registry*, std::uint32_t) {}
const wl_registry_listener kRegListener = {reg_global, reg_remove};

void usage() {
    std::fprintf(stderr, "usage: playplay-view [--open APP] [--title TEXT] [--app-id ID] [--socket PATH]\n"
                         "The PlayPlay console in a window on the desktop. APP is a console app,\n"
                         "such as edit (Star Edit), switcher, grid or files.\n");
}

} // namespace

int main(int argc, char** argv) {
    Viewer v;
    v.socket_path = view::default_socket();
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        const char* val = i + 1 < argc ? argv[i + 1] : nullptr;
        if ((a == "--open" || a == "--title" || a == "--app-id" || a == "--socket") && !val) {
            usage();
            return 2;
        }
        if (a == "--open")
            v.open_app = argv[++i];
        else if (a == "--title")
            v.title = argv[++i];
        else if (a == "--app-id")
            v.app_id = argv[++i];
        else if (a == "--socket")
            v.socket_path = argv[++i];
        else {
            usage();
            return a == "--help" || a == "-h" ? 0 : 2;
        }
    }

    v.dpy = wl_display_connect(nullptr);
    if (!v.dpy) {
        std::fprintf(stderr, "playplay-view: no Wayland desktop to show the window on\n");
        return 1;
    }
    v.reg = wl_display_get_registry(v.dpy);
    wl_registry_add_listener(v.reg, &kRegListener, &v);
    wl_display_roundtrip(v.dpy);
    wl_display_roundtrip(v.dpy); // the seat's capabilities
    if (!v.comp || !v.shm || !v.wm) {
        std::fprintf(stderr, "playplay-view: this desktop lacks what the window needs (xdg-shell)\n");
        return 1;
    }

    v.surf = wl_compositor_create_surface(v.comp);
    v.xsurf = xdg_wm_base_get_xdg_surface(v.wm, v.surf);
    xdg_surface_add_listener(v.xsurf, &kXsurfListener, &v);
    v.top = xdg_surface_get_toplevel(v.xsurf);
    xdg_toplevel_add_listener(v.top, &kTopListener, &v);
    xdg_toplevel_set_title(v.top, v.title.c_str());
    xdg_toplevel_set_app_id(v.top, v.app_id.c_str());
    if (v.vp)
        v.viewport = wp_viewporter_get_viewport(v.vp, v.surf);
    if (v.deco_mgr) {
        v.deco = zxdg_decoration_manager_v1_get_toplevel_decoration(v.deco_mgr, v.top);
        zxdg_toplevel_decoration_v1_set_mode(v.deco, ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
    }
    v.repeat_fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);

    connect_console(v);
    if (v.cli.connected())
        xdg_toplevel_set_min_size(v.top, std::int32_t(std::max(320u, v.cur.width / 4)),
                                  std::int32_t(std::max(180u, v.cur.height / 4)));
    wl_surface_commit(v.surf); // asks for the first configure

    while (!v.closed) {
        while (wl_display_prepare_read(v.dpy) != 0)
            wl_display_dispatch_pending(v.dpy);
        if (wl_display_flush(v.dpy) < 0 && errno != EAGAIN) {
            wl_display_cancel_read(v.dpy);
            break;
        }
        pollfd fds[3] = {{wl_display_get_fd(v.dpy), POLLIN, 0}, {v.cli.fd(), POLLIN, 0}, {v.repeat_fd, POLLIN, 0}};
        int timeout = -1;
        if (!v.cli.connected())
            timeout = int(std::clamp<std::int64_t>(v.retry_at - mono_ms(), 0, 1000));
        const int n = ::poll(fds, 3, timeout);
        if (n > 0 && (fds[0].revents & POLLIN)) {
            if (wl_display_read_events(v.dpy) < 0)
                break;
        } else {
            wl_display_cancel_read(v.dpy);
        }
        if (fds[0].revents & (POLLERR | POLLHUP))
            break;
        if (wl_display_dispatch_pending(v.dpy) < 0)
            break;

        if (v.cli.connected() && (fds[1].revents & (POLLIN | POLLHUP | POLLERR))) {
            bool gone = false;
            std::vector<std::uint32_t> got = v.cli.read(&gone);
            if (!got.empty()) {
                // Show the newest; any older one that came in the same
                // batch goes straight back.
                for (std::size_t k = 0; k + 1 < got.size(); ++k)
                    if (!v.cur.held[got[k]])
                        v.cli.release(got[k]);
                show(v, got.back());
            }
            if (gone)
                console_lost(v);
        }
        if (fds[2].revents & POLLIN) {
            std::uint64_t ticks = 0;
            if (read(v.repeat_fd, &ticks, sizeof ticks) == ssize_t(sizeof ticks) && v.repeat_key)
                for (std::uint64_t t = 0; t < std::min<std::uint64_t>(ticks, 4); ++t)
                    v.cli.key(v.repeat_key, mod_flags(v) | view::kRepeat);
        }
        if (!v.cli.connected() && mono_ms() >= v.retry_at)
            connect_console(v);
    }

    v.cli.close();
    destroy(v.cur);
    destroy(v.old);
    if (v.deco)
        zxdg_toplevel_decoration_v1_destroy(v.deco);
    if (v.viewport)
        wp_viewport_destroy(v.viewport);
    xdg_toplevel_destroy(v.top);
    xdg_surface_destroy(v.xsurf);
    wl_surface_destroy(v.surf);
    wl_display_disconnect(v.dpy);
    if (v.repeat_fd >= 0)
        close(v.repeat_fd);
    return 0;
}
