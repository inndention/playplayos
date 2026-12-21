// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The console API on this box, for the command-line tools (playplayctl, pp):
// the owner-only token file and one plain HTTP request on the loopback.
#pragma once

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>

namespace playplay::cli {

/// The token file, read only when nobody but its owner can read it.
inline std::string read_token(const std::string& path) {
    struct stat st{};
    if (::stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || (st.st_mode & 077) != 0)
        return {};
    std::ifstream f(path);
    std::string t;
    std::getline(f, t);
    while (!t.empty() && (t.back() == '\r' || t.back() == ' '))
        t.pop_back();
    return t;
}

inline bool http(const std::string& at, const std::string& method, const std::string& path, const std::string& token,
          const std::string& who, const std::string& body, int& code, std::string& out, std::string& err) {
    const std::size_t colon = at.rfind(':');
    const std::string host = colon == std::string::npos ? "127.0.0.1" : at.substr(0, colon);
    const int port = std::atoi(colon == std::string::npos ? at.c_str() : at.c_str() + colon + 1);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(static_cast<std::uint16_t>(port));
    if (port <= 0 || port > 65535 || inet_pton(AF_INET, host.c_str(), &a.sin_addr) != 1) {
        err = "bad address " + at;
        return false;
    }
    const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0 || ::connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) {
        err = "the console isn't answering on " + at + " (" + std::strerror(errno) + ")";
        if (fd >= 0)
            ::close(fd);
        return false;
    }
    timeval tv{30, 0};
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    std::string req = method + " " + path + " HTTP/1.1\r\nHost: " + at + "\r\nAuthorization: Bearer " + token +
                      "\r\nConnection: close\r\n";
    if (!who.empty())
        req += "X-PlayPlay-Who: " + who + "\r\n";
    if (method == "POST")
        req += "Content-Type: application/json\r\nContent-Length: " + std::to_string(body.size()) + "\r\n";
    req += "\r\n" + body;
    std::size_t sent = 0;
    while (sent < req.size()) {
        const ssize_t n = ::send(fd, req.data() + sent, req.size() - sent, MSG_NOSIGNAL);
        if (n <= 0)
            break;
        sent += std::size_t(n);
    }
    std::string resp;
    char buf[8192];
    for (;;) {
        const ssize_t n = ::recv(fd, buf, sizeof buf, 0);
        if (n <= 0)
            break;
        resp.append(buf, std::size_t(n));
    }
    ::close(fd);
    const std::size_t hend = resp.find("\r\n\r\n");
    if (resp.rfind("HTTP/1.", 0) != 0 || hend == std::string::npos) {
        err = "no answer from the console";
        return false;
    }
    code = std::atoi(resp.c_str() + 9);
    out = resp.substr(hend + 4);
    return true;
}

} // namespace playplay::cli
