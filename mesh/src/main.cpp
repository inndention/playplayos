// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// playplay-mesh: the mesh service and its command line.
//
//   playplay-mesh serve              run the peer and the agent (the service)
//   playplay-mesh check              is the config good enough to start?
//   playplay-mesh status             how the service is doing
//   playplay-mesh nodes              the mesh's nodes, from the bridge
//   playplay-mesh browse PEER [PATH] a folder on another node
//   playplay-mesh pull PEER REMOTE LOCAL
//   playplay-mesh push PEER LOCAL REMOTE_FOLDER [--conflict rename|overwrite|skip]
//
// PEER is http://host:port. The token comes from the config file only.
#include "playplay/mesh/mesh.hpp"

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <sstream>
#include <thread>

namespace fs = std::filesystem;
using namespace playplay;

namespace {

std::atomic<bool> g_stop{false};
void on_signal(int) { g_stop = true; }

int usage() {
    std::cerr << "usage: playplay-mesh [--config FILE] serve|check|status|nodes\n"
                 "       playplay-mesh [--config FILE] browse PEER [PATH]\n"
                 "       playplay-mesh [--config FILE] pull PEER REMOTE LOCAL\n"
                 "       playplay-mesh [--config FILE] push PEER LOCAL REMOTE_FOLDER [--conflict rename|overwrite|skip]\n"
                 "PEER is http://host:port; the config is /var/lib/playplay/mesh.conf unless --config says otherwise.\n";
    return 2;
}

std::string human(std::uint64_t b) {
    char buf[32];
    if (b >= 1000000000ULL)
        std::snprintf(buf, sizeof buf, "%.2f GB", static_cast<double>(b) / 1e9);
    else if (b >= 1000000ULL)
        std::snprintf(buf, sizeof buf, "%.1f MB", static_cast<double>(b) / 1e6);
    else
        std::snprintf(buf, sizeof buf, "%llu bytes", static_cast<unsigned long long>(b));
    return buf;
}

bool write_state(const std::string& path, const json::Value& v) {
    std::error_code ec;
    fs::create_directories(fs::path(path).parent_path(), ec);
    std::string tmp = path + ".tmp";
    {
        std::ofstream f(tmp, std::ios::trunc);
        if (!f)
            return false;
        f << json::dump(v, 2) << "\n";
    }
    fs::rename(tmp, path, ec);
    return !ec;
}

json::Value state_json(const mesh::Config& c, const mesh::Agent& a, const mesh::Peer& p, std::int64_t now) {
    const auto& st = a.state();
    json::Value v = json::Value::object();
    v["name"] = c.name;
    v["nodeId"] = c.node_id;
    v["port"] = p.port();
    v["bridge"] = c.bridge; // the address only; the token never leaves the config
    v["hub"] = c.hub;
    v["bridgeOk"] = st.bridge_ok;
    v["bridgeError"] = st.bridge_error;
    v["hubOk"] = st.hub_ok;
    v["hubError"] = st.hub_error;
    v["agentId"] = st.agent_id;
    v["indexed"] = static_cast<std::int64_t>(st.indexed);
    v["lastIndex"] = st.last_index;
    v["lastCheckin"] = st.last_checkin;
    v["requests"] = static_cast<std::int64_t>(p.stats().requests.load());
    v["refused"] = static_cast<std::int64_t>(p.stats().refused.load());
    v["bytesIn"] = static_cast<std::int64_t>(p.stats().bytes_in.load());
    v["bytesOut"] = static_cast<std::int64_t>(p.stats().bytes_out.load());
    v["updated"] = now;
    auto& sh = v["shares"];
    sh = json::Value::array();
    for (const auto& s : c.shares) {
        json::Value e = json::Value::object();
        e["name"] = s.name;
        e["path"] = s.path;
        e["writable"] = s.writable;
        sh.push(std::move(e));
    }
    return v;
}

int serve(mesh::Config c) {
    c = mesh::resolved(std::move(c));
    for (const auto& why : mesh::validate(c))
        std::cerr << "playplay-mesh: " << why << "\n";
    if (!mesh::validate(c).empty())
        return 1;
    mesh::Peer peer(c);
    peer.on_arrival([](const std::string& path) {
        static std::mutex m;
        std::lock_guard lock(m);
        std::cout << "arrived: " << path << std::endl;
    });
    std::string err;
    if (!peer.start(&err)) {
        std::cerr << "playplay-mesh: " << err << "\n";
        return 1;
    }
    std::cout << "playplay-mesh: " << c.name << " shares " << c.shares.size() << " folder(s) on port " << peer.port()
              << (c.bridge.empty() ? ", no bridge set" : ", announcing to the bridge")
              << (c.hub.empty() ? ", no hub set" : ", checking in with the hub") << std::endl;
    std::signal(SIGTERM, on_signal);
    std::signal(SIGINT, on_signal);
    std::signal(SIGPIPE, SIG_IGN);
    mesh::Agent agent(c);
    std::string last_bridge, last_hub;
    while (!g_stop) {
        auto now = std::chrono::duration_cast<std::chrono::seconds>(
                       std::chrono::system_clock::now().time_since_epoch())
                       .count();
        agent.tick(now);
        const auto& st = agent.state();
        // Say when reaching the bridge or the hub starts or stops working, not every time.
        if (st.bridge_error != last_bridge) {
            std::cout << (st.bridge_error.empty() ? "bridge: reached" : "bridge: " + st.bridge_error) << std::endl;
            last_bridge = st.bridge_error;
        }
        if (st.hub_error != last_hub) {
            std::cout << (st.hub_error.empty() ? "hub: checked in" : "hub: " + st.hub_error) << std::endl;
            last_hub = st.hub_error;
        }
        if (!c.state.empty())
            write_state(c.state, state_json(c, agent, peer, now));
        for (int i = 0; i < 10 && !g_stop; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    peer.stop();
    return 0;
}

bool show_progress(std::uint64_t done, std::uint64_t total) {
    if (total)
        std::fprintf(stderr, "\r%s of %s (%d%%)   ", human(done).c_str(), human(total).c_str(),
                     static_cast<int>(done * 100 / total));
    else
        std::fprintf(stderr, "\r%s   ", human(done).c_str());
    return true;
}

} // namespace

int main(int argc, char** argv) {
    std::string config = "/var/lib/playplay/mesh.conf";
    if (const char* e = std::getenv("PLAYPLAY_MESH_CONFIG"))
        config = e;
    std::vector<std::string> args;
    std::string conflict = "rename";
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--config" && i + 1 < argc)
            config = argv[++i];
        else if (a == "--conflict" && i + 1 < argc)
            conflict = argv[++i];
        else if (a == "-h" || a == "--help")
            return usage(), 0;
        else
            args.push_back(a);
    }
    if (args.empty())
        return usage();
    const std::string& cmd = args[0];

    std::string err;
    auto c = mesh::load_config(config, &err);
    if (!c) {
        std::cerr << "playplay-mesh: " << err << "\n";
        return 1;
    }
    if (cmd == "serve")
        return serve(*c);
    if (cmd == "check") {
        auto why = mesh::validate(mesh::resolved(*c));
        for (const auto& w : why)
            std::cout << "- " << w << "\n";
        if (why.empty())
            std::cout << "The mesh config is ready.\n";
        return why.empty() ? 0 : 1;
    }
    if (cmd == "status") {
        auto r = mesh::resolved(*c);
        std::ifstream f(r.state.empty() ? "/run/playplay-mesh/state.json" : r.state);
        std::stringstream ss;
        ss << f.rdbuf();
        auto v = json::parse(ss.str());
        if (!v) {
            std::cout << "The mesh service isn't running.\n";
            return 1;
        }
        std::cout << json::dump(*v, 2) << "\n";
        return 0;
    }
    if (cmd == "nodes") {
        if (c->bridge.empty()) {
            std::cerr << "playplay-mesh: no bridge in the config\n";
            return 1;
        }
        auto v = mesh::nodes(c->bridge, c->token, &err);
        if (!v) {
            std::cerr << "playplay-mesh: " << err << "\n";
            return 1;
        }
        std::cout << json::dump(*v, 2) << "\n";
        return 0;
    }
    if (cmd == "browse" && args.size() >= 2) {
        auto v = mesh::browse(args[1], c->token, args.size() > 2 ? args[2] : "", &err);
        if (!v) {
            std::cerr << "playplay-mesh: " << err << "\n";
            return 1;
        }
        std::cout << (*v)["currentPath"].as_string() << "\n";
        for (const auto& it : (*v)["items"].items())
            std::cout << (it["isDirectory"].as_bool() ? "  [folder] " : "  ") << it["name"].as_string()
                      << (it["isDirectory"].as_bool()
                              ? std::string()
                              : "  " + human(static_cast<std::uint64_t>(it["size"].as_int())))
                      << "\n";
        return 0;
    }
    if (cmd == "pull" && args.size() == 4) {
        bool ok = mesh::pull(args[1], c->token, args[2], args[3], show_progress, &err);
        std::fprintf(stderr, "\n");
        if (!ok) {
            std::cerr << "playplay-mesh: " << err << "\n";
            return 1;
        }
        std::cout << args[3] << "\n";
        return 0;
    }
    if (cmd == "push" && args.size() == 4) {
        auto where = mesh::push(args[1], c->token, args[2], args[3], conflict, show_progress, &err);
        std::fprintf(stderr, "\n");
        if (!where) {
            std::cerr << "playplay-mesh: " << err << "\n";
            return 1;
        }
        std::cout << (where->empty() ? "Skipped: a file with that name is already there." : *where) << "\n";
        return 0;
    }
    return usage();
}
