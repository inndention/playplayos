// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/cast/discover.hpp"
#include "playplay/core/tiers.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <set>

namespace playplay::cast {

const char* kind_name(ScreenKind k) noexcept {
    return k == ScreenKind::Chromecast ? "Chromecast" : "Smart TV (DLNA)";
}

namespace {

std::string lower(std::string_view s) {
    std::string o(s);
    for (char& c : o)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return o;
}

std::string trim(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())))
        s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
        s.remove_suffix(1);
    return std::string(s);
}

std::string xml_unescape(std::string_view s) {
    std::string o;
    o.reserve(s.size());
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '&') {
            o += s[i];
            continue;
        }
        const std::size_t semi = s.find(';', i);
        if (semi == std::string_view::npos) {
            o += s[i];
            continue;
        }
        const std::string_view ent = s.substr(i + 1, semi - i - 1);
        if (ent == "amp") o += '&';
        else if (ent == "lt") o += '<';
        else if (ent == "gt") o += '>';
        else if (ent == "quot") o += '"';
        else if (ent == "apos") o += '\'';
        else if (!ent.empty() && ent[0] == '#') {
            const long v = ent.size() > 1 && (ent[1] == 'x' || ent[1] == 'X')
                               ? std::strtol(std::string(ent.substr(2)).c_str(), nullptr, 16)
                               : std::strtol(std::string(ent.substr(1)).c_str(), nullptr, 10);
            if (v > 0 && v < 128)
                o += static_cast<char>(v);
            else
                o += '?';
        } else {
            o += s.substr(i, semi - i + 1);
        }
        i = semi;
    }
    return o;
}

/// Text of the first <tag> (any namespace prefix) inside [from, to).
std::string xml_text(std::string_view xml, std::string_view tag, std::size_t from = 0,
                     std::size_t to = std::string_view::npos) {
    if (to > xml.size())
        to = xml.size();
    std::size_t p = from;
    while (p < to) {
        const std::size_t lt = xml.find('<', p);
        if (lt == std::string_view::npos || lt >= to)
            return {};
        std::size_t name_end = lt + 1;
        while (name_end < xml.size() && xml[name_end] != '>' && xml[name_end] != ' ' && xml[name_end] != '/')
            ++name_end;
        std::string_view name = xml.substr(lt + 1, name_end - lt - 1);
        if (const std::size_t colon = name.find(':'); colon != std::string_view::npos)
            name = name.substr(colon + 1);
        const std::size_t gt = xml.find('>', lt);
        if (gt == std::string_view::npos)
            return {};
        if (name == tag && xml[gt - 1] != '/') {
            const std::size_t close = xml.find("</", gt);
            if (close == std::string_view::npos || close > to)
                return {};
            return trim(xml_unescape(xml.substr(gt + 1, close - gt - 1)));
        }
        p = gt + 1;
    }
    return {};
}

} // namespace

bool parse_ssdp(std::string_view text, SsdpReply& out) {
    out = {};
    if (!(text.starts_with("HTTP/1.1 200") || text.starts_with("NOTIFY")))
        return false;
    std::size_t p = text.find("\r\n");
    while (p != std::string_view::npos && p + 2 < text.size()) {
        const std::size_t e = text.find("\r\n", p + 2);
        const std::string_view line = text.substr(p + 2, (e == std::string_view::npos ? text.size() : e) - p - 2);
        if (line.empty())
            break;
        if (const std::size_t c = line.find(':'); c != std::string_view::npos) {
            const std::string k = lower(trim(line.substr(0, c)));
            const std::string v = trim(line.substr(c + 1));
            if (k == "location") out.location = v;
            else if (k == "usn") out.usn = v;
            else if (k == "st" || k == "nt") out.st = v;
            else if (k == "server") out.server = v;
        }
        p = e;
    }
    return !out.location.empty();
}

bool split_url(std::string_view url, std::string& host, std::uint16_t& port, std::string& path) {
    if (!url.starts_with("http://"))
        return false;
    url.remove_prefix(7);
    const std::size_t slash = url.find('/');
    std::string_view hp = url.substr(0, slash);
    path = slash == std::string_view::npos ? "/" : std::string(url.substr(slash));
    port = 80;
    if (const std::size_t c = hp.rfind(':'); c != std::string_view::npos) {
        const long v = std::strtol(std::string(hp.substr(c + 1)).c_str(), nullptr, 10);
        if (v <= 0 || v > 65535)
            return false;
        port = static_cast<std::uint16_t>(v);
        hp = hp.substr(0, c);
    }
    host = std::string(hp);
    return !host.empty();
}

