// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/console/links.hpp"
#include "playplay/console/remote.hpp"
#include "playplay/console/settings.hpp"
#include "playplay/core/tiers.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <sstream>

namespace playplay::console {

namespace {

constexpr char kAlphabet[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789"; // 32 letters: 5 bits each
constexpr std::int64_t kPairMs = 120'000;
constexpr std::int64_t kSkewMs = 60'000;
constexpr std::int64_t kNonceKeepMs = 2 * kSkewMs + 10'000;
constexpr int kBadTries = 3;
constexpr std::size_t kMaxNonces = 20'000;

std::int64_t wall_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

bool is_hex(const std::string& s, std::size_t min, std::size_t max) {
    if (s.size() < min || s.size() > max)
        return false;
    for (char c : s)
        if (!std::isxdigit(static_cast<unsigned char>(c)) || std::isupper(static_cast<unsigned char>(c)))
            return false;
    return true;
}

std::string lower(std::string s) {
    for (char& c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

/// The value of header `name` in a request or response head ("" if absent).
std::string head_value(const std::string& head, const std::string& name) {
    const std::string want = lower(name) + ":";
    std::size_t at = head.find("\r\n");
    while (at != std::string::npos && at + 2 < head.size()) {
        const std::size_t start = at + 2;
        const std::size_t end = head.find("\r\n", start);
        const std::string line = head.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (line.size() >= want.size() && lower(line.substr(0, want.size())) == want) {
            std::string v = line.substr(want.size());
            while (!v.empty() && (v.front() == ' ' || v.front() == '\t'))
                v.erase(v.begin());
            while (!v.empty() && (v.back() == ' ' || v.back() == '\t'))
                v.pop_back();
            return v;
        }
        at = end;
    }
    return {};
}

std::string reason(int code) {
    switch (code) {
    case 200: return "OK";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 413: return "Payload Too Large";
    case 503: return "Service Unavailable";
    default: return "Error";
    }
}

std::string response(int code, const std::string& body, const std::string& extra = {}) {
    return "HTTP/1.1 " + std::to_string(code) + " " + reason(code) +
           "\r\nContent-Type: application/json\r\nContent-Length: " + std::to_string(body.size()) +
           "\r\nCache-Control: no-store\r\nConnection: close\r\n" + extra + "\r\n" + body;
}

std::string error_response(int code, const std::string& why) {
    json::Value o = json::Value::object();
    o["ok"] = false;
    o["error"] = why;
    return response(code, json::dump(o));
}

std::string pair_key(const std::string& code) { return hmac_sha256_hex(code, "playplay-link-pair"); }

std::string trimmed(std::string s) {
    while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' '))
        s.pop_back();
    return s;
}

std::vector<std::string> split_bar(const std::string& line) {
    std::vector<std::string> out;
    std::size_t at = 0;
    while (true) {
        const std::size_t bar = line.find('|', at);
        out.push_back(line.substr(at, bar == std::string::npos ? std::string::npos : bar - at));
        if (bar == std::string::npos)
            break;
        at = bar + 1;
    }
    return out;
}

} // namespace

// ---------------------------------------------------------------- levels

const char* to_string(LinkLevel l) noexcept {
    switch (l) {
    case LinkLevel::Watch: return "watch";
    case LinkLevel::Run: return "run";
    case LinkLevel::Air: return "air";
    }
    return "watch";
}

bool parse_link_level(const std::string& s, LinkLevel& out) noexcept {
    if (s == "watch")
        out = LinkLevel::Watch;
    else if (s == "run")
        out = LinkLevel::Run;
    else if (s == "air")
        out = LinkLevel::Air;
    else
        return false;
    return true;
}

bool link_allows(LinkLevel level, Risk risk) noexcept {
    switch (risk) {
    case Risk::Read: return true;
    case Risk::Change: return level == LinkLevel::Run || level == LinkLevel::Air;
    case Risk::OnAir: return level == LinkLevel::Air;
    case Risk::Remove: return false;
    }
    return false;
}

bool link_name_ok(const std::string& name) noexcept {
    if (name.empty() || name.size() > 40 || name.front() == ' ' || name.back() == ' ')
        return false;
    for (char c : name) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (!(std::isalnum(u) || c == ' ' || c == '.' || c == '-' || c == '_'))
            return false;
    }
    return true;
}

bool link_address_ok(const std::string& address) noexcept {
    const std::size_t colon = address.rfind(':');
    if (colon == std::string::npos || colon == 0 || colon + 1 >= address.size() || address.size() > 21)
        return false;
    const std::string host = address.substr(0, colon), port = address.substr(colon + 1);
    for (char c : port)
        if (!std::isdigit(static_cast<unsigned char>(c)))
            return false;
    const long p = std::strtol(port.c_str(), nullptr, 10);
    in_addr a{};
    return p > 0 && p <= 65535 && port.size() <= 5 && inet_pton(AF_INET, host.c_str(), &a) == 1;
}

// ---------------------------------------------------------------- the book

LinkBook::LinkBook(std::string path) : path_(std::move(path)) {}

bool LinkBook::load(std::string* error) {
    std::lock_guard<std::mutex> l(m_);
    peers_.clear();
    targets_.clear();
    if (path_.empty())
        return true;
    if (::access(path_.c_str(), F_OK) != 0)
        return true; // no links yet
    const std::string text = read_private(path_);
    if (text.empty()) {
        // Present but unreadable, or readable by others: use none of it.
        struct stat st{};
        if (::stat(path_.c_str(), &st) == 0 && st.st_size == 0)
            return true;
        if (error)
            *error = path_ + " isn't private to this user, so no links were loaded";
        return false;
    }
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        line = trimmed(line);
        if (line.empty() || line[0] == '#')
            continue;
        const auto f = split_bar(line);
        if (f.size() != 4 || !link_name_ok(f[1]) || !is_hex(f[3], 64, 64))
            continue;
        if (f[0] == "peer") {
            LinkPeer p;
            p.name = f[1];
            if (!parse_link_level(f[2], p.level))
                continue;
            p.secret = f[3];
            peers_.push_back(std::move(p));
        } else if (f[0] == "link" && link_address_ok(f[2])) {
            targets_.push_back({f[1], f[2], f[3]});
        }
    }
    return true;
}

