// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/cast/control.hpp"
#include "playplay/core/tiers.hpp"

#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

#ifdef PLAYPLAY_CAST_TLS
#include <fcntl.h>
#include <openssl/err.h>
#include <openssl/ssl.h>
#endif

namespace playplay::cast {

std::string local_address_for(const std::string& remote) {
    const int fd = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return "127.0.0.1";
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(9);
    std::string out = "127.0.0.1";
    if (::inet_pton(AF_INET, remote.c_str(), &a.sin_addr) == 1 &&
        ::connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0) {
        sockaddr_in me{};
        socklen_t l = sizeof me;
        if (::getsockname(fd, reinterpret_cast<sockaddr*>(&me), &l) == 0) {
            char ip[INET_ADDRSTRLEN];
            ::inet_ntop(AF_INET, &me.sin_addr, ip, sizeof ip);
            out = ip;
        }
    }
    ::close(fd);
    return out;
}

std::string xml_escape(std::string_view s) {
    std::string o;
    for (char c : s) {
        switch (c) {
        case '&': o += "&amp;"; break;
        case '<': o += "&lt;"; break;
        case '>': o += "&gt;"; break;
        case '"': o += "&quot;"; break;
        case '\'': o += "&apos;"; break;
        default: o += c;
        }
    }
    return o;
}

// --- DLNA ---------------------------------------------------------------------

std::string soap_body(std::string_view action, std::string_view args_xml) {
    std::string b = "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
                    "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
                    "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body>"
                    "<u:";
    b += action;
    b += " xmlns:u=\"urn:schemas-upnp-org:service:AVTransport:1\"><InstanceID>0</InstanceID>";
    b += args_xml;
    b += "</u:";
    b += action;
    b += "></s:Body></s:Envelope>";
    return b;
}

namespace {

bool soap(const Screen& s, const char* action, const std::string& args, std::string* error) {
    std::string host, path;
    std::uint16_t port = 0;
    if (!split_url(s.control_url, host, port, path)) {
        if (error)
            *error = "the TV gave no control address";
        return false;
    }
    const std::string headers = std::string("Content-Type: text/xml; charset=\"utf-8\"\r\n") +
                                "SOAPACTION: \"urn:schemas-upnp-org:service:AVTransport:1#" + action + "\"\r\n";
    HttpResult r;
    if (!http_request(host, port, "POST", path, headers, soap_body(action, args), r, 6000, error))
        return false;
    if (r.status != 200) {
        if (error) {
            std::string why = r.body;
            if (const std::size_t a = why.find("errorDescription>"); a != std::string::npos) {
                const std::size_t e = why.find('<', a);
                why = why.substr(a + 17, e - a - 17);
            } else {
                why = "HTTP " + std::to_string(r.status);
            }
            *error = std::string("the TV refused ") + action + ": " + why;
        }
        return false;
    }
    return true;
}

} // namespace

bool dlna_play(const Screen& s, const std::string& url, const std::string& title, std::string* error) {
    const std::string didl =
        "<DIDL-Lite xmlns=\"urn:schemas-upnp-org:metadata-1-0/DIDL-Lite/\" "
        "xmlns:dc=\"http://purl.org/dc/elements/1.1/\" "
        "xmlns:upnp=\"urn:schemas-upnp-org:metadata-1-0/upnp/\">"
        "<item id=\"0\" parentID=\"-1\" restricted=\"1\"><dc:title>" +
        xml_escape(title) +
        "</dc:title><upnp:class>object.item.videoItem</upnp:class>"
        "<res protocolInfo=\"http-get:*:video/mp2t:DLNA.ORG_OP=00;DLNA.ORG_CI=0;"
        "DLNA.ORG_FLAGS=01700000000000000000000000000000\">" +
        xml_escape(url) + "</res></item></DIDL-Lite>";
    const std::string set = "<CurrentURI>" + xml_escape(url) + "</CurrentURI><CurrentURIMetaData>" +
                            xml_escape(didl) + "</CurrentURIMetaData>";
    std::string ignore;
    soap(s, "Stop", "", &ignore); // some TVs refuse a new URI while playing
    if (!soap(s, "SetAVTransportURI", set, error))
        return false;
    return soap(s, "Play", "<Speed>1</Speed>", error);
}

bool dlna_stop(const Screen& s, std::string* error) { return soap(s, "Stop", "", error); }

// --- Cast v2 ----------------------------------------------------------------------

namespace castv2 {

namespace {

void varint(std::vector<std::uint8_t>& o, std::uint64_t v) {
    while (v >= 0x80) {
        o.push_back(static_cast<std::uint8_t>(v | 0x80));
        v >>= 7;
    }
    o.push_back(static_cast<std::uint8_t>(v));
}

void field_str(std::vector<std::uint8_t>& o, int field, const std::string& s) {
    o.push_back(static_cast<std::uint8_t>((field << 3) | 2));
    varint(o, s.size());
    o.insert(o.end(), s.begin(), s.end());
}

std::string json_quote(std::string_view s) {
    std::string o = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') {
            o += '\\';
            o += c;
        } else if (static_cast<unsigned char>(c) < 0x20) {
            char b[8];
            std::snprintf(b, sizeof b, "\\u%04x", c);
            o += b;
        } else {
            o += c;
        }
    }
    return o + "\"";
}

} // namespace

