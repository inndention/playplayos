// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Casting to network screens, all on loopback: the transport stream packets,
// the HLS playlist and segments, the stream server, finding screens (SSDP
// replies, device descriptions, mDNS answers), DLNA control against a fake
// renderer, and Cast v2 against a fake receiver. No real screen is touched.
#include "check.hpp"
#include "playplay/cast/control.hpp"
#include "playplay/cast/discover.hpp"
#include "playplay/cast/stream.hpp"
#include "playplay/cast/ts.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace playplay;
using namespace playplay::cast;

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

bool has(const std::string& s, const char* what) { return s.find(what) != std::string::npos; }

// --- Transport stream ------------------------------------------------------------

std::vector<std::uint8_t> fake_au(std::size_t n, std::uint8_t fill) {
    std::vector<std::uint8_t> au = {0, 0, 0, 1, 0x09, 0xF0}; // access unit delimiter
    au.resize(n, fill);
    return au;
}

std::uint16_t pid_of(const std::uint8_t* p) { return static_cast<std::uint16_t>(((p[1] & 0x1F) << 8) | p[2]); }

void test_ts() {
    TsMuxer mux;
    std::vector<std::uint8_t> out;
    mux.write(fake_au(5000, 0x11), 90000, true, out);
    mux.write(fake_au(10, 0x22), 93003, false, out);   // shorter than one packet
    mux.write(fake_au(184 * 3, 0x33), 96006, false, out); // lands on packet edges
    CHECK(!out.empty());
    CHECK_EQ(out.size() % 188, 0u);

    int pat = 0, pmt = 0, video = 0, starts = 0, pcrs = 0;
    int last_cc = -1;
    for (std::size_t i = 0; i < out.size(); i += 188) {
        const std::uint8_t* p = &out[i];
        CHECK_EQ(p[0], 0x47);
        const std::uint16_t pid = pid_of(p);
        const bool pusi = p[1] & 0x40;
        const int afc = (p[3] >> 4) & 3;
        if (pid == 0) {
            ++pat;
            // section: pointer, table id 0, length, ..., CRC over the section must be zero remainder
            CHECK_EQ(p[4], 0);
            CHECK_EQ(p[5], 0x00);
            const std::size_t len = std::size_t(((p[6] & 0x0F) << 8) | p[7]);
            CHECK_EQ(crc32_mpeg({p + 5, 3 + len}), 0u);
        } else if (pid == TsMuxer::kPmtPid) {
            ++pmt;
            CHECK_EQ(p[5], 0x02);
            const std::size_t len = std::size_t(((p[6] & 0x0F) << 8) | p[7]);
            CHECK_EQ(crc32_mpeg({p + 5, 3 + len}), 0u);
            // the one stream: H.264 on the video PID
            CHECK_EQ(p[17], TsMuxer::kH264);
            CHECK_EQ(pid_of(p + 17), TsMuxer::kVideoPid);
        } else if (pid == TsMuxer::kVideoPid) {
            ++video;
            const int cc = p[3] & 0x0F;
            if (last_cc >= 0)
                CHECK_EQ(cc, (last_cc + 1) & 0x0F);
            last_cc = cc;
            std::size_t payload = 4;
            if (afc & 2) {
                CHECK(p[4] <= 183);
                if (p[4] > 0 && (p[5] & 0x10))
                    ++pcrs;
                payload += 1u + p[4];
            }
            CHECK(afc & 1);
            if (pusi) {
                ++starts;
                CHECK_EQ(p[payload], 0);
                CHECK_EQ(p[payload + 1], 0);
                CHECK_EQ(p[payload + 2], 1);
                CHECK_EQ(p[payload + 3], 0xE0);
            }
        } else {
            CHECK(pid == 0 || pid == TsMuxer::kPmtPid || pid == TsMuxer::kVideoPid); // no stray PIDs
        }
    }
    CHECK(pat >= 1);
    CHECK(pmt >= 1);
    CHECK_EQ(starts, 3);
    CHECK_EQ(pcrs, 3);
    CHECK(video > 30);

    // A new client starts with the tables alone.
    std::vector<std::uint8_t> t;
    mux.write_tables(t);
    CHECK_EQ(t.size(), 2u * 188u);
}