bool LinkBook::save_locked(std::string* error) const {
    if (path_.empty()) {
        if (error)
            *error = "there is no state folder to keep links in";
        return false;
    }
    std::string out = "# PlayPlay linked boxes. Private: holds the link secrets.\n";
    for (const auto& p : peers_)
        out += "peer|" + p.name + "|" + to_string(p.level) + "|" + p.secret + "\n";
    for (const auto& t : targets_)
        out += "link|" + t.name + "|" + t.address + "|" + t.secret + "\n";
    return write_private(path_, out, error);
}

bool LinkBook::save(std::string* error) const {
    std::lock_guard<std::mutex> l(m_);
    return save_locked(error);
}

std::vector<LinkPeer> LinkBook::peers() const {
    std::lock_guard<std::mutex> l(m_);
    return peers_;
}

std::vector<LinkTarget> LinkBook::targets() const {
    std::lock_guard<std::mutex> l(m_);
    return targets_;
}

bool LinkBook::find_peer(const std::string& name, LinkPeer& out) const {
    std::lock_guard<std::mutex> l(m_);
    for (const auto& p : peers_)
        if (p.name == name) {
            out = p;
            return true;
        }
    return false;
}

bool LinkBook::find_target(const std::string& name, LinkTarget& out) const {
    std::lock_guard<std::mutex> l(m_);
    for (const auto& t : targets_)
        if (t.name == name) {
            out = t;
            return true;
        }
    return false;
}

bool LinkBook::put_peer(const LinkPeer& p, std::string* error) {
    if (!link_name_ok(p.name) || !is_hex(p.secret, 64, 64)) {
        if (error)
            *error = "that link isn't valid";
        return false;
    }
    std::lock_guard<std::mutex> l(m_);
    auto it = std::find_if(peers_.begin(), peers_.end(), [&](const LinkPeer& x) { return x.name == p.name; });
    if (it == peers_.end())
        peers_.push_back(p);
    else
        *it = p;
    return save_locked(error);
}

bool LinkBook::put_target(const LinkTarget& t, std::string* error) {
    if (!link_name_ok(t.name) || !link_address_ok(t.address) || !is_hex(t.secret, 64, 64)) {
        if (error)
            *error = "that link isn't valid";
        return false;
    }
    std::lock_guard<std::mutex> l(m_);
    auto it = std::find_if(targets_.begin(), targets_.end(), [&](const LinkTarget& x) { return x.name == t.name; });
    if (it == targets_.end())
        targets_.push_back(t);
    else
        *it = t;
    return save_locked(error);
}

bool LinkBook::set_level(const std::string& peer, LinkLevel level, std::string* error) {
    std::lock_guard<std::mutex> l(m_);
    for (auto& p : peers_)
        if (p.name == peer) {
            p.level = level;
            return save_locked(error);
        }
    if (error)
        *error = "no linked box called " + peer;
    return false;
}

bool LinkBook::forget_peer(const std::string& name, std::string* error) {
    std::lock_guard<std::mutex> l(m_);
    const auto n = peers_.size();
    peers_.erase(std::remove_if(peers_.begin(), peers_.end(), [&](const LinkPeer& p) { return p.name == name; }),
                 peers_.end());
    if (n == peers_.size()) {
        if (error)
            *error = "no linked box called " + name;
        return false;
    }
    return save_locked(error);
}

bool LinkBook::forget_target(const std::string& name, std::string* error) {
    std::lock_guard<std::mutex> l(m_);
    const auto n = targets_.size();
    targets_.erase(
        std::remove_if(targets_.begin(), targets_.end(), [&](const LinkTarget& t) { return t.name == name; }),
        targets_.end());
    if (n == targets_.size()) {
        if (error)
            *error = "no linked box called " + name;
        return false;
    }
    return save_locked(error);
}

