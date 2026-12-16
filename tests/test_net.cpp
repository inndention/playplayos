// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Network cameras: the WS-Discovery and ONVIF parsers, the WS-Security
// digest, VISCA bytes, NDI and RTSP sources from mDNS, searching against
// made-up cameras on loopback, an ONVIF camera that checks its password,
// the stream reader (through ffmpeg, when it is installed), the camera
// list and its secret file, PTZ, the I/O hub, and the window's Network tab
// and PTZ pad.
#include "check.hpp"
#include "loopback.hpp"
#include "playplay/cast/discover.hpp"
#include "playplay/console/console.hpp"
#include "playplay/console/desktop.hpp"
#include "playplay/console/io.hpp"
#include "playplay/console/ndi.hpp"
#include "playplay/console/net.hpp"
#include "playplay/core/frame_pool.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>

using namespace playplay;
using namespace playplay::console;
namespace fs = std::filesystem;

#define CHECK_STR(a, b)                                                                            \
    do {                                                                                           \
        const std::string sa_ = (a), sb_ = (b);                                                    \
        if (sa_ != sb_) {                                                                          \
            std::fprintf(stderr, "%s:%d: CHECK_STR failed: %s == %s (\"%s\" vs \"%s\")\n", __FILE__,  \
                         __LINE__, #a, #b, sa_.c_str(), sb_.c_str());                              \
            ++playplay::check::failures;                                                           \
        }                                                                                          \
    } while (0)

namespace {

std::string hex(std::string_view s) {
    static const char* d = "0123456789abcdef";
    std::string o;
    for (unsigned char c : s) {
        o += d[c >> 4];
        o += d[c & 15];
    }
    return o;
}

std::string hexv(const std::vector<std::uint8_t>& v) {
    return hex(std::string_view(reinterpret_cast<const char*>(v.data()), v.size()));
}

std::string unbase64(std::string_view s) {
    auto val = [](char c) -> int {
        if (c >= 'A' && c <= 'Z')
            return c - 'A';
        if (c >= 'a' && c <= 'z')
            return c - 'a' + 26;
        if (c >= '0' && c <= '9')
            return c - '0' + 52;
        return c == '+' ? 62 : c == '/' ? 63 : -1;
    };
    std::string out;
    int bits = 0, acc = 0;
    for (char c : s) {
        const int v = val(c);
        if (v < 0)
            continue;
        acc = (acc << 6) | v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out += static_cast<char>((acc >> bits) & 0xFF);
        }
    }
    return out;
}

json::Value obj(const std::string& text) {
    auto v = json::parse(text);
    return v ? *v : json::Value::object();
}

template <class F> bool wait_for(F f, int ms = 6000) {
    for (int i = 0; i < ms / 10; ++i) {
        if (f())
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return f();
}

bool click(Desktop& d, const std::string& name) {
    const auto r = d.find(name);
    if (!r)
        return false;
    d.pointer_move(std::int32_t(r->x + r->w / 2), std::int32_t(r->y + r->h / 2));
    d.pointer_button(true);
    d.pointer_button(false);
    return true;
}

int udp_socket(std::uint16_t& port) {
    const int fd = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    ::bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a);
    socklen_t l = sizeof a;
    ::getsockname(fd, reinterpret_cast<sockaddr*>(&a), &l);
    port = ntohs(a.sin_port);
    return fd;
}

std::vector<std::uint8_t> recv_one(int fd, int ms) {
    pollfd p{fd, POLLIN, 0};
    if (::poll(&p, 1, ms) != 1)
        return {};
    std::vector<std::uint8_t> b(2048);
    const ssize_t n = ::recv(fd, b.data(), b.size(), 0);
    b.resize(n > 0 ? std::size_t(n) : 0);
    return b;
}

// An mDNS answer: PTR <service> -> <instance>, SRV, TXT and an A record.
std::vector<std::uint8_t> mdns_answer(const std::string& instance, const std::string& service, std::uint16_t port,
                                      std::vector<std::string> txt, std::array<std::uint8_t, 4> ip) {
    std::vector<std::uint8_t> p = {0, 0, 0x84, 0, 0, 0, 0, 4, 0, 0, 0, 0};
    auto u16 = [&](unsigned v) {
        p.push_back(static_cast<std::uint8_t>(v >> 8));
        p.push_back(static_cast<std::uint8_t>(v));
    };
    auto name = [&](const std::string& dotted) {
        std::stringstream ss(dotted);
        std::string part;
        while (std::getline(ss, part, '.')) {
            p.push_back(static_cast<std::uint8_t>(part.size()));
            p.insert(p.end(), part.begin(), part.end());
        }
        p.push_back(0);
    };
    auto rr = [&](unsigned type) {
        u16(type);
        u16(0x8001);
        u16(0);
        u16(120);
    };
    auto rdata = [&](const std::vector<std::uint8_t>& d) {
        u16(unsigned(d.size()));
        p.insert(p.end(), d.begin(), d.end());
    };
    auto encoded = [](const std::string& dotted) {
        std::vector<std::uint8_t> o;
        std::stringstream ss(dotted);
        std::string part;
        while (std::getline(ss, part, '.')) {
            o.push_back(static_cast<std::uint8_t>(part.size()));
            o.insert(o.end(), part.begin(), part.end());
        }
        o.push_back(0);
        return o;
    };
    const std::string inst = instance + "." + service;
    name(service);
    rr(12);
    rdata(encoded(inst));
    name(inst);
    rr(33);
    std::vector<std::uint8_t> srv = {0, 0, 0, 0, static_cast<std::uint8_t>(port >> 8), static_cast<std::uint8_t>(port)};
    const auto tgt = encoded("box.local");
    srv.insert(srv.end(), tgt.begin(), tgt.end());
    rdata(srv);
    name(inst);
    rr(16);
    std::vector<std::uint8_t> t;
    for (const auto& kv : txt) {
        t.push_back(static_cast<std::uint8_t>(kv.size()));
        t.insert(t.end(), kv.begin(), kv.end());
    }
    if (t.empty())
        t.push_back(0);
    rdata(t);
    name("box.local");
    rr(1);
    rdata({ip[0], ip[1], ip[2], ip[3]});
    return p;
}

const char* kProbeMatches =
    "<?xml version=\"1.0\"?><SOAP-ENV:Envelope xmlns:SOAP-ENV=\"http://www.w3.org/2003/05/soap-envelope\" "
    "xmlns:wsa=\"http://schemas.xmlsoap.org/ws/2004/08/addressing\" "
    "xmlns:d=\"http://schemas.xmlsoap.org/ws/2005/04/discovery\" xmlns:dn=\"http://www.onvif.org/ver10/network/wsdl\">"
    "<SOAP-ENV:Body><d:ProbeMatches><d:ProbeMatch>"
    "<wsa:EndpointReference><wsa:Address>urn:uuid:1a2b3c4d-0000-1111-2222-333344445555</wsa:Address>"
    "</wsa:EndpointReference><d:Types>dn:NetworkVideoTransmitter</d:Types>"
    "<d:Scopes>onvif://www.onvif.org/type/video_encoder onvif://www.onvif.org/type/ptz "
    "onvif://www.onvif.org/name/Stage_Left onvif://www.onvif.org/hardware/PTZ%2030X "
    "onvif://www.onvif.org/location/</d:Scopes>"
    "<d:XAddrs>https://192.0.2.50/onvif/device_service http://192.0.2.50/onvif/device_service</d:XAddrs>"
    "<d:MetadataVersion>1</d:MetadataVersion></d:ProbeMatch></d:ProbeMatches></SOAP-ENV:Body></SOAP-ENV:Envelope>";

// A made-up ONVIF camera: device, media and PTZ services on one port. It
// checks the WS-Security digest against its password.
struct FakeOnvif {
    int fd = -1;
    std::uint16_t port = 0;
    std::string password = "s3cret pass";
    std::thread th;
    std::atomic<bool> quit{false};
    std::atomic<int> requests{0}, refused{0};
    std::vector<std::string> ops;
    std::mutex m;

    FakeOnvif() {
        fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        const int one = 1;
        ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        ::bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a);
        ::listen(fd, 8);
        socklen_t l = sizeof a;
        ::getsockname(fd, reinterpret_cast<sockaddr*>(&a), &l);
        port = ntohs(a.sin_port);
        th = std::thread([this] { run(); });
    }
    ~FakeOnvif() {
        quit = true;
        ::shutdown(fd, SHUT_RDWR);
        ::close(fd);
        if (th.joinable())
            th.join();
    }
    std::string base() const { return "http://127.0.0.1:" + std::to_string(port); }
    void run() {
        while (!quit) {
            pollfd p{fd, POLLIN, 0};
            if (::poll(&p, 1, 100) != 1)
                continue;
            const int c = ::accept(fd, nullptr, nullptr);
            if (c < 0)
                continue;
            std::string req;
            char buf[4096];
            std::size_t want = std::string::npos;
            while (true) {
                pollfd q{c, POLLIN, 0};
                if (::poll(&q, 1, 2000) != 1)
                    break;
                const ssize_t n = ::recv(c, buf, sizeof buf, 0);
                if (n <= 0)
                    break;
                req.append(buf, std::size_t(n));
                const auto he = req.find("\r\n\r\n");
                if (he != std::string::npos && want == std::string::npos) {
                    std::string lowered = req.substr(0, he);
                    for (char& ch : lowered)
                        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                    const auto cl = lowered.find("content-length:");
                    want = he + 4 + (cl == std::string::npos ? 0 : std::size_t(std::atoi(lowered.c_str() + cl + 15)));
                }
                if (want != std::string::npos && req.size() >= want)
                    break;
            }
            ++requests;
            const std::string body = req.substr(std::min(req.size(), req.find("\r\n\r\n") + 4));
            int status = 200;
            std::string reply;
            const std::string nonce = unbase64(xml_text(body, "Nonce"));
            const std::string created = xml_text(body, "Created");
            const std::string digest = xml_text(body, "Password");
            if (xml_text(body, "Username") != "admin" || digest != onvif_digest(nonce, created, password)) {
                status = 400;
                ++refused;
                reply = "<s:Envelope xmlns:s=\"http://www.w3.org/2003/05/soap-envelope\"><s:Body><s:Fault><s:Code>"
                        "<s:Value>s:Sender</s:Value><s:Subcode><s:Value>ter:NotAuthorized</s:Value></s:Subcode>"
                        "</s:Code><s:Reason><s:Text xml:lang=\"en\">Sender not Authorized</s:Text></s:Reason>"
                        "</s:Fault></s:Body></s:Envelope>";
            } else {
                std::string op;
                for (const char* o : {"GetDeviceInformation", "GetCapabilities", "GetProfiles", "GetStreamUri",
                                      "ContinuousMove", "Stop", "GetPresets", "GotoPreset", "SetPreset",
                                      "GotoHomePosition"})
                    if (body.find(std::string("<") + o) != std::string::npos)
                        op = o;
                {
                    std::lock_guard<std::mutex> l(m);
                    ops.push_back(op);
                }
                std::string inner;
                if (op == "GetDeviceInformation")
                    inner = "<tds:GetDeviceInformationResponse xmlns:tds=\"x\"><tds:Manufacturer>Acme</tds:Manufacturer>"
                            "<tds:Model>PTZ 30X</tds:Model></tds:GetDeviceInformationResponse>";
                else if (op == "GetCapabilities")
                    inner = "<tds:GetCapabilitiesResponse xmlns:tds=\"x\" xmlns:tt=\"y\"><tds:Capabilities>"
                            "<tt:Device><tt:XAddr>" + base() + "/onvif/device_service</tt:XAddr></tt:Device>"
                            "<tt:Media><tt:XAddr>" + base() + "/onvif/media</tt:XAddr></tt:Media>"
                            "<tt:PTZ><tt:XAddr>" + base() + "/onvif/ptz</tt:XAddr></tt:PTZ>"
                            "</tds:Capabilities></tds:GetCapabilitiesResponse>";
                else if (op == "GetProfiles")
                    inner = "<trt:GetProfilesResponse xmlns:trt=\"x\" xmlns:tt=\"y\">"
                            "<trt:Profiles token=\"main_1\" fixed=\"true\"><tt:Name>Main</tt:Name>"
                            "<tt:PTZConfiguration token=\"ptz0\"><tt:Name>PTZ</tt:Name></tt:PTZConfiguration>"
                            "</trt:Profiles><trt:Profiles token=\"sub_2\"><tt:Name>Sub</tt:Name></trt:Profiles>"
                            "</trt:GetProfilesResponse>";
                else if (op == "GetStreamUri")
                    inner = "<trt:GetStreamUriResponse xmlns:trt=\"x\" xmlns:tt=\"y\"><trt:MediaUri>"
                            "<tt:Uri>rtsp://admin:pw@192.0.2.50:554/main</tt:Uri></trt:MediaUri></trt:GetStreamUriResponse>";
                else if (op == "GetPresets")
                    inner = "<tptz:GetPresetsResponse xmlns:tptz=\"x\" xmlns:tt=\"y\">"
                            "<tptz:Preset token=\"7\"><tt:Name>Wide</tt:Name></tptz:Preset>"
                            "<tptz:Preset token=\"9\"><tt:Name>2</tt:Name></tptz:Preset></tptz:GetPresetsResponse>";
                else
                    inner = "<r/>";
                reply = "<s:Envelope xmlns:s=\"http://www.w3.org/2003/05/soap-envelope\"><s:Body>" + inner +
                        "</s:Body></s:Envelope>";
            }
            const std::string resp = "HTTP/1.1 " + std::to_string(status) + (status == 200 ? " OK" : " Bad Request") +
                                     "\r\nContent-Type: application/soap+xml\r\nContent-Length: " +
                                     std::to_string(reply.size()) + "\r\nConnection: close\r\n\r\n" + reply;
            (void)::send(c, resp.data(), resp.size(), MSG_NOSIGNAL);
            ::close(c);
        }
    }
    std::vector<std::string> taken() {
        std::lock_guard<std::mutex> l(m);
        auto o = ops;
        ops.clear();
        return o;
    }
};

