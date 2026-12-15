// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/edit/http.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#ifdef PLAYPLAY_EDIT_TLS
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#endif

namespace playplay::edit::http {

namespace {

using Clock = std::chrono::steady_clock;

int ms_left(Clock::time_point deadline) {
    auto d = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
    return d < 0 ? 0 : int(std::min<long long>(d, 1 << 30));
}

int connect_to(const Url& u, Clock::time_point deadline, std::string& err) {
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* res = nullptr;
    std::string port = std::to_string(u.port);
    if (int g = getaddrinfo(u.host.c_str(), port.c_str(), &hints, &res); g != 0) {
        err = "can't find " + u.host + ": " + gai_strerror(g);
        return -1;
    }
    int fd = -1;
    for (addrinfo* a = res; a; a = a->ai_next) {
        fd = socket(a->ai_family, a->ai_socktype | SOCK_CLOEXEC | SOCK_NONBLOCK, a->ai_protocol);
        if (fd < 0) continue;
        if (connect(fd, a->ai_addr, a->ai_addrlen) == 0) break;
        if (errno == EINPROGRESS) {
            pollfd p{fd, POLLOUT, 0};
            if (poll(&p, 1, ms_left(deadline)) == 1) {
                int e = 0;
                socklen_t l = sizeof e;
                getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &l);
                if (e == 0) break;
            }
        }
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    if (fd < 0) err = "can't connect to " + u.host + ":" + port;
    return fd;
}

/// A connection: plain or TLS, with a deadline on every read and write.
struct Conn {
    int fd = -1;
    Clock::time_point deadline;
#ifdef PLAYPLAY_EDIT_TLS
    SSL_CTX* ctx = nullptr;
    SSL* ssl = nullptr;
#endif
    ~Conn() {
#ifdef PLAYPLAY_EDIT_TLS
        if (ssl) SSL_free(ssl);
        if (ctx) SSL_CTX_free(ctx);
#endif
        if (fd >= 0) close(fd);
    }
    bool wait(short ev) {
        pollfd p{fd, ev, 0};
        return poll(&p, 1, ms_left(deadline)) == 1;
    }
    bool write_all(const std::string& s, std::string& err) {
        std::size_t at = 0;
        while (at < s.size()) {
#ifdef PLAYPLAY_EDIT_TLS
            if (ssl) {
                int n = SSL_write(ssl, s.data() + at, int(std::min<std::size_t>(s.size() - at, 1 << 20)));
                if (n > 0) {
                    at += std::size_t(n);
                    continue;
                }
                int e = SSL_get_error(ssl, n);
                if ((e == SSL_ERROR_WANT_WRITE && wait(POLLOUT)) || (e == SSL_ERROR_WANT_READ && wait(POLLIN)))
                    continue;
                err = "the connection failed while sending";
                return false;
            }
#endif
            ssize_t n = ::send(fd, s.data() + at, s.size() - at, MSG_NOSIGNAL);
            if (n > 0) {
                at += std::size_t(n);
                continue;
            }
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK) && wait(POLLOUT)) continue;
            err = ms_left(deadline) == 0 ? "timed out" : "the connection failed while sending";
            return false;
        }
        return true;
    }
    /// Bytes read; 0 at the end; -1 on error or timeout.
    long read_some(char* buf, std::size_t n, std::string& err) {
        while (true) {
#ifdef PLAYPLAY_EDIT_TLS
            if (ssl) {
                int r = SSL_read(ssl, buf, int(n));
                if (r > 0) return r;
                int e = SSL_get_error(ssl, r);
                if (e == SSL_ERROR_ZERO_RETURN) return 0;
                if ((e == SSL_ERROR_WANT_READ && wait(POLLIN)) || (e == SSL_ERROR_WANT_WRITE && wait(POLLOUT)))
                    continue;
                if (e == SSL_ERROR_SYSCALL && ERR_peek_error() == 0) return 0; // closed without notify
                err = ms_left(deadline) == 0 ? "timed out" : "the connection failed while reading";
                return -1;
            }
#endif
            ssize_t r = ::recv(fd, buf, n, 0);
            if (r >= 0) return long(r);
            if ((errno == EAGAIN || errno == EWOULDBLOCK) && wait(POLLIN)) continue;
            err = ms_left(deadline) == 0 ? "timed out" : "the connection failed while reading";
            return -1;
        }
    }
};

