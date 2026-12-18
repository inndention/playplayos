// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The agent: tells the file mesh's bridge this peer is here, sends it an
// index of the shares when something changed, and checks in with the fleet
// hub. Unlike the Windows peers it never sends the whole index on a timer:
// a full report that changes nothing is what wears the bridge down.
#include "playplay/edit/http.hpp"
#include "playplay/mesh/mesh.hpp"

#include <arpa/inet.h>
#include <cstring>
#include <netdb.h>
#include <sys/socket.h>
#include <sys/statvfs.h>
#include <sys/utsname.h>
#include <unistd.h>

namespace playplay::mesh {

namespace {

/// The address this box would use to reach `host` (nothing is sent).
std::string local_ip_for(const std::string& host, int port) {
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    addrinfo* res = nullptr;
    if (host.empty() || ::getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res) != 0 || !res)
        return {};
    std::string ip;
    int fd = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd >= 0 && ::connect(fd, res->ai_addr, res->ai_addrlen) == 0) {
        sockaddr_in a{};
        socklen_t len = sizeof a;
        char buf[INET_ADDRSTRLEN] = {};
        if (::getsockname(fd, reinterpret_cast<sockaddr*>(&a), &len) == 0 &&
            ::inet_ntop(AF_INET, &a.sin_addr, buf, sizeof buf))
            ip = buf;
    }
    if (fd >= 0)
        ::close(fd);
    ::freeaddrinfo(res);
    return ip;
}

double free_gb(const std::string& path) {
    struct statvfs vs{};
    if (::statvfs(path.c_str(), &vs) != 0)
        return 0;
    double b = static_cast<double>(vs.f_bavail) * static_cast<double>(vs.f_frsize);
    return static_cast<double>(static_cast<long long>(b / 1e9 * 10)) / 10;
}

json::Value shares_json(const Shares& s) {
    json::Value list = json::Value::array();
    for (const auto& sh : s.list()) {
        json::Value e = json::Value::object();
        e["name"] = sh.name;
        e["path"] = sh.path;
        e["writable"] = sh.writable;
        list.push(std::move(e));
    }
    return list;
}

} // namespace

Answer send_http(const Call& c) {
    edit::http::Request r;
    r.method = c.method;
    r.url = c.url;
    r.headers = c.headers;
    r.body = c.body;
    r.timeout_ms = 10000;
    auto res = edit::http::send(r);
    return Answer{res.status, std::move(res.body), std::move(res.error)};
}

json::Value register_body(const Config& c, const Shares& s) {
    json::Value v = json::Value::object();
    v["hostname"] = c.name;
    v["machineName"] = c.name;
    std::string ip;
    if (auto u = edit::http::parse_url(c.bridge))
        ip = local_ip_for(u->host, u->port);
    v["ip"] = ip;
    v["port"] = c.port;
    auto& drives = v["drives"];
    drives = json::Value::array();
    for (const auto& sh : s.list()) {
        json::Value d = json::Value::object();
        struct statvfs vs{};
        std::int64_t size = 0, free = 0;
        if (::statvfs(sh.path.c_str(), &vs) == 0) {
            size = static_cast<std::int64_t>(vs.f_blocks) * static_cast<std::int64_t>(vs.f_frsize);
            free = static_cast<std::int64_t>(vs.f_bavail) * static_cast<std::int64_t>(vs.f_frsize);
        }
        d["letter"] = sh.path;
        d["name"] = sh.name;
        d["size"] = size;
        d["free"] = free;
        d["used"] = size - free;
        drives.push(std::move(d));
    }
    v["sharedFolders"] = shares_json(s);
    v["dropboxPath"] = c.dropbox;
    v["fullDrives"] = false;
    v["relayOnly"] = false;
    v["nodeId"] = c.node_id;
    v["elevated"] = false;
    v["platform"] = "linux";
    v["os"] = "PlayPlay OS";
    v["version"] = c.version;
    return v;
}