// --- HLS -------------------------------------------------------------------------

void feed(LiveStream& s, int frames, std::int64_t& pts) {
    for (int i = 0; i < frames; ++i) {
        const bool key = (i % 30) == 0; // one key picture a second at 30 fps
        const auto au = fake_au(key ? 3000 : 600, static_cast<std::uint8_t>(i));
        s.push(au, pts, key);
        pts += 3000;
    }
}

void test_hls() {
    LiveStream s(2.0, 3);
    CHECK(s.playlist().empty()); // nothing finished yet
    std::int64_t pts = 90000;
    feed(s, 30 * 20, pts);       // twenty seconds
    const std::string pl = s.playlist();
    CHECK(has(pl, "#EXTM3U"));
    CHECK(has(pl, "#EXT-X-TARGETDURATION:2"));
    int segs = 0;
    for (std::size_t p = 0; (p = pl.find("#EXTINF:2.000", p)) != std::string::npos; ++p)
        ++segs;
    CHECK_EQ(segs, 3); // keeps three
    const std::size_t at = pl.find("#EXT-X-MEDIA-SEQUENCE:");
    CHECK(at != std::string::npos);
    const unsigned long long first = std::stoull(pl.substr(at + 22));
    CHECK(first >= 2);
    std::string bytes;
    CHECK(s.segment(first, bytes));
    CHECK(!bytes.empty());
    CHECK_EQ(bytes.size() % 188, 0u);
    CHECK_EQ(static_cast<std::uint8_t>(bytes[0]), 0x47);
    CHECK_EQ(pid_of(reinterpret_cast<const std::uint8_t*>(bytes.data())), 0); // starts with the PAT
    CHECK(!s.segment(0, bytes));                                                 // long gone
    CHECK(s.pictures() >= 360u);
    CHECK(s.watched());

    s.reset();
    CHECK(s.playlist().empty());
}

// --- Stream server ---------------------------------------------------------------