std::vector<std::uint8_t> encode(const Message& m) {
    std::vector<std::uint8_t> b;
    b.push_back(0x08); // protocol_version = CASTV2_1_0
    b.push_back(0x00);
    field_str(b, 2, m.source);
    field_str(b, 3, m.destination);
    field_str(b, 4, m.ns);
    b.push_back(0x28); // payload_type = STRING
    b.push_back(0x00);
    field_str(b, 6, m.payload);
    std::vector<std::uint8_t> o(4);
    const std::uint32_t n = static_cast<std::uint32_t>(b.size());
    o[0] = static_cast<std::uint8_t>(n >> 24);
    o[1] = static_cast<std::uint8_t>(n >> 16);
    o[2] = static_cast<std::uint8_t>(n >> 8);
    o[3] = static_cast<std::uint8_t>(n);
    o.insert(o.end(), b.begin(), b.end());
    return o;
}

bool decode(std::span<const std::uint8_t> b, Message& out) {
    out = {};
    std::size_t p = 0;
    auto get_varint = [&](std::uint64_t& v) {
        v = 0;
        for (int shift = 0; shift < 64 && p < b.size(); shift += 7) {
            const std::uint8_t c = b[p++];
            v |= std::uint64_t(c & 0x7F) << shift;
            if (!(c & 0x80))
                return true;
        }
        return false;
    };
    while (p < b.size()) {
        std::uint64_t key = 0;
        if (!get_varint(key))
            return false;
        const int field = static_cast<int>(key >> 3), wire = static_cast<int>(key & 7);
        if (wire == 0) {
            std::uint64_t v;
            if (!get_varint(v))
                return false;
        } else if (wire == 2) {
            std::uint64_t n;
            if (!get_varint(n) || p + n > b.size())
                return false;
            const std::string s(reinterpret_cast<const char*>(b.data() + p), std::size_t(n));
            p += std::size_t(n);
            if (field == 2) out.source = s;
            else if (field == 3) out.destination = s;
            else if (field == 4) out.ns = s;
            else if (field == 6) out.payload = s;
        } else {
            return false;
        }
    }
    return !out.ns.empty();
}

std::string json_string(std::string_view json, std::string_view key, std::size_t from) {
    const std::string k = "\"" + std::string(key) + "\"";
    std::size_t p = json.find(k, from);
    if (p == std::string_view::npos)
        return {};
    p = json.find(':', p + k.size());
    if (p == std::string_view::npos)
        return {};
    ++p;
    while (p < json.size() && (json[p] == ' ' || json[p] == '\t' || json[p] == '\n'))
        ++p;
    if (p >= json.size() || json[p] != '"')
        return {};
    std::string out;
    for (++p; p < json.size() && json[p] != '"'; ++p) {
        if (json[p] == '\\' && p + 1 < json.size())
            ++p;
        out += json[p];
    }
    return out;
}

