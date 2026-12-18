// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/console/console.hpp"
#include "playplay/core/tiers.hpp"
#include "playplay/console/actions.hpp"
#include "playplay/console/settings.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <chrono>
#include <map>

namespace playplay::console {

extern const char* const kControlPage;
extern const char* const kShowControlPage;

void ControlBus::push(Command c) {
    std::lock_guard<std::mutex> l(m_);
    if (cmds_.size() < 64)
        cmds_.push_back(std::move(c));
}

std::vector<Command> ControlBus::take() {
    std::lock_guard<std::mutex> l(m_);
    std::vector<Command> out;
    out.swap(cmds_);
    return out;
}

void ControlBus::publish(const State& s, const Frame* small) {
    std::lock_guard<std::mutex> l(m_);
    st_ = s;
    if (small && small->data) {
        w_ = small->desc.width;
        h_ = small->desc.height;
        px_.resize(std::size_t(w_) * h_ * 4);
        for (std::uint32_t y = 0; y < h_; ++y)
            std::memcpy(px_.data() + std::size_t(y) * w_ * 4,
                        reinterpret_cast<const std::uint8_t*>(small->data) + std::size_t(y) * small->stride,
                        std::size_t(w_) * 4);
    }
}

State ControlBus::state() const {
    std::lock_guard<std::mutex> l(m_);
    return st_;
}

std::string ControlBus::screen_bmp() const {
    std::lock_guard<std::mutex> l(m_);
    if (px_.empty())
        return {};
    const std::uint32_t row = w_ * 4, size = 54 + row * h_;
    std::string b(54, '\0');
    auto put32 = [&](std::size_t at, std::uint32_t v) {
        for (int i = 0; i < 4; ++i)
            b[at + std::size_t(i)] = static_cast<char>((v >> (8 * i)) & 0xFF);
    };
    b[0] = 'B';
    b[1] = 'M';
    put32(2, size);
    put32(10, 54);
    put32(14, 40);
    put32(18, w_);
    put32(22, h_); // bottom-up rows
    b[26] = 1;     // planes
    b[28] = 32;    // bits per pixel
    put32(34, row * h_);
    b.reserve(size);
    for (std::uint32_t y = h_; y-- > 0;)
        b.append(reinterpret_cast<const char*>(px_.data() + std::size_t(y) * row), row);
    return b;
}

std::string url_decode(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '+') {
            out += ' ';
        } else if (s[i] == '%' && i + 2 < s.size() && std::isxdigit(static_cast<unsigned char>(s[i + 1])) &&
                   std::isxdigit(static_cast<unsigned char>(s[i + 2]))) {
            out += static_cast<char>(std::stoi(s.substr(i + 1, 2), nullptr, 16));
            i += 2;
        } else {
            out += s[i];
        }
    }
    return out;
}

std::string json_escape(const std::string& s) {
    std::string o;
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') {
            o += '\\';
            o += static_cast<char>(c);
        } else if (c < 0x20) {
            char b[8];
            std::snprintf(b, sizeof b, "\\u%04x", c);
            o += b;
        } else {
            o += static_cast<char>(c);
        }
    }
    return o;
}

namespace {

std::string response(int code, const char* type, const std::string& body, const char* extra = "") {
    const char* text = code == 200 ? "OK" : code == 400 ? "Bad Request" : code == 403 ? "Forbidden" : code == 404 ? "Not Found" : code == 405 ? "Method Not Allowed" : "Service Unavailable";
    char head[512];
    std::snprintf(head, sizeof head,
                  "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nCache-Control: no-store\r\n"
                  "X-Content-Type-Options: nosniff\r\nConnection: close\r\n%s\r\n",
                  code, text, type, body.size(), extra);
    return head + body;
}

std::string state_json(const State& s) {
    std::string j = "{\"sources\":[";
    for (std::size_t i = 0; i < s.sources.size(); ++i)
        j += (i ? ",\"" : "\"") + json_escape(s.sources[i]) + "\"";
    j += "],\"program\":" + std::to_string(s.program) + ",\"preview\":" + std::to_string(s.preview) +
         ",\"in_transition\":" + (s.in_transition ? "true" : "false") +
         ",\"lower_third\":" + (s.lower_third ? "true" : "false") + ",\"crawl\":" + (s.crawl ? "true" : "false") +
         ",\"l3_name\":\"" + json_escape(s.l3_name) + "\",\"l3_title\":\"" + json_escape(s.l3_title) +
         "\",\"crawl_text\":\"" + json_escape(s.crawl_text) + "\",\"format\":\"" + json_escape(s.format) +
         "\",\"browser\":\"" + json_escape(s.browser) + "\",\"selftest\":\"" + json_escape(s.selftest) +
         "\",\"frames\":" + std::to_string(s.frames) + ",\"late\":" + std::to_string(s.late) +
         ",\"tick_us\":" + std::to_string(s.tick_us) + ",\"cast\":\"" + json_escape(s.cast) +
         "\",\"cast_scanning\":" + (s.cast_scanning ? "true" : "false") + ",\"screens\":[";
    for (std::size_t i = 0; i < s.screens.size(); ++i) {
        const CastScreen& sc = s.screens[i];
        j += std::string(i ? "," : "") + "{\"id\":\"" + json_escape(sc.id) + "\",\"name\":\"" + json_escape(sc.name) +
             "\",\"kind\":\"" + json_escape(sc.kind) + "\",\"model\":\"" + json_escape(sc.model) +
             "\",\"address\":\"" + json_escape(sc.address) + "\",\"state\":\"" + json_escape(sc.state) +
             "\",\"casting\":" + (sc.casting ? "true" : "false") + "}";
    }
    j += "]}";
    return j;
}

} // namespace