std::string join_url(std::string_view base, std::string_view ref) {
    if (ref.starts_with("http://") || ref.starts_with("https://"))
        return std::string(ref);
    std::string host, path;
    std::uint16_t port = 0;
    if (!split_url(base, host, port, path))
        return std::string(ref);
    std::string root = "http://" + host + ":" + std::to_string(port);
    if (ref.starts_with("/"))
        return root + std::string(ref);
    const std::size_t dir = path.rfind('/');
    return root + path.substr(0, dir + 1) + std::string(ref);
}

bool parse_device_description(std::string_view xml, std::string_view location, Screen& out) {
    out.kind = ScreenKind::Dlna;
    out.name = xml_text(xml, "friendlyName");
    out.model = xml_text(xml, "modelName");
    out.id = xml_text(xml, "UDN");
    std::string base = xml_text(xml, "URLBase");
    if (base.empty())
        base = std::string(location);
    // Find the AVTransport service and its control URL. Each service block
    // ends at a closing </service> (any prefix); look inside one block at a time.
    out.control_url.clear();
    std::size_t blk = 0, p = 0;
    while ((p = xml.find("service>", p)) != std::string_view::npos) {
        const std::size_t lt = xml.rfind('<', p);
        const bool closing = lt != std::string_view::npos && lt + 1 < xml.size() && xml[lt + 1] == '/' &&
                             (p == lt + 2 || xml[p - 1] == ':');
        p += 8;
        if (!closing)
            continue;
        const std::string type = xml_text(xml, "serviceType", blk, lt);
        if (type.find(":service:AVTransport:") != std::string::npos) {
            const std::string ctl = xml_text(xml, "controlURL", blk, lt);
            if (!ctl.empty())
                out.control_url = join_url(base, ctl);
            break;
        }
        blk = p;
    }
    std::string host, path;
    if (!split_url(location, host, out.port, path))
        return false;
    out.address = host;
    if (out.id.empty())
        out.id = "dlna:" + out.address;
    if (out.name.empty())
        out.name = out.model.empty() ? "TV at " + out.address : out.model;
    return !out.control_url.empty();
}

// --- mDNS ---------------------------------------------------------------------

std::vector<std::uint8_t> mdns_query(std::string_view service) {
    std::vector<std::uint8_t> q = {0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0}; // id 0, one question
    std::size_t start = 0;
    while (start < service.size()) {
        std::size_t dot = service.find('.', start);
        if (dot == std::string_view::npos)
            dot = service.size();
        q.push_back(static_cast<std::uint8_t>(dot - start));
        q.insert(q.end(), service.begin() + static_cast<std::ptrdiff_t>(start),
                 service.begin() + static_cast<std::ptrdiff_t>(dot));
        start = dot + 1;
    }
    q.push_back(0);
    q.insert(q.end(), {0x00, 0x0C, 0x80, 0x01}); // PTR, class IN with the unicast-response bit
    return q;
}

namespace {

struct Rd {
    std::span<const std::uint8_t> b;
    bool ok = true;
    std::uint16_t u16(std::size_t at) {
        if (at + 2 > b.size()) {
            ok = false;
            return 0;
        }
        return static_cast<std::uint16_t>((b[at] << 8) | b[at + 1]);
    }
    /// Reads a (possibly compressed) name at `at`; returns where it ends.
    std::size_t name(std::size_t at, std::string& out) {
        out.clear();
        std::size_t end = 0;
        bool jumped = false;
        for (int hops = 0; hops < 32; ++hops) {
            if (at >= b.size()) {
                ok = false;
                return b.size();
            }
            const std::uint8_t len = b[at];
            if (len == 0) {
                if (!jumped)
                    end = at + 1;
                return end;
            }
            if ((len & 0xC0) == 0xC0) {
                if (at + 1 >= b.size()) {
                    ok = false;
                    return b.size();
                }
                if (!jumped)
                    end = at + 2;
                jumped = true;
                at = static_cast<std::size_t>(((len & 0x3F) << 8) | b[at + 1]);
                continue;
            }
            if (at + 1 + len > b.size()) {
                ok = false;
                return b.size();
            }
            if (!out.empty())
                out += '.';
            out.append(reinterpret_cast<const char*>(b.data() + at + 1), len);
            at += 1 + std::size_t(len);
        }
        ok = false;
        return b.size();
    }
};

bool same_name(std::string_view a, std::string_view b) { return lower(a) == lower(b); }

} // namespace