namespace {

class FdTransport final : public Transport {
  public:
    explicit FdTransport(int fd) : fd_(fd) {}
    ~FdTransport() override { ::close(fd_); }
    bool write(const void* d, std::size_t n) override {
        const char* p = static_cast<const char*>(d);
        while (n) {
            const ssize_t w = ::send(fd_, p, n, MSG_NOSIGNAL);
            if (w <= 0)
                return false;
            p += w;
            n -= std::size_t(w);
        }
        return true;
    }
    int read(void* d, std::size_t n, int timeout_ms) override {
        pollfd p{fd_, POLLIN, 0};
        const int r = ::poll(&p, 1, timeout_ms);
        if (r == 0)
            return 0;
        if (r < 0)
            return errno == EINTR ? 0 : -1;
        const ssize_t got = ::recv(fd_, d, n, 0);
        return got <= 0 ? -1 : static_cast<int>(got);
    }

  private:
    int fd_;
};

#ifdef PLAYPLAY_CAST_TLS
class TlsTransport final : public Transport {
  public:
    TlsTransport(int fd, SSL_CTX* ctx, SSL* ssl) : fd_(fd), ctx_(ctx), ssl_(ssl) {}
    ~TlsTransport() override {
        SSL_shutdown(ssl_);
        SSL_free(ssl_);
        SSL_CTX_free(ctx_);
        ::close(fd_);
    }
    bool write(const void* d, std::size_t n) override {
        std::size_t done = 0;
        while (done < n) {
            const int w = SSL_write(ssl_, static_cast<const char*>(d) + done, static_cast<int>(n - done));
            if (w <= 0)
                return false;
            done += std::size_t(w);
        }
        return true;
    }
    int read(void* d, std::size_t n, int timeout_ms) override {
        if (SSL_pending(ssl_) == 0) {
            pollfd p{fd_, POLLIN, 0};
            const int r = ::poll(&p, 1, timeout_ms);
            if (r == 0)
                return 0;
            if (r < 0)
                return errno == EINTR ? 0 : -1;
        }
        const int got = SSL_read(ssl_, d, static_cast<int>(n));
        if (got > 0)
            return got;
        const int e = SSL_get_error(ssl_, got);
        return (e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE) ? 0 : -1;
    }

  private:
    int fd_;
    SSL_CTX* ctx_;
    SSL* ssl_;
};
#endif

} // namespace

std::unique_ptr<Transport> plain_transport(int fd) { return std::make_unique<FdTransport>(fd); }

bool tls_available() noexcept {
#ifdef PLAYPLAY_CAST_TLS
    return true;
#else
    return false;
#endif
}

std::unique_ptr<Transport> tls_connect(const std::string& host, std::uint16_t port, std::string* error) {
#ifdef PLAYPLAY_CAST_TLS
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    if (::inet_pton(AF_INET, host.c_str(), &a.sin_addr) != 1) {
        if (error)
            *error = "not an address: " + host;
        return nullptr;
    }
    const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return nullptr;
    timeval tv{5, 0};
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) < 0) {
        if (error)
            *error = "cannot reach the Chromecast at " + host + " (" + std::strerror(errno) + ")";
        ::close(fd);
        return nullptr;
    }
    SSL_CTX* ctx = SSL_CTX_new(TLS_client_method());
    if (!ctx) {
        ::close(fd);
        return nullptr;
    }
    SSL_CTX_set_verify(ctx, SSL_VERIFY_NONE, nullptr);
    SSL* ssl = SSL_new(ctx);
    SSL_set_fd(ssl, fd);
    if (SSL_connect(ssl) != 1) {
        if (error)
            *error = "the Chromecast refused a secure connection";
        SSL_free(ssl);
        SSL_CTX_free(ctx);
        ::close(fd);
        return nullptr;
    }
    return std::make_unique<TlsTransport>(fd, ctx, ssl);
#else
    (void)host;
    (void)port;
    if (error)
        *error = "this build has no TLS (OpenSSL), so it cannot talk to Chromecasts";
    return nullptr;
#endif
}

Session::Session(std::unique_ptr<Transport> t) : t_(std::move(t)) {}

Session::~Session() { stop(); }

bool Session::send(const Message& m) {
    const std::vector<std::uint8_t> b = encode(m);
    std::lock_guard<std::mutex> l(wm_);
    return t_ && t_->write(b.data(), b.size());
}

