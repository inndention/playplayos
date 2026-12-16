// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The mesh: config, keeping paths inside the shares, the peer's routes over
// a real socket, uploads, transfers, direct copies with resume, and what
// the agent sends to the bridge and the hub.
#include "check.hpp"
#include "loopback.hpp"
#include "playplay/edit/http.hpp"
#include "playplay/mesh/mesh.hpp"

#include <algorithm>
#include <arpa/inet.h>
#include <filesystem>
#include <fstream>
#include <netinet/in.h>
#include <sstream>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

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

mesh::Answer call(const std::string& method, const std::string& url, const std::string& body = "",
                  std::vector<std::pair<std::string, std::string>> headers = {{"x-agent-auth", kToken}}) {
    return mesh::send_http(mesh::Call{method, url, body, std::move(headers)});
}

json::Value as_json(const mesh::Answer& a) {
    auto v = json::parse(a.body);
    return v ? *v : json::Value();
}

/// Sends raw bytes and returns the whole answer (for chunked bodies).
std::string raw(int port, const std::string& bytes) {
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(static_cast<std::uint16_t>(port));
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) {
        ::close(fd);
        return {};
    }
    (void)!::send(fd, bytes.data(), bytes.size(), MSG_NOSIGNAL);
    std::string out;
    char buf[4096];
    ssize_t r;
    while ((r = ::recv(fd, buf, sizeof buf, 0)) > 0)
        out.append(buf, static_cast<std::size_t>(r));
    ::close(fd);
    return out;
}

} // namespace