std::vector<MdnsService> parse_mdns(std::span<const std::uint8_t> packet, std::string_view sender,
                                    std::string_view service) {
    std::vector<MdnsService> out;
    Rd r{packet};
    if (packet.size() < 12)
        return out;
    const std::uint16_t flags = r.u16(2);
    if (!(flags & 0x8000)) // not a response
        return out;
    const std::size_t qd = r.u16(4);
    const std::size_t rr = std::size_t(r.u16(6)) + r.u16(8) + r.u16(10);
    std::size_t at = 12;
    std::string nm;
    for (std::size_t i = 0; i < qd && r.ok; ++i)
        at = r.name(at, nm) + 4;

    std::vector<std::string> instances;
    std::map<std::string, std::pair<std::string, std::uint16_t>> srv;
    std::map<std::string, std::map<std::string, std::string>> txt;
    std::map<std::string, std::string> addr;
    for (std::size_t i = 0; i < rr && r.ok && at < packet.size(); ++i) {
        at = r.name(at, nm);
        const std::uint16_t type = r.u16(at);
        const std::size_t len = r.u16(at + 8);
        const std::size_t data = at + 10;
        if (!r.ok || data + len > packet.size())
            break;
        if (type == 12 && same_name(nm, service)) { // PTR
            std::string inst;
            r.name(data, inst);
            if (std::find(instances.begin(), instances.end(), inst) == instances.end())
                instances.push_back(inst);
        } else if (type == 33 && len >= 7) { // SRV
            std::string target;
            r.name(data + 6, target);
            srv[lower(nm)] = {target, r.u16(data + 4)};
        } else if (type == 16) { // TXT
            auto& kv = txt[lower(nm)];
            std::size_t p = data;
            while (p < data + len) {
                const std::size_t l = packet[p];
                if (p + 1 + l > data + len)
                    break;
                const std::string s(reinterpret_cast<const char*>(packet.data() + p + 1), l);
                if (const std::size_t eq = s.find('='); eq != std::string::npos)
                    kv[lower(s.substr(0, eq))] = s.substr(eq + 1);
                p += 1 + l;
            }
        } else if (type == 1 && len == 4) { // A
            char ip[INET_ADDRSTRLEN];
            ::inet_ntop(AF_INET, packet.data() + data, ip, sizeof ip);
            addr[lower(nm)] = ip;
        }
        at = data + len;
    }
    for (const std::string& inst : instances) {
        MdnsService s;
        s.instance = inst;
        if (auto it = srv.find(lower(inst)); it != srv.end()) {
            s.host = it->second.first;
            s.port = it->second.second;
        }
        if (auto it = txt.find(lower(inst)); it != txt.end())
            s.txt = it->second;
        if (auto it = addr.find(lower(s.host)); it != addr.end())
            s.address = it->second;
        else
            s.address = std::string(sender);
        if (s.port == 0)
            s.port = 8009;
        out.push_back(std::move(s));
    }
    return out;
}

Screen screen_from_mdns(const MdnsService& s) {
    Screen sc;
    sc.kind = ScreenKind::Chromecast;
    sc.address = s.address;
    sc.port = s.port;
    auto get = [&](const char* k) {
        auto it = s.txt.find(k);
        return it == s.txt.end() ? std::string() : it->second;
    };
    sc.name = get("fn");
    sc.model = get("md");
    sc.id = get("id");
    if (sc.id.empty())
        sc.id = s.instance;
    sc.id = "cast:" + sc.id;
    if (sc.name.empty()) {
        sc.name = s.instance;
        if (const std::size_t dot = sc.name.find("._googlecast"); dot != std::string::npos)
            sc.name.resize(dot);
    }
    return sc;
}

// --- HTTP client ------------------------------------------------------------------

namespace {

int connect_to(const std::string& host, std::uint16_t port, int timeout_ms, std::string* error) {
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* res = nullptr;
    if (::getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res) != 0 || !res) {
        if (error)
            *error = "cannot resolve " + host;
        return -1;
    }
    const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    int r = fd < 0 ? -1 : ::connect(fd, res->ai_addr, res->ai_addrlen);
    ::freeaddrinfo(res);
    if (fd < 0)
        return -1;
    if (r < 0 && errno == EINPROGRESS) {
        pollfd p{fd, POLLOUT, 0};
        if (::poll(&p, 1, timeout_ms) == 1) {
            int err = 0;
            socklen_t l = sizeof err;
            ::getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &l);
            r = err == 0 ? 0 : -1;
            errno = err;
        } else {
            errno = ETIMEDOUT;
        }
    }
    if (r < 0) {
        if (error)
            *error = "cannot reach " + host + ":" + std::to_string(port) + " (" + std::strerror(errno) + ")";
        ::close(fd);
        return -1;
    }
    ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) & ~O_NONBLOCK);
    return fd;
}

} // namespace