bool Session::receive(Message& m, int timeout_ms) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    for (;;) {
        if (in_.size() >= 4) {
            const std::uint32_t n = (std::uint32_t(in_[0]) << 24) | (std::uint32_t(in_[1]) << 16) |
                                    (std::uint32_t(in_[2]) << 8) | in_[3];
            if (n > (1u << 20)) {
                alive_ = false;
                return false;
            }
            if (in_.size() >= 4 + n) {
                const bool ok = decode(std::span(in_.data() + 4, n), m);
                in_.erase(in_.begin(), in_.begin() + 4 + n);
                if (ok)
                    return true;
                continue;
            }
        }
        const int left = static_cast<int>(
            std::chrono::duration_cast<std::chrono::milliseconds>(end - std::chrono::steady_clock::now()).count());
        if (left <= 0)
            return false;
        std::uint8_t buf[4096];
        const int r = t_->read(buf, sizeof buf, std::min(left, 250));
        if (r < 0) {
            alive_ = false;
            return false;
        }
        in_.insert(in_.end(), buf, buf + r);
        if (stop_)
            return false;
    }
}

void Session::handle(const Message& m) {
    const std::string type = json_string(m.payload, "type");
    if (m.ns == kHeartbeat && type == "PING") {
        Message pong{kHeartbeat, "sender-0", m.source, "{\"type\":\"PONG\"}"};
        send(pong);
    } else if (m.ns == kConnection && type == "CLOSE") {
        if (m.source == "receiver-0" || m.source == transport_id_)
            alive_ = false;
    } else if (m.ns == kReceiver && type == "RECEIVER_STATUS") {
        const std::size_t app = m.payload.find(std::string("\"") + kDefaultMediaReceiver + "\"");
        std::lock_guard<std::mutex> l(sm_);
        if (app == std::string::npos) {
            if (!transport_id_.empty() && m.payload.find("\"applications\"") != std::string::npos)
                alive_ = false; // someone started something else on the screen
            else if (!transport_id_.empty() && m.payload.find("\"applications\"") == std::string::npos &&
                     m.payload.find("\"volume\"") != std::string::npos)
                alive_ = false; // back to the idle screen
            return;
        }
        // The app object around our appId: look back for its start.
        const std::size_t obj = m.payload.rfind('{', app);
        const std::string tid = json_string(m.payload, "transportId", obj);
        const std::string sid = json_string(m.payload, "sessionId", obj);
        if (!tid.empty())
            transport_id_ = tid;
        if (!sid.empty())
            session_id_ = sid;
    } else if (m.ns == kMedia && type == "MEDIA_STATUS") {
        const std::string st = json_string(m.payload, "playerState");
        std::lock_guard<std::mutex> l(sm_);
        if (!st.empty())
            player_state_ = st;
    } else if (m.ns == kMedia && (type == "LOAD_FAILED" || type == "LOAD_CANCELLED" || type == "INVALID_REQUEST")) {
        std::lock_guard<std::mutex> l(sm_);
        player_state_ = type;
    }
}