// ---------------------------------------------------------------- codes and signatures

std::string make_pair_code() {
    const std::string r = random_hex(16);
    if (r.size() != 32)
        return {};
    std::string out;
    for (std::size_t i = 0; i < 16; ++i) {
        const unsigned v = unsigned(std::strtoul(r.substr(i * 2, 2).c_str(), nullptr, 16));
        out += kAlphabet[v % 32]; // 256 is a multiple of 32: no bias
        if (i % 4 == 3 && i != 15)
            out += '-';
    }
    return out;
}

std::string normal_pair_code(const std::string& typed) {
    std::string out;
    for (char c : typed) {
        if (c == '-' || c == ' ')
            continue;
        const char u = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        if (!std::strchr(kAlphabet, u) || u == '\0')
            return {};
        out += u;
    }
    if (out.size() != 16)
        return {};
    std::string shown;
    for (std::size_t i = 0; i < 16; ++i) {
        shown += out[i];
        if (i % 4 == 3 && i != 15)
            shown += '-';
    }
    return shown;
}

std::string link_call_sig(const std::string& secret, const std::string& method, const std::string& path,
                          const std::string& time, const std::string& nonce, const std::string& body) {
    return hmac_sha256_hex(secret, method + "\n" + path + "\n" + time + "\n" + nonce + "\n" + sha256_hex(body));
}

std::string link_reply_sig(const std::string& secret, const std::string& nonce, const std::string& body) {
    return hmac_sha256_hex(secret, "reply\n" + nonce + "\n" + sha256_hex(body));
}

// ---------------------------------------------------------------- the server

struct LinkServer::Impl {
    mutable std::mutex m;
    std::string self;
    std::string code;
    std::int64_t code_until = 0;
    int bad = 0;
    struct Pending {
        std::string name, na, nb;
        std::int64_t at = 0;
    };
    std::vector<Pending> pending;
    std::map<std::string, std::int64_t> nonces;
    std::vector<Note> notes;

    int fd = -1;
    std::atomic<bool> stop{false};
    std::atomic<bool> running{false};
    std::thread th;
    std::mutex conn_m;
    std::condition_variable conn_cv;
    int conns = 0;

    bool open_at(std::int64_t now) const { return !code.empty() && now < code_until; }
    void close() {
        code.clear();
        code_until = 0;
        bad = 0;
        pending.clear();
    }
    void note(std::string level, std::string text) {
        notes.push_back({std::move(level), std::move(text)});
        if (notes.size() > 50)
            notes.erase(notes.begin());
    }
};

LinkServer::LinkServer(LinkBook& book, Actions& actions, std::string self_name, Options opt)
    : d_(std::make_unique<Impl>()), book_(book), actions_(actions), opt_(std::move(opt)) {
    if (!opt_.clock)
        opt_.clock = wall_ms;
    d_->self = std::move(self_name);
}

LinkServer::~LinkServer() { stop(); }

void LinkServer::set_name(std::string name) {
    std::lock_guard<std::mutex> l(d_->m);
    d_->self = std::move(name);
}

std::string LinkServer::open_pairing() {
    std::lock_guard<std::mutex> l(d_->m);
    d_->close();
    d_->code = make_pair_code();
    d_->code_until = d_->code.empty() ? 0 : opt_.clock() + kPairMs;
    return d_->code;
}

void LinkServer::close_pairing() {
    std::lock_guard<std::mutex> l(d_->m);
    d_->close();
}

std::string LinkServer::pairing_code() const {
    std::lock_guard<std::mutex> l(d_->m);
    return d_->open_at(opt_.clock()) ? d_->code : std::string();
}

std::int64_t LinkServer::pairing_until_ms() const {
    std::lock_guard<std::mutex> l(d_->m);
    return d_->open_at(opt_.clock()) ? d_->code_until : 0;
}

std::vector<LinkServer::Note> LinkServer::take_notes() {
    std::lock_guard<std::mutex> l(d_->m);
    std::vector<Note> out;
    out.swap(d_->notes);
    return out;
}

