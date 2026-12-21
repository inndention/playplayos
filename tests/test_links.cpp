// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Linked boxes: pairing codes, the link book, pairing, signed calls, levels,
// replays, clocks and the network rule.
#include "check.hpp"
#include "playplay/console/links.hpp"
#include "playplay/console/settings.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <cstdlib>
#include <cstring>
#include <string>

using namespace playplay;
using namespace playplay::console;

namespace {

std::uint32_t ipv4(unsigned a, unsigned b, unsigned c, unsigned d) { return (a << 24) | (b << 16) | (c << 8) | d; }

std::string temp_dir() {
    char tmpl[] = "/tmp/pp-links-XXXXXX";
    const char* d = ::mkdtemp(tmpl);
    return d ? d : "";
}

void add_actions(Actions& a, int& calls) {
    auto counted = [&calls](json::Value v) {
        return [&calls, v](const json::Value&) {
            ++calls;
            return ActionResult::done(v);
        };
    };
    a.add({"look.now", "Looks", Risk::Read, {}, false}, counted(json::Value("looked")));
    a.add({"tweak.it", "Changes", Risk::Change, {}, false}, counted(json::Value("tweaked")));
    a.add({"air.cut", "Cuts", Risk::OnAir, {}, false}, counted(json::Value("cut")));
    a.add({"trash.it", "Trashes", Risk::Remove, {}, false}, counted(json::Value("trashed")));
    ActionSpec plumb{"plumb.it", "Plumbing", Risk::Read, {}, true};
    a.add(plumb, counted(json::Value("plumbed")));
    a.add({"links.list", "Links", Risk::Read, {}, false}, counted(json::Value("listed")));
    a.add({"echo.say", "Says back", Risk::Read, {{"text", "string", "", true, {}}}, false},
          [](const json::Value& args) { return ActionResult::done(args["text"]); });
}

std::string body_of(const std::string& resp) {
    const auto at = resp.find("\r\n\r\n");
    return at == std::string::npos ? std::string() : resp.substr(at + 4);
}

} // namespace