void test_server() {
    LiveStream s(2.0, 6);
    StreamServer srv(s);
    std::string err;
    CHECK(srv.start(0, &err));
    const std::uint16_t port = srv.port();
    CHECK(port != 0);

    HttpResult r;
    CHECK(http_request("127.0.0.1", port, "GET", "/program.m3u8", "", "", r, 3000, &err));
    CHECK_EQ(r.status, 503);

    std::int64_t pts = 90000;
    feed(s, 30 * 6, pts);
    CHECK(http_request("127.0.0.1", port, "GET", "/program.m3u8", "", "", r, 3000, &err));
    CHECK_EQ(r.status, 200);
    CHECK(has(r.headers, "Access-Control-Allow-Origin: *"));
    CHECK(has(r.body, "seg/"));
    const std::size_t a = r.body.find("seg/");
    const std::string seg = "/" + r.body.substr(a, r.body.find('\n', a) - a);
    CHECK(http_request("127.0.0.1", port, "GET", seg, "", "", r, 3000, &err));
    CHECK_EQ(r.status, 200);
    CHECK_EQ(r.body.size() % 188, 0u);
    CHECK(http_request("127.0.0.1", port, "GET", "/seg/99999.ts", "", "", r, 3000, &err));
    CHECK_EQ(r.status, 404);
    CHECK(http_request("127.0.0.1", port, "OPTIONS", "/program.m3u8", "", "", r, 3000, &err));
    CHECK_EQ(r.status, 204);
    CHECK(http_request("127.0.0.1", port, "POST", "/program.m3u8", "", "x", r, 3000, &err));
    CHECK_EQ(r.status, 405);

    // The endless stream: connect, read the header and some packets, keep feeding.
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    CHECK_EQ(::connect(fd, reinterpret_cast<sockaddr*>(&sa), sizeof sa), 0);
    const char* req = "GET /program.ts HTTP/1.1\r\nHost: x\r\n\r\n";
    CHECK(::send(fd, req, std::strlen(req), 0) > 0);
    std::atomic<bool> done{false};
    std::thread feeder([&] {
        while (!done) {
            feed(s, 30, pts);
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    });
    timeval tv{3, 0};
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    std::string got;
    char buf[8192];
    while (got.size() < 64 * 1024) {
        const ssize_t n = ::recv(fd, buf, sizeof buf, 0);
        if (n <= 0)
            break;
        got.append(buf, std::size_t(n));
    }
    done = true;
    feeder.join();
    ::close(fd);
    const std::size_t body = got.find("\r\n\r\n");
    CHECK(body != std::string::npos);
    CHECK(has(got.substr(0, body), "200 OK"));
    CHECK(has(got.substr(0, body), "transferMode.dlna.org: Streaming"));
    const std::string ts = got.substr(body + 4);
    CHECK(ts.size() >= 188 * 10);
    CHECK_EQ(static_cast<std::uint8_t>(ts[0]), 0x47);
    CHECK_EQ(pid_of(reinterpret_cast<const std::uint8_t*>(ts.data())), 0); // tables first
    for (std::size_t i = 0; i + 188 <= ts.size(); i += 188)
        CHECK_EQ(static_cast<std::uint8_t>(ts[i]), 0x47);
    srv.stop();
}

// --- Finding screens -------------------------------------------------------------

void test_discovery_parse() {
    SsdpReply r;
    CHECK(parse_ssdp("HTTP/1.1 200 OK\r\nCACHE-CONTROL: max-age=1800\r\nLOCATION: http://192.0.2.9:52235/dmr.xml\r\n"
                     "ST: urn:schemas-upnp-org:device:MediaRenderer:1\r\nUSN: uuid:abc::urn:x\r\n"
                     "SERVER: Linux UPnP/1.0\r\n\r\n",
                     r));
    CHECK_STR(r.location, "http://192.0.2.9:52235/dmr.xml");
    CHECK(has(r.st, "MediaRenderer"));
    CHECK(!parse_ssdp("M-SEARCH * HTTP/1.1\r\n\r\n", r));

    const char* xml =
        "<?xml version=\"1.0\"?><root xmlns=\"urn:schemas-upnp-org:device-1-0\"><device>"
        "<deviceType>urn:schemas-upnp-org:device:MediaRenderer:1</deviceType>"
        "<friendlyName>Lobby TV</friendlyName><modelName>Model 55</modelName>"
        "<UDN>uuid:1234-abcd</UDN><serviceList>"
        "<service><serviceType>urn:schemas-upnp-org:service:RenderingControl:1</serviceType>"
        "<controlURL>/rc/control</controlURL></service>"
        "<service><serviceType>urn:schemas-upnp-org:service:AVTransport:1</serviceType>"
        "<controlURL>upnp/control/AVTransport1</controlURL></service>"
        "</serviceList></device></root>";
    Screen s;
    CHECK(parse_device_description(xml, "http://192.0.2.9:52235/dmr/desc.xml", s));
    CHECK_STR(s.name, "Lobby TV");
    CHECK_STR(s.model, "Model 55");
    CHECK_STR(s.id, "uuid:1234-abcd");
    CHECK_STR(s.address, "192.0.2.9");
    CHECK_STR(s.control_url, "http://192.0.2.9:52235/dmr/upnp/control/AVTransport1");
    CHECK(s.kind == ScreenKind::Dlna);

    Screen none;
    CHECK(!parse_device_description("<root><device><friendlyName>Speaker</friendlyName></device></root>",
                                    "http://192.0.2.8/d.xml", none));

    CHECK_STR(join_url("http://h:1/a/b.xml", "/c"), "http://h:1/c");
    CHECK_STR(join_url("http://h:1/a/b.xml", "http://x/y"), "http://x/y");
    std::string host, path;
    std::uint16_t port = 0;
    CHECK(split_url("http://198.51.100.3:8008/p?q=1", host, port, path));
    CHECK_STR(host, "198.51.100.3");
    CHECK_EQ(port, 8008);
    CHECK_STR(path, "/p?q=1");
    CHECK(split_url("http://h", host, port, path));
    CHECK_EQ(port, 80);
    CHECK_STR(path, "/");
}

// Builds an mDNS answer the way a Chromecast does: PTR, then SRV, TXT and A with
// name compression pointing back into the packet.
std::vector<std::uint8_t> chromecast_answer() {
    std::vector<std::uint8_t> p = {0, 0, 0x84, 0, 0, 0, 0, 4, 0, 0, 0, 0};
    auto label = [&](const char* s) {
        p.push_back(static_cast<std::uint8_t>(std::strlen(s)));
        p.insert(p.end(), s, s + std::strlen(s));
    };
    auto u16 = [&](unsigned v) {
        p.push_back(static_cast<std::uint8_t>(v >> 8));
        p.push_back(static_cast<std::uint8_t>(v));
    };
    auto rr = [&](unsigned type) {
        u16(type);
        u16(0x8001);
        u16(0);
        u16(120);
    };
    // PTR _googlecast._tcp.local -> Chromecast-xyz._googlecast._tcp.local
    const std::size_t svc = p.size();
    label("_googlecast");
    label("_tcp");
    label("local");
    p.push_back(0);
    rr(12);
    const std::size_t rdlen_at = p.size();
    u16(0);
    const std::size_t inst = p.size();
    label("Chromecast-xyz");
    u16(0xC000 | unsigned(svc));
    const std::size_t rdlen = p.size() - rdlen_at - 2;
    p[rdlen_at] = static_cast<std::uint8_t>(rdlen >> 8);
    p[rdlen_at + 1] = static_cast<std::uint8_t>(rdlen);
    // SRV on the instance: port 8009, target cc-host.local
    u16(0xC000 | unsigned(inst));
    rr(33);
    std::vector<std::uint8_t> srv = {0, 0, 0, 0, 0x1F, 0x49, 7, 'c', 'c', '-', 'h', 'o', 's', 't', 5, 'l', 'o', 'c', 'a', 'l', 0};
    u16(unsigned(srv.size()));
    const std::size_t host = p.size() + 6;
    p.insert(p.end(), srv.begin(), srv.end());
    // TXT on the instance
    u16(0xC000 | unsigned(inst));
    rr(16);
    std::vector<std::uint8_t> txt;
    for (const char* kv : {"id=feedbeef", "md=Chromecast", "fn=Studio Monitor"}) {
        txt.push_back(static_cast<std::uint8_t>(std::strlen(kv)));
        txt.insert(txt.end(), kv, kv + std::strlen(kv));
    }
    u16(unsigned(txt.size()));
    p.insert(p.end(), txt.begin(), txt.end());
    // A for the target
    u16(0xC000 | unsigned(host));
    rr(1);
    u16(4);
    p.insert(p.end(), {198, 51, 100, 7});
    return p;
}

void test_mdns() {
    const auto q = mdns_query();
    CHECK(q.size() > 12);
    CHECK_EQ(q[5], 1); // one question
    const auto pkt = chromecast_answer();
    const auto found = parse_mdns(pkt, "198.51.100.99");
    CHECK_EQ(found.size(), 1u);
    if (found.size() == 1) {
        const MdnsService& m = found[0];
        CHECK_EQ(m.port, 8009);
        CHECK_STR(m.address, "198.51.100.7");
        CHECK_STR(m.txt.at("fn"), "Studio Monitor");
        const Screen s = screen_from_mdns(m);
        CHECK(s.kind == ScreenKind::Chromecast);
        CHECK_STR(s.id, "cast:feedbeef");
        CHECK_STR(s.name, "Studio Monitor");
        CHECK_STR(s.model, "Chromecast");
    }
    // Garbage must not crash or find anything.
    std::vector<std::uint8_t> junk(pkt.begin(), pkt.begin() + 40);
    CHECK(parse_mdns(junk, "1.2.3.4").size() <= 1u);
    std::vector<std::uint8_t> loop = {0, 0, 0x84, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0xC0, 12};
    CHECK(parse_mdns(loop, "1.2.3.4").empty());
}

// --- DLNA control against a fake renderer -----------------------------------------

struct FakeRenderer {
    int fd = -1;
    std::uint16_t port = 0;
    std::thread th;
    std::mutex m;
    std::vector<std::string> actions, bodies;
    std::atomic<bool> stop{false};

    FakeRenderer() {
        fd = ::socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in sa{};
        sa.sin_family = AF_INET;
        sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        ::bind(fd, reinterpret_cast<sockaddr*>(&sa), sizeof sa);
        socklen_t l = sizeof sa;
        ::getsockname(fd, reinterpret_cast<sockaddr*>(&sa), &l);
        port = ntohs(sa.sin_port);
        ::listen(fd, 8);
        th = std::thread([this] { run(); });
    }
    ~FakeRenderer() {
        stop = true;
        ::shutdown(fd, SHUT_RDWR);
        ::close(fd);
        th.join();
    }
    void run() {
        while (!stop) {
            const int c = ::accept(fd, nullptr, nullptr);
            if (c < 0)
                return;
            std::string req;
            char buf[4096];
            std::size_t need = std::string::npos;
            while (true) {
                const ssize_t n = ::recv(c, buf, sizeof buf, 0);
                if (n <= 0)
                    break;
                req.append(buf, std::size_t(n));
                const std::size_t e = req.find("\r\n\r\n");
                if (e != std::string::npos && need == std::string::npos) {
                    std::string lower = req.substr(0, e);
                    for (char& ch : lower)
                        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                    const std::size_t cl = lower.find("content-length:");
                    need = e + 4 + (cl == std::string::npos ? 0 : std::stoul(lower.substr(cl + 15)));
                }
                if (need != std::string::npos && req.size() >= need)
                    break;
            }
            std::string action;
            const std::size_t a = req.find("#");
            if (a != std::string::npos)
                action = req.substr(a + 1, req.find('"', a) - a - 1);
            {
                std::lock_guard<std::mutex> l(m);
                actions.push_back(action);
                bodies.push_back(req);
            }
            const bool refuse = has(req, "refuse-me");
            const std::string body = refuse ? "<errorDescription>Transition not available</errorDescription>" : "<ok/>";
            const std::string resp = std::string(refuse ? "HTTP/1.1 500 Internal Server Error" : "HTTP/1.1 200 OK") +
                                     "\r\nContent-Type: text/xml\r\nContent-Length: " + std::to_string(body.size()) +
                                     "\r\nConnection: close\r\n\r\n" + body;
            ::send(c, resp.data(), resp.size(), MSG_NOSIGNAL);
            ::close(c);
        }
    }
};

void test_dlna() {
    FakeRenderer tv;
    Screen s;
    s.kind = ScreenKind::Dlna;
    s.id = "uuid:test-tv";
    s.name = "Test TV";
    s.address = "127.0.0.1";
    s.control_url = "http://127.0.0.1:" + std::to_string(tv.port) + "/upnp/control/AVTransport1";
    std::string err;
    CHECK(dlna_play(s, "http://127.0.0.1:8090/program.ts", "Program & more", &err));
    {
        std::lock_guard<std::mutex> l(tv.m);
        CHECK_EQ(tv.actions.size(), 3u);
        if (tv.actions.size() == 3) {
            CHECK_STR(tv.actions[0], "Stop");
            CHECK_STR(tv.actions[1], "SetAVTransportURI");
            CHECK_STR(tv.actions[2], "Play");
            CHECK(has(tv.bodies[1], "POST /upnp/control/AVTransport1 "));
            CHECK(has(tv.bodies[1], "<CurrentURI>http://127.0.0.1:8090/program.ts</CurrentURI>"));
            CHECK(has(tv.bodies[1], "Program &amp;amp; more")); // escaped twice inside the metadata
            CHECK(has(tv.bodies[1], "video/mp2t"));
        }
    }
    CHECK(!dlna_play(s, "http://127.0.0.1:8090/refuse-me", "x", &err));
    CHECK(has(err, "Transition not available"));
    CHECK(dlna_stop(s, &err));

    // Through the Caster, as the console uses it.
    Discovery d;
    d.add(s);
    Caster::Options o;
    o.stream_host = "127.0.0.1";
    Caster c(d, o);
    c.cast(s.id);
    bool playing = false;
    for (int i = 0; i < 100 && !playing; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        for (const ScreenStatus& st : c.statuses())
            if (st.screen.id == s.id && st.state == "playing")
                playing = true;
    }
    CHECK(playing);
    CHECK(c.active());
    c.stop(s.id);
    bool stopped = false;
    for (int i = 0; i < 100 && !stopped; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        stopped = !c.active();
    }
    CHECK(stopped);
    std::lock_guard<std::mutex> l(tv.m);
    CHECK(!tv.actions.empty() && tv.actions.back() == "Stop");
}

// --- Cast v2 against a fake receiver ----------------------------------------------

bool read_frame(int fd, castv2::Message& m) {
    std::uint8_t len[4];
    std::size_t got = 0;
    while (got < 4) {
        const ssize_t n = ::recv(fd, len + got, 4 - got, 0);
        if (n <= 0)
            return false;
        got += std::size_t(n);
    }
    const std::size_t n = (std::size_t(len[0]) << 24) | (std::size_t(len[1]) << 16) | (std::size_t(len[2]) << 8) | len[3];
    std::vector<std::uint8_t> body(n);
    got = 0;
    while (got < n) {
        const ssize_t r = ::recv(fd, body.data() + got, n - got, 0);
        if (r <= 0)
            return false;
        got += std::size_t(r);
    }
    return castv2::decode(body, m);
}

void write_frame(int fd, const castv2::Message& m) {
    const auto b = castv2::encode(m);
    ::send(fd, b.data(), b.size(), MSG_NOSIGNAL);
}

void test_castv2() {
    castv2::Message m{castv2::kMedia, "sender-0", "web-5", "{\"type\":\"LOAD\",\"x\":\"\\\"q\\\"\"}"};
    const auto b = castv2::encode(m);
    castv2::Message back;
    CHECK(castv2::decode({b.data() + 4, b.size() - 4}, back));
    CHECK_STR(back.ns, m.ns);
    CHECK_STR(back.destination, m.destination);
    CHECK_STR(back.payload, m.payload);
    CHECK_STR(castv2::json_string(m.payload, "type"), "LOAD");
    CHECK(!castv2::decode({b.data() + 4, 3}, back));

    int sv[2];
    CHECK_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv), 0);
    std::vector<std::string> seen;
    std::string load;
    std::thread receiver([&] {
        castv2::Message in;
        while (read_frame(sv[1], in)) {
            const std::string type = castv2::json_string(in.payload, "type");
            seen.push_back(in.ns + " " + type + " " + in.destination);
            if (type == "LAUNCH") {
                write_frame(sv[1], {castv2::kHeartbeat, "receiver-0", "sender-0", "{\"type\":\"PING\"}"});
                write_frame(sv[1], {castv2::kReceiver, "receiver-0", "sender-0",
                                    "{\"type\":\"RECEIVER_STATUS\",\"status\":{\"applications\":[{\"appId\":\"CC1AD845\","
                                    "\"sessionId\":\"sess-1\",\"transportId\":\"web-5\"}],\"volume\":{\"level\":1}}}"});
            } else if (type == "LOAD") {
                load = in.payload;
                write_frame(sv[1], {castv2::kMedia, "web-5", "sender-0",
                                    "{\"type\":\"MEDIA_STATUS\",\"status\":[{\"playerState\":\"BUFFERING\"}]}"});
            } else if (type == "STOP") {
                write_frame(sv[1], {castv2::kReceiver, "receiver-0", "sender-0",
                                    "{\"type\":\"RECEIVER_STATUS\",\"status\":{\"volume\":{\"level\":1}}}"});
            } else if (type == "CLOSE") {
                break;
            }
        }
        ::close(sv[1]);
    });
    {
        castv2::Session s(castv2::plain_transport(sv[0]));
        std::string err;
        CHECK(s.start("http://192.0.2.2:8090/program.m3u8", "application/x-mpegURL", "Program", &err, 5000));
        CHECK(s.alive());
        CHECK(has(load, "\"contentId\":\"http://192.0.2.2:8090/program.m3u8\""));
        CHECK(has(load, "\"streamType\":\"LIVE\""));
        s.stop();
        CHECK(!s.alive());
    }
    receiver.join();
    bool pong = false, connect_app = false, stop = false;
    for (const std::string& e : seen) {
        pong = pong || has(e, "heartbeat PONG");
        connect_app = connect_app || e == std::string(castv2::kConnection) + " CONNECT web-5";
        stop = stop || has(e, "receiver STOP");
    }
    CHECK(pong);
    CHECK(connect_app);
    CHECK(stop);

    // A receiver that refuses the stream.
    CHECK_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv), 0);
    std::thread refuser([&] {
        castv2::Message in;
        while (read_frame(sv[1], in)) {
            const std::string type = castv2::json_string(in.payload, "type");
            if (type == "LAUNCH")
                write_frame(sv[1], {castv2::kReceiver, "receiver-0", "sender-0",
                                    "{\"type\":\"RECEIVER_STATUS\",\"status\":{\"applications\":[{\"appId\":\"CC1AD845\","
                                    "\"sessionId\":\"s\",\"transportId\":\"t\"}]}}"});
            else if (type == "LOAD")
                write_frame(sv[1], {castv2::kMedia, "t", "sender-0", "{\"type\":\"LOAD_FAILED\"}"});
        }
        ::close(sv[1]);
    });
    {
        castv2::Session s(castv2::plain_transport(sv[0]));
        std::string err;
        CHECK(!s.start("http://x/p.m3u8", "application/x-mpegURL", "P", &err, 5000));
        CHECK(has(err, "LOAD_FAILED"));
    }
    refuser.join();
}

} // namespace

// True when this machine can reach its own loopback address. Image builds run
// in a network namespace whose loopback is down, so the TCP tests skip there.
bool loopback_ok() {
    const int l = ::socket(AF_INET, SOCK_STREAM, 0);
    if (l < 0)
        return false;
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t len = sizeof a;
    bool ok = ::bind(l, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0 && ::listen(l, 1) == 0 &&
              ::getsockname(l, reinterpret_cast<sockaddr*>(&a), &len) == 0;
    if (ok) {
        const int c = ::socket(AF_INET, SOCK_STREAM, 0);
        ok = c >= 0 && ::connect(c, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0;
        if (c >= 0)
            ::close(c);
    }
    ::close(l);
    return ok;
}

int main() {
    test_ts();
    test_hls();
    const bool tcp = loopback_ok();
    if (tcp)
        test_server();
    else
        std::printf("skip: loopback is down here, so the stream server and DLNA tests did not run\n");
    test_discovery_parse();
    test_mdns();
    if (tcp)
        test_dlna();
    test_castv2();
    CHECK_DONE();
}
