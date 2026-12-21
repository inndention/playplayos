// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The beacon, the join code and folder sync. See connect.hpp.
#include "playplay/mesh/connect.hpp"

#include "playplay/edit/json.hpp"

#include <arpa/inet.h>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <map>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace fs = std::filesystem;

namespace playplay::mesh {

namespace {

std::int64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

void set_error(std::string* e, std::string msg) {
    if (e)
        *e = std::move(msg);
}

struct Fd {
    int fd = -1;
    explicit Fd(int f) : fd(f) {}
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    ~Fd() {
        if (fd >= 0)
            ::close(fd);
    }
};

std::string clip(std::string s, std::size_t n) {
    if (s.size() > n)
        s.resize(n);
    return s;
}

bool is_http(std::string_view u) { return u.rfind("http://", 0) == 0 || u.rfind("https://", 0) == 0; }

} // namespace

// --- beacon ------------------------------------------------------------------------

std::string beacon_packet(const Beacon& b) {
    json::Value v = json::Value::object();
    v["pp"] = "beacon";
    v["v"] = 1;
    v["id"] = clip(b.id, 64);
    v["name"] = clip(b.name, 64);
    v["port"] = b.port;
    v["ver"] = clip(b.version, 32);
    v["mesh"] = b.on_mesh;
    return json::dump(v);
}

std::optional<Beacon> parse_beacon(std::string_view packet) {
    if (packet.size() > 512)
        return std::nullopt;
    auto v = json::parse(packet);
    if (!v || !v->is_object() || (*v)["pp"].str() != "beacon" || (*v)["v"].as_int() != 1)
        return std::nullopt;
    Beacon b;
    b.id = clip((*v)["id"].str(), 64);
    b.name = clip((*v)["name"].str(), 64);
    b.version = clip((*v)["ver"].str(), 32);
    b.on_mesh = (*v)["mesh"].as_bool();
    const auto port = (*v)["port"].as_int();
    if (b.id.empty() || port < 1 || port > 65535)
        return std::nullopt;
    b.port = static_cast<int>(port);
    // Names and ids are shown on screen: keep them to printable text.
    for (auto* s : {&b.id, &b.name, &b.version})
        for (char& c : *s)
            if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f)
                c = ' ';
    return b;
}

bool send_beacon(const Beacon& b, int port, const std::string& to, std::string* error) {
    Fd s(::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0));
    if (s.fd < 0) {
        set_error(error, std::string("socket: ") + std::strerror(errno));
        return false;
    }
    int on = 1;
    ::setsockopt(s.fd, SOL_SOCKET, SO_BROADCAST, &on, sizeof on);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(static_cast<std::uint16_t>(port));
    if (::inet_pton(AF_INET, to.c_str(), &a.sin_addr) != 1) {
        set_error(error, "not an IPv4 address: " + to);
        return false;
    }
    const std::string pkt = beacon_packet(b);
    if (::sendto(s.fd, pkt.data(), pkt.size(), 0, reinterpret_cast<sockaddr*>(&a), sizeof a) < 0) {
        set_error(error, std::string("send: ") + std::strerror(errno));
        return false;
    }
    return true;
}