namespace {

std::string lower_text(std::string s) {
    for (char& c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

/// A header's value ("" when absent), the name matched without case.
std::string header(const std::string& head, const std::string& name) {
    const std::string low = lower_text(head), want = "\r\n" + lower_text(name) + ":";
    const std::size_t at = low.find(want);
    if (at == std::string::npos)
        return {};
    std::size_t b = at + want.size();
    const std::size_t e = head.find("\r\n", b);
    while (b < e && (head[b] == ' ' || head[b] == '\t'))
        ++b;
    std::size_t end = e == std::string::npos ? head.size() : e;
    while (end > b && (head[end - 1] == ' ' || head[end - 1] == '\t'))
        --end;
    return head.substr(b, end - b);
}

std::string json_response(int code, const json::Value& v) { return response(code, "application/json", json::dump(v)); }

std::string json_error(int code, const std::string& why) {
    json::Value o = json::Value::object();
    o["ok"] = false;
    o["error"] = why;
    return json_response(code, o);
}

} // namespace

void WebControl::set_actions(Actions* actions, std::string token) {
    actions_ = actions;
    set_token(std::move(token));
}

void WebControl::set_token(std::string token) {
    std::lock_guard<std::mutex> l(token_m_);
    token_ = std::move(token);
}

std::string WebControl::token() const {
    std::lock_guard<std::mutex> l(token_m_);
    return token_;
}

std::string WebControl::api(const std::string& method, const std::string& path, const std::string& query,
                            const std::string& head, const std::string& body) {
    const std::string want = token();
    if (!actions_ || want.empty())
        return json_error(404, "the API is off on this console");
    const std::string auth = header(head, "Authorization");
    if (auth.size() < 8 || lower_text(auth.substr(0, 7)) != "bearer " || !same_secret(auth.substr(7), want))
        return json_error(401, "this needs the console's API token (Authorization: Bearer ...)");
    std::map<std::string, std::string> args;
    std::size_t at = 0;
    while (at < query.size()) {
        std::size_t amp = query.find('&', at);
        if (amp == std::string::npos)
            amp = query.size();
        const std::string kv = query.substr(at, amp - at);
        const std::size_t eq = kv.find('=');
        args[url_decode(kv.substr(0, eq))] = eq == std::string::npos ? "" : url_decode(kv.substr(eq + 1));
        at = amp + 1;
    }
    if (path == "/mcp") {
        if (method != "POST")
            return response(405, "text/plain", "use POST\n", "Allow: POST\r\n");
        const std::string out = mcp_handle(*actions_, body, "mcp");
        return out.empty() ? response(202, "application/json", "") : response(200, "application/json", out);
    }
    if (method == "GET" && path == "/api/v1/actions")
        return json_response(200, actions_->catalog());
    if (method == "GET" && path == "/api/v1/events") {
        const std::uint64_t after = std::strtoull(args["after"].c_str(), nullptr, 10);
        json::Value out = json::Value::array();
        for (const auto& e : actions_->events_since(after)) {
            json::Value o = json::Value::object();
            o["seq"] = std::int64_t(e.seq);
            o["name"] = e.name;
            o["data"] = e.data;
            o["at_ms"] = e.at_ms;
            out.push(std::move(o));
        }
        return json_response(200, out);
    }
    if (method == "GET" && path == "/api/v1/log") {
        json::Value out = json::Value::array();
        for (const auto& l : actions_->log()) {
            json::Value o = json::Value::object();
            o["at_ms"] = l.at_ms;
            o["who"] = l.who;
            o["action"] = l.name;
            o["ok"] = l.ok;
            if (!l.error.empty())
                o["error"] = l.error;
            out.push(std::move(o));
        }
        return json_response(200, out);
    }
    if (path == "/api/v1/call") {
        if (method != "POST")
            return response(405, "text/plain", "use POST\n", "Allow: POST\r\n");
        json::ParseError pe;
        const auto v = json::parse(body, &pe);
        if (!v || !v->is_object() || !(*v)["action"].is_string())
            return json_error(400, "send JSON {\"action\": \"name\", \"args\": {...}}");
        const json::Value* a = v->find("args");
        const json::Value call_args = a ? *a : json::Value::object();
        const std::string who = header(head, "X-PlayPlay-Who");
        const ActionResult r =
            actions_->call_wait((*v)["action"].str(), call_args, who.empty() ? "api" : "api:" + who.substr(0, 40));
        json::Value o = json::Value::object();
        o["ok"] = r.ok;
        if (r.ok)
            o["result"] = r.value;
        else
            o["error"] = r.error;
        return json_response(r.ok ? 200 : 422, o);
    }
    return json_error(404, "no such API route");
}

std::string WebControl::handle(const std::string& full) {
    const std::size_t hend = full.find("\r\n\r\n");
    const std::string req = hend == std::string::npos ? full : full.substr(0, hend + 2);
    const std::string body = hend == std::string::npos ? std::string() : full.substr(hend + 4);
    const std::size_t eol = req.find("\r\n");
    const std::string line = req.substr(0, eol);
    const std::size_t sp1 = line.find(' '), sp2 = line.find(' ', sp1 == std::string::npos ? 0 : sp1 + 1);
    if (sp1 == std::string::npos || sp2 == std::string::npos)
        return response(400, "text/plain", "bad request\n");
    const std::string method = line.substr(0, sp1), target = line.substr(sp1 + 1, sp2 - sp1 - 1);
    const std::size_t q = target.find('?');
    const std::string path = target.substr(0, q);
    std::map<std::string, std::string> args;
    if (q != std::string::npos) {
        std::string qs = target.substr(q + 1);
        std::size_t at = 0;
        while (at <= qs.size()) {
            std::size_t amp = qs.find('&', at);
            if (amp == std::string::npos)
                amp = qs.size();
            const std::string kv = qs.substr(at, amp - at);
            const std::size_t eq = kv.find('=');
            if (!kv.empty())
                args[url_decode(kv.substr(0, eq))] = eq == std::string::npos ? "" : url_decode(kv.substr(eq + 1));
            at = amp + 1;
        }
    }

    if (path == "/mcp" || path.rfind("/api/v1/", 0) == 0)
        return api(method, path, q == std::string::npos ? std::string() : target.substr(q + 1), req, body);
    if (method == "GET" && path == "/")
        return response(200, "text/html; charset=utf-8", kControlPage);
    if (method == "GET" && path == "/api/state")
        return response(200, "application/json", state_json(bus_.state()));
    if (method == "GET" && path == "/screen.bmp") {
        std::string bmp = bus_.screen_bmp();
        return bmp.empty() ? response(503, "text/plain", "no picture yet\n") : response(200, "image/bmp", bmp);
    }
    // Only the control pages send this header. A page on another site can't
    // add it without the browser asking first, which we never allow.
    auto from_our_page = [&req] {
        std::string lower = req;
        for (char& c : lower)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return lower.find("\r\nx-playplay: 1\r\n") != std::string::npos;
    };
    if (method == "GET" && path == "/control")
        return response(200, "text/html; charset=utf-8", kShowControlPage);
    if (path == "/api/show") {
        // The show's operator page: bus.*, show.* and ledger.* actions, as the
        // operator.
        if (method != "POST")
            return response(405, "text/plain", "use POST\n", "Allow: POST\r\n");
        if (!from_our_page())
            return response(403, "text/plain", "missing X-PlayPlay header\n");
        if (!actions_)
            return response(503, "application/json", "{\"ok\":false,\"error\":\"the console's actions are off\"}");
        const auto v = json::parse(body);
        const std::string action = v ? (*v)["action"].str() : std::string();
        if (action.rfind("bus.", 0) != 0 && action.rfind("show.", 0) != 0 && action.rfind("ledger.", 0) != 0 &&
            action.rfind("caller.", 0) != 0)
            return response(400, "application/json",
                            "{\"ok\":false,\"error\":\"only bus.*, show.*, ledger.* and caller.* here\"}");
        const json::Value& a = (*v)["args"];
        const ActionResult r = actions_->call_wait(action, a.is_object() ? a : json::Value::object(), "operator");
        json::Value out = json::Value::object();
        out["ok"] = r.ok;
        if (r.ok)
            out["result"] = r.value;
        else
            out["error"] = r.error;
        return response(200, "application/json", json::dump(out));
    }
    // The station ledger's incidents (docs/nhtv.md, phase 3): /incidents/today
    // or /incidents/YYYY-MM-DD, with ?tag= to pick one kind.
    if (path.rfind("/incidents/", 0) == 0) {
        if (method != "GET")
            return response(405, "text/plain", "use GET\n", "Allow: GET\r\n");
        if (!actions_)
            return response(503, "application/json", "{\"ok\":false,\"error\":\"the console's actions are off\"}");
        const std::string day = path.substr(11);
        json::Value a = json::Value::object();
        if (day != "today")
            a["date"] = day;
        if (auto t = args.find("tag"); t != args.end() && !t->second.empty())
            a["tag"] = t->second;
        const ActionResult r = actions_->call_wait("ledger.incidents", a, "operator");
        if (!r.ok) {
            json::Value e = json::Value::object();
            e["ok"] = false;
            e["error"] = r.error;
            return response(400, "application/json", json::dump(e));
        }
        return response(200, "application/json", json::dump(r.value, 2));
    }
    if (path == "/api/cmd") {
        if (method != "POST")
            return response(405, "text/plain", "use POST\n", "Allow: POST\r\n");
        if (!from_our_page())
            return response(403, "text/plain", "missing X-PlayPlay header\n");
        const std::string op = args["op"];
        Command c;
        if (op == "preview") {
            c.op = Op::Preview;
            char* end = nullptr;
            const unsigned long v = std::strtoul(args["src"].c_str(), &end, 10);
            if (args["src"].empty() || *end || v > 64)
                return response(400, "text/plain", "bad src\n");
            c.value = static_cast<std::uint32_t>(v);
        } else if (op == "cut") {
            c.op = Op::Cut;
        } else if (op == "auto") {
            c.op = Op::Auto;
        } else if (op == "wipe") {
            c.op = Op::Wipe;
        } else if (op == "l3") {
            c.op = Op::LowerThird;
        } else if (op == "l3set") {
            c.op = Op::SetLowerThird;
            c.text = args["name"].substr(0, 200);
            c.text2 = args["title"].substr(0, 200);
        } else if (op == "crawl") {
            c.op = Op::Crawl;
        } else if (op == "crawlset") {
            c.op = Op::SetCrawl;
            c.text = args["text"].substr(0, 2000);
            if (c.text.empty())
                return response(400, "text/plain", "empty text\n");
        } else if (op == "castscan") {
            c.op = Op::CastScan;
        } else if (op == "cast" || op == "caststop") {
            c.op = op == "cast" ? Op::CastStart : Op::CastStop;
            c.text = args["id"].substr(0, 200);
            if (c.text.empty())
                return response(400, "text/plain", "no screen id\n");
        } else {
            return response(400, "text/plain", "unknown op\n");
        }
        bus_.push(std::move(c));
        return response(200, "application/json", "{\"ok\":true}");
    }
    return response(404, "text/plain", "not found\n");
}

WebControl::~WebControl() { stop(); }

bool WebControl::start(const std::string& listen, std::string* error) {
    const std::size_t colon = listen.rfind(':');
    const std::string host = colon == std::string::npos ? "127.0.0.1" : listen.substr(0, colon);
    const int port = std::atoi(colon == std::string::npos ? listen.c_str() : listen.c_str() + colon + 1);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(static_cast<std::uint16_t>(port));
    if (port <= 0 || port > 65535 || inet_pton(AF_INET, host.c_str(), &a.sin_addr) != 1) {
        if (error)
            *error = "bad listen address: " + listen;
        return false;
    }
    fd_ = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    const int one = 1;
    ::setsockopt(fd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    if (fd_ < 0 || ::bind(fd_, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 || ::listen(fd_, 16) != 0) {
        if (error)
            *error = "cannot listen on " + listen + ": " + std::strerror(errno);
        if (fd_ >= 0)
            ::close(fd_);
        fd_ = -1;
        return false;
    }
    stop_ = false;
    th_ = std::thread([this] { playplay::core::set_thread_tier(playplay::core::Tier::Ui); run(); });
    return true;
}

void WebControl::stop() {
    stop_ = true;
    if (th_.joinable())
        th_.join();
    {
        // Connections finish within their timeouts; wait for them.
        std::unique_lock<std::mutex> l(conn_m_);
        conn_cv_.wait_for(l, std::chrono::seconds(30), [this] { return conns_ == 0; });
    }
    if (fd_ >= 0)
        ::close(fd_);
    fd_ = -1;
}

void WebControl::run() {
    while (!stop_) {
        pollfd p{fd_, POLLIN, 0};
        if (::poll(&p, 1, 200) <= 0)
            continue;
        const int c = ::accept4(fd_, nullptr, nullptr, SOCK_CLOEXEC);
        if (c < 0)
            continue;
        {
            std::lock_guard<std::mutex> l(conn_m_);
            if (conns_ >= 8) {
                const std::string busy = response(503, "text/plain", "busy, try again\n");
                (void)!::send(c, busy.data(), busy.size(), MSG_NOSIGNAL);
                ::close(c);
                continue;
            }
            ++conns_;
        }
        // A call to an action can wait a frame or more for the main loop, so
        // each connection gets its own short-lived thread.
        std::thread([this, c] {
            playplay::core::set_thread_tier(playplay::core::Tier::Ui);
            serve(c);
            std::lock_guard<std::mutex> l(conn_m_);
            --conns_;
            conn_cv_.notify_all();
        }).detach();
    }
}

namespace {

bool peer_is_local(int fd) {
    sockaddr_storage ss{};
    socklen_t len = sizeof ss;
    if (::getpeername(fd, reinterpret_cast<sockaddr*>(&ss), &len) != 0)
        return false;
    if (ss.ss_family == AF_INET) {
        const auto* a = reinterpret_cast<const sockaddr_in*>(&ss);
        return (ntohl(a->sin_addr.s_addr) >> 24) == 127;
    }
    if (ss.ss_family == AF_INET6) {
        const auto* a = reinterpret_cast<const sockaddr_in6*>(&ss);
        if (IN6_IS_ADDR_LOOPBACK(&a->sin6_addr))
            return true;
        return IN6_IS_ADDR_V4MAPPED(&a->sin6_addr) && a->sin6_addr.s6_addr[12] == 127;
    }
    return false;
}

} // namespace

void WebControl::serve(int c) {
    timeval tv{2, 0};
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
    if (hend != std::string::npos) {
        std::string out;
        // A body: read as much as Content-Length says, up to 1 MB.
        const std::string len = header(req.substr(0, hend + 2), "Content-Length");
        char* end = nullptr;
        const unsigned long long want = len.empty() ? 0 : std::strtoull(len.c_str(), &end, 10);
        if (!len.empty() && (*end || want > (1u << 20))) {
            out = response(413, "text/plain", "body too large (1 MB at most)\n");
        } else {
            while (req.size() - (hend + 4) < want) {
                const ssize_t n = ::recv(c, buf, sizeof buf, 0);
                if (n <= 0)
                    break;
                req.append(buf, static_cast<std::size_t>(n));
            }
            req.resize(std::min<std::size_t>(req.size(), hend + 4 + want));
            // The show's operator page acts as the operator with no token,
            // so it answers only on this box, whatever address we listen on.
            const std::size_t sp = req.find(' ');
            const std::string target = sp == std::string::npos ? std::string() : req.substr(sp + 1, 12);
            if ((target.rfind("/control", 0) == 0 || target.rfind("/api/show", 0) == 0 ||
                 target.rfind("/incidents", 0) == 0) &&
                !peer_is_local(c))
                out = response(403, "text/plain", "the show's control page answers only on this box\n");
            else
                out = handle(req);
        }
        std::size_t at = 0;
        while (at < out.size()) {
            const ssize_t n = ::send(c, out.data() + at, out.size() - at, MSG_NOSIGNAL);
            if (n <= 0)
                break;
            at += static_cast<std::size_t>(n);
        }
    }
    ::close(c);
}

} // namespace playplay::console