bool Session::start(const std::string& url, const std::string& content_type, const std::string& title,
                    std::string* error, int timeout_ms) {
    const auto fail = [&](const std::string& why) {
        if (error)
            *error = why;
        alive_ = false;
        return false;
    };
    if (!t_)
        return fail("no connection");
    alive_ = true;
    if (!send({kConnection, "sender-0", "receiver-0", "{\"type\":\"CONNECT\"}"}) ||
        !send({kReceiver, "sender-0", "receiver-0",
               std::string("{\"type\":\"LAUNCH\",\"appId\":\"") + kDefaultMediaReceiver +
                   "\",\"requestId\":" + std::to_string(request_++) + "}"}))
        return fail("the Chromecast closed the connection");

    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    auto left = [&] {
        return static_cast<int>(
            std::chrono::duration_cast<std::chrono::milliseconds>(end - std::chrono::steady_clock::now()).count());
    };
    Message m;
    std::string tid;
    while (left() > 0 && alive_) {
        if (!receive(m, left()))
            continue;
        handle(m);
        std::lock_guard<std::mutex> l(sm_);
        if (!transport_id_.empty()) {
            tid = transport_id_;
            break;
        }
    }
    if (tid.empty())
        return fail(alive_ ? "the Chromecast did not start its media player" : "the Chromecast closed the connection");

    send({kConnection, "sender-0", tid, "{\"type\":\"CONNECT\"}"});
    const std::string load =
        "{\"type\":\"LOAD\",\"requestId\":" + std::to_string(request_++) +
        ",\"autoplay\":true,\"currentTime\":0,\"media\":{\"contentId\":" + json_quote(url) +
        ",\"contentType\":" + json_quote(content_type) +
        ",\"streamType\":\"LIVE\",\"metadata\":{\"metadataType\":0,\"title\":" + json_quote(title) + "}}}";
    if (!send({kMedia, "sender-0", tid, load}))
        return fail("the Chromecast closed the connection");
    while (left() > 0 && alive_) {
        if (!receive(m, left()))
            continue;
        handle(m);
        std::lock_guard<std::mutex> l(sm_);
        if (player_state_ == "PLAYING" || player_state_ == "BUFFERING")
            break;
        if (player_state_ == "LOAD_FAILED" || player_state_ == "LOAD_CANCELLED" || player_state_ == "INVALID_REQUEST")
            return fail("the Chromecast could not play the stream (" + player_state_ + ")");
    }
    {
        std::lock_guard<std::mutex> l(sm_);
        if (player_state_ != "PLAYING" && player_state_ != "BUFFERING")
            return fail("the Chromecast did not start playing");
    }
    stop_ = false;
    th_ = std::thread([this] { playplay::core::set_thread_tier(playplay::core::Tier::Ui); loop(); });
    return true;
}

void Session::loop() {
    auto next_ping = std::chrono::steady_clock::now();
    Message m;
    while (!stop_ && alive_) {
        if (std::chrono::steady_clock::now() >= next_ping) {
            if (!send({kHeartbeat, "sender-0", "receiver-0", "{\"type\":\"PING\"}"}))
                alive_ = false;
            next_ping = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        }
        if (receive(m, 500))
            handle(m);
    }
}

void Session::stop() {
    stop_ = true;
    if (th_.joinable())
        th_.join();
    if (alive_ && t_) {
        std::string sid;
        {
            std::lock_guard<std::mutex> l(sm_);
            sid = session_id_;
        }
        if (!sid.empty())
            send({kReceiver, "sender-0", "receiver-0",
                  "{\"type\":\"STOP\",\"sessionId\":" + json_quote(sid) + ",\"requestId\":" +
                      std::to_string(request_++) + "}"});
        send({kConnection, "sender-0", "receiver-0", "{\"type\":\"CLOSE\"}"});
    }
    alive_ = false;
    t_.reset();
}

std::string Session::status() const {
    std::lock_guard<std::mutex> l(sm_);
    return player_state_;
}

} // namespace castv2

// --- the caster -------------------------------------------------------------------

Caster::Caster(Discovery& d, Options o) : d_(d), o_(std::move(o)) {
    if (!o_.cast_connect)
        o_.cast_connect = [](const Screen& s, std::string* err) { return castv2::tls_connect(s.address, s.port, err); };
    th_ = std::thread([this] { playplay::core::set_thread_tier(playplay::core::Tier::Ui); run(); });
}

Caster::~Caster() {
    stop_all();
    {
        std::lock_guard<std::mutex> l(m_);
        stop_ = true;
    }
    cv_.notify_all();
    if (th_.joinable())
        th_.join();
    for (auto& [id, s] : sessions_)
        s->stop();
}

void Caster::cast(const std::string& id) {
    std::lock_guard<std::mutex> l(m_);
    state_[id] = {"connecting", true};
    jobs_.push_back({true, id});
    cv_.notify_all();
}

void Caster::stop(const std::string& id) {
    std::lock_guard<std::mutex> l(m_);
    jobs_.push_back({false, id});
    cv_.notify_all();
}

void Caster::stop_all() {
    std::lock_guard<std::mutex> l(m_);
    for (const auto& [id, s] : casting_)
        jobs_.push_back({false, id});
    cv_.notify_all();
}

void Caster::set(const std::string& id, std::string state, bool casting) {
    std::lock_guard<std::mutex> l(m_);
    state_[id] = {std::move(state), casting};
}