struct FakePtz final : Ptz {
    struct Log {
        std::mutex m;
        std::vector<std::string> calls;
    };
    std::shared_ptr<Log> log;
    explicit FakePtz(std::shared_ptr<Log> l) : log(std::move(l)) {}
    void add(std::string s) {
        std::lock_guard<std::mutex> l(log->m);
        log->calls.push_back(std::move(s));
    }
    bool move(double p, double t, double z, std::string*) override {
        char b[64];
        std::snprintf(b, sizeof b, "move %.1f %.1f %.1f", p, t, z);
        add(b);
        return true;
    }
    bool preset(int n, bool save, std::string*) override {
        add((save ? "save " : "preset ") + std::to_string(n));
        return true;
    }
    bool home(std::string*) override {
        add("home");
        return true;
    }
    std::string describe() const override { return "fake"; }
};

std::vector<std::string> calls(FakePtz::Log& l) {
    std::lock_guard<std::mutex> g(l.m);
    return l.calls;
}

} // namespace

int main() {
    const fs::path root = fs::temp_directory_path() / ("playplay-net-" + std::to_string(::getpid()));
    fs::remove_all(root);
    fs::create_directories(root / "state");
    const bool lo = check::loopback_ok();

    // --- without an NDI runtime (test_ndi loads a made-up one)
    if (!ndi_available()) {
        CHECK(ndi_status().why.find("isn't installed") != std::string::npos);
        CHECK(!output_kind_built("ndi"));
        CHECK(ndi_find(50).empty());
        std::string why;
        CHECK(!ndi_grabber("X (Y)", {320, 180, core::PixelFormat::UYVY})->open(&why) && !why.empty());
    }

    // --- helpers
    CHECK_STR(hex(sha1_raw("abc")), "a9993e364706816aba3e25717850c26c9cd0d89d");
    CHECK_STR(hex(sha1_raw("")), "da39a3ee5e6b4b0d3255bfef95601890afd80709");
    CHECK_STR(base64("Man"), "TWFu");
    CHECK_STR(base64("Ma"), "TWE=");
    CHECK_STR(base64("M"), "TQ==");
    CHECK_STR(xml_text("<a:x><b:y q=\"1\">hi &amp; bye</b:y></a:x>", "y"), "hi & bye");
    CHECK_STR(xml_attr("<a:x><b:y q=\"1\">t</b:y></a:x>", "y", "q"), "1");
    CHECK_STR(xml_escape("a<b&\"c\""), "a&lt;b&amp;&quot;c&quot;");
    CHECK_STR(percent_decode("PTZ%2030X"), "PTZ 30X");
    CHECK(xml_elements("<r><i>1</i><p:i>2</p:i><ii>3</ii></r>", "i").size() == 2);

    // --- WS-Discovery
    {
        const std::string probe = onvif_probe("abc-123");
        CHECK(probe.find("Probe") != std::string::npos && probe.find("abc-123") != std::string::npos);
        CHECK(probe.find("NetworkVideoTransmitter") != std::string::npos);
        const auto m = parse_probe_matches(kProbeMatches);
        CHECK(m.size() == 1);
        if (m.size() == 1) {
            CHECK_STR(m[0].name, "Stage Left");
            CHECK_STR(m[0].model, "PTZ 30X");
            CHECK_STR(m[0].service, "http://192.0.2.50/onvif/device_service"); // plain http wins
            CHECK_STR(m[0].address, "192.0.2.50");
            CHECK(m[0].ptz && m[0].kind == NetKind::Onvif);
            CHECK(m[0].id.rfind("onvif-", 0) == 0 && m[0].id.find("1a2b3c4d") != std::string::npos);
        }
        CHECK(parse_probe_matches("<not xml").empty());
        CHECK(parse_probe_matches("<ProbeMatch><XAddrs></XAddrs></ProbeMatch>").empty());
    }

    // --- ONVIF: digest, envelope and answers
    {
        // WS-Security digest of a known nonce, time and password.
        const std::string d = onvif_digest("nonce-bytes", "2026-12-15T12:00:00Z", "pw");
        CHECK_STR(d, base64(sha1_raw("nonce-bytes2026-12-15T12:00:00Zpw")));
        const OnvifAuth a{"admin", "pw"};
        const std::string e = onvif_envelope("<X/>", &a, "nonce-bytes", "2026-12-15T12:00:00Z");
        CHECK(e.find("<Username>admin</Username>") != std::string::npos);
        CHECK(e.find(d) != std::string::npos && e.find(base64("nonce-bytes")) != std::string::npos);
        CHECK(e.find(">pw<") == std::string::npos); // never the password itself
        CHECK(onvif_envelope("<X/>", nullptr, "n", "c").find("Security") == std::string::npos);
        OnvifInfo info;
        CHECK(parse_capabilities("<Capabilities><Media><XAddr>http://192.0.2.5/m</XAddr></Media>"
                                 "<PTZ><XAddr>http://192.0.2.5/p</XAddr></PTZ></Capabilities>",
                                 info));
        CHECK_STR(info.media_url, "http://192.0.2.5/m");
        CHECK_STR(info.ptz_url, "http://192.0.2.5/p");
        CHECK(parse_profiles("<r><trt:Profiles token=\"p1\"><tt:PTZConfiguration token=\"z\"/></trt:Profiles></r>", info));
        CHECK_STR(info.profile, "p1");
        CHECK(info.ptz);
        CHECK(parse_stream_uri("<MediaUri><Uri>rtsp://192.0.2.5/s</Uri></MediaUri>", info));
        CHECK_STR(info.stream_url, "rtsp://192.0.2.5/s");
        const std::string presets = "<r><Preset token=\"a\"><Name>Wide</Name></Preset>"
                                    "<Preset token=\"b\"><Name>3</Name></Preset><Preset token=\"c\"/></r>";
        CHECK_STR(preset_token(presets, 3), "b"); // named "3"
        CHECK_STR(preset_token(presets, 1), "a"); // the first
        CHECK_STR(preset_token(presets, 9), "");
        CHECK(soap_fault("<Fault><Reason><Text>Bad thing</Text></Reason></Fault>").find("Bad thing") != std::string::npos);
        CHECK(soap_fault("<ok/>").empty());
    }

    // --- VISCA bytes
    {
        CHECK_STR(hexv(visca_pan_tilt(0, 0)), "8101060101010303ff");
        CHECK_STR(hexv(visca_pan_tilt(-1, 1)), "8101060118140101ff");  // left, up, full speed
        CHECK_STR(hexv(visca_pan_tilt(1, -1)), "8101060118140202ff");  // right, down
        CHECK_STR(hexv(visca_zoom(0)), "81010407" "00ff");
        CHECK(visca_zoom(1)[4] >= 0x20 && visca_zoom(1)[4] <= 0x27);
        CHECK(visca_zoom(-1)[4] >= 0x30 && visca_zoom(-1)[4] <= 0x37);
        CHECK_STR(hexv(visca_preset(1, false)), "8101043f0200ff");
        CHECK_STR(hexv(visca_preset(3, true)), "8101043f0102ff");
        CHECK_STR(hexv(visca_home()), "81010604ff");
        CHECK_STR(hexv(visca_over_ip(visca_home(), 7)), "0100000500000007" "81010604ff");
        CHECK(ptz_kinds().size() == 5 && ptz_kinds().front() == "none");
    }

    // --- NDI and RTSP from mDNS
    {
        const auto pkt = mdns_answer("STUDIO-PC (Program)", "_ndi._tcp.local", 5961, {}, {198, 51, 100, 30});
        const auto f = cast::parse_mdns(pkt, "198.51.100.99", "_ndi._tcp.local");
        CHECK(f.size() == 1);
        if (f.size() == 1) {
            const NetSource s = ndi_source(f[0]);
            CHECK(s.kind == NetKind::Ndi);
            CHECK_STR(s.name, "STUDIO-PC (Program)");
            CHECK_STR(s.address, "198.51.100.30");
            CHECK(s.id.rfind("ndi-", 0) == 0);
        }
        const auto r = mdns_answer("Door Cam", "_rtsp._tcp.local", 8554, {"path=/live/1"}, {198, 51, 100, 31});
        const auto g = cast::parse_mdns(r, "198.51.100.99", "_rtsp._tcp.local");
        CHECK(g.size() == 1);
        if (g.size() == 1)
            CHECK_STR(rtsp_source(g[0]).url, "rtsp://198.51.100.31:8554/live/1");
    }

    // --- stream addresses
    {
        CHECK(stream_url_ok("rtsp://192.0.2.5/main") && stream_url_ok("srt://192.0.2.5:9000") &&
              stream_url_ok("udp://239.1.1.1:5000") && stream_url_ok("/srv/media/loop.ts"));
        CHECK(!stream_url_ok("-i rtsp://x") && !stream_url_ok("rtsp://a b") && !stream_url_ok("file:///etc/passwd") &&
              !stream_url_ok("rtsp://") && !stream_url_ok("concat:a|b") && !stream_url_ok(""));
        CHECK_STR(with_credentials("rtsp://192.0.2.5/main", "ad min", "p@ss:w"), "rtsp://ad%20min:p%40ss%3Aw@192.0.2.5/main");
        CHECK_STR(with_credentials("rtsp://192.0.2.5/main", "", "x"), "rtsp://192.0.2.5/main");
        CHECK_STR(with_credentials("rtsp://u:p@192.0.2.5/main", "a", "b"), "rtsp://u:p@192.0.2.5/main");
    }

    // --- searching, against a made-up ONVIF camera and NDI sender on loopback
    if (lo) {
        std::uint16_t wport = 0, mport = 0;
        const int wfd = udp_socket(wport), mfd = udp_socket(mport);
        std::atomic<bool> quit{false};
        std::thread responder([&] {
            while (!quit) {
                pollfd p[2] = {{wfd, POLLIN, 0}, {mfd, POLLIN, 0}};
                if (::poll(p, 2, 50) <= 0)
                    continue;
                for (int k = 0; k < 2; ++k) {
                    if (!(p[k].revents & POLLIN))
                        continue;
                    char b[4096];
                    sockaddr_in from{};
                    socklen_t fl = sizeof from;
                    const ssize_t n = ::recvfrom(p[k].fd, b, sizeof b, 0, reinterpret_cast<sockaddr*>(&from), &fl);
                    if (n <= 0)
                        continue;
                    if (k == 0) {
                        if (std::string_view(b, std::size_t(n)).find("Probe") != std::string_view::npos)
                            ::sendto(wfd, kProbeMatches, std::strlen(kProbeMatches), 0,
                                     reinterpret_cast<sockaddr*>(&from), fl);
                    } else {
                        const auto a = mdns_answer("STUDIO-PC (Program)", "_ndi._tcp.local", 5961, {}, {127, 0, 0, 1});
                        ::sendto(mfd, a.data(), a.size(), 0, reinterpret_cast<sockaddr*>(&from), fl);
                    }
                }
            }
        });
        NetHub::Options no;
        no.wsd_addr = "127.0.0.1";
        no.wsd_port = wport;
        no.mdns_addr = "127.0.0.1";
        no.mdns_port = mport;
        no.listen_ms = 400;
        no.every_s = 0;
        NetHub hub(no);
        hub.discover_once();
        auto found = hub.found();
        CHECK(found.size() == 2);
        if (found.size() == 2) {
            CHECK(found[0].kind == NetKind::Onvif && found[0].name == "Stage Left");
            CHECK(found[1].kind == NetKind::Ndi && found[1].address == "127.0.0.1");
        }
        // Started, "Search" runs on the worker.
        hub.start();
        hub.scan_now();
        CHECK(wait_for([&] { return !hub.searching() && hub.found().size() == 2; }));
        hub.stop();
        quit = true;
        responder.join();
        ::close(wfd);
        ::close(mfd);
        // Forgotten after three searches without an answer.
        hub.discover_once();
        hub.discover_once();
        CHECK(hub.found().size() == 2);
        hub.discover_once();
        CHECK(hub.found().empty());
    } else {
        std::puts("loopback is down: skipping the search on loopback");
    }

    // --- the camera list and its secret file
    const std::string conf = (root / "state/netcams.conf").string(), secret = (root / "state/net.secret").string();
    {
        NetHub::Options no;
        no.conf = conf;
        no.secret = secret;
        no.network = false;
        NetHub hub(no);
        std::string err;
        NetCam c;
        CHECK(!hub.add_cam(c, "", &err) && err.find("name") != std::string::npos);
        c.name = "Door";
        CHECK(!hub.add_cam(c, "", &err)); // no address
        c.url = "rtsp://admin:pw@192.0.2.5/main";
        CHECK(!hub.add_cam(c, "", &err) && err.find("own boxes") != std::string::npos);
        c.url = "file:///etc/passwd";
        CHECK(!hub.add_cam(c, "", &err));
        c.url = "rtsp://192.0.2.5/main";
        c.name = "Bad|name";
        CHECK(!hub.add_cam(c, "", &err));
        c.name = "Door";
        c.onvif = "https://192.0.2.5/onvif/device_service";
        CHECK(!hub.add_cam(c, "", &err) && err.find("https") != std::string::npos);
        c.onvif.clear();
        c.ptz = "telepathy";
        CHECK(!hub.add_cam(c, "", &err));
        c.ptz = "visca-udp"; // the host comes from the stream address
        c.user = "admin";
        CHECK(hub.add_cam(c, "door pass", &err));
        auto cams = hub.cams();
        CHECK(cams.size() == 1 && cams[0].id == "net-door" && cams[0].ptz_host == "192.0.2.5" && cams[0].state == "ready");
        CHECK(hub.has_password("net-door"));
        const auto vd = hub.video_devices();
        CHECK(vd.size() == 1 && vd[0].driver == "network" && vd[0].id == "net-door" && vd[0].node == c.url);
        CHECK_STR(hub.stream_url(vd[0]), "rtsp://admin:door%20pass@192.0.2.5/main");
        CHECK(hub.has_ptz(vd[0]));
        // Kept apart: the conf has no password, the secret file is the owner's alone.
        std::ifstream cf(conf);
        const std::string ctext((std::istreambuf_iterator<char>(cf)), std::istreambuf_iterator<char>());
        CHECK(ctext.find("net-door") != std::string::npos && ctext.find("door pass") == std::string::npos);
        struct stat st {};
        CHECK(::stat(secret.c_str(), &st) == 0 && (st.st_mode & 0777) == 0600);
        // A change with no password keeps the saved one.
        c.ptz = "none";
        const auto gen = hub.generation();
        CHECK(hub.add_cam(c, "", &err));
        CHECK(hub.has_password("net-door") && hub.generation() > gen);
        CHECK(!hub.has_ptz(hub.video_devices()[0]));
        std::string perr;
        CHECK(!hub.ptz_move(hub.video_devices()[0], 1, 0, 0, 0, &perr) && !perr.empty());
    }
    {
        NetHub::Options no;
        no.conf = conf;
        no.secret = secret;
        no.network = false;
        NetHub again(no);
        CHECK(again.cams().size() == 1 && again.has_password("net-door"));
        CHECK(again.remove_cam("net-door") && !again.remove_cam("net-door"));
        CHECK(!fs::exists(secret)); // nothing left to keep
    }

    // --- an ONVIF camera that checks its password
    if (lo) {
        FakeOnvif cam;
        OnvifInfo info;
        std::string err;
        CHECK(onvif_query(cam.base() + "/onvif/device_service", OnvifAuth{"admin", "s3cret pass"}, info, &err));
        CHECK_STR(info.manufacturer, "Acme");
        CHECK_STR(info.profile, "main_1");
        CHECK(info.ptz && info.ptz_url == cam.base() + "/onvif/ptz");
        CHECK_STR(info.stream_url, "rtsp://admin:pw@192.0.2.50:554/main");
        CHECK(!onvif_query(cam.base() + "/onvif/device_service", OnvifAuth{"admin", "wrong"}, info, &err));
        CHECK(err.find("turned down") != std::string::npos);
        // Its PTZ service.
        auto head = onvif_ptz(cam.base() + "/onvif/ptz", "main_1", OnvifAuth{"admin", "s3cret pass"});
        cam.taken();
        CHECK(head->move(0.5, 0, 0, &err));
        CHECK(head->move(0, 0, 0, &err));
        CHECK(head->preset(2, false, &err)); // a preset named "2"
        CHECK(head->home(&err));
        auto ops = cam.taken();
        CHECK(ops.size() == 5 && ops[0] == "ContinuousMove" && ops[1] == "Stop" && ops[2] == "GetPresets" &&
              ops[3] == "GotoPreset" && ops[4] == "GotoHomePosition");
        CHECK(!head->preset(5, false, &err)); // there's no fifth preset

        // Through the hub: added with its ONVIF address, the hub asks for
        // the stream and the head, keeping the password out of the address.
        NetHub::Options no;
        no.conf = conf;
        no.secret = secret;
        no.every_s = 0;
        NetHub hub(no);
        hub.start();
        NetCam c;
        c.name = "Stage Left";
        c.onvif = cam.base() + "/onvif/device_service";
        c.user = "admin";
        CHECK(hub.add_cam(c, "s3cret pass", &err));
        CHECK(wait_for([&] { return hub.cams().size() == 1 && hub.cams()[0].state == "ready"; }));
        auto cams = hub.cams();
        CHECK(cams.size() == 1 && cams[0].url == "rtsp://192.0.2.50:554/main" && cams[0].ptz == "onvif" &&
              cams[0].profile == "main_1");
        const auto vd = hub.video_devices();
        CHECK(vd.size() == 1 && hub.has_ptz(vd[0]));
        cam.taken();
        const auto done = hub.ptz_done();
        CHECK(hub.ptz_move(vd[0], 0.3, 0, 0, 100, &err)); // stops by itself
        CHECK(wait_for([&] { return hub.ptz_done() >= done + 2; }));
        ops = cam.taken();
        CHECK(ops.size() == 2 && ops[0] == "ContinuousMove" && ops[1] == "Stop");
        // A wrong password shows on the camera and as an alert.
        c.name = "Stage Right";
        CHECK(hub.add_cam(c, "nope", &err));
        CHECK(wait_for([&] {
            const auto all = hub.cams();
            return all.size() == 2 && all[1].state.rfind("failed", 0) == 0;
        }));
        bool warned = false;
        for (const auto& [level, text] : hub.take_alerts())
            warned = warned || (level == "warning" && text.find("Stage Right") != std::string::npos);
        CHECK(warned);
        hub.stop();
        hub.remove_cam("net-stage-left");
        hub.remove_cam("net-stage-right");
    }

    // --- VISCA over UDP, to a made-up camera
    if (lo) {
        std::uint16_t port = 0;
        const int fd = udp_socket(port);
        std::string err;
        auto raw = visca_ptz("visca-udp", "127.0.0.1", port);
        CHECK(raw && raw->move(-1, 0, 0, &err));
        CHECK_STR(hexv(recv_one(fd, 1000)), hexv(visca_pan_tilt(-1, 0)));
        CHECK_STR(hexv(recv_one(fd, 1000)), hexv(visca_zoom(0)));
        auto ip = visca_ptz("visca-ip", "127.0.0.1", port);
        CHECK(ip && ip->home(&err));
        CHECK_STR(hexv(recv_one(fd, 1000)), "020000010000000001"); // sequence reset
        CHECK_STR(hexv(recv_one(fd, 1000)), hexv(visca_over_ip(visca_home(), 1)));
        CHECK(ip->preset(4, false, &err));
        CHECK_STR(hexv(recv_one(fd, 1000)), hexv(visca_over_ip(visca_preset(4, false), 2)));
        CHECK(!visca_ptz("visca-carrier-pigeon", "127.0.0.1", port));
        ::close(fd);
    }

    // --- the stream reader, through ffmpeg
    const core::FrameDesc video{320, 180, core::PixelFormat::UYVY, {}, {}, {}, {30, 1}};
    std::string clip;
    if (have_ffmpeg()) {
        clip = (root / "clip.ts").string();
        const std::string cmd = "ffmpeg -nostdin -hide_banner -loglevel error -f lavfi -i testsrc2=size=640x360:rate=30 "
                                "-t 2 -c:v mpeg2video -y '" + clip + "'";
        CHECK(std::system(cmd.c_str()) == 0);
        auto g = stream_grabber(clip, video);
        std::string err;
        CHECK(g->open(&err));
        core::FramePool pool(video, 2);
        auto f = pool.acquire();
        bool got = false;
        for (int i = 0; i < 20 && !got; ++i)
            got = g->grab(*f, 500, &err);
        CHECK(got);
        if (got) {
            // Something other than one flat colour came through.
            const auto* p = reinterpret_cast<const std::uint8_t*>(f->data);
            int distinct = 0;
            for (std::uint32_t x = 3; x < 320 * 2; x += 2)
                distinct += p[x] != p[x - 2] ? 1 : 0;
            CHECK(distinct > 10);
            CHECK(g->describe().find("320x180") != std::string::npos);
        }
        // A missing file ends with ffmpeg's reason.
        auto bad = stream_grabber((root / "nope.ts").string(), video);
        CHECK(bad->open(&err));
        bool failed = false;
        err.clear();
        for (int i = 0; i < 20 && !failed; ++i)
            failed = !bad->grab(*f, 300, &err) && !err.empty();
        CHECK(failed && err.find("ended") != std::string::npos);
        auto refused = stream_grabber("-rf /", video);
        CHECK(!refused->open(&err));
    } else {
        std::puts("ffmpeg isn't installed: skipping the stream reader");
    }

    // --- the I/O hub: a network camera has to be picked; "auto" never takes it
    {
        NetHub::Options no;
        no.network = false;
        NetHub net(no);
        std::string err;
        NetCam c;
        c.name = "Loop";
        c.url = clip.empty() ? std::string("rtsp://192.0.2.9/x") : clip;
        CHECK(net.add_cam(c, "", &err));
        IoHub::Options o;
        o.cameras = 2;
        o.video = video;
        o.roots = {(root / "none").string(), (root / "none").string(), (root / "none").string()};
        o.query = false;
        o.hardware = false;
        o.scan_ms = 100;
        o.stream_url = [&net](const VideoDevice& d) { return net.stream_url(d); };
        CameraSource cam1("CAM 1", video), cam2("CAM 2", video);
        IoHub io(o);
        io.attach({&cam1, &cam2});
        io.set_network(net.video_devices());
        io.rescan();
        const auto devs = io.devices();
        CHECK(devs.video.size() == 1 && devs.video[0].id == "net-loop");
        CHECK(io.cameras()[0].device.empty()); // auto left it alone
        CHECK(io.assign_camera(0, "net-loop", &err));
        CHECK(io.cameras()[0].device == "net-loop");
        if (!clip.empty()) {
            CHECK(wait_for([&] { return io.cameras()[0].state.rfind("live", 0) == 0; }, 8000));
            io.reopen("net-loop");
            CHECK(wait_for([&] { return io.cameras()[0].state.rfind("live", 0) == 0; }, 8000));
        }
        // Gone from the list, gone from the camera source.
        net.remove_cam("net-loop");
        io.set_network(net.video_devices());
        CHECK(io.cameras()[0].device.empty() && io.devices().video.empty());
        io.stop();
    }

    // --- the window's Network tab and PTZ pad, and the actions
    {
        NetHub::Options no;
        no.conf = (root / "desk-netcams.conf").string();
        no.secret = (root / "desk-net.secret").string();
        no.network = false;
        NetHub net(no);
        auto log = std::make_shared<FakePtz::Log>();
        net.set_ptz_factory([log](const NetCam* cam, const VideoDevice&) -> std::unique_ptr<Ptz> {
            if (!cam || cam->ptz == "none")
                return nullptr;
            return std::make_unique<FakePtz>(log);
        });
        net.start();
        IoHub::Options o;
        o.cameras = 2;
        o.video = video;
        o.roots = {(root / "none").string(), (root / "none").string(), (root / "none").string()};
        o.query = false;
        o.hardware = false;
        o.grabber = [](const VideoDevice&, const core::FrameDesc& d) { return pattern_grabber(d, 30); };
        CameraSource cam1("CAM 1", video), cam2("CAM 2", video);
        IoHub io(o);
        io.attach({&cam1, &cam2});
        io.rescan();
        DesktopConfig dc;
        dc.web = false;
        dc.state_dir = (root / "desk").string();
        dc.ai_key_file = (root / "no-keys").string();
        fs::create_directories(dc.state_dir);
        Desktop d(dc);
        Actions& a = d.actions();
        CHECK(!a.call("io.network", json::Value::object(), "test").ok); // not attached yet
        d.attach_io(&io);
        d.attach_net(&net);
        State st;
        st.sources = {"Bars", "Black", "Colour", "CAM 1", "CAM 2"};

        CHECK(a.spec("io.ptz")->risk == Risk::OnAir && a.spec("io.ptz_preset")->risk == Risk::OnAir &&
              a.spec("io.netcam_remove")->risk == Risk::Remove && a.spec("io.network")->risk == Risk::Read);
        const auto add_spec = a.spec("io.netcam_add");
        CHECK(add_spec.has_value());
        if (add_spec)
            for (const auto& p : add_spec->params)
                CHECK(p.name.find("pass") == std::string::npos); // a password is only typed in the window
        CHECK(a.call("io.netcam_add",
                     obj(R"({"name":"Pulpit","url":"rtsp://192.0.2.7/main","ptz":"visca-ip","user":"op"})"), "test")
                  .ok);
        CHECK(!a.call("io.netcam_add", obj(R"({"name":"X","url":"rtsp://u:p@192.0.2.7/"})"), "test").ok);
        d.tick(st); // the I/O hub gets the list
        CHECK(io.devices().video.size() == 1);
        const auto nw = a.call("io.network", json::Value::object(), "test");
        CHECK(nw.ok && nw.value["cameras"].size() == 1);
        if (nw.ok && nw.value["cameras"].size() == 1) {
            const auto& cam0 = nw.value["cameras"].items().front();
            CHECK_STR(cam0["id"].str(), "net-pulpit");
            CHECK(!cam0["password_set"].as_bool(true));
        }
        // No PTZ before the camera is on a camera source.
        CHECK(!a.call("io.ptz", obj(R"({"camera":1,"pan":0.5})"), "test").ok);
        CHECK(a.call("io.camera_assign", obj(R"({"camera":1,"device":"net-pulpit"})"), "test").ok);
        CHECK(!a.call("io.ptz", obj(R"({"camera":1,"pan":3})"), "test").ok);
        CHECK(a.call("io.ptz", obj(R"({"camera":1,"pan":0.5,"ms":50})"), "test").ok);
        CHECK(wait_for([&] { return calls(*log).size() == 2; }));
        auto c2 = calls(*log);
        CHECK(c2.size() == 2 && c2[0] == "move 0.5 0.0 0.0" && c2[1] == "move 0.0 0.0 0.0");
        CHECK(a.call("io.ptz_preset", obj(R"({"camera":1,"preset":3,"save":true})"), "test").ok);
        CHECK(a.call("io.ptz_home", obj(R"({"camera":1})"), "test").ok);
        CHECK(!a.call("io.ptz_preset", obj(R"({"camera":1,"preset":0})"), "test").ok);
        CHECK(!a.call("io.ptz_home", obj(R"({"camera":2})"), "test").ok);
        CHECK(wait_for([&] { return calls(*log).size() == 4; }));
        c2 = calls(*log);
        CHECK(c2.size() == 4 && c2[2] == "save 3" && c2[3] == "home");
        // A button can drive PTZ.
        CHECK(a.call("io.bind", obj(R"({"trigger":"test:home","action":"io.ptz_home","args":{"camera":1}})"), "test").ok);
        CHECK(!a.call("io.bind", obj(R"({"trigger":"test:x","action":"io.netcam_add","args":{}})"), "test").ok);

        core::FramePool canvas_pool({1280, 720, core::PixelFormat::BGRA8}, 1);
        FrameRef canvas = canvas_pool.acquire();
        SwitcherConfig sc;
        sc.width = 320;
        sc.height = 180;
        sc.browser = false;
        sc.cameras = 2;
        Switcher sw(sc);
        std::string err;
        CHECK(sw.build(&err));
        d.open(App::IO);
        d.draw(*canvas, sw, st);
        CHECK(click(d, "inputs and outputs.tab.cameras"));
        d.draw(*canvas, sw, st);
        CHECK(d.find("inputs and outputs.ptz.left").has_value());
        CHECK(click(d, "inputs and outputs.ptz.up"));
        CHECK(click(d, "inputs and outputs.ptz.save"));
        d.draw(*canvas, sw, st);
        CHECK(click(d, "inputs and outputs.ptz.preset.2"));
        CHECK(wait_for([&] { return calls(*log).size() >= 7; }));
        std::this_thread::sleep_for(std::chrono::milliseconds(600)); // let the stop land
        c2 = calls(*log);
        // The stop comes 400 ms after the press, so the preset may land first.
        CHECK(c2.size() >= 7 && c2[4] == "move 0.0 0.5 0.0");
        CHECK(std::count(c2.begin() + 4, c2.end(), std::string("move 0.0 0.0 0.0")) == 1 &&
              std::count(c2.begin() + 4, c2.end(), std::string("save 2")) == 1);
        for (std::size_t i = 4; i < c2.size(); ++i)
            std::printf("  ptz pad: %s\n", c2[i].c_str());
        CHECK(click(d, "inputs and outputs.tab.network"));
        d.draw(*canvas, sw, st);
        CHECK(d.find("inputs and outputs.search").has_value());
        CHECK(d.find("inputs and outputs.add_camera").has_value());
        CHECK(click(d, "inputs and outputs.ptz_kind"));
        CHECK(click(d, "inputs and outputs.add_camera")); // no name: refused, nothing added
        CHECK(net.cams().size() == 1);
        CHECK(click(d, "inputs and outputs.remove_camera.net-pulpit"));
        CHECK(net.cams().empty());
        d.tick(st);
        CHECK(io.devices().video.empty());
        net.stop();
        io.stop();
    }

    fs::remove_all(root);
    CHECK_DONE();
}