int main() {
    fs::path root = fs::temp_directory_path() / ("pp-mesh-test-" + std::to_string(::getpid()));
    fs::remove_all(root);
    fs::path media = root / "media", ro = root / "library", outside = root / "outside", spool = root / "spool";
    fs::create_directories(media);
    fs::create_directories(ro);
    fs::create_directories(outside);
    write_file(media / "promo.mp4", std::string(300000, 'v'));
    write_file(media / "notes.txt", "Run the promo at the top of the hour.\n");
    write_file(media / ".hidden", "x");
    write_file(media / "News" / "story.mov", "story");
    write_file(ro / "logo.png", "png");
    write_file(outside / "secret.txt", "keep out");
    fs::create_symlink(outside, media / "escape");

    // --- config ------------------------------------------------------------------------
    {
        std::string text = "# a comment\nname = test-box\nport = 0\ntoken = " + kToken +
                           "\nshare = media:" + media.string() + ":rw\nshare = library:" + ro.string() +
                           "\nannounce_s = 7\nnode = Studio B:http://192.0.2.31:8899\n";
        std::string err;
        auto c = mesh::parse_config(text, &err);
        CHECK(c.has_value());
        CHECK(c && c->shares.size() == 2);
        CHECK(c && c->shares[0].writable && !c->shares[1].writable);
        CHECK(c && c->announce_s == 7);
        CHECK(c && c->nodes.size() == 1 && c->nodes[0].name == "Studio B" && c->nodes[0].url == "http://192.0.2.31:8899");
        CHECK(!mesh::parse_config("node = B:ftp://x\n", &err));
        CHECK(!mesh::parse_config("port = 70000\n", &err));
        CHECK(!mesh::parse_config("share = media:relative/path\n", &err));
        CHECK(!mesh::parse_config("nonsense\n", &err));
        CHECK(!mesh::parse_config("what = 1\n", &err));

        // A token in a file others can read is refused.
        fs::path cf = root / "mesh.conf";
        write_file(cf, text);
        ::chmod(cf.c_str(), 0644);
        CHECK(!mesh::load_config(cf.string(), &err));
        CHECK(err.find("chmod 600") != std::string::npos);
        CHECK(err.find(kToken) == std::string::npos);
        ::chmod(cf.c_str(), 0600);
        CHECK(mesh::load_config(cf.string(), &err).has_value());

        mesh::Config empty;
        CHECK(mesh::validate(empty).size() >= 2); // no token, nothing shared
        CHECK(c && mesh::validate(*c).empty());
    }

    // --- paths -------------------------------------------------------------------------
    {
        mesh::Shares s({{"media", media.string(), true}, {"library", ro.string(), false}});
        auto canon = [](const fs::path& p) { return fs::canonical(p).string(); };
        CHECK(s.resolve((media / "promo.mp4").string()) == canon(media / "promo.mp4"));
        CHECK(s.resolve("media/News/story.mov") == canon(media / "News" / "story.mov"));
        CHECK(!s.resolve((media / ".." / "outside" / "secret.txt").string()));
        CHECK(!s.resolve("media/../outside/secret.txt"));
        CHECK(!s.resolve((media / "escape" / "secret.txt").string())); // a link out is not followed out
        CHECK(!s.resolve("/etc/passwd"));
        CHECK(!s.resolve(std::string("media/a\0b", 9)));
        CHECK(!s.resolve("nosuchshare/x"));
        CHECK(!s.resolve("media/new.mp4"));                                  // reading needs it to exist
        CHECK(s.resolve("media/new.mp4", true).has_value());                 // a new file in a writable share
        CHECK(!s.resolve("library/new.png", true));                          // the library is read only
        CHECK(!s.resolve("media/nofolder/new.mp4", true));                   // its folder must exist
        CHECK(s.share_of(canon(media / "News")) && s.share_of(canon(media / "News"))->name == "media");

        CHECK(mesh::safe_rel("../../a\\b/./c:/../d") == "a/b/d");
        CHECK(mesh::safe_rel("C:\\clips\\..\\day1") == "clips/day1");
        CHECK(mesh::free_name((media / "notes.txt").string(), "rename") == (media / "notes (1).txt").string());
        CHECK(mesh::free_name((media / "notes.txt").string(), "skip").empty());
        CHECK(mesh::free_name((media / "fresh.txt").string(), "skip") == (media / "fresh.txt").string());
        CHECK(mesh::url_decode(mesh::url_encode("a b/ü&x=1")) == "a b/ü&x=1");
    }

    // --- the index -----------------------------------------------------------------------
    {
        mesh::Shares s({{"media", media.string(), true}});
        auto e = mesh::scan(s, 1000);
        auto has = [&](const std::string& name) {
            return std::any_of(e.begin(), e.end(), [&](const mesh::Entry& x) { return fs::path(x.path).filename() == name; });
        };
        CHECK(has("promo.mp4") && has("story.mov") && has("News"));
        CHECK(!has(".hidden"));
        CHECK(!has("secret.txt")); // the link is listed, never followed
        bool cut = false;
        CHECK(mesh::scan(s, 2, &cut).size() == 2 && cut);
        std::string before = mesh::fingerprint(e);
        CHECK(before == mesh::fingerprint(mesh::scan(s, 1000)));
        write_file(media / "added.txt", "new");
        CHECK(before != mesh::fingerprint(mesh::scan(s, 1000)));
        fs::remove(media / "added.txt");
    }

    // --- the peer ------------------------------------------------------------------------
    mesh::Config cfg;
    cfg.name = "test-box";
    cfg.node_id = "pp-test";
    cfg.listen = "127.0.0.1";
    cfg.port = 0;
    cfg.token = kToken;
    cfg.shares = {{"media", media.string(), true}, {"library", ro.string(), false}};
    cfg.spool = spool.string();
    if (playplay::check::loopback_ok()) {
        mesh::Peer peer(cfg);
        std::vector<std::string> arrived;
        peer.on_arrival([&](const std::string& p) { arrived.push_back(p); });
        std::string err;
        CHECK(peer.start(&err));
        const std::string base = "http://127.0.0.1:" + std::to_string(peer.port());

        {
            CHECK(call("GET", base + "/", "", {}).status == 200);
            CHECK(call("GET", base + "/api/browse", "", {}).status == 401);
            CHECK(call("GET", base + "/api/browse", "", {{"x-agent-auth", kToken + "x"}}).status == 401);
            CHECK(call("GET", base + "/api/browse?auth=" + kToken).status == 200); // the query form works too
            CHECK(peer.stats().refused >= 2);

            auto b = as_json(call("GET", base + "/api/browse?path=" + mesh::url_encode(media.string())));
            const auto& items = b["items"].items();
            CHECK(!items.empty() && items.front()["isDirectory"].as_bool()); // folders first
            bool hidden = false, promo = false;
            for (const auto& it : items) {
                hidden |= it["name"].as_string() == ".hidden";
                if (it["name"].as_string() == "promo.mp4")
                    promo = it["size"].as_int() == 300000 && it["ext"].as_string() == ".mp4" &&
                            it["mtime"].as_string().size() == 24;
            }
            CHECK(!hidden && promo);
            CHECK(b["writable"].as_bool());
            CHECK(b["share"].as_string() == "media");

            auto pick = as_json(call("GET", base + "/api/browse-pick?path=" + mesh::url_encode(media.string())));
            for (const auto& it : pick["items"].items())
                CHECK(it["isDirectory"].as_bool());

            CHECK(call("GET", base + "/api/browse?path=" + mesh::url_encode(outside.string())).status == 404);
            CHECK(call("GET", base + "/api/download?path=" + mesh::url_encode((media / "escape" / "secret.txt").string()))
                      .status == 404);
            CHECK(call("GET", base + "/api/download?path=%2Fetc%2Fpasswd").status == 404);

            auto t = as_json(call("GET", base + "/api/preview-text?path=" + mesh::url_encode((media / "notes.txt").string())));
            CHECK(t["content"].as_string().find("top of the hour") != std::string::npos);
            CHECK(!t["truncated"].as_bool());

            auto d = as_json(call("GET", base + "/api/drives"));
            auto d2 = mesh::drives(base, kToken, &err);
            CHECK(d2 && (*d2)["drives"].size() == 2);
            CHECK(d["drives"].size() == 2);
            CHECK(call("POST", base + "/api/exec", "{\"command\":\"id\"}").status == 403);
            CHECK(!as_json(call("GET", base + "/api/exec/status"))["enabled"].as_bool(true));
            CHECK(call("POST", base + "/api/config", "{}").status == 403);
            CHECK(call("POST", base + "/api/shares", "{}").status == 403);

            auto w = as_json(call("GET", base + "/api/walk?path=media"));
            CHECK(w["isDir"].as_bool());
            CHECK(w["fileCount"].as_int() == 3); // promo, notes, News/story; nothing through the link
            bool rel = false;
            for (const auto& f : w["files"].items())
                rel |= f["rel"].as_string() == "News/story.mov";
            CHECK(rel);

            auto s = as_json(call("GET", base + "/api/setup"));
            CHECK(s["name"].as_string() == "test-box");
            CHECK(!s["exec"].as_bool(true));
        }

        // Ranged downloads and a copy that picks up where it stopped.
        {
            std::string body = read_file(media / "promo.mp4");
            std::string hdr = "GET /api/download?path=media%2Fpromo.mp4 HTTP/1.1\r\nHost: x\r\nx-agent-auth: " + kToken +
                              "\r\nRange: bytes=100-199\r\n\r\n";
            std::string ans = raw(peer.port(), hdr);
            CHECK(ans.rfind("HTTP/1.1 206", 0) == 0);
            CHECK(ans.find("Content-Range: bytes 100-199/300000") != std::string::npos);
            CHECK(ans.size() >= 100 && ans.substr(ans.size() - 100) == body.substr(100, 100));
            std::string past = raw(peer.port(), "GET /api/download?path=media%2Fpromo.mp4 HTTP/1.1\r\nx-agent-auth: " +
                                                     kToken + "\r\nRange: bytes=999999-\r\n\r\n");
            CHECK(past.rfind("HTTP/1.1 416", 0) == 0);

            fs::path local = root / "copy.mp4";
            CHECK(mesh::pull(base, kToken, "media/promo.mp4", local.string(), {}, &err));
            CHECK(read_file(local) == body);
            // Half a copy left behind: the next pull asks only for the rest.
            fs::path again = root / "again.mp4";
            write_file(again.string() + ".part", body.substr(0, 123456));
            std::uint64_t first_seen = 0;
            CHECK(mesh::pull(base, kToken, "media/promo.mp4", again.string(),
                             [&](std::uint64_t done, std::uint64_t) {
                                 if (!first_seen)
                                     first_seen = done;
                                 return true;
                             },
                             &err));
            CHECK(read_file(again) == body);
            CHECK(first_seen >= 123456);
            CHECK(!fs::exists(again.string() + ".part"));
            CHECK(!mesh::pull(base, "wrong-token-xxxxxxxx", "media/promo.mp4", (root / "nope").string(), {}, &err));
            CHECK(err.find("token") != std::string::npos);
        }

        // Uploads in chunks.
        {
            auto init = as_json(call("POST", base + "/api/upload/init",
                                     "{\"name\":\"clip.mp4\",\"targetDir\":\"media/News\",\"fileId\":42}"));
            std::string id = init["uploadId"].as_string();
            CHECK(id.size() == 16);
            CHECK(init["uploadedChunks"].size() == 0);
            CHECK(call("POST", base + "/api/upload/chunk", "evil",
                       {{"x-agent-auth", kToken}, {"x-upload-id", "../../../tmp/x"}, {"x-chunk-index", "0"}})
                      .status == 400);
            CHECK(call("POST", base + "/api/upload/chunk", "first-",
                       {{"x-agent-auth", kToken}, {"x-upload-id", id}, {"x-chunk-index", "0"}})
                      .status == 200);
            // Asking again shows chunk 0 is already there, so a stopped upload can go on.
            auto again = as_json(call("POST", base + "/api/upload/init",
                                      "{\"name\":\"clip.mp4\",\"targetDir\":\"media/News\",\"fileId\":42}"));
            CHECK(again["uploadId"].as_string() == id && again["uploadedChunks"].size() == 1);
            CHECK(call("POST", base + "/api/upload/chunk", "second",
                       {{"x-agent-auth", kToken}, {"x-upload-id", id}, {"x-chunk-index", "1"}})
                      .status == 200);
            auto done = as_json(call("POST", base + "/api/upload/complete",
                                     "{\"uploadId\":\"" + id +
                                         "\",\"name\":\"clip.mp4\",\"targetDir\":\"media/News\",\"totalChunks\":2}"));
            CHECK(done["success"].as_bool());
            CHECK(read_file(media / "News" / "clip.mp4") == "first-second");
            CHECK(!arrived.empty() && fs::path(arrived.back()).filename() == "clip.mp4");

            // The same name again does not overwrite.
            auto init2 = as_json(call("POST", base + "/api/upload/init",
                                      "{\"name\":\"clip.mp4\",\"targetDir\":\"media/News\",\"fileId\":43}"));
            std::string id2 = init2["uploadId"].as_string();
            call("POST", base + "/api/upload/chunk", "v2", {{"x-agent-auth", kToken}, {"x-upload-id", id2}, {"x-chunk-index", "0"}});
            auto done2 = as_json(call("POST", base + "/api/upload/complete",
                                      "{\"uploadId\":\"" + id2 +
                                          "\",\"name\":\"clip.mp4\",\"targetDir\":\"media/News\",\"totalChunks\":1}"));
            CHECK(fs::path(done2["path"].as_string()).filename() == "clip (1).mp4");
            CHECK(read_file(media / "News" / "clip.mp4") == "first-second");

            // A missing chunk, a read-only share, and a name with a slash are refused.
            auto init3 = as_json(call("POST", base + "/api/upload/init",
                                      "{\"name\":\"gap.mp4\",\"targetDir\":\"media\",\"fileId\":44}"));
            CHECK(call("POST", base + "/api/upload/complete",
                       "{\"uploadId\":\"" + init3["uploadId"].as_string() +
                           "\",\"name\":\"gap.mp4\",\"targetDir\":\"media\",\"totalChunks\":1}")
                      .status == 409);
            CHECK(call("POST", base + "/api/upload/init", "{\"name\":\"x.png\",\"targetDir\":\"library\",\"fileId\":1}")
                      .status == 403);
            CHECK(call("POST", base + "/api/upload/init", "{\"name\":\"../x\",\"targetDir\":\"media\",\"fileId\":1}")
                      .status == 403);

            auto folder = as_json(call("POST", base + "/api/create-folder", "{\"parentPath\":\"media\",\"name\":\"Ingest\"}"));
            CHECK(folder["success"].as_bool() && fs::is_directory(media / "Ingest"));
            CHECK(call("POST", base + "/api/create-folder", "{\"parentPath\":\"media\",\"name\":\"..\"}").status == 403);
        }

        // Transfers in: a chunked body, a plain one, conflicts, and folders.
        {
            std::string chunked = "POST /api/transfer-receive?dstDir=media&fileName=wire.txt&relPath=Day1%2Fwire.txt "
                                  "HTTP/1.1\r\nx-agent-auth: " +
                                  kToken + "\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nhello\r\n6\r\n world\r\n0\r\n\r\n";
            std::string ans = raw(peer.port(), chunked);
            CHECK(ans.rfind("HTTP/1.1 200", 0) == 0);
            CHECK(read_file(media / "Day1" / "wire.txt") == "hello world");
            std::string sneaky = "POST /api/transfer-receive?dstDir=media&fileName=x.txt&relPath=..%2F..%2Fx.txt "
                                 "HTTP/1.1\r\nx-agent-auth: " +
                                 kToken + "\r\nContent-Length: 2\r\n\r\nhi";
            CHECK(raw(peer.port(), sneaky).rfind("HTTP/1.1 200", 0) == 0);
            CHECK(fs::exists(media / "x.txt"));     // .. was dropped, so it stayed in the share
            CHECK(!fs::exists(root / "x.txt"));

            fs::path local = root / "send-me.txt";
            write_file(local, "pushed");
            auto where = mesh::push(base, kToken, local.string(), "media", "rename", {}, &err);
            CHECK(where && fs::path(*where).filename() == "send-me.txt");
            auto second = mesh::push(base, kToken, local.string(), "media", "rename", {}, &err);
            CHECK(second && fs::path(*second).filename() == "send-me (1).txt");
            auto skipped = mesh::push(base, kToken, local.string(), "media", "skip", {}, &err);
            CHECK(skipped && skipped->empty());
            write_file(local, "newer");
            auto over = mesh::push(base, kToken, local.string(), "media", "overwrite", {}, &err);
            CHECK(over && read_file(media / "send-me.txt") == "newer");
            CHECK(!mesh::push(base, kToken, local.string(), "library", "rename", {}, &err));
            // No half-written files are left lying around.
            for (const auto& e : fs::directory_iterator(media))
                CHECK(e.path().filename().string().find(".part-") == std::string::npos);
        }
        peer.stop();
    } else {
        std::printf("skip: loopback is down here, so the peer checks did not run\n");
    }

    // --- the agent ---------------------------------------------------------------------
    {
        std::vector<mesh::Call> sent;
        std::string agent_id = "agent-1";
        auto fake = [&](const mesh::Call& c) {
            sent.push_back(c);
            mesh::Answer a;
            a.status = 200;
            a.body = c.url.find("/api/agent/register") != std::string::npos ? "{\"agentId\":\"" + agent_id + "\"}"
                                                                              : "{\"update\":false}";
            return a;
        };
        mesh::Config c = cfg;
        c.port = 8899;
        c.bridge = "http://192.0.2.10:8080";
        c.hub = "http://192.0.2.20:8790";
        c.index_s = 10;
        c.announce_s = 5;
        c.checkin_s = 3600;
        c.version = "0.13";
        mesh::Agent agent(c, fake);
        agent.tick(1000);
        auto count = [&](const std::string& path) {
            return std::count_if(sent.begin(), sent.end(),
                                 [&](const mesh::Call& x) { return x.url.find(path) != std::string::npos; });
        };
        CHECK(count("/api/agent/register") == 1);
        CHECK(count("/api/watchdog/report") == 1);
        CHECK(count("/register") == 2); // the bridge's register and the hub's
        CHECK(agent.state().agent_id == "agent-1");
        CHECK(agent.state().bridge_ok && agent.state().hub_ok);
        for (const auto& s : sent) {
            bool to_bridge = s.url.rfind(c.bridge, 0) == 0;
            bool has_token = std::any_of(s.headers.begin(), s.headers.end(),
                                         [](const auto& h) { return h.first == "x-agent-auth" && h.second == kToken; });
            CHECK(to_bridge == has_token); // the token goes to the bridge only
            CHECK(s.body.find(kToken) == std::string::npos);
        }
        auto reg = json::parse(sent[0].body);
        CHECK(reg && (*reg)["hostname"].as_string() == "test-box" && (*reg)["port"].as_int() == 8899);
        CHECK(reg && (*reg)["drives"].size() == 2 && !(*reg)["elevated"].as_bool(true));
        auto idx = json::parse(sent[1].body);
        CHECK(idx && (*idx)["agentId"].as_string() == "agent-1" && (*idx)["entries"].size() > 3);
        auto hub = json::parse(sent[2].body);
        CHECK(hub && (*hub)["standard"].as_int() == 1 && (*hub)["role"].as_string() == "playplay-os");
        CHECK(hub && !(*hub)["autoUpdate"].as_bool(true));

        // Nothing changed: announces go on, the index is not sent again.
        sent.clear();
        agent.tick(1011);
        CHECK(count("/api/agent/register") == 1);
        CHECK(count("/api/watchdog/report") == 0);
        CHECK(count(":8790/register") == 0);
        // A file arrives: the index goes out at the next chance.
        write_file(media / "late.mp4", "late");
        agent.tick(1022);
        CHECK(count("/api/watchdog/report") == 1);
        // The bridge restarted and gave a new id: the whole index again.
        sent.clear();
        agent_id = "agent-2";
        agent.tick(1027);
        agent.tick(1033);
        CHECK(agent.state().agent_id == "agent-2");
        CHECK(count("/api/watchdog/report") == 1);

        // A bridge that can't be reached is reported, not fatal.
        mesh::Agent down(c, [](const mesh::Call&) { return mesh::Answer{0, "", "connection refused"}; });
        down.tick(1);
        CHECK(!down.state().bridge_ok && down.state().bridge_error == "connection refused");

        // With no bridge and no hub, nothing is sent at all.
        sent.clear();
        mesh::Agent quiet(cfg, fake);
        quiet.tick(1);
        quiet.tick(100000);
        CHECK(sent.empty());
    }

    fs::remove_all(root);
    CHECK_DONE();
}