std::string LinkServer::handle(const std::string& full, std::uint32_t ipv4) {
    if (opt_.lan_only && !RemoteDesktop::lan_address(ipv4))
        return error_response(403, "this box only takes links from its own network");
    const std::size_t hend = full.find("\r\n\r\n");
    if (hend == std::string::npos)
        return error_response(400, "bad request");
    const std::string head = full.substr(0, hend + 2);
    const std::string body = full.substr(hend + 4);
    const std::string line = head.substr(0, head.find("\r\n"));
    const std::size_t sp1 = line.find(' '), sp2 = sp1 == std::string::npos ? sp1 : line.find(' ', sp1 + 1);
    if (sp1 == std::string::npos || sp2 == std::string::npos)
        return error_response(400, "bad request");
    const std::string method = line.substr(0, sp1), path = line.substr(sp1 + 1, sp2 - sp1 - 1);
    const std::int64_t now = opt_.clock();

    if (path == "/link/info") {
        if (method != "GET")
            return error_response(405, "use GET");
        json::Value o = json::Value::object();
        std::lock_guard<std::mutex> l(d_->m);
        o["name"] = d_->self;
        o["product"] = "PlayPlay OS";
        o["pairing"] = d_->open_at(now);
        return response(200, json::dump(o));
    }
    if (path != "/link/hello" && path != "/link/confirm" && path != "/link/call")
        return error_response(404, "no such link route");
    if (method != "POST")
        return error_response(405, "use POST");
    json::ParseError pe;
    const auto v = json::parse(body, &pe);
    if (!v || !v->is_object())
        return error_response(400, "send a JSON object");

    if (path == "/link/hello") {
        const std::string name = (*v)["name"].str(), na = (*v)["nonce"].str();
        if (!link_name_ok(name) || !is_hex(na, 32, 32))
            return error_response(400, "send {\"name\", \"nonce\"}");
        std::lock_guard<std::mutex> l(d_->m);
        if (!d_->open_at(now))
            return error_response(403, "this box isn't taking new links; show a pairing code in its Settings first");
        if (name == d_->self)
            return error_response(400, "both boxes have the same name; rename one in Settings first");
        const std::string nb = random_hex(16);
        if (nb.empty())
            return error_response(503, "no random numbers right now");
        auto& pend = d_->pending;
        pend.erase(std::remove_if(pend.begin(), pend.end(),
                                  [&](const Impl::Pending& p) { return p.name == name || now - p.at > kPairMs; }),
                   pend.end());
        if (pend.size() >= 8)
            pend.erase(pend.begin());
        pend.push_back({name, na, nb, now});
        const std::string k0 = pair_key(normal_pair_code(d_->code));
        json::Value o = json::Value::object();
        o["name"] = d_->self;
        o["nonce"] = nb;
        o["proof"] = hmac_sha256_hex(k0, "B|" + na + "|" + nb + "|" + name + "|" + d_->self);
        return response(200, json::dump(o));
    }

    if (path == "/link/confirm") {
        const std::string name = (*v)["name"].str(), na = (*v)["nonce"].str(), proof = (*v)["proof"].str();
        if (!link_name_ok(name) || !is_hex(na, 32, 32) || !is_hex(proof, 64, 64))
            return error_response(400, "send {\"name\", \"nonce\", \"proof\"}");
        std::lock_guard<std::mutex> l(d_->m);
        if (!d_->open_at(now))
            return error_response(403, "this box isn't taking new links; show a pairing code in its Settings first");
        auto it = std::find_if(d_->pending.begin(), d_->pending.end(),
                               [&](const Impl::Pending& p) { return p.name == name && p.na == na; });
        if (it == d_->pending.end())
            return error_response(403, "say hello first");
        const Impl::Pending p = *it;
        d_->pending.erase(it);
        const std::string k0 = pair_key(normal_pair_code(d_->code));
        const std::string want = hmac_sha256_hex(k0, "A|" + na + "|" + p.nb + "|" + name + "|" + d_->self);
        if (!same_secret(proof, want)) {
            if (++d_->bad >= kBadTries) {
                d_->close();
                d_->note("warning", "A box called " + name +
                                        " tried a wrong pairing code three times, so the code is spent. Show a new one to link a box.");
                return error_response(403, "wrong code three times; the code is spent");
            }
            return error_response(403, "that isn't the code this box shows");
        }
        LinkPeer peer;
        peer.name = name;
        peer.level = LinkLevel::Watch;
        peer.secret = hmac_sha256_hex(k0, "S|" + na + "|" + p.nb);
        std::string why;
        if (!book_.put_peer(peer, &why))
            return error_response(503, "couldn't keep the link: " + why);
        d_->close();
        d_->note("info", name + " is linked to this box. It can watch; Settings changes what it can do.");
        json::Value o = json::Value::object();
        o["ok"] = true;
        o["level"] = to_string(peer.level);
        return response(200, json::dump(o));
    }

    // A signed call.
    const std::string from = head_value(head, "X-PP-From"), time = head_value(head, "X-PP-Time"),
                      nonce = head_value(head, "X-PP-Nonce"), sig = head_value(head, "X-PP-Sig");
    LinkPeer peer;
    if (!link_name_ok(from) || !book_.find_peer(from, peer))
        return error_response(401, "this box isn't linked to one called that");
    char* end = nullptr;
    const long long secs = std::strtoll(time.c_str(), &end, 10);
    if (time.empty() || *end || time.size() > 12)
        return error_response(401, "the call has no time on it");
    if (std::llabs(secs * 1000 - now) > kSkewMs)
        return error_response(401, "the two boxes' clocks are more than a minute apart");
    if (!is_hex(nonce, 32, 64))
        return error_response(401, "the call has no one-time number");
    if (!same_secret(sig, link_call_sig(peer.secret, method, path, time, nonce, body)))
        return error_response(401, "the call isn't signed with this link's secret");
    {
        std::lock_guard<std::mutex> l(d_->m);
        for (auto it = d_->nonces.begin(); it != d_->nonces.end();)
            it = now - it->second > kNonceKeepMs ? d_->nonces.erase(it) : std::next(it);
        if (d_->nonces.count(from + "|" + nonce))
            return error_response(401, "that call was already made once");
        if (d_->nonces.size() >= kMaxNonces)
            return error_response(503, "too many calls; try again in a minute");
        d_->nonces[from + "|" + nonce] = now;
    }

    // From here on every answer is signed, so the caller can trust a refusal too.
    auto reply = [&](int code, json::Value o) {
        const std::string b = json::dump(o);
        return response(code, b, "X-PP-Sig: " + link_reply_sig(peer.secret, nonce, b) + "\r\n");
    };
    auto refuse = [&](const std::string& why) {
        json::Value o = json::Value::object();
        o["ok"] = false;
        o["error"] = why;
        return reply(403, std::move(o));
    };
    const std::string action = (*v)["action"].str();
    const json::Value* a = v->find("args");
    const bool read_only = (*v)["read_only"].as_bool(false);
    if (action.empty())
        return refuse("send {\"action\": \"name\", \"args\": {...}}");
    if (action.rfind("links.", 0) == 0)
        return refuse("links are only changed in Settings on each box");
    const auto spec = actions_.spec(action);
    if (!spec)
        return refuse("no action called " + action);
    if (spec->internal)
        return refuse(action + " is only for this box's own operator");
    if (read_only && spec->risk != Risk::Read)
        return refuse(action + " changes things, and this call only looks");
    if (!link_allows(peer.level, spec->risk)) {
        const std::string can = peer.level == LinkLevel::Watch ? "only watch"
                                : peer.level == LinkLevel::Run ? "watch and change things that aren't on air"
                                                               : "watch and change what goes out";
        return refuse(spec->risk == Risk::Remove ? action + " removes things, which no linked box may do"
                                                 : from + " may " + can + " here; " + action + " needs more");
    }
    const ActionResult r = actions_.call_wait(action, a ? *a : json::Value::object(), "link:" + from);
    json::Value o = json::Value::object();
    o["ok"] = r.ok;
    if (r.ok)
        o["result"] = r.value;
    else
        o["error"] = r.error;
    return reply(200, std::move(o));
}