bool http_request(const std::string& host, std::uint16_t port, const std::string& method,
                  const std::string& path, const std::string& extra_headers, const std::string& body,
                  HttpResult& out, int timeout_ms, std::string* error) {
    out = {};
    const int fd = connect_to(host, port, timeout_ms, error);
    if (fd < 0)
        return false;
    std::string req = method + " " + path + " HTTP/1.1\r\nHost: " + host + ":" + std::to_string(port) +
                      "\r\nUser-Agent: PlayPlayOS/0 UPnP/1.0\r\nConnection: close\r\n" + extra_headers;
    if (!body.empty() || method == "POST")
        req += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    req += "\r\n" + body;
    std::size_t sent = 0;
    while (sent < req.size()) {
        const ssize_t w = ::send(fd, req.data() + sent, req.size() - sent, MSG_NOSIGNAL);
        if (w <= 0) {
            ::close(fd);
            if (error)
                *error = "send failed";
            return false;
        }
        sent += std::size_t(w);
    }
    std::string resp;
    char buf[4096];
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (resp.size() < (4u << 20)) {
        const int left = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                              deadline - std::chrono::steady_clock::now())
                                              .count());
        if (left <= 0)
            break;
        pollfd p{fd, POLLIN, 0};
        if (::poll(&p, 1, left) <= 0)
            break;
        const ssize_t r = ::recv(fd, buf, sizeof buf, 0);
        if (r <= 0)
            break;
        resp.append(buf, std::size_t(r));
        // Stop once a Content-Length body is complete (some devices keep the socket open).
        const std::size_t he = resp.find("\r\n\r\n");
        if (he != std::string::npos) {
            const std::string h = lower(resp.substr(0, he));
            const std::size_t cl = h.find("content-length:");
            if (cl != std::string::npos &&
                resp.size() >= he + 4 + std::strtoul(h.c_str() + cl + 15, nullptr, 10))
                break;
        }
    }
    ::close(fd);
    const std::size_t he = resp.find("\r\n\r\n");
    if (resp.size() < 12 || he == std::string::npos) {
        if (error)
            *error = "no answer from " + host;
        return false;
    }
    out.status = std::atoi(resp.c_str() + 9);
    out.headers = resp.substr(0, he);
    out.body = resp.substr(he + 4);
    if (lower(out.headers).find("transfer-encoding: chunked") != std::string::npos) {
        std::string plain;
        std::size_t p = 0;
        while (p < out.body.size()) {
            const std::size_t e = out.body.find("\r\n", p);
            if (e == std::string::npos)
                break;
            const std::size_t n = std::strtoul(out.body.c_str() + p, nullptr, 16);
            if (n == 0 || e + 2 + n > out.body.size())
                break;
            plain.append(out.body, e + 2, n);
            p = e + 2 + n + 2;
        }
        out.body = plain;
    }
    return true;
}

// --- the scanner ---------------------------------------------------------------------

Discovery::~Discovery() { stop(); }

void Discovery::start() {
    if (th_.joinable())
        return;
    stop_ = false;
    th_ = std::thread([this] { playplay::core::set_thread_tier(playplay::core::Tier::Ui); run(); });
}

void Discovery::stop() {
    {
        std::lock_guard<std::mutex> l(m_);
        stop_ = true;
        wake_ = true;
    }
    cv_.notify_all();
    if (th_.joinable())
        th_.join();
}

void Discovery::scan_now() {
    {
        std::lock_guard<std::mutex> l(m_);
        wake_ = true;
    }
    cv_.notify_all();
}

std::vector<Screen> Discovery::screens() const {
    std::lock_guard<std::mutex> l(m_);
    std::vector<Screen> v;
    for (const auto& [id, s] : seen_)
        v.push_back(s.s);
    std::sort(v.begin(), v.end(), [](const Screen& a, const Screen& b) {
        return lower(a.name) < lower(b.name);
    });
    return v;
}

void Discovery::add(const Screen& s) {
    std::lock_guard<std::mutex> l(m_);
    seen_[s.id] = {s, scans_, true};
}

void Discovery::run() {
    while (!stop_) {
        scan_once();
        std::unique_lock<std::mutex> l(m_);
        cv_.wait_for(l, std::chrono::seconds(opt_.every_s), [&] { return wake_ || stop_.load(); });
        wake_ = false;
    }
}

