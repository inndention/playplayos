// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// NDI against a made-up runtime (fake_ndi.cpp), loaded the way a real one
// is: finding sources, receiving UYVY and BGRA pictures, a source that's
// gone or broken, sending, an NDI camera input and an NDI programme output.
#include "check.hpp"
#include "playplay/console/desktop.hpp"
#include "playplay/console/io.hpp"
#include "playplay/console/ndi.hpp"
#include "playplay/console/net.hpp"
#include "playplay/core/frame_pool.hpp"

#include <dlfcn.h>
#include <unistd.h>

#include <chrono>
#include <cstring>
#include <filesystem>
#include <thread>

using namespace playplay;
using namespace playplay::console;
namespace fs = std::filesystem;

namespace {

template <class F> bool wait_for(F f, int ms = 6000) {
    for (int i = 0; i < ms / 10; ++i) {
        if (f())
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return f();
}

template <class F> F hook(void* lib, const char* name) { return reinterpret_cast<F>(::dlsym(lib, name)); }

} // namespace

int main() {
    const fs::path root = fs::temp_directory_path() / ("playplay-ndi-" + std::to_string(::getpid()));
    fs::remove_all(root);
    fs::create_directories(root);

    ndi_use_library(FAKE_NDI_LIB);
    const NdiStatus st = ndi_status();
    CHECK(st.ok);
    CHECK(st.version == "fake NDI 6");
    CHECK(st.library == FAKE_NDI_LIB);
    ndi_use_library("/nowhere/libndi.so"); // too late: the first one stays
    CHECK(ndi_available());
    void* lib = ::dlopen(FAKE_NDI_LIB, RTLD_NOW | RTLD_NOLOAD);
    CHECK(lib != nullptr);
    if (!lib)
        return 1;
    auto sent = hook<int (*)()>(lib, "fakendi_sent");
    auto receivers = hook<int (*)()>(lib, "fakendi_receivers");
    auto last_w = hook<int (*)()>(lib, "fakendi_last_w");
    auto last_luma = hook<int (*)()>(lib, "fakendi_last_luma");
    auto sender_name = hook<const char* (*)()>(lib, "fakendi_sender");

    // --- names and nodes
    CHECK(stream_url_ok("ndi://TEST-BOX (Camera 1)"));
    CHECK(!stream_url_ok("ndi://") && !stream_url_ok("ndi://a|b"));
    CHECK(ndi_name_of(ndi_node("A B (C)")) == "A B (C)");
    CHECK(!is_ndi_node("rtsp://x") && ndi_name_of("rtsp://x").empty());

    // --- finding
    const auto found = ndi_find(200);
    CHECK(found.size() == 2);
    if (found.size() == 2) {
        CHECK(found[0].kind == NetKind::Ndi && found[0].name == "TEST-BOX (Camera 1)");
        CHECK(found[0].url == "ndi://TEST-BOX (Camera 1)" && found[0].address == "127.0.0.1");
        CHECK(found[0].id == "ndi-test-box-camera-1");
    }

    // --- receiving
    const core::FrameDesc video{320, 180, core::PixelFormat::UYVY, {}, {}, {}, {30000, 1001}};
    core::FramePool pool(video, 2);
    std::string err;
    {
        auto g = ndi_grabber("TEST-BOX (Camera 1)", video);
        CHECK(g->open(&err));
        CHECK(receivers() == 1);
        auto f = pool.acquire();
        CHECK(g->grab(*f, 500, &err));
        const auto* p = reinterpret_cast<const std::uint8_t*>(f->data);
        // 640x360 into 320x180: left half bright, right half dark.
        CHECK(p[90 * f->stride + 40 * 2 + 1] > 180);
        CHECK(p[90 * f->stride + 280 * 2 + 1] < 60);
        CHECK(g->describe().find("640x360") != std::string::npos);
    }
    CHECK(receivers() == 0);
    {
        auto g = ndi_grabber("TEST-BOX (Graphics)", video);
        CHECK(g->open(&err));
        auto f = pool.acquire();
        CHECK(g->grab(*f, 500, &err));
        const auto* p = reinterpret_cast<const std::uint8_t*>(f->data);
        const std::uint8_t* px = p + 90 * f->stride + 160 * 2; // U Y V Y
        CHECK(px[1] >= 60 && px[1] <= 66);   // red's luma, studio range
        CHECK(px[2] >= 236 && px[2] <= 242); // red's Cr
        CHECK(px[0] >= 98 && px[0] <= 104);  // red's Cb
    }
    {
        auto g = ndi_grabber("TEST-BOX (Gone)", video);
        CHECK(!g->open(&err) && err.find("Gone") != std::string::npos);
        auto b = ndi_grabber("TEST-BOX (Broken)", video);
        CHECK(b->open(&err));
        auto f = pool.acquire();
        err.clear();
        CHECK(!b->grab(*f, 200, &err) && err.find("broke") != std::string::npos);
    }

    // --- sending
    {
        CHECK(!ndi_sender("", &err) && !err.empty());
        auto s = ndi_sender("PlayPlay Test", &err);
        CHECK(s != nullptr);
        std::vector<std::uint8_t> pic(320 * 2 * 180, 77);
        const int before = sent();
        CHECK(s->send(pic.data(), 320, 180, 640, {30000, 1001}));
        CHECK(sent() == before + 1 && last_w() == 320 && last_luma() == 77);
        CHECK(std::string(sender_name()) == "PlayPlay Test");
    }

    // --- an NDI camera input and an NDI programme output, through the I/O hub
    {
        NetHub::Options no;
        no.network = false;
        NetHub net(no);
        NetCam c;
        c.name = "Studio";
        c.url = ndi_node("TEST-BOX (Camera 1)");
        CHECK(net.add_cam(c, "", &err));
        c.name = "Studio PTZ";
        c.ptz = "visca-ip"; // an NDI address isn't a host: VISCA needs its own
        CHECK(!net.add_cam(c, "", &err) && err.find("VISCA") != std::string::npos);
        c.ptz_host = "192.0.2.40";
        CHECK(net.add_cam(c, "", &err));
        const auto vd = net.video_devices();
        CHECK(vd.size() == 2 && vd[0].node == "ndi://TEST-BOX (Camera 1)");

        IoHub::Options o;
        o.cameras = 1;
        o.video = video;
        o.roots = {(root / "none").string(), (root / "none").string(), (root / "none").string()};
        o.query = false;
        o.hardware = false;
        o.scan_ms = 100;
        o.recordings = (root / "rec").string();
        o.conf = (root / "io.conf").string();
        o.stream_url = [&net](const VideoDevice& d) { return net.stream_url(d); };
        CameraSource cam1("CAM 1", video);
        IoHub io(o);
        io.attach({&cam1});
        io.set_network(net.video_devices());
        CHECK(io.assign_camera(0, "net-studio", &err));
        CHECK(wait_for([&] { return io.cameras()[0].state.rfind("live", 0) == 0; }));
        CHECK(io.cameras()[0].frames > 0 || wait_for([&] { return io.cameras()[0].frames > 0; }));

        CHECK(output_kind_built("ndi"));
        OutputConfig oc;
        oc.name = "Out";
        oc.kind = "ndi";
        oc.on = true;
        CHECK(io.add_output(oc, &err));
        const auto outs = io.outputs();
        CHECK(outs.size() == 1 && outs[0].cfg.target == "PlayPlay Out");
        const int before = sent();
        for (int k = 0; k < 40 && sent() < before + 3; ++k) {
            FrameRef f = pool.acquire();
            CHECK(f);
            if (!f)
                break;
            std::memset(f->data, 99, frame_bytes(video));
            io.offer(f);
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
        }
        CHECK(sent() >= before + 3);
        CHECK(std::string(sender_name()) == "PlayPlay Out" && last_luma() == 99);
        CHECK(io.outputs()[0].state.find("NDI") != std::string::npos && io.outputs()[0].bytes > 0);
        CHECK(io.set_output("Out", false, &err));
        oc.name = "Bad";
        oc.target = "a|b";
        CHECK(!io.add_output(oc, &err));
        io.stop();
    }

    // --- searching uses the runtime's finder too (no network needed)
    {
        NetHub::Options no;
        no.wsd_addr = "127.0.0.1";
        no.wsd_port = 9; // nothing answers
        no.mdns_addr = "127.0.0.1";
        no.mdns_port = 9;
        no.listen_ms = 150;
        no.every_s = 0;
        NetHub net(no);
        net.discover_once();
        const auto f = net.found();
        CHECK(f.size() == 2);
        if (!f.empty())
            CHECK(f[0].kind == NetKind::Ndi && f[0].url.rfind("ndi://", 0) == 0);
    }

    fs::remove_all(root);
    CHECK_DONE();
}
