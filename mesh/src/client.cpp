// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The client side: list a peer's folders, list the mesh's nodes, and copy
// files straight between peers. A copy goes peer to peer, never through the
// bridge, which is many times faster on a LAN.
#include "playplay/edit/http.hpp"
#include "playplay/mesh/connect.hpp"
#include "playplay/mesh/mesh.hpp"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <netdb.h>
#include <sys/sendfile.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

namespace fs = std::filesystem;

namespace playplay::mesh {

namespace {

bool set_error(std::string* error, const std::string& why) {
    if (error)
        *error = why;
    return false;
}

std::string trim_slash(std::string s) {
    while (!s.empty() && s.back() == '/')
        s.pop_back();
    return s;
}

std::optional<json::Value> get_json(const std::string& url, const std::string& token, std::string* error) {
    Call c{"GET", url, "", {{"x-agent-auth", token}}};
    Answer a = send_http(c);
    if (a.status != 200) {
        set_error(error, a.status ? "the node answered " + std::to_string(a.status) : a.error);
        return std::nullopt;
    }
    auto v = json::parse(a.body);
    if (!v)
        set_error(error, "the node's answer wasn't JSON");
    return v;
}

class Socket {
  public:
    ~Socket() {
        if (fd_ >= 0)
            ::close(fd_);
    }
    bool open(const std::string& host, int port, std::string* error) {
        addrinfo hints{};
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        addrinfo* res = nullptr;
        if (::getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res) != 0 || !res)
            return set_error(error, "can't find " + host);
        for (auto* p = res; p; p = p->ai_next) {
            fd_ = ::socket(p->ai_family, p->ai_socktype | SOCK_CLOEXEC, p->ai_protocol);
            if (fd_ < 0)
                continue;
            timeval tv{30, 0};
            ::setsockopt(fd_, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
            ::setsockopt(fd_, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
            if (::connect(fd_, p->ai_addr, p->ai_addrlen) == 0)
                break;
            ::close(fd_);
            fd_ = -1;
        }
        ::freeaddrinfo(res);
        return fd_ >= 0 || set_error(error, "can't reach " + host + ":" + std::to_string(port));
    }
    bool write_all(const std::string& s) {
        const char* p = s.data();
        std::size_t n = s.size();
        while (n > 0) {
            ssize_t w = ::send(fd_, p, n, MSG_NOSIGNAL);
            if (w <= 0)
                return false;
            p += w;
            n -= static_cast<std::size_t>(w);
        }
        return true;
    }
    /// Reads the status line and headers; the rest of what came stays in `rest`.
    bool read_head(int& status, std::string& head, std::string& rest) {
        std::string buf;
        char tmp[8192];
        for (;;) {
            auto e = buf.find("\r\n\r\n");
            if (e != std::string::npos) {
                head = buf.substr(0, e + 2);
                rest = buf.substr(e + 4);
                break;
            }
            if (buf.size() > 65536)
                return false;
            ssize_t r = ::recv(fd_, tmp, sizeof tmp, 0);
            if (r <= 0)
                return false;
            buf.append(tmp, static_cast<std::size_t>(r));
        }
        auto sp = head.find(' ');
        if (sp == std::string::npos)
            return false;
        status = std::atoi(head.c_str() + sp + 1);
        return status > 0;
    }
    ssize_t recv_some(char* p, std::size_t n) { return ::recv(fd_, p, n, 0); }
    int fd() const noexcept { return fd_; }

  private:
    int fd_ = -1;
};

std::string header_of(const std::string& head, const std::string& name) {
    // Case-insensitive search for "\r\nname:".
    std::string lh = head, ln = "\r\n" + name + ":";
    for (auto& ch : lh)
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    for (auto& ch : ln)
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    auto p = lh.find(ln);
    if (p == std::string::npos)
        return {};
    p += ln.size();
    auto e = head.find("\r\n", p);
    std::string v = head.substr(p, e - p);
    while (!v.empty() && v.front() == ' ')
        v.erase(v.begin());
    return v;
}

std::optional<edit::http::Url> peer_url(const std::string& peer, std::string* error) {
    auto u = edit::http::parse_url(trim_slash(peer) + "/");
    if (!u) {
        set_error(error, peer + " isn't an address like http://host:8899");
        return std::nullopt;
    }
    if (u->tls) {
        set_error(error, "copies between peers go over http on the local network");
        return std::nullopt;
    }
    return u;
}

} // namespace

std::optional<json::Value> browse(const std::string& peer, const std::string& token, const std::string& path,
                                  std::string* error) {
    return get_json(trim_slash(peer) + "/api/browse?path=" + url_encode(path), token, error);
}

std::optional<json::Value> walk(const std::string& peer, const std::string& token, const std::string& path,
                                std::string* error) {
    return get_json(trim_slash(peer) + "/api/walk?path=" + url_encode(path), token, error);
}

std::optional<json::Value> drives(const std::string& peer, const std::string& token, std::string* error) {
    return get_json(trim_slash(peer) + "/api/drives", token, error);
}

std::optional<json::Value> nodes(const std::string& bridge, const std::string& token, std::string* error) {
    return get_json(trim_slash(bridge) + "/api/nodes", token, error);
}

bool pull(const std::string& peer, const std::string& token, const std::string& remote, const std::string& local,
          const std::function<bool(std::uint64_t, std::uint64_t)>& progress, std::string* error) {
    auto u = peer_url(peer, error);
    if (!u)
        return false;
    std::string part = local + ".part";
    std::error_code ec;
    std::uint64_t have = fs::exists(part, ec) ? fs::file_size(part, ec) : 0;
    Socket s;
    if (!s.open(u->host, u->port, error))
        return false;
    std::string req = "GET /api/download?path=" + url_encode(remote) + " HTTP/1.1\r\nHost: " + u->host +
                      "\r\nx-agent-auth: " + token + "\r\nConnection: close\r\n";
    if (have > 0)
        req += "Range: bytes=" + std::to_string(have) + "-\r\n";
    req += "\r\n";
    int status = 0;
    std::string head, rest;
    if (!s.write_all(req) || !s.read_head(status, head, rest))
        return set_error(error, "the peer closed the connection");
    std::uint64_t total = 0;
    if (status == 416 && have > 0) {
        // The part file already holds it all.
        fs::rename(part, local, ec);
        return !ec || set_error(error, "couldn't put the file in place");
    }
    if (status == 200) {
        have = 0;
    } else if (status == 206) {
        std::string cr = header_of(head, "content-range"); // bytes a-b/total
        unsigned long long a = 0, b = 0, t = 0;
        if (std::sscanf(cr.c_str(), "bytes %llu-%llu/%llu", &a, &b, &t) != 3 || a != have)
            return set_error(error, "the peer sent the wrong part of the file");
        total = t;
    } else if (status == 401) {
        return set_error(error, "the peer refused the mesh token");
    } else {
        return set_error(error, "the peer answered " + std::to_string(status));
    }
    std::string cl = header_of(head, "content-length");
    std::uint64_t len = cl.empty() ? 0 : std::strtoull(cl.c_str(), nullptr, 10);
    if (status == 200)
        total = len;
    int f = ::open(part.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC | (status == 200 ? O_TRUNC : O_APPEND), 0644);
    if (f < 0)
        return set_error(error, "can't write " + part);
    std::uint64_t got = 0;
    auto put = [&](const char* p, std::size_t n) {
        while (n > 0) {
            ssize_t w = ::write(f, p, n);
            if (w <= 0)
                return false;
            p += w;
            n -= static_cast<std::size_t>(w);
        }
        return true;
    };
    bool ok = put(rest.data(), rest.size());
    got += rest.size();
    std::vector<char> buf(1 << 20);
    while (ok && (cl.empty() || got < len)) {
        if (progress && !progress(have + got, total)) {
            ok = false;
            set_error(error, "stopped");
            break;
        }
        ssize_t r = s.recv_some(buf.data(), buf.size());
        if (r <= 0)
            break;
        ok = put(buf.data(), static_cast<std::size_t>(r));
        got += static_cast<std::uint64_t>(r);
    }
    ::close(f);
    if (!ok)
        return error && !error->empty() ? false : set_error(error, "couldn't write " + part);
    if (!cl.empty() && got < len)
        return set_error(error, "the copy broke off; run it again to pick up where it stopped");
    if (progress)
        progress(have + got, total);
    fs::rename(part, local, ec);
    return !ec || set_error(error, "couldn't put the file in place");
}

std::optional<std::string> push(const std::string& peer, const std::string& token, const std::string& local,
                                const std::string& remote_dir, const std::string& conflict,
                                const std::function<bool(std::uint64_t, std::uint64_t)>& progress,
                                std::string* error) {
    auto u = peer_url(peer, error);
    if (!u)
        return std::nullopt;
    int f = ::open(local.c_str(), O_RDONLY | O_CLOEXEC);
    struct stat st{};
    if (f < 0 || ::fstat(f, &st) != 0 || !S_ISREG(st.st_mode)) {
        if (f >= 0)
            ::close(f);
        set_error(error, "no such file " + local);
        return std::nullopt;
    }
    auto size = static_cast<std::uint64_t>(st.st_size);
    Socket s;
    if (!s.open(u->host, u->port, error)) {
        ::close(f);
        return std::nullopt;
    }
    std::string name = fs::path(local).filename().string();
    std::string req = "POST /api/transfer-receive?dstDir=" + url_encode(remote_dir) + "&fileName=" + url_encode(name) +
                      "&conflict=" + url_encode(conflict) + " HTTP/1.1\r\nHost: " + u->host +
                      "\r\nx-agent-auth: " + token +
                      "\r\nContent-Type: application/octet-stream\r\nContent-Length: " + std::to_string(size) +
                      "\r\nConnection: close\r\n\r\n";
    bool ok = s.write_all(req);
    off_t off = 0;
    std::uint64_t left = size;
    while (ok && left > 0) {
        if (progress && !progress(size - left, size)) {
            ::close(f);
            set_error(error, "stopped");
            return std::nullopt;
        }
        ssize_t w = ::sendfile(s.fd(), f, &off, static_cast<std::size_t>(std::min<std::uint64_t>(left, 1u << 22)));
        if (w <= 0)
            ok = false;
        else
            left -= static_cast<std::uint64_t>(w);
    }
    ::close(f);
    int status = 0;
    std::string head, rest;
    if (!s.read_head(status, head, rest)) {
        set_error(error, "the peer closed the connection");
        return std::nullopt;
    }
    std::string cl = header_of(head, "content-length");
    std::size_t len = cl.empty() ? 0 : static_cast<std::size_t>(std::strtoull(cl.c_str(), nullptr, 10));
    char buf[4096];
    while (rest.size() < len && rest.size() < 65536) {
        ssize_t r = s.recv_some(buf, sizeof buf);
        if (r <= 0)
            break;
        rest.append(buf, static_cast<std::size_t>(r));
    }
    if (!ok || status != 200) {
        std::string why = status == 401 ? "the peer refused the mesh token" : "the peer answered " + std::to_string(status);
        if (auto v = json::parse(rest); v && (*v)["error"].is_string())
            why = (*v)["error"].as_string();
        set_error(error, why);
        return std::nullopt;
    }
    if (progress)
        progress(size, size);
    auto v = json::parse(rest);
    if (!v) {
        set_error(error, "the peer's answer wasn't JSON");
        return std::nullopt;
    }
    if ((*v)["skipped"].as_bool())
        return std::string();
    return (*v)["path"].str();
}

} // namespace playplay::mesh
