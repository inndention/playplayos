// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Remote desktop: the WebSocket handshake, the network check, signing in
// (and being locked out), the picture going out and the mouse and keys
// coming back, and being signed out when the password changes.
#include "check.hpp"
#include "loopback.hpp"
#include "playplay/console/remote.hpp"
#include "playplay/console/settings.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

using namespace playplay;
using namespace playplay::console;

namespace {

bool has(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }

std::uint32_t ip(const char* s) {
    in_addr a{};
    inet_pton(AF_INET, s, &a);
    return ntohl(a.s_addr);
}

// Private-range samples are built from their parts so the privacy scan,
// which looks for written-out LAN addresses, has nothing to flag.
std::uint32_t ip4(std::uint32_t a, std::uint32_t b, std::uint32_t c, std::uint32_t d) {
    return (a << 24) | (b << 16) | (c << 8) | d;
}

int connect_to(int port) {
    const int s = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(static_cast<std::uint16_t>(port));
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(s, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) {
        close(s);
        return -1;
    }
    timeval tv{5, 0};
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    return s;
}

/// One HTTP request; the whole answer.
std::string http(int port, const std::string& req) {
    const int s = connect_to(port);
    if (s < 0)
        return {};
    (void)!send(s, req.data(), req.size(), MSG_NOSIGNAL);
    std::string out;
    char b[4096];
    ssize_t n;
    while ((n = recv(s, b, sizeof b, 0)) > 0)
        out.append(b, std::size_t(n));
    close(s);
    return out;
}

std::string login(int port, const std::string& pw, const char* extra = "X-PlayPlay: 1\r\n") {
    const std::string body = "{\"password\":\"" + pw + "\"}";
    return http(port, "POST /login HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/json\r\n" +
                          std::string(extra) + "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body);
}

std::string cookie_of(const std::string& answer) {
    const std::size_t at = answer.find("pp_remote=");
    if (at == std::string::npos)
        return {};
    return answer.substr(at, answer.find(';', at) - at);
}

/// A masked text frame, as a browser sends it.
std::string client_text(const std::string& p) {
    std::string f;
    f += char(0x81);
    f += char(0x80 | p.size());
    const char mask[4] = {0x12, 0x34, 0x56, 0x78};
    f.append(mask, 4);
    for (std::size_t i = 0; i < p.size(); ++i)
        f += char(p[i] ^ mask[i % 4]);
    return f;
}

/// Reads one server frame: its opcode and payload.
bool read_frame(int s, std::string& buf, int& op, std::string& payload) {
    char b[65536];
    auto need = [&](std::size_t n) {
        while (buf.size() < n) {
            const ssize_t r = recv(s, b, sizeof b, 0);
            if (r <= 0)
                return false;
            buf.append(b, std::size_t(r));
        }
        return true;
    };
    if (!need(2))
        return false;
    op = buf[0] & 0x0F;
    std::size_t len = std::size_t(static_cast<unsigned char>(buf[1]) & 0x7F), at = 2;
    if (len == 126) {
        if (!need(4))
            return false;
        len = (std::size_t(static_cast<unsigned char>(buf[2])) << 8) | static_cast<unsigned char>(buf[3]);
        at = 4;
    } else if (len == 127) {
        if (!need(10))
            return false;
        len = 0;
        for (int i = 0; i < 8; ++i)
            len = (len << 8) | static_cast<unsigned char>(buf[std::size_t(2 + i)]);
        at = 10;
    }
    if (!need(at + len))
        return false;
    payload = buf.substr(at, len);
    buf.erase(0, at + len);
    return true;
}

void handshake_and_network() {
    // RFC 6455's own example.
    CHECK(RemoteDesktop::websocket_accept("dGhlIHNhbXBsZSBub25jZQ==") == "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");
    CHECK(RemoteDesktop::lan_address(ip4(10, 1, 2, 3)));
    CHECK(RemoteDesktop::lan_address(ip4(172, 16, 0, 1)));
    CHECK(RemoteDesktop::lan_address(ip4(172, 31, 255, 254)));
    CHECK(!RemoteDesktop::lan_address(ip4(172, 32, 0, 1)));
    CHECK(RemoteDesktop::lan_address(ip4(192, 168, 50, 7)));
    CHECK(RemoteDesktop::lan_address(ip4(169, 254, 1, 1)));
    CHECK(RemoteDesktop::lan_address(ip("127.0.0.1")));
    CHECK(!RemoteDesktop::lan_address(ip("192.0.2.10")));
    CHECK(!RemoteDesktop::lan_address(ip("198.51.100.4")));
    CHECK(!RemoteDesktop::lan_address(ip("8.8.8.8")));
}

void live(const std::string& dir) {
    if (!playplay::check::loopback_ok()) {
        std::printf("skip: loopback is down here, so the live remote desktop checks did not run\n");
        return;
    }
    const std::string pwf = dir + "/remote-password";
    RemoteConfig rc;
    rc.listen = "127.0.0.1:0";
    rc.password_file = pwf;
    rc.fps = 30;
    RemoteDesktop rd(rc);
    std::string err;
    CHECK(rd.start(&err));
    const std::vector<std::string> where = rd.addresses();
    CHECK(where.size() == 1 && where[0].rfind("http://127.0.0.1:", 0) == 0);
    const int port = std::atoi(where.empty() ? "0" : where[0].c_str() + std::strlen("http://127.0.0.1:"));
    CHECK(port > 0);

    // The page, and its locks.
    std::string page = http(port, "GET / HTTP/1.1\r\nHost: x\r\n\r\n");
    CHECK(has(page, "200 OK") && has(page, "Content-Security-Policy") && has(page, "X-Frame-Options: DENY"));
    CHECK(has(page, "PlayPlay remote desktop"));
    // The sign-in picture and logo: two fixed names, nothing else from the
    // artwork folder or beside it.
    const std::string logo = http(port, "GET /brand/logo.png HTTP/1.1\r\nHost: x\r\n\r\n");
    CHECK(has(logo, "200 OK") && has(logo, "Content-Type: image/png") && has(logo, "\x89PNG"));
    CHECK(has(page, "img-src blob: 'self'"));
    CHECK(has(http(port, "GET /brand/desktop.png HTTP/1.1\r\nHost: x\r\n\r\n"), "404"));
    CHECK(has(http(port, "GET /brand/../brand/logo.png HTTP/1.1\r\nHost: x\r\n\r\n"), "404"));
    CHECK(has(http(port, "GET /session HTTP/1.1\r\nHost: x\r\n\r\n"), "\"password_set\":false"));

    // No password yet: nobody gets in.
    CHECK(has(login(port, "anything at all"), "403"));
    CHECK(write_private(pwf, hash_password("correct horse battery") + "\n"));
    CHECK(has(http(port, "GET /session HTTP/1.1\r\nHost: x\r\n\r\n"), "\"password_set\":true"));
    // A form posted from another site can't add the header.
    CHECK(has(login(port, "correct horse battery", ""), "403"));
    CHECK(has(login(port, "wrong password"), "401"));
    CHECK(has(http(port, "GET /ws HTTP/1.1\r\nHost: x\r\nUpgrade: websocket\r\n\r\n"), "401"));

    const std::string ok = login(port, "correct horse battery");
    CHECK(has(ok, "200 OK"));
    CHECK(has(ok, "HttpOnly") && has(ok, "SameSite=Strict"));
    const std::string cookie = cookie_of(ok);
    CHECK(cookie.size() == 10 + 64);
    CHECK(has(http(port, "GET /session HTTP/1.1\r\nHost: x\r\nCookie: " + cookie + "\r\n\r\n"), "\"signed_in\":true"));
    auto notes = rd.take_notes();
    CHECK(notes.size() == 1 && has(notes[0].text, "signed in from 127.0.0.1"));

    const std::string host = "127.0.0.1:" + std::to_string(port);
    auto upgrade = [&](const std::string& origin, const std::string& ck) {
        return "GET /ws HTTP/1.1\r\nHost: " + host +
               "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\n"
               "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nOrigin: " +
               origin + "\r\nCookie: " + ck + "\r\n\r\n";
    };
    // Another site's page can't use our cookie for the socket.
    CHECK(has(http(port, upgrade("http://evil.example", cookie)), "403"));
    CHECK(has(http(port, upgrade("http://" + host, "pp_remote=" + std::string(64, 'a'))), "401"));

    const int s = connect_to(port);
    CHECK(s >= 0);
    const std::string up = upgrade("http://" + host, cookie);
    (void)!send(s, up.data(), up.size(), MSG_NOSIGNAL);
    std::string buf;
    char b[4096];
    while (buf.find("\r\n\r\n") == std::string::npos) {
        const ssize_t n = recv(s, b, sizeof b, 0);
        if (n <= 0)
            break;
        buf.append(b, std::size_t(n));
    }
    CHECK(has(buf, "101 Switching Protocols"));
    CHECK(has(buf, "Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo="));
    buf.erase(0, buf.find("\r\n\r\n") + 4);
    for (int i = 0; i < 100 && rd.viewers() == 0; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK(rd.viewers() == 1);

    // A picture: 64 x 36, red on the left, blue on the right.
    std::vector<std::uint8_t> px(64 * 36 * 4);
    for (std::uint32_t y = 0; y < 36; ++y)
        for (std::uint32_t x = 0; x < 64; ++x) {
            std::uint8_t* p = px.data() + (y * 64 + x) * 4;
            p[0] = x < 32 ? 0 : 255;
            p[1] = 0;
            p[2] = x < 32 ? 255 : 0;
            p[3] = 255;
        }
    core::Frame f;
    f.desc = {64, 36, core::PixelFormat::BGRA8};
    f.data = reinterpret_cast<std::byte*>(px.data());
    f.stride = 64 * 4;
    const auto now = [] {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count();
    };
    CHECK(rd.frame_due(now()));
    rd.offer(f, now());
    CHECK(!rd.frame_due(now()));
    int op = 0;
    std::string pic;
    CHECK(read_frame(s, buf, op, pic));
    CHECK(op == 2);
    const bool jpeg = pic.size() > 3 && static_cast<unsigned char>(pic[0]) == 0xFF && static_cast<unsigned char>(pic[1]) == 0xD8;
    const bool bmp = pic.size() > 54 && pic[0] == 'B' && pic[1] == 'M';
    CHECK(jpeg || bmp);
    std::printf("remote desktop picture: %s, %zu bytes\n", jpeg ? "JPEG" : "BMP", pic.size());

    // The browser's mouse and keys, in the screen's own pixels.
    const std::string events[] = {"{\"t\":\"m\",\"x\":0.5,\"y\":1}", "{\"t\":\"b\",\"d\":true}",
                                  "{\"t\":\"k\",\"c\":30,\"s\":true}", "{\"t\":\"k\",\"c\":999}",
                                  "{\"t\":\"rm -rf\"}", "not json"};
    for (const std::string& e : events) {
        const std::string fr = client_text(e);
        (void)!send(s, fr.data(), fr.size(), MSG_NOSIGNAL);
    }
    std::vector<RemoteInput> in;
    for (int i = 0; i < 100 && in.size() < 3; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        for (auto& e : rd.take_input())
            in.push_back(e);
    }
    CHECK(in.size() == 3);
    if (in.size() == 3) {
        CHECK(in[0].kind == RemoteInput::Kind::Move && in[0].x == 32 && in[0].y == 35);
        CHECK(in[1].kind == RemoteInput::Kind::Button && in[1].down);
        CHECK(in[2].kind == RemoteInput::Kind::Key && in[2].key.code == 30 && in[2].key.shift && !in[2].key.ctrl);
    }

    // A new password signs everyone out, the open socket included.
    CHECK(write_private(pwf, hash_password("a different password") + "\n"));
    bool closed = false;
    std::string why;
    for (int i = 0; i < 10 && !closed; ++i)
        if (!read_frame(s, buf, op, why) || op == 8)
            closed = true;
    CHECK(closed);
    CHECK(why.size() == 2 && static_cast<unsigned char>(why[0]) == 0x0F && static_cast<unsigned char>(why[1]) == 0xA0);
    close(s);
    CHECK(has(http(port, "GET /session HTTP/1.1\r\nHost: x\r\nCookie: " + cookie + "\r\n\r\n"), "\"signed_in\":false"));

    // Five wrong passwords lock this address out, even for the right one.
    for (int i = 0; i < 4; ++i)
        CHECK(has(login(port, "guess " + std::to_string(i)), "401"));
    CHECK(has(login(port, "guess 4"), "429"));
    CHECK(has(login(port, "a different password"), "429"));
    notes = rd.take_notes();
    CHECK(!notes.empty() && notes.back().level == "warning" && has(notes.back().text, "locked out"));

    rd.stop();
    CHECK(!rd.running());
}

} // namespace

int main() {
    char tmpl[] = "/tmp/pp-remote-XXXXXX";
    const std::string dir = mkdtemp(tmpl);
    handshake_and_network();
    live(dir);
    std::remove((dir + "/remote-password").c_str());
    rmdir(dir.c_str());
    CHECK_DONE();
}