bool LinkServer::start(std::string* error) {
    if (d_->running)
        return true;
    const std::size_t colon = opt_.listen.rfind(':');
    const std::string host = colon == std::string::npos ? "0.0.0.0" : opt_.listen.substr(0, colon);
    const int port = std::atoi(colon == std::string::npos ? opt_.listen.c_str() : opt_.listen.c_str() + colon + 1);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(static_cast<std::uint16_t>(port));
    if (port <= 0 || port > 65535 || inet_pton(AF_INET, host.c_str(), &a.sin_addr) != 1) {
        if (error)
            *error = "bad listen address: " + opt_.listen;
        return false;
    }
    const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    const int one = 1;
    if (fd >= 0)
        ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    if (fd < 0 || ::bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 || ::listen(fd, 16) != 0) {
        if (error)
            *error = "can't listen on " + opt_.listen + ": " + std::strerror(errno);
        if (fd >= 0)
            ::close(fd);
        return false;
    }
    d_->fd = fd;
    d_->stop = false;
    d_->running = true;
    d_->th = std::thread([this] {
        core::set_thread_tier(core::Tier::Ui);
        while (!d_->stop) {
            pollfd p{d_->fd, POLLIN, 0};
            if (::poll(&p, 1, 200) <= 0)
                continue;
            sockaddr_in from{};
            socklen_t fl = sizeof from;
            const int c = ::accept4(d_->fd, reinterpret_cast<sockaddr*>(&from), &fl, SOCK_CLOEXEC);
            if (c < 0)
                continue;
            const std::uint32_t ip = ntohl(from.sin_addr.s_addr);
            {
                std::lock_guard<std::mutex> l(d_->conn_m);
                if (d_->conns >= 8 || (opt_.lan_only && !RemoteDesktop::lan_address(ip))) {
                    ::close(c);
                    continue;
                }
                ++d_->conns;
            }
            std::thread([this, c, ip] {
                core::set_thread_tier(core::Tier::Ui);
                timeval tv{3, 0};
                ::setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
                tv = timeval{20, 0};
                ::setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
                std::string req;
                char buf[8192];
                while (req.size() < 16384 && req.find("\r\n\r\n") == std::string::npos) {
                    const ssize_t n = ::recv(c, buf, sizeof buf, 0);
                    if (n <= 0)
                        break;
                    req.append(buf, static_cast<std::size_t>(n));
                }
                const std::size_t hend = req.find("\r\n\r\n");
                std::string out;
                if (hend != std::string::npos) {
                    const std::string len = head_value(req.substr(0, hend + 2), "Content-Length");
                    char* end = nullptr;
                    const unsigned long long want = len.empty() ? 0 : std::strtoull(len.c_str(), &end, 10);
                    if (!len.empty() && (*end || want > (1u << 20))) {
                        out = error_response(413, "body too large (1 MB at most)");
                    } else {
                        while (req.size() - (hend + 4) < want) {
                            const ssize_t n = ::recv(c, buf, sizeof buf, 0);
                            if (n <= 0)
                                break;
                            req.append(buf, static_cast<std::size_t>(n));
                        }
                        req.resize(std::min<std::size_t>(req.size(), hend + 4 + want));
                        out = handle(req, ip);
                    }
                }
                std::size_t at = 0;
                while (at < out.size()) {
                    const ssize_t n = ::send(c, out.data() + at, out.size() - at, MSG_NOSIGNAL);
                    if (n <= 0)
                        break;
                    at += static_cast<std::size_t>(n);
                }
                ::close(c);
                std::lock_guard<std::mutex> l(d_->conn_m);
                --d_->conns;
                d_->conn_cv.notify_all();
            }).detach();
        }
    });
    return true;
}

