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
//   playplay-mesh nearby             PlayPlay boxes saying hello on this network
//   playplay-mesh code               the join code for this mesh (as secret as the token)
//   playplay-mesh sync               run every sync rule once now
//
// PEER is http://host:port. The token comes from the config file only.
#include "playplay/mesh/connect.hpp"
#include "playplay/core/tiers.hpp"
#include "playplay/mesh/mesh.hpp"

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>
#include <sstream>
#include <thread>

namespace fs = std::filesystem;
using namespace playplay;

namespace {

std::atomic<bool> g_stop{false};
void on_signal(int) { g_stop = true; }

int usage() {
    std::cerr << "usage: playplay-mesh [--config FILE] serve|check|status|nodes|nearby|code|sync\n"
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

json::Value sync_json(const mesh::SyncRule& r, const mesh::SyncResult& x, std::int64_t last, std::int64_t next) {
    json::Value e = json::Value::object();
    e["name"] = r.name;
    e["peer"] = r.peer;
    e["remote"] = r.remote;
    e["local"] = r.local;
    e["every"] = r.every_s;
    e["changed"] = r.replace ? "replace" : "keep";
    e["lastRun"] = last;
    e["nextRun"] = next;
    e["seen"] = static_cast<std::int64_t>(x.seen);
    e["copied"] = static_cast<std::int64_t>(x.copied);
    e["same"] = static_cast<std::int64_t>(x.same);
    e["changedFiles"] = static_cast<std::int64_t>(x.changed);
    e["replaced"] = static_cast<std::int64_t>(x.replaced);
    e["failed"] = static_cast<std::int64_t>(x.failed);
    e["filtered"] = static_cast<std::int64_t>(x.filtered);
    e["bytes"] = static_cast<std::int64_t>(x.bytes);
    e["truncated"] = x.truncated;
    e["error"] = x.error;
    auto& files = e["copiedFiles"];
    files = json::Value::array();
    for (const auto& f : x.copied_files)
        files.push(f);
    return e;
}

/// The beacon and the sync timers, beside the peer and the agent.
class Connect {
  public:
    explicit Connect(const mesh::Config& c) : c_(c) {
        for (const auto& r : c_.syncs)
            runs_.push_back({r, {}, 0, 0});
        if (!c_.state.empty())
            trigger_ = (fs::path(c_.state).parent_path() / "sync-now").string();
        if (c_.beacon)
            beacon_ = std::thread([this] { playplay::core::set_thread_tier(playplay::core::Tier::Background); beacon_loop(); });
        if (!runs_.empty())
            sync_ = std::thread([this] { playplay::core::set_thread_tier(playplay::core::Tier::Background); sync_loop(); });
    }
    Connect(const Connect&) = delete;
    Connect& operator=(const Connect&) = delete;
    ~Connect() {
        stop_ = true;
        if (beacon_.joinable())
            beacon_.join();
        if (sync_.joinable())
            sync_.join();
    }

    void fill(json::Value& v) {
        std::lock_guard lock(m_);
        v["beacon"] = c_.beacon;
        auto& nb = v["nearby"];
        nb = json::Value::array();
        for (const auto& [id, n] : nearby_) {
            json::Value e = json::Value::object();
            e["id"] = n.beacon.id;
            e["name"] = n.beacon.name;
            e["url"] = n.url();
            e["version"] = n.beacon.version;
            e["onMesh"] = n.beacon.on_mesh;
            e["seen"] = n.seen_ms;
            nb.push(std::move(e));
        }
        auto& sy = v["syncs"];
        sy = json::Value::array();
        for (const auto& r : runs_)
            sy.push(sync_json(r.rule, r.last, r.last_run, r.next_run));
    }

  private:
    struct Run {
        mesh::SyncRule rule;
        mesh::SyncResult last;
        std::int64_t last_run, next_run;
    };

    static std::int64_t now_s() {
        return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
            .count();
    }

    void beacon_loop() {
        mesh::Beacon b{c_.node_id, c_.name, c_.port, c_.version, !c_.token.empty()};
        auto next = std::chrono::steady_clock::now();
        bool told = false;
        while (!stop_) {
            if (std::chrono::steady_clock::now() >= next) {
                std::string err;
                if (!mesh::send_beacon(b, c_.beacon_port, "255.255.255.255", &err) && !told) {
                    std::cout << "beacon: " << err << std::endl;
                    told = true;
                }
                next = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            }
            auto seen = mesh::listen_beacons(1000, c_.node_id, c_.beacon_port, &stop_);
            const auto cut = now_s() * 1000 - 30000;
            std::lock_guard lock(m_);
            for (auto& n : seen) {
                const std::string id = n.beacon.id;
                nearby_[id] = std::move(n);
            }
            for (auto it = nearby_.begin(); it != nearby_.end();)
                it = it->second.seen_ms < cut ? nearby_.erase(it) : std::next(it);
        }
    }

    void sync_loop() {
        const mesh::Shares shares(c_.shares);
        {
            std::lock_guard lock(m_);
            const auto t = now_s() + 10; // let the network come up first
            for (auto& r : runs_)
                r.next_run = t;
        }
        while (!stop_) {
            bool all = false;
            std::error_code ec;
            if (!trigger_.empty() && fs::exists(trigger_, ec)) {
                fs::remove(trigger_, ec); // the console's request file, not media
                all = true;
            }
            for (std::size_t i = 0; i < runs_.size() && !stop_; ++i) {
                mesh::SyncRule rule;
                {
                    std::lock_guard lock(m_);
                    if (!all && runs_[i].next_run > now_s())
                        continue;
                    rule = runs_[i].rule;
                }
                auto res = mesh::sync_once(rule, c_.token, shares, &stop_);
                if (!res.error.empty())
                    std::cout << "sync " << rule.name << ": " << res.error << std::endl;
                else if (res.copied || res.replaced || res.failed)
                    std::cout << "sync " << rule.name << ": " << res.copied << " copied, " << res.replaced
                              << " replaced, " << res.failed << " failed" << std::endl;
                std::lock_guard lock(m_);
                runs_[i].last = std::move(res);
                runs_[i].last_run = now_s();
                runs_[i].next_run = runs_[i].last_run + rule.every_s;
            }
            for (int k = 0; k < 10 && !stop_; ++k)
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }

    const mesh::Config c_;
    std::atomic<bool> stop_{false};
    std::mutex m_;
    std::map<std::string, mesh::Nearby> nearby_;
    std::vector<Run> runs_;
    std::string trigger_;
    std::thread beacon_, sync_;
};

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

std::int64_t mtime_of(const std::string& path) {
    std::error_code ec;
    auto t = fs::last_write_time(path, ec);
    return ec ? 0 : static_cast<std::int64_t>(t.time_since_epoch().count());
}

/// Runs until a signal (0), a bad config (1) or the config file changing (-1).
int serve_once(mesh::Config c, const std::string& conf_path) {
    c = mesh::resolved(std::move(c));
    const auto stamp = mtime_of(conf_path);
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
    Connect connect(c);
    std::string last_bridge, last_hub;
    int ret = 0;
    while (!g_stop) {
        if (mtime_of(conf_path) != stamp) {
            std::cout << "playplay-mesh: the config changed; starting again with it" << std::endl;
            ret = -1;
            break;
        }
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
        if (!c.state.empty()) {
            auto v = state_json(c, agent, peer, now);
            connect.fill(v);
            write_state(c.state, v);
        }
        for (int i = 0; i < 10 && !g_stop; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    peer.stop();
    return ret;
}

int serve(const std::string& path) {
    for (;;) {
        std::string err;
        auto c = mesh::load_config(path, &err);
        if (!c) {
            std::cerr << "playplay-mesh: " << err << "\n";
            return 1;
        }
        const int r = serve_once(*c, path);
        if (r >= 0)
            return r;
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }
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
        return serve(config);
    if (cmd == "nearby") {
        auto r = mesh::resolved(*c);
        auto seen = mesh::listen_beacons(6000, r.node_id, r.beacon_port, nullptr, &err);
        if (!err.empty()) {
            std::cerr << "playplay-mesh: " << err << "\n";
            return 1;
        }
        if (seen.empty())
            std::cout << "No other PlayPlay boxes said hello in 6 seconds.\n";
        for (const auto& n : seen)
            std::cout << n.beacon.name << "  " << n.url() << (n.beacon.on_mesh ? "  (on a mesh)" : "") << "\n";
        return 0;
    }
    if (cmd == "code") {
        auto code = mesh::make_join_code({c->bridge, c->hub, c->token});
        if (code.empty()) {
            std::cerr << "playplay-mesh: this box has no mesh token, so there is no code to give\n";
            return 1;
        }
        std::cout << code << "\n";
        return 0;
    }
    if (cmd == "sync") {
        auto r = mesh::resolved(*c);
        if (r.syncs.empty()) {
            std::cout << "No sync rules in the config.\n";
            return 0;
        }
        const mesh::Shares shares(r.shares);
        int bad = 0;
        for (const auto& rule : r.syncs) {
            auto x = mesh::sync_once(rule, r.token, shares, &g_stop);
            if (!x.error.empty()) {
                ++bad;
                std::cout << rule.name << ": " << x.error << "\n";
                continue;
            }
            std::cout << rule.name << ": " << x.copied << " copied, " << x.same << " already here, " << x.changed
                      << " changed there (" << x.replaced << " replaced), " << x.filtered << " left out by type, "
                      << x.failed << " failed, " << human(x.bytes) << (x.truncated ? " (listing cut short)" : "")
                      << "\n";
            bad += x.failed ? 1 : 0;
        }
        return bad ? 1 : 0;
    }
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