std::vector<ScreenStatus> Caster::statuses() const {
    std::vector<ScreenStatus> v;
    const std::vector<Screen> found = d_.screens();
    std::lock_guard<std::mutex> l(m_);
    for (const Screen& s : found) {
        ScreenStatus st{s, {}, false};
        if (auto it = state_.find(s.id); it != state_.end()) {
            st.state = it->second.first;
            st.casting = it->second.second;
        }
        v.push_back(std::move(st));
    }
    // A screen being cast to stays listed even if a scan missed it.
    for (const auto& [id, s] : casting_) {
        bool listed = false;
        for (const ScreenStatus& r : v)
            listed = listed || r.screen.id == id;
        if (!listed) {
            ScreenStatus st{s, {}, true};
            if (auto it = state_.find(id); it != state_.end())
                st.state = it->second.first;
            v.push_back(std::move(st));
        }
    }
    return v;
}

bool Caster::active() const {
    std::lock_guard<std::mutex> l(m_);
    for (const auto& [id, s] : state_)
        if (s.second)
            return true;
    return false;
}

void Caster::run() {
    for (;;) {
        std::pair<bool, std::string> job;
        {
            std::unique_lock<std::mutex> l(m_);
            cv_.wait_for(l, std::chrono::seconds(2), [&] { return stop_.load() || !jobs_.empty(); });
            if (stop_)
                return;
            if (jobs_.empty()) {
                // Notice Chromecasts that ended on their own (someone pressed stop on the TV).
                for (auto it = sessions_.begin(); it != sessions_.end();) {
                    if (!it->second->alive()) {
                        state_[it->first] = {"stopped on the screen", false};
                        casting_.erase(it->first);
                        it = sessions_.erase(it);
                    } else {
                        ++it;
                    }
                }
                continue;
            }
            job = jobs_.front();
            jobs_.pop_front();
        }
        if (job.first) {
            Screen s;
            bool found = false;
            for (const Screen& x : d_.screens())
                if (x.id == job.second) {
                    s = x;
                    found = true;
                }
            if (!found) {
                set(job.second, "failed: the screen is no longer on the network", false);
                continue;
            }
            do_cast(s);
        } else {
            do_stop(job.second);
        }
    }
}

void Caster::do_cast(const Screen& s) {
    do_stop(s.id); // a fresh start if it was already playing
    set(s.id, "connecting", true);
    const std::string host = o_.stream_host.empty() ? local_address_for(s.address) : o_.stream_host;
    const std::string base = "http://" + host + ":" + std::to_string(o_.stream_port);
    std::string err;
    if (s.kind == ScreenKind::Dlna) {
        if (dlna_play(s, base + "/program.ts", o_.title, &err)) {
            std::lock_guard<std::mutex> l(m_);
            casting_[s.id] = s;
            state_[s.id] = {"playing", true};
        } else {
            set(s.id, "failed: " + err, false);
        }
        return;
    }
    auto t = o_.cast_connect(s, &err);
    if (!t) {
        set(s.id, "failed: " + err, false);
        return;
    }
    auto session = std::make_unique<castv2::Session>(std::move(t));
    if (!session->start(base + "/program.m3u8", "application/x-mpegURL", o_.title, &err)) {
        set(s.id, "failed: " + err, false);
        return;
    }
    std::lock_guard<std::mutex> l(m_);
    casting_[s.id] = s;
    sessions_[s.id] = std::move(session);
    state_[s.id] = {"playing", true};
}

void Caster::do_stop(const std::string& id) {
    Screen s;
    std::unique_ptr<castv2::Session> session;
    {
        std::lock_guard<std::mutex> l(m_);
        auto it = casting_.find(id);
        if (it == casting_.end())
            return;
        s = it->second;
        casting_.erase(it);
        if (auto si = sessions_.find(id); si != sessions_.end()) {
            session = std::move(si->second);
            sessions_.erase(si);
        }
    }
    if (session)
        session->stop();
    else if (s.kind == ScreenKind::Dlna) {
        std::string err;
        dlna_stop(s, &err);
    }
    set(id, "stopped", false);
}

} // namespace playplay::cast