void LinkServer::stop() {
    if (!d_->running)
        return;
    d_->stop = true;
    if (d_->th.joinable())
        d_->th.join();
    {
        std::unique_lock<std::mutex> l(d_->conn_m);
        d_->conn_cv.wait_for(l, std::chrono::seconds(30), [this] { return d_->conns == 0; });
    }
    if (d_->fd >= 0)
        ::close(d_->fd);
    d_->fd = -1;
    d_->running = false;
}

bool LinkServer::running() const noexcept { return d_->running; }

// ---------------------------------------------------------------- the client

bool link_send_tcp(const std::string& address, const std::string& request, std::string& out, std::string& error) {
    if (!link_address_ok(address)) {
        error = "\"" + address + "\" isn't an address like 192.0.2.10:8092";
        return false;
    }
    const std::size_t colon = address.rfind(':');
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(static_cast<std::uint16_t>(std::atoi(address.c_str() + colon + 1)));
    inet_pton(AF_INET, address.substr(0, colon).c_str(), &a.sin_addr);
    const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        error = std::strerror(errno);
        return false;
    }
    timeval tv{10, 0};
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) {
        error = "no PlayPlay box is answering at " + address + " (" + std::strerror(errno) + ")";
        ::close(fd);
        return false;
    }
    std::size_t at = 0;
    while (at < request.size()) {
        const ssize_t n = ::send(fd, request.data() + at, request.size() - at, MSG_NOSIGNAL);
        if (n <= 0) {
            error = "the connection to " + address + " broke";
            ::close(fd);
            return false;
        }
        at += static_cast<std::size_t>(n);
    }
    out.clear();
    char buf[16384];
    while (out.size() < (8u << 20)) {
        const ssize_t n = ::recv(fd, buf, sizeof buf, 0);
        if (n <= 0)
            break;
        out.append(buf, static_cast<std::size_t>(n));
    }
    ::close(fd);
    if (out.empty()) {
        error = address + " didn't answer";
        return false;
    }
    return true;
}

LinkClient::LinkClient(LinkBook& book, std::string self_name, LinkSend send, std::function<std::int64_t()> clock)
    : book_(book), self_(std::move(self_name)), send_(std::move(send)), clock_(std::move(clock)) {
    if (!send_)
        send_ = link_send_tcp;
    if (!clock_)
        clock_ = wall_ms;
}

void LinkClient::set_name(std::string name) {
    std::lock_guard<std::mutex> l(m_);
    self_ = std::move(name);
}

bool LinkClient::exchange(const std::string& address, const std::string& method, const std::string& path,
                          const std::string& body, const std::vector<std::pair<std::string, std::string>>& headers,
                          int& code, std::string& out_body, std::string& out_head, std::string& error) {
    std::string req = method + " " + path + " HTTP/1.1\r\nHost: " + address + "\r\nConnection: close\r\n";
    if (method == "POST")
        req += "Content-Type: application/json\r\nContent-Length: " + std::to_string(body.size()) + "\r\n";
    for (const auto& h : headers)
        req += h.first + ": " + h.second + "\r\n";
    req += "\r\n" + body;
    std::string resp;
    if (!send_(address, req, resp, error))
        return false;
    const std::size_t hend = resp.find("\r\n\r\n");
    if (resp.rfind("HTTP/1.", 0) != 0 || hend == std::string::npos || resp.size() < 12) {
        error = address + " didn't answer like a PlayPlay box";
        return false;
    }
    code = std::atoi(resp.c_str() + 9);
    out_head = resp.substr(0, hend + 2);
    out_body = resp.substr(hend + 4);
    const std::string len = head_value(out_head, "Content-Length");
    if (!len.empty()) {
        const unsigned long long want = std::strtoull(len.c_str(), nullptr, 10);
        if (want < out_body.size())
            out_body.resize(static_cast<std::size_t>(want));
    }
    return true;
}