int main() {
    // Codes.
    const std::string code = make_pair_code();
    CHECK_EQ(code.size(), 19u);
    CHECK(code[4] == '-' && code[9] == '-' && code[14] == '-');
    CHECK(normal_pair_code(code) == code);
    std::string typed = code;
    for (char& c : typed)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    CHECK(normal_pair_code(typed) == code);
    CHECK(normal_pair_code("ABCD EFGH JKLM NPQR") == "ABCD-EFGH-JKLM-NPQR");
    CHECK(normal_pair_code("ABCD-EFGH-JKLM-NPQ0").empty()); // 0 isn't in the alphabet
    CHECK(normal_pair_code("ABCD-EFGH").empty());
    CHECK(make_pair_code() != code);

    // Names, addresses, levels.
    CHECK(link_name_ok("Studio B-2"));
    CHECK(!link_name_ok(""));
    CHECK(!link_name_ok("a|b"));
    CHECK(!link_name_ok(std::string(41, 'x')));
    CHECK(link_address_ok("192.0.2.10:8092"));
    CHECK(!link_address_ok("192.0.2.10"));
    CHECK(!link_address_ok("192.0.2.10:0"));
    CHECK(!link_address_ok("example:8092"));
    CHECK(link_allows(LinkLevel::Watch, Risk::Read));
    CHECK(!link_allows(LinkLevel::Watch, Risk::Change));
    CHECK(link_allows(LinkLevel::Run, Risk::Change));
    CHECK(!link_allows(LinkLevel::Run, Risk::OnAir));
    CHECK(link_allows(LinkLevel::Air, Risk::OnAir));
    CHECK(!link_allows(LinkLevel::Air, Risk::Remove));
    LinkLevel lv{};
    CHECK(parse_link_level("run", lv) && lv == LinkLevel::Run);
    CHECK(!parse_link_level("all", lv));

    const std::string dir = temp_dir();
    CHECK(!dir.empty());

    // The book: owner-only, survives a reload, refuses a file others can read.
    {
        LinkBook b(dir + "/book.secret");
        CHECK(b.load());
        CHECK(b.peers().empty());
        const std::string s(64, 'a');
        CHECK(b.put_peer({"Studio B", LinkLevel::Run, s}));
        CHECK(b.put_target({"Master", "192.0.2.20:8092", s}));
        CHECK(!b.put_target({"Bad", "nowhere", s}));
        struct stat st{};
        CHECK(::stat(b.path().c_str(), &st) == 0 && (st.st_mode & 077) == 0);
        LinkBook again(b.path());
        CHECK(again.load());
        CHECK_EQ(again.peers().size(), 1u);
        CHECK(again.peers()[0].level == LinkLevel::Run);
        CHECK_EQ(again.targets().size(), 1u);
        CHECK(again.set_level("Studio B", LinkLevel::Air));
        CHECK(!again.set_level("Nobody", LinkLevel::Air));
        CHECK(again.forget_target("Master"));
        CHECK(!again.forget_target("Master"));
        ::chmod(b.path().c_str(), 0644);
        LinkBook leaky(b.path());
        std::string why;
        CHECK(!leaky.load(&why));
        CHECK(leaky.peers().empty());
        ::unlink(b.path().c_str());
    }

    // Two boxes: A calls B.
    std::int64_t now = 1'800'000'000'000;
    auto clock = [&now] { return now; };
    const std::uint32_t lan = ipv4(192, 168, 7, 20);
    Actions acts_b;
    acts_b.own();
    int calls = 0;
    add_actions(acts_b, calls);
    LinkBook book_a(dir + "/a.secret"), book_b(dir + "/b.secret");
    LinkServer::Options opt;
    opt.clock = clock;
    LinkServer server(book_b, acts_b, "Box B", opt);
    std::string last_request;
    std::uint32_t from_ip = lan;
    LinkSend to_b = [&](const std::string&, const std::string& req, std::string& resp, std::string&) {
        last_request = req;
        resp = server.handle(req, from_ip);
        return true;
    };
    LinkClient client(book_a, "Box A", to_b, clock);
    const std::string addr = "192.0.2.30:8092";

    // Not pairing: refused.
    std::string name, err;
    CHECK(!client.pair(addr, make_pair_code(), name, err));
    CHECK(err.find("isn't taking new links") != std::string::npos);

    // Wrong codes: refused, and three of them spend the real one.
    const std::string shown = server.open_pairing();
    CHECK(server.pairing_code() == shown);
    CHECK(server.pairing_until_ms() == now + 120000);
    std::string wrong = make_pair_code();
    CHECK(!client.pair(addr, wrong, name, err));
    CHECK(err.find("doesn't match") != std::string::npos);
    CHECK(book_a.targets().empty());
    CHECK(book_b.peers().empty());

    // A box that answers hello with a good proof but then sends a wrong
    // confirm three times (someone guessing): the code is spent.
    for (int i = 0; i < 3; ++i) {
        const std::string na = random_hex(16);
        std::string hello = "{\"name\":\"Guesser\",\"nonce\":\"" + na + "\"}";
        std::string r = server.handle("POST /link/hello HTTP/1.1\r\nContent-Length: " + std::to_string(hello.size()) +
                                          "\r\n\r\n" + hello,
                                      lan);
        CHECK(r.rfind("HTTP/1.1 200", 0) == 0);
        std::string confirm =
            "{\"name\":\"Guesser\",\"nonce\":\"" + na + "\",\"proof\":\"" + std::string(64, 'b') + "\"}";
        r = server.handle("POST /link/confirm HTTP/1.1\r\n\r\n" + confirm, lan);
        CHECK(r.rfind("HTTP/1.1 403", 0) == 0);
    }
    CHECK(server.pairing_code().empty());
    {
        const auto notes = server.take_notes();
        CHECK_EQ(notes.size(), 1u);
        CHECK(!notes.empty() && notes[0].level == "warning");
    }
    CHECK(!client.pair(addr, shown, name, err)); // spent

    // A fresh code pairs, once.
    const std::string fresh = server.open_pairing();
    CHECK(client.pair(addr, fresh, name, err));
    CHECK(name == "Box B");
    CHECK(server.pairing_code().empty()); // one use
    CHECK_EQ(book_b.peers().size(), 1u);
    CHECK_EQ(book_a.targets().size(), 1u);
    CHECK(book_b.peers()[0].name == "Box A" && book_b.peers()[0].level == LinkLevel::Watch);
    CHECK(book_b.peers()[0].secret == book_a.targets()[0].secret);
    CHECK(last_request.find(fresh) == std::string::npos); // the code never travels
    CHECK(server.take_notes().size() == 1u);

    // Pairing expires after two minutes.
    const std::string late = server.open_pairing();
    now += 121'000;
    CHECK(server.pairing_code().empty());
    LinkBook book_c(dir + "/c.secret");
    LinkClient late_client(book_c, "Box C", to_b, clock);
    CHECK(!late_client.pair(addr, late, name, err));

    // Calls at Watch: looking only.
    ActionResult r = client.call("Box B", "look.now", json::Value::object());
    CHECK(r.ok && r.value.str() == "looked");
    r = client.call("Box B", "echo.say", [] {
        json::Value a = json::Value::object();
        a["text"] = "hello";
        return a;
    }());
    CHECK(r.ok && r.value.str() == "hello");
    r = client.call("Box B", "tweak.it", json::Value::object());
    CHECK(!r.ok && r.error.find("may only watch") != std::string::npos);
    r = client.call("Box B", "air.cut", json::Value::object());
    CHECK(!r.ok);
    r = client.call("Box B", "nope.none", json::Value::object());
    CHECK(!r.ok && r.error.find("no action") != std::string::npos);
    r = client.call("Box Z", "look.now", json::Value::object());
    CHECK(!r.ok && r.error.find("isn't linked") != std::string::npos);

    // Run, then Air.
    CHECK(book_b.set_level("Box A", LinkLevel::Run));
    CHECK(client.call("Box B", "tweak.it", json::Value::object()).ok);
    CHECK(!client.call("Box B", "air.cut", json::Value::object()).ok);
    CHECK(book_b.set_level("Box A", LinkLevel::Air));
    CHECK(client.call("Box B", "air.cut", json::Value::object()).ok);
    // Never: removing, plumbing, the links themselves.
    calls = 0;
    r = client.call("Box B", "trash.it", json::Value::object());
    CHECK(!r.ok && r.error.find("removes") != std::string::npos);
    CHECK(!client.call("Box B", "plumb.it", json::Value::object()).ok);
    CHECK(!client.call("Box B", "links.list", json::Value::object()).ok);
    CHECK_EQ(calls, 0);
    // A read-only call stays read-only whatever the level.
    r = client.call("Box B", "air.cut", json::Value::object(), true);
    CHECK(!r.ok && r.error.find("only looks") != std::string::npos);
    CHECK(client.call("Box B", "look.now", json::Value::object(), true).ok);

    // Replays, changed bodies, clocks and strangers.
    calls = 0;
    CHECK(client.call("Box B", "look.now", json::Value::object()).ok);
    const std::string signed_call = last_request;
    std::string resp = server.handle(signed_call, lan);
    CHECK(resp.rfind("HTTP/1.1 401", 0) == 0);
    CHECK(body_of(resp).find("already made") != std::string::npos);
    std::string changed = signed_call;
    const auto at = changed.find("look.now");
    CHECK(at != std::string::npos);
    changed.replace(at, 8, "air.cut!");
    changed.replace(changed.find("air.cut!"), 8, "air.cut ");
    resp = server.handle(changed, lan);
    CHECK(resp.rfind("HTTP/1.1 401", 0) == 0);
    CHECK_EQ(calls, 1);
    {
        LinkClient skewed(book_a, "Box A", to_b, [&now] { return now + 90'000; });
        r = skewed.call("Box B", "look.now", json::Value::object());
        CHECK(!r.ok && r.error.find("clocks") != std::string::npos);
    }
    {
        LinkClient stranger(book_a, "Box Q", to_b, clock);
        CHECK(!stranger.call("Box B", "look.now", json::Value::object()).ok);
    }
    from_ip = ipv4(203, 0, 113, 9); // RFC 5737: not this network
    r = client.call("Box B", "look.now", json::Value::object());
    CHECK(!r.ok);
    resp = server.handle("GET /link/info HTTP/1.1\r\n\r\n", from_ip);
    CHECK(resp.rfind("HTTP/1.1 403", 0) == 0);
    from_ip = lan;

    // A reply that isn't signed by the other box isn't believed.
    {
        LinkSend fake = [](const std::string&, const std::string&, std::string& out, std::string&) {
            out = "HTTP/1.1 200 OK\r\nContent-Length: 30\r\n\r\n{\"ok\":true,\"result\":\"forged\"}";
            return true;
        };
        LinkClient fooled(book_a, "Box A", fake, clock);
        r = fooled.call("Box B", "look.now", json::Value::object());
        CHECK(!r.ok);
    }

    // Jobs: calls off the console's thread, picked up when done.
    {
        LinkJobs jobs(client);
        const std::uint64_t id = jobs.call("Box B", "look.now", json::Value::object(), true);
        CHECK(id != 0);
        std::vector<LinkJobs::Done> got;
        for (int i = 0; i < 2000 && got.empty(); ++i) {
            acts_b.pump(); // the other box's console loop
            got = jobs.take_done();
            if (got.empty())
                ::usleep(1000);
        }
        CHECK_EQ(got.size(), 1u);
        CHECK(!got.empty() && got[0].id == id && got[0].result.ok && got[0].result.value.str() == "looked");
        const json::Value st = jobs.status(id);
        CHECK(st["state"].str() == "done" && st["ok"].as_bool());
        CHECK(jobs.status(9999)["state"].str() == "unknown");
        const std::uint64_t bad = jobs.pair("192.0.2.31:8092", "nonsense");
        jobs.drain();
        const auto failed = jobs.take_done();
        CHECK_EQ(failed.size(), 1u);
        CHECK(!failed.empty() && failed[0].id == bad && !failed[0].result.ok);
    }

    // Forgetting a box ends its calls.
    CHECK(book_b.forget_peer("Box A"));
    CHECK(!client.call("Box B", "look.now", json::Value::object()).ok);

    // Info over a real socket, when this machine has a loopback.
    {
        LinkServer::Options o;
        o.listen = "127.0.0.1:38192";
        LinkServer tcp(book_b, acts_b, "Box B", o);
        std::string why;
        if (tcp.start(&why)) {
            LinkClient over_tcp(book_a, "Box A");
            json::Value info;
            if (over_tcp.info("127.0.0.1:38192", info, why)) {
                CHECK(info["name"].str() == "Box B");
                CHECK(!info["pairing"].as_bool());
            } else {
                std::fprintf(stderr, "skipping the socket check: %s\n", why.c_str());
            }
            tcp.stop();
            CHECK(!tcp.running());
        } else {
            std::fprintf(stderr, "skipping the socket check: %s\n", why.c_str());
        }
    }

    ::unlink(book_a.path().c_str());
    ::unlink(book_b.path().c_str());
    ::rmdir(dir.c_str());
    CHECK_DONE();
}