std::vector<Nearby> listen_beacons(int ms, const std::string& skip_id, int port, const std::atomic<bool>* stop,
                                   std::string* error) {
    std::vector<Nearby> out;
    Fd s(::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0));
    if (s.fd < 0) {
        set_error(error, std::string("socket: ") + std::strerror(errno));
        return out;
    }
    int on = 1;
    ::setsockopt(s.fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
#ifdef SO_REUSEPORT
    ::setsockopt(s.fd, SOL_SOCKET, SO_REUSEPORT, &on, sizeof on);
#endif
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(static_cast<std::uint16_t>(port));
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (::bind(s.fd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) {
        set_error(error, std::string("bind: ") + std::strerror(errno));
        return out;
    }
    std::map<std::string, Nearby> seen;
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    for (;;) {
        if (stop && stop->load())
            break;
        const auto left =
            std::chrono::duration_cast<std::chrono::milliseconds>(end - std::chrono::steady_clock::now()).count();
        if (left <= 0)
            break;
        pollfd p{s.fd, POLLIN, 0};
        const int r = ::poll(&p, 1, static_cast<int>(std::min<long long>(left, 250)));
        if (r < 0 && errno != EINTR)
            break;
        if (r <= 0)
            continue;
        char buf[600];
        sockaddr_in from{};
        socklen_t fl = sizeof from;
        const auto n = ::recvfrom(s.fd, buf, sizeof buf, 0, reinterpret_cast<sockaddr*>(&from), &fl);
        if (n <= 0)
            continue;
        auto b = parse_beacon(std::string_view(buf, static_cast<std::size_t>(n)));
        if (!b || b->id == skip_id)
            continue;
        char ip[INET_ADDRSTRLEN] = {};
        ::inet_ntop(AF_INET, &from.sin_addr, ip, sizeof ip);
        const std::string id = b->id;
        Nearby nb;
        nb.beacon = std::move(*b);
        nb.address = ip;
        nb.seen_ms = now_ms();
        seen[id] = std::move(nb);
    }
    for (auto& [id, nb] : seen)
        out.push_back(std::move(nb));
    return out;
}

// --- base64url and the join code ---------------------------------------------------

std::string base64url(std::string_view bytes) {
    static const char* k = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string out;
    out.reserve((bytes.size() + 2) / 3 * 4);
    std::size_t i = 0;
    for (; i + 2 < bytes.size(); i += 3) {
        const unsigned n = (unsigned(static_cast<unsigned char>(bytes[i])) << 16) |
                           (unsigned(static_cast<unsigned char>(bytes[i + 1])) << 8) |
                           unsigned(static_cast<unsigned char>(bytes[i + 2]));
        out += k[(n >> 18) & 63];
        out += k[(n >> 12) & 63];
        out += k[(n >> 6) & 63];
        out += k[n & 63];
    }
    const std::size_t rest = bytes.size() - i;
    if (rest == 1) {
        const unsigned n = unsigned(static_cast<unsigned char>(bytes[i])) << 16;
        out += k[(n >> 18) & 63];
        out += k[(n >> 12) & 63];
    } else if (rest == 2) {
        const unsigned n = (unsigned(static_cast<unsigned char>(bytes[i])) << 16) |
                           (unsigned(static_cast<unsigned char>(bytes[i + 1])) << 8);
        out += k[(n >> 18) & 63];
        out += k[(n >> 12) & 63];
        out += k[(n >> 6) & 63];
    }
    return out;
}

std::optional<std::string> unbase64url(std::string_view text) {
    auto val = [](char c) -> int {
        if (c >= 'A' && c <= 'Z')
            return c - 'A';
        if (c >= 'a' && c <= 'z')
            return c - 'a' + 26;
        if (c >= '0' && c <= '9')
            return c - '0' + 52;
        if (c == '-' || c == '+')
            return 62;
        if (c == '_' || c == '/')
            return 63;
        return -1;
    };
    while (!text.empty() && text.back() == '=')
        text.remove_suffix(1);
    if (text.size() % 4 == 1)
        return std::nullopt;
    std::string out;
    unsigned acc = 0;
    int bits = 0;
    for (char c : text) {
        const int v = val(c);
        if (v < 0)
            return std::nullopt;
        acc = (acc << 6) | unsigned(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out += static_cast<char>((acc >> bits) & 0xff);
        }
    }
    return out;
}

std::string make_join_code(const JoinCode& j) {
    if (j.token.empty())
        return {};
    json::Value v = json::Value::object();
    v["b"] = j.bridge;
    v["h"] = j.hub;
    v["t"] = j.token;
    return "PPMESH1-" + base64url(json::dump(v));
}

std::optional<JoinCode> read_join_code(std::string_view code, std::string* error) {
    while (!code.empty() && std::isspace(static_cast<unsigned char>(code.front())))
        code.remove_prefix(1);
    while (!code.empty() && std::isspace(static_cast<unsigned char>(code.back())))
        code.remove_suffix(1);
    constexpr std::string_view head = "PPMESH1-";
    if (code.substr(0, head.size()) != head) {
        set_error(error, "That isn't a mesh join code (it starts with PPMESH1-)");
        return std::nullopt;
    }
    auto raw = unbase64url(code.substr(head.size()));
    auto v = raw ? json::parse(*raw) : std::nullopt;
    if (!v || !v->is_object()) {
        set_error(error, "The join code is damaged; copy it again");
        return std::nullopt;
    }
    JoinCode j{(*v)["b"].str(), (*v)["h"].str(), (*v)["t"].str()};
    if (j.token.empty()) {
        set_error(error, "The join code holds no mesh token");
        return std::nullopt;
    }
    if (j.bridge.empty() && j.hub.empty()) {
        set_error(error, "The join code names no bridge or hub");
        return std::nullopt;
    }
    for (const auto* u : {&j.bridge, &j.hub})
        if (!u->empty() && !is_http(*u)) {
            set_error(error, "The join code's addresses must start with http:// or https://");
            return std::nullopt;
        }
    for (char c : j.token)
        if (static_cast<unsigned char>(c) < 0x21 || c == 0x7f) {
            set_error(error, "The join code's token has spaces or control characters");
            return std::nullopt;
        }
    return j;
}

// --- sync --------------------------------------------------------------------------

namespace {

/// A rel path from the other node, made a safe "a/b/c" or empty.
std::string clean_rel(std::string rel) {
    for (char& c : rel)
        if (c == '\\')
            c = '/';
    if (rel.empty() || rel.front() == '/' || rel.find(':') != std::string::npos)
        return {};
    std::string out;
    std::size_t i = 0;
    while (i <= rel.size()) {
        const std::size_t j = std::min(rel.find('/', i), rel.size());
        const std::string part = rel.substr(i, j - i);
        if (part.empty() || part == "." || part == ".." || part.front() == '.')
            return {};
        for (char c : part)
            if (static_cast<unsigned char>(c) < 0x20)
                return {};
        if (!out.empty())
            out += '/';
        out += part;
        i = j + 1;
    }
    return out;
}

std::string lower_ext(const std::string& name) {
    const auto dot = name.rfind('.');
    if (dot == std::string::npos || dot + 1 == name.size())
        return {};
    std::string e = name.substr(dot + 1);
    for (char& c : e)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return e;
}

/// Makes `local` (and the folders above it that are missing) after checking
/// that its nearest existing folder is inside a writable share.
std::optional<std::string> make_local_dir(const std::string& local, const Shares& shares, std::string* error) {
    fs::path p = fs::path(local).lexically_normal();
    for (const auto& part : p)
        if (part == "..") {
            set_error(error, "the local folder may not hold ..");
            return std::nullopt;
        }
    std::error_code ec;
    fs::path have = p;
    std::vector<fs::path> missing;
    while (!have.empty() && !fs::exists(fs::symlink_status(have, ec))) {
        missing.push_back(have.filename());
        if (have == have.parent_path())
            break;
        have = have.parent_path();
    }
    auto real = shares.resolve(have.string(), true);
    if (!real || !fs::is_directory(*real, ec)) {
        set_error(error, "the local folder isn't inside a writable share");
        return std::nullopt;
    }
    fs::path out(*real);
    for (auto it = missing.rbegin(); it != missing.rend(); ++it)
        out /= *it;
    fs::create_directories(out, ec);
    if (ec) {
        set_error(error, "couldn't make the local folder: " + ec.message());
        return std::nullopt;
    }
    return out.string();
}

} // namespace

SyncResult sync_once(const SyncRule& rule, const std::string& token, const Shares& shares,
                     const std::atomic<bool>* stop) {
    SyncResult res;
    std::string err;
    auto dir = make_local_dir(rule.local, shares, &err);
    if (!dir) {
        res.error = err;
        return res;
    }
    auto listing = walk(rule.peer, token, rule.remote, &err);
    if (!listing || !listing->is_object()) {
        res.error = err.empty() ? "the other node gave no listing" : err;
        return res;
    }
    const json::Value& L = *listing;
    res.truncated = L["truncated"].as_bool();
    std::string root = L["root"].str();
    if (root.empty())
        root = rule.remote;
    const bool single = !L["isDir"].as_bool(true);
    const char sep = (root.find('\\') != std::string::npos && root.find('/') == std::string::npos) ? '\\' : '/';
    while (!root.empty() && (root.back() == '/' || root.back() == '\\'))
        root.pop_back();

    for (const auto& f : L["files"].items()) {
        if (stop && stop->load())
            break;
        ++res.seen;
        const std::string rel = clean_rel(f["rel"].str());
        if (rel.empty()) {
            ++res.failed;
            continue;
        }
        const std::string leaf = rel.substr(rel.rfind('/') == std::string::npos ? 0 : rel.rfind('/') + 1);
        if (!rule.types.empty()) {
            const std::string e = lower_ext(leaf);
            bool want = false;
            for (const auto& t : rule.types)
                want = want || t == e;
            if (!want) {
                ++res.filtered;
                continue;
            }
        }
        const auto size = static_cast<std::uint64_t>(std::max<std::int64_t>(0, f["size"].as_int()));
        std::string remote = root;
        if (!single) {
            std::string r = rel;
            if (sep == '\\')
                for (char& c : r)
                    if (c == '/')
                        c = '\\';
            remote += sep;
            remote += r;
        }

        std::error_code ec;
        const fs::path want_path = fs::path(*dir) / rel;
        fs::create_directories(want_path.parent_path(), ec);
        auto real = shares.resolve(want_path.string(), true);
        if (!real) {
            ++res.failed;
            continue;
        }
        const auto st = fs::symlink_status(*real, ec);
        if (fs::exists(st)) {
            if (!fs::is_regular_file(st)) {
                ++res.failed;
                continue;
            }
            const auto have = fs::file_size(*real, ec);
            if (!ec && have == size) {
                ++res.same;
                continue;
            }
            ++res.changed;
            if (!rule.replace)
                continue;
            // Fetch the new copy beside it first, so the old one stays until
            // the new one is whole.
            const fs::path in = fs::path(*real).parent_path() / ("." + leaf + ".incoming");
            if (!pull(rule.peer, token, remote, in.string(), {}, &err)) {
                ++res.failed;
                continue;
            }
            const Share* sh = shares.share_of(*real);
            const fs::path bin = fs::path(sh ? sh->path : *dir) / ".trash";
            fs::create_directories(bin, ec);
            const std::string old = free_name((bin / leaf).string(), "rename");
            fs::rename(*real, old, ec);
            if (ec || old.empty()) {
                fs::remove(in, ec); // our own half, never theirs
                ++res.failed;
                continue;
            }
            fs::rename(in, *real, ec);
            if (ec) {
                fs::rename(old, *real, ec); // put the old copy back
                ++res.failed;
                continue;
            }
            ++res.replaced;
            res.bytes += size;
            continue;
        }
        if (!pull(rule.peer, token, remote, *real, {}, &err)) {
            ++res.failed;
            continue;
        }
        ++res.copied;
        res.bytes += size;
        if (res.copied_files.size() < 50)
            res.copied_files.push_back(*real);
    }
    return res;
}

} // namespace playplay::mesh
