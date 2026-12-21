// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Joining the mesh and keeping folders in step: sync rules in the config,
// the join code, the beacon (on loopback), and a sync pass against a real
// peer (new files copied, a changed file kept or replaced with the old copy
// in .trash, the types filter, and that nothing is ever removed here).
#include "check.hpp"
#include "loopback.hpp"
#include "playplay/mesh/connect.hpp"
#include "playplay/mesh/mesh.hpp"

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <unistd.h>

namespace fs = std::filesystem;
using namespace playplay;

namespace {

const std::string kToken = "test-token-0123456789abcdef";

void write_file(const fs::path& p, const std::string& s) {
    fs::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f << s;
}

std::string read_file(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

} // namespace

int main() {
    const fs::path root = fs::temp_directory_path() / ("pp-mesh-connect-" + std::to_string(::getpid()));
    fs::remove_all(root);
    const fs::path there = root / "there", here = root / "here", outside = root / "outside";
    fs::create_directories(here);
    fs::create_directories(outside);

    // --- sync rules in the config ------------------------------------------------------
    {
        std::string err;
        auto r = mesh::parse_sync("Studio B promos | http://198.51.100.7:8899 | D:\\Promos | " + here.string() +
                                      "/promos/ | every=120 | types=.MP4,mov | changed=replace",
                                  &err);
        CHECK(r.has_value());
        if (r) {
            CHECK(r->name == "Studio B promos");
            CHECK(r->remote == "D:\\Promos");
            CHECK(r->local == here.string() + "/promos"); // trailing slash trimmed
            CHECK(r->every_s == 120);
            CHECK((r->types == std::vector<std::string>{"mp4", "mov"}));
            CHECK(r->replace);
            auto again = mesh::parse_sync(mesh::sync_line(*r), &err);
            CHECK(again && mesh::sync_line(*again) == mesh::sync_line(*r));
        }
        CHECK(!mesh::parse_sync("x | http://198.51.100.7:8899 | /a", &err));            // too few parts
        CHECK(!mesh::parse_sync("x | ftp://198.51.100.7 | /a | /b", &err));              // not http
        CHECK(!mesh::parse_sync("x | http://198.51.100.7:8899 | /a | relative", &err));  // not absolute
        CHECK(!mesh::parse_sync("x | http://198.51.100.7:8899 | /a | /b/../c", &err));   // ..
        CHECK(!mesh::parse_sync("x | http://198.51.100.7:8899 | /a | /b | every=5", &err));
        CHECK(!mesh::parse_sync(" | http://198.51.100.7:8899 | /a | /b", &err));

        const std::string conf = "token = " + kToken + "\nshare = media:" + here.string() + ":rw\n" +
                                 "sync = a | http://198.51.100.7:8899 | /x | " + here.string() + "/a\n";
        auto c = mesh::parse_config(conf, &err);
        CHECK(c && c->syncs.size() == 1 && c->beacon && c->beacon_port == mesh::kBeaconPort);
        if (c)
            CHECK(mesh::validate(mesh::resolved(*c)).empty());
        // The same name twice is refused.
        CHECK(!mesh::parse_config(conf + "sync = a | http://198.51.100.7:8899 | /y | " + here.string() + "/b\n", &err));
        // A sync that lands outside every writable share keeps the service from starting.
        auto bad = mesh::parse_config("token = " + kToken + "\nshare = media:" + here.string() + ":rw\n" +
                                          "sync = b | http://198.51.100.7:8899 | /x | " + outside.string() + "/b\n",
                                      &err);
        CHECK(bad && !mesh::validate(mesh::resolved(*bad)).empty());
        auto off = mesh::parse_config("beacon = off\nbeacon_port = 9000\n", &err);
        CHECK(off && !off->beacon && off->beacon_port == 9000);
    }

    // --- base64url and the join code ---------------------------------------------------
    {
        std::string bytes;
        for (int i = 0; i < 40; ++i) {
            CHECK(mesh::unbase64url(mesh::base64url(bytes)) == bytes);
            bytes += static_cast<char>((i * 73 + 11) & 0xff);
        }
        CHECK(mesh::base64url("hi?") == "aGk_");
        CHECK(!mesh::unbase64url("a"));
        CHECK(!mesh::unbase64url("ab$d"));

        CHECK(mesh::make_join_code({"http://198.51.100.7:8790", "", ""}).empty()); // no token, no code
        const std::string code = mesh::make_join_code({"http://198.51.100.7:8790", "https://203.0.113.9", kToken});
        CHECK(code.rfind("PPMESH1-", 0) == 0);
        CHECK(code.find(kToken) == std::string::npos); // not readable at a glance
        std::string err;
        auto j = mesh::read_join_code("  " + code + "\n", &err);
        CHECK(j && j->bridge == "http://198.51.100.7:8790" && j->hub == "https://203.0.113.9" && j->token == kToken);
        CHECK(!mesh::read_join_code("PPMESH2-abc", &err));
        CHECK(!mesh::read_join_code("PPMESH1-!!!!", &err));
        CHECK(!mesh::read_join_code("PPMESH1-" + mesh::base64url("{\"b\":\"http://198.51.100.7\"}"), &err));
        CHECK(!mesh::read_join_code("PPMESH1-" + mesh::base64url("{\"t\":\"" + kToken + "\"}"), &err));
        CHECK(!mesh::read_join_code(
            "PPMESH1-" + mesh::base64url("{\"b\":\"ftp://198.51.100.7\",\"t\":\"" + kToken + "\"}"), &err));
        CHECK(!mesh::read_join_code(
            "PPMESH1-" + mesh::base64url("{\"b\":\"http://198.51.100.7\",\"t\":\"two words\"}"), &err));
    }

    // --- the beacon --------------------------------------------------------------------
    {
        mesh::Beacon b{"pp-one", "Studio B", 8899, "0.1", true};
        const std::string pkt = mesh::beacon_packet(b);
        CHECK(pkt.size() <= 512);
        CHECK(pkt.find("token") == std::string::npos);
        auto back = mesh::parse_beacon(pkt);
        CHECK(back && back->id == "pp-one" && back->name == "Studio B" && back->port == 8899 && back->on_mesh);
        CHECK(!mesh::parse_beacon("hello"));
        CHECK(!mesh::parse_beacon("{\"pp\":\"beacon\",\"v\":1,\"id\":\"x\",\"port\":0}"));
        CHECK(!mesh::parse_beacon("{\"pp\":\"other\",\"v\":1,\"id\":\"x\",\"port\":80}"));
        CHECK(!mesh::parse_beacon(std::string(600, ' ')));
        auto odd = mesh::parse_beacon("{\"pp\":\"beacon\",\"v\":1,\"id\":\"x\",\"name\":\"a\\u0007b\",\"port\":80}");
        CHECK(odd && odd->name == "a b");
        mesh::Beacon longname{"pp-two", std::string(300, 'n'), 8899, "0.1", false};
        CHECK(mesh::beacon_packet(longname).size() <= 512);

        if (playplay::check::loopback_ok()) {
            const int port = 20000 + static_cast<int>(::getpid() % 20000);
            std::vector<mesh::Nearby> seen, seen2;
            std::thread listener([&] { seen = mesh::listen_beacons(1500, "pp-self", port); });
            std::thread listener2([&] { seen2 = mesh::listen_beacons(1500, "pp-self", port); });
            for (int i = 0; i < 6; ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(150));
                std::string err;
                CHECK(mesh::send_beacon(b, port, "127.0.0.1", &err));
                CHECK(mesh::send_beacon({"pp-self", "me", 8899, "0.1", false}, port, "127.0.0.1", &err));
            }
            listener.join();
            listener2.join();
            // Two listeners can share the port (the service and the command line).
            CHECK(!seen.empty() || !seen2.empty());
            for (const auto* list : {&seen, &seen2}) {
                for (const auto& n : *list) {
                    CHECK(n.beacon.id == "pp-one"); // this box itself is left out
                    CHECK(n.address == "127.0.0.1");
                    CHECK(n.url() == "http://127.0.0.1:8899");
                }
                CHECK(list->size() <= 1); // each box once
            }
            // The stop flag ends a listen early.
            std::atomic<bool> stop{true};
            const auto t0 = std::chrono::steady_clock::now();
            mesh::listen_beacons(5000, "", port + 1, &stop);
            CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(2));
        }
    }

    // --- a sync pass against a real peer -----------------------------------------------
    if (playplay::check::loopback_ok()) {
        write_file(there / "Promos" / "one.mp4", "first cut");
        write_file(there / "Promos" / "Spring" / "two.mov", "second");
        write_file(there / "Promos" / "notes.txt", "notes");
        write_file(there / "Promos" / ".hidden", "never");
        mesh::Config pc;
        pc.name = "other-box";
        pc.node_id = "pp-other";
        pc.listen = "127.0.0.1";
        pc.port = 0;
        pc.token = kToken;
        pc.shares = {{"promos", there.string(), false}};
        pc.spool = (root / "spool").string();
        mesh::Peer peer(pc);
        std::string err;
        CHECK(peer.start(&err));
        const std::string base = "http://127.0.0.1:" + std::to_string(peer.port());

        // The walk answer carries each file's time too.
        auto w = mesh::walk(base, kToken, (there / "Promos").string(), &err);
        CHECK(w && (*w)["fileCount"].as_int() == 3 && (*w)["files"].items().front()["mtimeMs"].as_int() > 0);
        CHECK(!mesh::walk(base, "wrong-token-000000", (there / "Promos").string(), &err));

        const mesh::Shares shares({{"media", here.string(), true}});
        mesh::SyncRule rule;
        rule.name = "promos";
        rule.peer = base;
        rule.remote = (there / "Promos").string();
        rule.local = (here / "From other" / "Promos").string();

        auto r1 = mesh::sync_once(rule, kToken, shares);
        CHECK(r1.error.empty());
        CHECK(r1.seen == 3 && r1.copied == 3 && r1.failed == 0);
        CHECK(read_file(here / "From other" / "Promos" / "Spring" / "two.mov") == "second");
        CHECK(!fs::exists(here / "From other" / "Promos" / ".hidden"));
        CHECK(r1.copied_files.size() == 3);

        auto r2 = mesh::sync_once(rule, kToken, shares);
        CHECK(r2.copied == 0 && r2.same == 3);

        // Changed there, kept here.
        write_file(there / "Promos" / "one.mp4", "the final cut");
        auto r3 = mesh::sync_once(rule, kToken, shares);
        CHECK(r3.changed == 1 && r3.replaced == 0);
        CHECK(read_file(here / "From other" / "Promos" / "one.mp4") == "first cut");

        // Changed there, replaced here, the old copy in the share's .trash.
        rule.replace = true;
        auto r4 = mesh::sync_once(rule, kToken, shares);
        CHECK(r4.changed == 1 && r4.replaced == 1 && r4.failed == 0);
        CHECK(read_file(here / "From other" / "Promos" / "one.mp4") == "the final cut");
        CHECK(read_file(here / ".trash" / "one.mp4") == "first cut");
        CHECK(!fs::exists(here / "From other" / "Promos" / ".one.mp4.incoming"));

        // Gone there: still here (a sync never removes anything).
        fs::remove(there / "Promos" / "notes.txt");
        auto r5 = mesh::sync_once(rule, kToken, shares);
        CHECK(r5.error.empty() && r5.seen == 2);
        CHECK(fs::exists(here / "From other" / "Promos" / "notes.txt"));

        // Only some types.
        mesh::SyncRule only = rule;
        only.local = (here / "Only mov").string();
        only.types = {"mov"};
        auto r6 = mesh::sync_once(only, kToken, shares);
        CHECK(r6.copied == 1 && r6.filtered == 1);
        CHECK(fs::exists(here / "Only mov" / "Spring" / "two.mov") && !fs::exists(here / "Only mov" / "one.mp4"));

        // One file rather than a folder.
        mesh::SyncRule one = rule;
        one.remote = (there / "Promos" / "one.mp4").string();
        one.local = (here / "Single").string();
        auto r7 = mesh::sync_once(one, kToken, shares);
        CHECK(r7.copied == 1 && read_file(here / "Single" / "one.mp4") == "the final cut");

        // A folder here that isn't in a writable share, a wrong token, a folder that isn't there.
        mesh::SyncRule out = rule;
        out.local = (outside / "x").string();
        CHECK(!mesh::sync_once(out, kToken, shares).error.empty());
        CHECK(!fs::exists(outside / "x"));
        CHECK(!mesh::sync_once(rule, "wrong-token-000000", shares).error.empty());
        mesh::SyncRule missing = rule;
        missing.remote = (there / "Nope").string();
        CHECK(!mesh::sync_once(missing, kToken, shares).error.empty());

        // A stop flag that is already up copies nothing.
        mesh::SyncRule fresh = rule;
        fresh.local = (here / "Stopped").string();
        std::atomic<bool> stop{true};
        CHECK(mesh::sync_once(fresh, kToken, shares, &stop).copied == 0);
        peer.stop();
    }

    fs::remove_all(root);
    CHECK_DONE();
}