#ifdef PLAYPLAY_EDIT_TLS
bool start_tls(Conn& c, const std::string& host, std::string& err) {
    c.ctx = SSL_CTX_new(TLS_client_method());
    if (!c.ctx) {
        err = "TLS is not available";
        return false;
    }
    SSL_CTX_set_min_proto_version(c.ctx, TLS1_2_VERSION);
    SSL_CTX_set_verify(c.ctx, SSL_VERIFY_PEER, nullptr);
    if (SSL_CTX_set_default_verify_paths(c.ctx) != 1) {
        err = "no trusted certificates on this system";
        return false;
    }
    c.ssl = SSL_new(c.ctx);
    SSL_set_fd(c.ssl, c.fd);
    SSL_set_tlsext_host_name(c.ssl, host.c_str());
    SSL_set_hostflags(c.ssl, X509_CHECK_FLAG_NO_PARTIAL_WILDCARDS);
    if (SSL_set1_host(c.ssl, host.c_str()) != 1) {
        err = "bad host name";
        return false;
    }
    while (true) {
        int r = SSL_connect(c.ssl);
        if (r == 1) break;
        int e = SSL_get_error(c.ssl, r);
        if ((e == SSL_ERROR_WANT_READ && c.wait(POLLIN)) || (e == SSL_ERROR_WANT_WRITE && c.wait(POLLOUT))) continue;
        long v = SSL_get_verify_result(c.ssl);
        if (v != X509_V_OK) err = std::string("the server's certificate was refused: ") + X509_verify_cert_error_string(v);
        else err = ms_left(c.deadline) == 0 ? "timed out" : "TLS handshake failed";
        return false;
    }
    return true;
}
#endif

std::string lower(std::string s) {
    for (char& ch : s)
        if (ch >= 'A' && ch <= 'Z') ch = char(ch - 'A' + 'a');
    return s;
}

const std::string* header(const Headers& h, const std::string& name) {
    for (const auto& [k, v] : h)
        if (lower(k) == name) return &v;
    return nullptr;
}

bool unchunk(const std::string& in, std::string& out) {
    std::size_t at = 0;
    out.clear();
    while (true) {
        auto eol = in.find("\r\n", at);
        if (eol == std::string::npos) return false;
        std::size_t size = 0;
        std::size_t k = at;
        for (; k < eol; ++k) {
            char ch = in[k];
            int d = ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : ch >= 'A' && ch <= 'F' ? ch - 'A' + 10 : -1;
            if (d < 0) break;
            if (size > (std::size_t(1) << 40)) return false;
            size = size * 16 + std::size_t(d);
        }
        if (k == at) return false;
        at = eol + 2;
        if (size == 0) return true;
        if (at + size + 2 > in.size()) return false;
        out.append(in, at, size);
        at += size + 2;
    }
}

constexpr std::size_t kMaxAnswer = 64u << 20;

} // namespace

bool tls_available() noexcept {
#ifdef PLAYPLAY_EDIT_TLS
    return true;
#else
    return false;
#endif
}

std::optional<Url> parse_url(const std::string& s) {
    Url u;
    std::string rest;
    if (s.rfind("https://", 0) == 0) {
        u.tls = true;
        u.port = 443;
        rest = s.substr(8);
    } else if (s.rfind("http://", 0) == 0) {
        rest = s.substr(7);
    } else {
        return std::nullopt;
    }
    auto slash = rest.find('/');
    std::string hostport = rest.substr(0, slash);
    u.path = slash == std::string::npos ? "/" : rest.substr(slash);
    if (hostport.empty() || hostport.find('@') != std::string::npos) return std::nullopt;
    if (hostport.front() == '[') { // IPv6
        auto close = hostport.find(']');
        if (close == std::string::npos) return std::nullopt;
        u.host = hostport.substr(1, close - 1);
        if (close + 1 < hostport.size()) {
            if (hostport[close + 1] != ':') return std::nullopt;
            u.port = std::atoi(hostport.c_str() + close + 2);
        }
    } else if (auto colon = hostport.rfind(':'); colon != std::string::npos) {
        u.host = hostport.substr(0, colon);
        u.port = std::atoi(hostport.c_str() + colon + 1);
    } else {
        u.host = hostport;
    }
    if (u.host.empty() || u.port <= 0 || u.port > 65535) return std::nullopt;
    for (char ch : u.path)
        if (ch == '\r' || ch == '\n' || ch == ' ') return std::nullopt;
    return u;
}

