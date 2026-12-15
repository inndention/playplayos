// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The real browser: WPE WebKit, the WebKit port built for embedded and
// headless use, packaged in Debian. It draws with no display and no window
// system through WPEBackend-fdo. This first version takes its pictures
// through the shared-memory export, which needs no GPU and runs on the
// oldest supported hardware; the GPU (DMA-BUF) export is the next step and
// slots into the same frame link.
//
// Page sound plays through GStreamer as usual; routing it into the frame
// link's audio ring (one PipeWire sink per input) is a planned step.
#include "host.hpp"

#include <wpe/fdo.h>
#include <wpe/unstable/fdo-shm.h>
#include <wpe/webkit.h>
#include <wpe/wpe.h>

#include <glib-unix.h>
#include <wayland-server.h>

#include <cstdio>
#include <cstring>

namespace playplay::browser_host {
namespace {

struct Wpe {
    link::Sender* tx = nullptr;
    Control* ctl = nullptr;
    GMainLoop* loop = nullptr;
    WebKitWebView* view = nullptr;
    wpe_view_backend_exportable_fdo* exportable = nullptr;
    std::uint64_t pictures = 0;
};

void on_shm_buffer(void* data, wpe_fdo_shm_exported_buffer* buffer) {
    auto* s = static_cast<Wpe*>(data);
    wl_shm_buffer* shm = wpe_fdo_shm_exported_buffer_get_shm_buffer(buffer);
    if (shm) {
        wl_shm_buffer_begin_access(shm);
        const auto* src = static_cast<const std::uint8_t*>(wl_shm_buffer_get_data(shm));
        const auto src_stride = static_cast<std::uint32_t>(wl_shm_buffer_get_stride(shm));
        const auto bw = static_cast<std::uint32_t>(wl_shm_buffer_get_width(shm));
        const auto bh = static_cast<std::uint32_t>(wl_shm_buffer_get_height(shm));
        const std::uint32_t fmt = wl_shm_buffer_get_format(shm);
        // ARGB8888 and XRGB8888 are B, G, R, A in memory on little-endian
        // machines: the link's premultiplied BGRA8 as it stands.
        if (fmt == WL_SHM_FORMAT_ARGB8888 || fmt == WL_SHM_FORMAT_XRGB8888) {
            if (std::uint8_t* dst = s->tx->begin_picture()) {
                const std::uint32_t w = std::min(bw, s->tx->width()), h = std::min(bh, s->tx->height());
                for (std::uint32_t y = 0; y < h; ++y) {
                    std::uint8_t* d = dst + std::size_t(y) * s->tx->stride();
                    std::memcpy(d, src + std::size_t(y) * src_stride, std::size_t(w) * 4);
                    if (fmt == WL_SHM_FORMAT_XRGB8888)
                        for (std::uint32_t x = 0; x < w; ++x)
                            d[x * 4 + 3] = 255;
                    if (w < s->tx->width())
                        std::memset(d + std::size_t(w) * 4, 0, std::size_t(s->tx->width() - w) * 4);
                }
                for (std::uint32_t y = h; y < s->tx->height(); ++y)
                    std::memset(dst + std::size_t(y) * s->tx->stride(), 0, s->tx->stride());
                s->tx->end_picture();
                ++s->pictures;
            }
        }
        wl_shm_buffer_end_access(shm);
    }
    wpe_view_backend_exportable_fdo_dispatch_release_shm_exported_buffer(s->exportable, buffer);
    wpe_view_backend_exportable_fdo_dispatch_frame_complete(s->exportable);
}

gboolean on_tick(gpointer data) {
    auto* s = static_cast<Wpe*>(data);
    s->tx->heartbeat(); // a still page draws nothing, but is not hung
    if (s->tx->stop_requested()) {
        g_main_loop_quit(s->loop);
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

gboolean on_control(gint, GIOCondition, gpointer data) {
    auto* s = static_cast<Wpe*>(data);
    std::string line;
    for (;;) {
        if (!s->ctl->poll(line)) {
            g_main_loop_quit(s->loop); // the engine closed the control socket
            return G_SOURCE_REMOVE;
        }
        if (line.empty())
            return G_SOURCE_CONTINUE;
        if (line.rfind("load ", 0) == 0) {
            const std::string url = line.substr(5);
            webkit_web_view_load_uri(s->view, url.c_str());
            s->tx->set_status(1, "loading " + url);
        } else if (line == "reload") {
            webkit_web_view_reload(s->view);
        }
    }
}

void on_load_changed(WebKitWebView* view, WebKitLoadEvent event, gpointer data) {
    auto* s = static_cast<Wpe*>(data);
    if (event == WEBKIT_LOAD_FINISHED) {
        const char* uri = webkit_web_view_get_uri(view);
        s->tx->set_status(1, std::string("showing ") + (uri ? uri : ""));
    }
}

gboolean on_load_failed(WebKitWebView*, WebKitLoadEvent, gchar* uri, GError* error, gpointer data) {
    auto* s = static_cast<Wpe*>(data);
    s->tx->set_status(2, std::string("failed ") + (uri ? uri : "") + ": " + (error ? error->message : ""));
    return FALSE;
}

void on_web_process_terminated(WebKitWebView*, WebKitWebProcessTerminationReason, gpointer data) {
    // The page's own process died (crash or out of memory). Leave; the
    // engine keeps the last picture and starts a fresh browser.
    auto* s = static_cast<Wpe*>(data);
    s->tx->set_status(2, "page process ended");
    g_main_loop_quit(s->loop);
}

} // namespace

int run_wpe_backend(link::Sender& tx, Control& ctl, const Options& o) {
    if (!wpe_loader_init("libWPEBackend-fdo-1.0.so.1")) {
        tx.set_status(2, "WPE backend library not found");
        return 4;
    }
    if (!wpe_fdo_initialize_shm()) {
        tx.set_status(2, "WPE shared-memory export not available");
        return 4;
    }
    Wpe s;
    s.tx = &tx;
    s.ctl = &ctl;
    s.loop = g_main_loop_new(nullptr, FALSE);

    static const wpe_view_backend_exportable_fdo_client client = {
        nullptr,       // export_buffer_resource
        nullptr,       // export_dmabuf_resource
        on_shm_buffer, // export_shm_buffer
        nullptr,
        nullptr,
    };
    s.exportable = wpe_view_backend_exportable_fdo_create(&client, &s, tx.width(), tx.height());
    wpe_view_backend* vb = wpe_view_backend_exportable_fdo_get_view_backend(s.exportable);
    // Pages behave as if shown in a focused window, so animations and video run.
    wpe_view_backend_add_activity_state(vb, wpe_view_activity_state_visible | wpe_view_activity_state_focused |
                                                wpe_view_activity_state_in_window);
    WebKitWebViewBackend* backend = webkit_web_view_backend_new(
        vb, [](gpointer p) { wpe_view_backend_exportable_fdo_destroy(static_cast<wpe_view_backend_exportable_fdo*>(p)); },
        s.exportable);
    s.view = webkit_web_view_new(backend);

    WebKitSettings* settings = webkit_web_view_get_settings(s.view);
    webkit_settings_set_enable_webaudio(settings, TRUE);
    webkit_settings_set_media_playback_requires_user_gesture(settings, FALSE);
    if (!o.user_agent.empty())
        webkit_settings_set_user_agent(settings, o.user_agent.c_str());
    if (o.transparent) {
        WebKitColor clear = {0.0, 0.0, 0.0, 0.0};
        webkit_web_view_set_background_color(s.view, &clear);
    }

    g_signal_connect(s.view, "load-changed", G_CALLBACK(on_load_changed), &s);
    g_signal_connect(s.view, "load-failed", G_CALLBACK(on_load_failed), &s);
    g_signal_connect(s.view, "web-process-terminated", G_CALLBACK(on_web_process_terminated), &s);
    if (ctl.fd() >= 0)
        g_unix_fd_add(ctl.fd(), static_cast<GIOCondition>(G_IO_IN | G_IO_HUP | G_IO_ERR), on_control, &s);
    g_timeout_add(250, on_tick, &s);

    tx.set_status(1, "loading " + o.url);
    webkit_web_view_load_uri(s.view, o.url.c_str());
    g_main_loop_run(s.loop);

    g_object_unref(s.view);
    g_main_loop_unref(s.loop);
    return 0;
}

} // namespace playplay::browser_host