void Discovery::scan_once() {
    scanning_ = true;
    const std::uint64_t scan = ++scans_;
    const int ssdp = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    const int mdns = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    std::set<std::string> locations;
    std::vector<Screen> casts;
    if (ssdp >= 0 && mdns >= 0) {
        const unsigned char ttl = 2;
        ::setsockopt(ssdp, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof ttl);
        ::setsockopt(mdns, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof ttl);
        sockaddr_in sa{};
        sa.sin_family = AF_INET;
        sa.sin_port = htons(opt_.ssdp_port);
        ::inet_pton(AF_INET, opt_.ssdp_addr.c_str(), &sa.sin_addr);
        const std::string search = "M-SEARCH * HTTP/1.1\r\nHOST: " + opt_.ssdp_addr + ":" +
                                   std::to_string(opt_.ssdp_port) +
                                   "\r\nMAN: \"ssdp:discover\"\r\nMX: 2\r\n"
                                   "ST: urn:schemas-upnp-org:device:MediaRenderer:1\r\n"
                                   "USER-AGENT: Linux UPnP/1.1 PlayPlayOS/0\r\n\r\n";
        sockaddr_in ma{};
        ma.sin_family = AF_INET;
        ma.sin_port = htons(opt_.mdns_port);
        ::inet_pton(AF_INET, opt_.mdns_addr.c_str(), &ma.sin_addr);
        const std::vector<std::uint8_t> q = mdns_query();
        for (int i = 0; i < 2; ++i) { // UDP may drop one
            ::sendto(ssdp, search.data(), search.size(), 0, reinterpret_cast<sockaddr*>(&sa), sizeof sa);
            ::sendto(mdns, q.data(), q.size(), 0, reinterpret_cast<sockaddr*>(&ma), sizeof ma);
        }
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(opt_.listen_ms);
        std::vector<std::uint8_t> buf(9000);
        while (!stop_) {
            const int left = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                                  end - std::chrono::steady_clock::now())
                                                  .count());
            if (left <= 0)
                break;
            pollfd p[2] = {{ssdp, POLLIN, 0}, {mdns, POLLIN, 0}};
            if (::poll(p, 2, left) <= 0)
                continue;
            for (int k = 0; k < 2; ++k) {
                if (!(p[k].revents & POLLIN))
                    continue;
                sockaddr_in from{};
                socklen_t fl = sizeof from;
                const ssize_t n = ::recvfrom(p[k].fd, buf.data(), buf.size(), 0,
                                             reinterpret_cast<sockaddr*>(&from), &fl);
                if (n <= 0)
                    continue;
                char ip[INET_ADDRSTRLEN];
                ::inet_ntop(AF_INET, &from.sin_addr, ip, sizeof ip);
                if (k == 0) {
                    SsdpReply r;
                    if (parse_ssdp(std::string_view(reinterpret_cast<const char*>(buf.data()), std::size_t(n)), r))
                        locations.insert(r.location);
                } else {
                    for (const MdnsService& s : parse_mdns(std::span(buf.data(), std::size_t(n)), ip))
                        casts.push_back(screen_from_mdns(s));
                }
            }
        }
    }
    if (ssdp >= 0)
        ::close(ssdp);
    if (mdns >= 0)
        ::close(mdns);

    std::vector<Screen> found = casts;
    for (const std::string& loc : locations) {
        bool have = false;
        {
            std::lock_guard<std::mutex> l(m_);
            if (auto it = described_.find(loc); it != described_.end()) {
                have = true;
                if (!it->second.id.empty())
                    found.push_back(it->second);
            }
        }
        if (have)
            continue;
        std::string host, path;
        std::uint16_t port = 0;
        HttpResult res;
        Screen s;
        if (split_url(loc, host, port, path) && http_request(host, port, "GET", path, "", "", res, 3000) &&
            res.status == 200 && parse_device_description(res.body, loc, s)) {
            found.push_back(s);
            std::lock_guard<std::mutex> l(m_);
            described_[loc] = s;
        } else {
            std::lock_guard<std::mutex> l(m_);
            described_[loc] = Screen{}; // not a player; don't ask it again
        }
    }

    std::lock_guard<std::mutex> l(m_);
    for (const Screen& s : found)
        seen_[s.id] = {s, scan, false};
    for (auto it = seen_.begin(); it != seen_.end();) {
        if (!it->second.manual && scan - it->second.last_scan >= std::uint64_t(opt_.forget_after))
            it = seen_.erase(it);
        else
            ++it;
    }
    scanning_ = false;
}

} // namespace playplay::cast