bool LinkClient::info(const std::string& address, json::Value& out, std::string& error) {
    int code = 0;
    std::string body, head;
    if (!exchange(address, "GET", "/link/info", "", {}, code, body, head, error))
        return false;
    const auto v = json::parse(body);
    if (code != 200 || !v || !v->is_object() || (*v)["product"].str() != "PlayPlay OS") {
        error = address + " isn't a PlayPlay box taking links";
        return false;
    }
    out = *v;
    return true;
}

bool LinkClient::pair(const std::string& address, const std::string& typed, std::string& name, std::string& error) {
    const std::string code = normal_pair_code(typed);
    if (code.empty()) {
        error = "a pairing code is 16 letters and digits, like ABCD-EFGH-JKMN-PQRS";
        return false;
    }
    if (!link_address_ok(address)) {
        error = "\"" + address + "\" isn't an address like 192.0.2.10:8092";
        return false;
    }
    std::string self;
    {
        std::lock_guard<std::mutex> l(m_);
        self = self_;
    }
    if (!link_name_ok(self)) {
        error = "give this box a name in Settings first (letters, digits, spaces, dots and dashes)";
        return false;
    }
    const std::string na = random_hex(16);
    if (na.empty()) {
        error = "no random numbers right now";
        return false;
    }
    const std::string k0 = pair_key(code);
    json::Value hello = json::Value::object();
    hello["name"] = self;
    hello["nonce"] = na;
    int status = 0;
    std::string body, head;
    if (!exchange(address, "POST", "/link/hello", json::dump(hello), {}, status, body, head, error))
        return false;
    auto v = json::parse(body);
    if (!v || !v->is_object()) {
        error = address + " didn't answer like a PlayPlay box";
        return false;
    }
    if (status != 200) {
        error = (*v)["error"].str("the box said no");
        return false;
    }
    const std::string other = (*v)["name"].str(), nb = (*v)["nonce"].str(), proof = (*v)["proof"].str();
    if (!link_name_ok(other) || !is_hex(nb, 32, 32) ||
        !same_secret(proof, hmac_sha256_hex(k0, "B|" + na + "|" + nb + "|" + self + "|" + other))) {
        error = "that code doesn't match the one the box at " + address + " shows";
        return false;
    }
    json::Value confirm = json::Value::object();
    confirm["name"] = self;
    confirm["nonce"] = na;
    confirm["proof"] = hmac_sha256_hex(k0, "A|" + na + "|" + nb + "|" + self + "|" + other);
    if (!exchange(address, "POST", "/link/confirm", json::dump(confirm), {}, status, body, head, error))
        return false;
    v = json::parse(body);
    if (status != 200 || !v || !(*v)["ok"].as_bool()) {
        error = v ? (*v)["error"].str("the box said no") : std::string("the box said no");
        return false;
    }
    LinkTarget t{other, address, hmac_sha256_hex(k0, "S|" + na + "|" + nb)};
    if (!book_.put_target(t, &error))
        return false;
    name = other;
    return true;
}

ActionResult LinkClient::call(const std::string& box, const std::string& action, const json::Value& args,
                              bool read_only) {
    LinkTarget t;
    if (!book_.find_target(box, t))
        return ActionResult::fail("this box isn't linked to one called " + box);
    std::string self;
    {
        std::lock_guard<std::mutex> l(m_);
        self = self_;
    }
    json::Value o = json::Value::object();
    o["action"] = action;
    o["args"] = args.is_null() ? json::Value::object() : args;
    if (read_only)
        o["read_only"] = true;
    const std::string body = json::dump(o);
    const std::string time = std::to_string(clock_() / 1000);
    const std::string nonce = random_hex(16);
    if (nonce.empty())
        return ActionResult::fail("no random numbers right now");
    const std::string path = "/link/call";
    int status = 0;
    std::string rbody, head, error;
    if (!exchange(t.address, "POST", path, body,
                  {{"X-PP-From", self},
                   {"X-PP-Time", time},
                   {"X-PP-Nonce", nonce},
                   {"X-PP-Sig", link_call_sig(t.secret, "POST", path, time, nonce, body)}},
                  status, rbody, head, error))
        return ActionResult::fail(box + ": " + error);
    const auto v = json::parse(rbody);
    const std::string sig = head_value(head, "X-PP-Sig");
    if (sig.empty() || !same_secret(sig, link_reply_sig(t.secret, nonce, rbody))) {
        // Unsigned: a refusal before the other box knew it was us, or not
        // the other box at all. Either way nothing here is trusted.
        const std::string said = v && v->is_object() ? (*v)["error"].str() : std::string();
        return ActionResult::fail(box + " refused the call" + (said.empty() ? std::string() : ": " + said));
    }
    if (!v || !v->is_object())
        return ActionResult::fail(box + " sent back something that isn't JSON");
    if (!(*v)["ok"].as_bool())
        return ActionResult::fail(box + ": " + (*v)["error"].str("refused"));
    const json::Value* res = v->find("result");
    return ActionResult::done(res ? *res : json::Value(true));
}