Response send(const Request& r) {
    Response out;
    auto u = parse_url(r.url);
    if (!u) {
        out.error = "bad address";
        return out;
    }
#ifndef PLAYPLAY_EDIT_TLS
    if (u->tls) {
        out.error = "this build has no TLS";
        return out;
    }
#endif
    for (const auto& [k, v] : r.headers)
        for (char ch : k + v)
            if (ch == '\r' || ch == '\n') {
                out.error = "bad header";
                return out;
            }
    Conn c;
    c.deadline = Clock::now() + std::chrono::milliseconds(std::max(1, r.timeout_ms));
    c.fd = connect_to(*u, c.deadline, out.error);
    if (c.fd < 0) return out;
#ifdef PLAYPLAY_EDIT_TLS
    if (u->tls && !start_tls(c, u->host, out.error)) return out;
#endif
    std::string host = u->host.find(':') != std::string::npos ? "[" + u->host + "]" : u->host;
    if ((u->tls && u->port != 443) || (!u->tls && u->port != 80)) host += ":" + std::to_string(u->port);
    std::string head = r.method + " " + u->path + " HTTP/1.1\r\nHost: " + host + "\r\nConnection: close\r\n";
    for (const auto& [k, v] : r.headers) head += k + ": " + v + "\r\n";
    if (r.method != "GET" || !r.body.empty()) head += "Content-Length: " + std::to_string(r.body.size()) + "\r\n";
    head += "\r\n";
    if (!c.write_all(head + r.body, out.error)) return out;

    std::string raw;
    char buf[16384];
    while (true) {
        long n = c.read_some(buf, sizeof buf, out.error);
        if (n < 0) return out;
        if (n == 0) break;
        raw.append(buf, std::size_t(n));
        if (raw.size() > kMaxAnswer) {
            out.error = "answer too large";
            return out;
        }
        // stop early once a Content-Length answer is complete
        auto end = raw.find("\r\n\r\n");
        if (end != std::string::npos) {
            Headers h;
            std::size_t at = raw.find("\r\n") + 2;
            while (at < end) {
                auto eol = raw.find("\r\n", at);
                auto colon = raw.find(':', at);
                if (colon != std::string::npos && colon < eol) {
                    std::string v = raw.substr(colon + 1, eol - colon - 1);
                    v.erase(0, v.find_first_not_of(' '));
                    h.emplace_back(raw.substr(at, colon - at), v);
                }
                at = eol + 2;
            }
            if (const std::string* cl = header(h, "content-length"))
                if (raw.size() >= end + 4 + std::size_t(std::atoll(cl->c_str()))) break;
        }
    }
    auto end = raw.find("\r\n\r\n");
    if (raw.rfind("HTTP/1.", 0) != 0 || end == std::string::npos) {
        out.error = "not an HTTP answer";
        return out;
    }
    auto sp = raw.find(' ');
    out.status = std::atoi(raw.c_str() + sp + 1);
    std::size_t at = raw.find("\r\n") + 2;
    while (at < end) {
        auto eol = raw.find("\r\n", at);
        auto colon = raw.find(':', at);
        if (colon != std::string::npos && colon < eol) {
            std::string v = raw.substr(colon + 1, eol - colon - 1);
            v.erase(0, v.find_first_not_of(' '));
            while (!v.empty() && (v.back() == ' ' || v.back() == '\t')) v.pop_back();
            out.headers.emplace_back(raw.substr(at, colon - at), v);
        }
        at = eol + 2;
    }
    std::string body = raw.substr(end + 4);
    const std::string* te = header(out.headers, "transfer-encoding");
    if (te && lower(*te).find("chunked") != std::string::npos) {
        if (!unchunk(body, out.body)) {
            out.error = "answer cut short";
            out.status = 0;
        }
    } else if (const std::string* cl = header(out.headers, "content-length")) {
        auto want = std::size_t(std::atoll(cl->c_str()));
        if (body.size() < want) {
            out.error = "answer cut short";
            out.status = 0;
            return out;
        }
        out.body = body.substr(0, want);
    } else {
        out.body = std::move(body);
    }
    return out;
}

} // namespace playplay::edit::http