json::Value index_body(const std::string& agent_id, const std::vector<Entry>& e) {
    json::Value v = json::Value::object();
    v["agentId"] = agent_id;
    auto& list = v["entries"];
    list = json::Value::array();
    for (const auto& x : e) {
        json::Value o = json::Value::object();
        o["path"] = x.path;
        o["isDirectory"] = x.dir;
        o["size"] = static_cast<std::int64_t>(x.size);
        o["mtime"] = x.mtime_ms;
        list.push(std::move(o));
    }
    return v;
}

json::Value checkin_body(const Config& c, const Shares& s) {
    json::Value v = json::Value::object();
    v["standard"] = 1;
    v["host"] = c.name;
    v["nodeId"] = c.node_id;
    v["user"] = "playplay";
    v["root"] = "/";
    v["role"] = c.role;
    v["kitVersion"] = c.version;
    v["playplay"] = c.version.empty() ? json::Value(true) : json::Value(c.version);
    utsname u{};
    std::string kernel = ::uname(&u) == 0 ? std::string(u.release) : std::string();
    v["os"] = "PlayPlay OS " + c.version + (kernel.empty() ? "" : " (Linux " + kernel + ")");
    v["freeGb"] = free_gb(s.list().empty() ? std::string("/") : s.list().front().path);
    v["peer"] = "playplay-meshd";
    v["peerPort"] = c.port;
    v["station"] = false;
    v["autoUpdate"] = false; // the OS updates as a whole image, never piecemeal
    v["shares"] = shares_json(s);
    return v;
}

Agent::Agent(Config c, Sender s) : c_(resolved(std::move(c))), shares_(c_.shares), send_(std::move(s)) {}

void Agent::tick(std::int64_t now) {
    if (!c_.bridge.empty() && now >= next_announce_) {
        next_announce_ = now + c_.announce_s;
        announce();
    }
    if (!c_.bridge.empty() && !st_.agent_id.empty() && now >= next_index_) {
        next_index_ = now + c_.index_s;
        index(now);
    }
    if (!c_.hub.empty() && now >= next_checkin_) {
        next_checkin_ = now + c_.checkin_s;
        checkin(now);
    }
}

void Agent::announce() {
    Call call{"POST", c_.bridge + "/api/agent/register", json::dump(register_body(c_, shares_)),
              {{"Content-Type", "application/json"}, {"x-agent-auth", c_.token}}};
    Answer a = send_(call);
    st_.bridge_ok = a.status >= 200 && a.status < 300;
    st_.bridge_error = st_.bridge_ok ? std::string()
                       : a.status ? "the bridge answered " + std::to_string(a.status)
                                  : a.error;
    if (!st_.bridge_ok)
        return;
    std::string id = c_.node_id;
    if (auto v = json::parse(a.body))
        if (auto f = v->find("agentId"); f && f->is_string() && !f->as_string().empty())
            id = f->as_string();
    if (id != st_.agent_id) {
        // A new id (the bridge restarted): it needs the whole index again.
        st_.agent_id = id;
        last_print_.clear();
        next_index_ = 0;
    }
}

void Agent::index(std::int64_t now) {
    bool cut = false;
    auto entries = scan(shares_, c_.index_cap, &cut);
    std::string print = fingerprint(entries);
    st_.indexed = entries.size();
    if (print == last_print_)
        return;
    Call call{"POST", c_.bridge + "/api/watchdog/report", json::dump(index_body(st_.agent_id, entries)),
              {{"Content-Type", "application/json"}, {"x-agent-auth", c_.token}}};
    Answer a = send_(call);
    if (a.status >= 200 && a.status < 300) {
        last_print_ = print;
        st_.last_index = now;
    } else {
        st_.bridge_error = a.status ? "the index was refused (" + std::to_string(a.status) + ")" : a.error;
    }
}

void Agent::checkin(std::int64_t now) {
    Call call{"POST", c_.hub + "/register", json::dump(checkin_body(c_, shares_)),
              {{"Content-Type", "application/json"}}};
    Answer a = send_(call);
    st_.hub_ok = a.status >= 200 && a.status < 300;
    st_.hub_error = st_.hub_ok ? std::string() : a.status ? "the hub answered " + std::to_string(a.status) : a.error;
    if (st_.hub_ok)
        st_.last_checkin = now;
}

} // namespace playplay::mesh