// ---------------------------------------------------------------- jobs

struct LinkJobs::Impl {
    struct Job {
        std::uint64_t id = 0;
        std::string kind, box, action, address, code;
        json::Value args;
        bool read_only = false;
    };
    LinkClient& client;
    mutable std::mutex m;
    std::condition_variable cv, idle_cv;
    std::deque<Job> queue;
    std::uint64_t running = 0;
    std::deque<Done> done;     ///< not yet taken
    std::deque<Done> history;  ///< the last 50, for status()
    std::uint64_t next = 1;
    bool stop = false;
    std::thread th;
    explicit Impl(LinkClient& c) : client(c) {}
};

LinkJobs::LinkJobs(LinkClient& client) : d_(std::make_unique<Impl>(client)) {
    d_->th = std::thread([this] {
        core::set_thread_tier(core::Tier::Ui);
        std::unique_lock<std::mutex> l(d_->m);
        while (true) {
            d_->cv.wait(l, [this] { return d_->stop || !d_->queue.empty(); });
            if (d_->stop)
                break;
            Impl::Job j = std::move(d_->queue.front());
            d_->queue.pop_front();
            d_->running = j.id;
            l.unlock();
            Done out;
            out.id = j.id;
            out.kind = j.kind;
            out.action = j.action;
            if (j.kind == "pair") {
                std::string name, err;
                if (d_->client.pair(j.address, j.code, name, err)) {
                    out.box = name;
                    out.result = ActionResult::done(json::Value(name));
                } else {
                    out.result = ActionResult::fail(err);
                }
            } else {
                out.box = j.box;
                const auto wall = [] {
                    return std::int64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
                                            std::chrono::system_clock::now().time_since_epoch())
                                            .count());
                };
                out.sent_ms = wall();
                out.result = d_->client.call(j.box, j.action, j.args, j.read_only);
                out.answered_ms = wall();
            }
            l.lock();
            d_->running = 0;
            d_->done.push_back(out);
            if (d_->done.size() > 200)
                d_->done.pop_front();
            d_->history.push_back(std::move(out));
            if (d_->history.size() > 50)
                d_->history.pop_front();
            d_->idle_cv.notify_all();
        }
    });
}

LinkJobs::~LinkJobs() {
    {
        std::lock_guard<std::mutex> l(d_->m);
        d_->stop = true;
        d_->queue.clear();
    }
    d_->cv.notify_all();
    if (d_->th.joinable())
        d_->th.join();
}

std::uint64_t LinkJobs::call(const std::string& box, const std::string& action, const json::Value& args,
                             bool read_only) {
    std::lock_guard<std::mutex> l(d_->m);
    if (d_->queue.size() >= 64)
        return 0;
    Impl::Job j;
    j.id = d_->next++;
    j.kind = "call";
    j.box = box;
    j.action = action;
    j.args = args;
    j.read_only = read_only;
    d_->queue.push_back(std::move(j));
    d_->cv.notify_all();
    return d_->next - 1;
}

std::uint64_t LinkJobs::pair(const std::string& address, const std::string& code) {
    std::lock_guard<std::mutex> l(d_->m);
    if (d_->queue.size() >= 64)
        return 0;
    Impl::Job j;
    j.id = d_->next++;
    j.kind = "pair";
    j.address = address;
    j.code = code;
    d_->queue.push_back(std::move(j));
    d_->cv.notify_all();
    return d_->next - 1;
}

std::vector<LinkJobs::Done> LinkJobs::take_done() {
    std::lock_guard<std::mutex> l(d_->m);
    std::vector<Done> out(d_->done.begin(), d_->done.end());
    d_->done.clear();
    return out;
}

json::Value LinkJobs::status(std::uint64_t id) const {
    json::Value o = json::Value::object();
    o["job"] = std::int64_t(id);
    std::lock_guard<std::mutex> l(d_->m);
    if (d_->running == id && id != 0) {
        o["state"] = "running";
        return o;
    }
    for (const auto& j : d_->queue)
        if (j.id == id) {
            o["state"] = "waiting";
            return o;
        }
    for (const auto& h : d_->history)
        if (h.id == id) {
            o["state"] = "done";
            o["box"] = h.box;
            if (!h.action.empty())
                o["action"] = h.action;
            o["ok"] = h.result.ok;
            if (h.result.ok)
                o["result"] = h.result.value;
            else
                o["error"] = h.result.error;
            return o;
        }
    o["state"] = "unknown";
    return o;
}

void LinkJobs::drain() {
    std::unique_lock<std::mutex> l(d_->m);
    d_->idle_cv.wait(l, [this] { return d_->queue.empty() && d_->running == 0; });
}

} // namespace playplay::console
