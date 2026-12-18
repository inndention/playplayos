// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Remote desktop in a browser (see remote.hpp).
#include "playplay/console/remote.hpp"
#include "playplay/core/tiers.hpp"
#include "playplay/console/brand.hpp"
#include "playplay/console/console.hpp"
#include "playplay/console/settings.hpp"
#include "playplay/edit/json.hpp"

#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <thread>

#ifdef PLAYPLAY_CONSOLE_HAVE_MJPEG
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
}
#endif

namespace playplay::console {

extern const char* const kRemotePage;

namespace {

std::int64_t wall_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
        .count();
}

// ---- SHA-1 and base64, for the WebSocket handshake only ----

std::array<std::uint8_t, 20> sha1(const std::string& msg) {
    std::uint32_t h[5] = {0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u};
    std::string m = msg;
    const std::uint64_t bits = std::uint64_t(msg.size()) * 8;
    m += static_cast<char>(0x80);
    while (m.size() % 64 != 56)
        m += '\0';
    for (int i = 7; i >= 0; --i)
        m += static_cast<char>((bits >> (8 * i)) & 0xFF);
    auto rol = [](std::uint32_t v, int s) { return (v << s) | (v >> (32 - s)); };
    for (std::size_t at = 0; at < m.size(); at += 64) {
        std::uint32_t w[80];
        for (int i = 0; i < 16; ++i) {
            const auto* p = reinterpret_cast<const unsigned char*>(m.data() + at + std::size_t(i) * 4);
            w[i] = (std::uint32_t(p[0]) << 24) | (std::uint32_t(p[1]) << 16) | (std::uint32_t(p[2]) << 8) | p[3];
        }
        for (int i = 16; i < 80; ++i)
            w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        std::uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; ++i) {
            std::uint32_t f, k;
            if (i < 20) {
                f = (b & c) | (~b & d);
                k = 0x5A827999u;
            } else if (i < 40) {
                f = b ^ c ^ d;
                k = 0x6ED9EBA1u;
            } else if (i < 60) {
                f = (b & c) | (b & d) | (c & d);
                k = 0x8F1BBCDCu;
            } else {
                f = b ^ c ^ d;
                k = 0xCA62C1D6u;
            }
            const std::uint32_t t = rol(a, 5) + f + e + k + w[i];
            e = d;
            d = c;
            c = rol(b, 30);
            b = a;
            a = t;
        }
        h[0] += a;
        h[1] += b;
        h[2] += c;
        h[3] += d;
        h[4] += e;
    }
    std::array<std::uint8_t, 20> out{};
    for (int i = 0; i < 5; ++i)
        for (int j = 0; j < 4; ++j)
            out[std::size_t(i * 4 + j)] = static_cast<std::uint8_t>((h[i] >> (24 - 8 * j)) & 0xFF);
    return out;
}

std::string base64(const std::uint8_t* p, std::size_t n) {
    static const char* const t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string o;
    for (std::size_t i = 0; i < n; i += 3) {
        const std::uint32_t v = (std::uint32_t(p[i]) << 16) | (i + 1 < n ? std::uint32_t(p[i + 1]) << 8 : 0u) |
                                (i + 2 < n ? std::uint32_t(p[i + 2]) : 0u);
        o += t[(v >> 18) & 63];
        o += t[(v >> 12) & 63];
        o += i + 1 < n ? t[(v >> 6) & 63] : '=';
        o += i + 2 < n ? t[v & 63] : '=';
    }
    return o;
}

std::string hex_token() {
    std::uint8_t b[32];
    std::size_t got = 0;
    while (got < sizeof b) {
        const ssize_t r = ::getrandom(b + got, sizeof b - got, 0);
        if (r <= 0)
            return {};
        got += std::size_t(r);
    }
    static const char* const hx = "0123456789abcdef";
    std::string s;
    for (std::uint8_t c : b) {
        s += hx[c >> 4];
        s += hx[c & 15];
    }
    return s;
}

std::string lower(std::string s) {
    for (char& c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string header_of(const std::string& head, const std::string& name) {
    const std::string low = lower(head), want = "\r\n" + lower(name) + ":";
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

std::string ip_text(std::uint32_t ip) {
    char b[INET_ADDRSTRLEN] = {};
    in_addr a{};
    a.s_addr = htonl(ip);
    ::inet_ntop(AF_INET, &a, b, sizeof b);
    return b;
}

const char* status_text(int code) {
    switch (code) {
    case 101: return "Switching Protocols";
    case 200: return "OK";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 413: return "Payload Too Large";
    case 429: return "Too Many Requests";
    default: return "Service Unavailable";
    }
}

std::string reply(int code, const char* type, const std::string& body, const std::string& extra = {}) {
    std::string h = "HTTP/1.1 " + std::to_string(code) + " " + status_text(code) + "\r\nContent-Type: " + type +
                    "\r\nContent-Length: " + std::to_string(body.size()) +
                    "\r\nCache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\nX-Frame-Options: DENY\r\n"
                    "Referrer-Policy: no-referrer\r\nConnection: close\r\n" +
                    extra + "\r\n";
    return h + body;
}

std::string json_reply(int code, const json::Value& v, const std::string& extra = {}) {
    return reply(code, "application/json", json::dump(v), extra);
}

std::string error_reply(int code, const std::string& why) {
    json::Value o = json::Value::object();
    o["ok"] = false;
    o["error"] = why;
    return json_reply(code, o);
}

bool send_all(int fd, const char* p, std::size_t n) {
    std::size_t at = 0;
    while (at < n) {
        const ssize_t r = ::send(fd, p + at, n - at, MSG_NOSIGNAL);
        if (r <= 0)
            return false;
        at += std::size_t(r);
    }
    return true;
}

bool send_all(int fd, const std::string& s) { return send_all(fd, s.data(), s.size()); }

/// A WebSocket frame from the server (never masked).
std::string ws_frame(std::uint8_t opcode, const char* p, std::size_t n) {
    std::string f;
    f += static_cast<char>(0x80 | opcode);
    if (n < 126) {
        f += static_cast<char>(n);
    } else if (n < 65536) {
        f += static_cast<char>(126);
        f += static_cast<char>((n >> 8) & 0xFF);
        f += static_cast<char>(n & 0xFF);
    } else {
        f += static_cast<char>(127);
        for (int i = 7; i >= 0; --i)
            f += static_cast<char>((std::uint64_t(n) >> (8 * i)) & 0xFF);
    }
    f.append(p, n);
    return f;
}

// ---- The picture: BGRA to JPEG (or BMP without libavcodec) ----

class Encoder {
  public:
    ~Encoder() { close(); }
    /// JPEG when this build has libavcodec's encoder, else BMP.
    std::string encode(const std::uint8_t* px, std::uint32_t w, std::uint32_t h) {
#ifdef PLAYPLAY_CONSOLE_HAVE_MJPEG
        if (std::string j = jpeg(px, w, h); !j.empty())
            return j;
#endif
        return bmp(px, w, h);
    }

  private:
    static std::string bmp(const std::uint8_t* px, std::uint32_t w, std::uint32_t h) {
        // 24-bit, bottom-up, rows padded to four bytes.
        const std::uint32_t row = (w * 3 + 3) & ~3u, size = 54 + row * h;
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
        put32(18, w);
        put32(22, h);
        b[26] = 1;
        b[28] = 24;
        put32(34, row * h);
        b.resize(size);
        for (std::uint32_t y = 0; y < h; ++y) {
            const std::uint8_t* s = px + std::size_t(h - 1 - y) * w * 4;
            char* d = b.data() + 54 + std::size_t(y) * row;
            for (std::uint32_t x = 0; x < w; ++x) {
                d[x * 3] = static_cast<char>(s[x * 4]);
                d[x * 3 + 1] = static_cast<char>(s[x * 4 + 1]);
                d[x * 3 + 2] = static_cast<char>(s[x * 4 + 2]);
            }
        }
        return b;
    }

#ifdef PLAYPLAY_CONSOLE_HAVE_MJPEG
    AVCodecContext* c_ = nullptr;
    AVFrame* f_ = nullptr;
    AVPacket* p_ = nullptr;
    std::uint32_t w_ = 0, h_ = 0;
    bool failed_ = false;
    std::int64_t pts_ = 0;

    void close() {
        if (c_)
            avcodec_free_context(&c_);
        if (f_)
            av_frame_free(&f_);
        if (p_)
            av_packet_free(&p_);
        w_ = h_ = 0;
    }

    bool open(std::uint32_t w, std::uint32_t h) {
        close();
        const AVCodec* codec = avcodec_find_encoder(AV_CODEC_ID_MJPEG);
        if (!codec)
            return false;
        c_ = avcodec_alloc_context3(codec);
        f_ = av_frame_alloc();
        p_ = av_packet_alloc();
        if (!c_ || !f_ || !p_)
            return false;
        c_->width = int(w);
        c_->height = int(h);
        c_->pix_fmt = AV_PIX_FMT_YUVJ420P;
        c_->color_range = AVCOL_RANGE_JPEG;
        c_->time_base = AVRational{1, 30};
        c_->flags |= AV_CODEC_FLAG_QSCALE;
        c_->global_quality = FF_QP2LAMBDA * 5;
        c_->thread_count = 1; // frame threads would hold packets back
        if (avcodec_open2(c_, codec, nullptr) < 0)
            return false;
        f_->format = AV_PIX_FMT_YUVJ420P;
        f_->width = int(w);
        f_->height = int(h);
        if (av_frame_get_buffer(f_, 32) < 0)
            return false;
        w_ = w;
        h_ = h;
        return true;
    }

    std::string jpeg(const std::uint8_t* px, std::uint32_t w, std::uint32_t h) {
        if (failed_)
            return {};
        const std::uint32_t ew = w & ~1u, eh = h & ~1u;
        if (ew < 2 || eh < 2)
            return {};
        if ((ew != w_ || eh != h_) && !open(ew, eh)) {
            failed_ = true;
            close();
            return {};
        }
        if (av_frame_make_writable(f_) < 0)
            return {};
        // BT.601, full range, chroma from each 2x2 block.
        for (std::uint32_t y = 0; y < eh; y += 2) {
            const std::uint8_t* r0 = px + std::size_t(y) * w * 4;
            const std::uint8_t* r1 = r0 + std::size_t(w) * 4;
            std::uint8_t* y0 = f_->data[0] + std::size_t(y) * std::size_t(f_->linesize[0]);
            std::uint8_t* y1 = y0 + f_->linesize[0];
            std::uint8_t* cb = f_->data[1] + std::size_t(y / 2) * std::size_t(f_->linesize[1]);
            std::uint8_t* cr = f_->data[2] + std::size_t(y / 2) * std::size_t(f_->linesize[2]);
            for (std::uint32_t x = 0; x < ew; x += 2) {
                int sr = 0, sg = 0, sb = 0;
                const std::uint8_t* q[4] = {r0 + x * 4, r0 + x * 4 + 4, r1 + x * 4, r1 + x * 4 + 4};
                std::uint8_t* yo[4] = {y0 + x, y0 + x + 1, y1 + x, y1 + x + 1};
                for (int k = 0; k < 4; ++k) {
                    const int b = q[k][0], g = q[k][1], r = q[k][2];
                    *yo[k] = static_cast<std::uint8_t>((77 * r + 150 * g + 29 * b + 128) >> 8);
                    sr += r;
                    sg += g;
                    sb += b;
                }
                sr = (sr + 2) / 4;
                sg = (sg + 2) / 4;
                sb = (sb + 2) / 4;
                cb[x / 2] = static_cast<std::uint8_t>(std::clamp(((-43 * sr - 85 * sg + 128 * sb + 128) >> 8) + 128, 0, 255));
                cr[x / 2] = static_cast<std::uint8_t>(std::clamp(((128 * sr - 107 * sg - 21 * sb + 128) >> 8) + 128, 0, 255));
            }
        }
        f_->pts = pts_++;
        f_->quality = c_->global_quality;
        if (avcodec_send_frame(c_, f_) < 0)
            return {};
        std::string out;
        if (avcodec_receive_packet(c_, p_) == 0) {
            out.assign(reinterpret_cast<const char*>(p_->data), std::size_t(p_->size));
            av_packet_unref(p_);
        }
        return out;
    }
#else
    void close() {}
#endif
};

constexpr std::int64_t kSessionMs = 12LL * 3600 * 1000;
constexpr int kMaxFails = 5;
constexpr std::int64_t kLockMs = 5LL * 60 * 1000;
constexpr int kMaxViewers = 4;
constexpr std::size_t kMaxSessions = 8;

} // namespace

struct RemoteDesktop::Impl {
    RemoteConfig cfg;
    int fd = -1;
    std::atomic<bool> stop{true};
    std::thread accept_th, encode_th;
    std::uint16_t port = 0;
    std::uint32_t host = 0;

    // Connections in flight (each has its own thread).
    std::mutex conn_m;
    std::condition_variable conn_cv;
    int conns = 0;
    std::atomic<int> viewers{0};
    std::atomic<std::int64_t> next_frame_ns{0};
    std::atomic<int> fps{15};

    // The picture: the newest screen for the encoder, the newest encoded frame
    // for the viewers.
    std::mutex pic_m;
    std::condition_variable pic_cv, out_cv;
    std::vector<std::uint8_t> raw;
    std::uint32_t raw_w = 0, raw_h = 0;
    bool raw_new = false;
    std::shared_ptr<const std::string> out;
    std::uint64_t out_seq = 0;

    // What the console reads back each frame.
    std::mutex in_m;
    std::vector<RemoteInput> inputs;
    std::vector<Note> notes;
    std::uint32_t screen_w = 1920, screen_h = 1080;

    // Sign-in.
    struct Session {
        std::int64_t created_ms = 0;
        std::string fingerprint; ///< of the password hash it was made with
        std::uint32_t ip = 0;
    };
    std::mutex auth_m;
    std::mutex check_m; ///< one password check at a time
    std::map<std::string, Session> sessions;
    struct Fails {
        int count = 0;
        std::int64_t until_ms = 0;
    };
    std::map<std::uint32_t, Fails> fails;

    void note(const std::string& level, const std::string& text) {
        std::lock_guard<std::mutex> l(in_m);
        if (notes.size() < 32)
            notes.push_back({level, text});
    }

    std::string stored_hash() const {
        if (cfg.password_file.empty())
            return {};
        std::string s = read_private(cfg.password_file);
        while (!s.empty() && (s.back() == '\n' || s.back() == ' ' || s.back() == '\r'))
            s.pop_back();
        return s.rfind("pbkdf2-sha256$", 0) == 0 ? s : std::string();
    }

    /// The session this request carries, if it is still good.
    bool signed_in(const std::string& head, std::string* token_out = nullptr) {
        const std::string cookie = header_of(head, "Cookie");
        std::string token;
        std::size_t at = 0;
        while (at < cookie.size()) {
            std::size_t semi = cookie.find(';', at);
            if (semi == std::string::npos)
                semi = cookie.size();
            std::string kv = cookie.substr(at, semi - at);
            while (!kv.empty() && kv.front() == ' ')
                kv.erase(0, 1);
            if (kv.rfind("pp_remote=", 0) == 0)
                token = kv.substr(10);
            at = semi + 1;
        }
        if (token.size() != 64)
            return false;
        const std::string hash = stored_hash();
        if (hash.empty())
            return false;
        const std::string fp = sha256_hex(hash);
        std::lock_guard<std::mutex> l(auth_m);
        for (auto it = sessions.begin(); it != sessions.end(); ++it) {
            if (!same_secret(it->first, token))
                continue;
            if (wall_ms() - it->second.created_ms > kSessionMs || it->second.fingerprint != fp) {
                sessions.erase(it);
                return false;
            }
            if (token_out)
                *token_out = it->first;
            return true;
        }
        return false;
    }

    bool still_signed_in(const std::string& token) {
        const std::string hash = stored_hash();
        if (hash.empty())
            return false;
        const std::string fp = sha256_hex(hash);
        std::lock_guard<std::mutex> l(auth_m);
        auto it = sessions.find(token);
        return it != sessions.end() && it->second.fingerprint == fp &&
               wall_ms() - it->second.created_ms <= kSessionMs;
    }

    std::string login(std::uint32_t ip, const std::string& head, const std::string& body) {
        if (header_of(head, "X-PlayPlay") != "1")
            return error_reply(403, "missing X-PlayPlay header");
        const std::int64_t now = wall_ms();
        {
            std::lock_guard<std::mutex> l(auth_m);
            Fails& f = fails[ip];
            if (f.until_ms > now) {
                const std::int64_t mins = (f.until_ms - now + 59999) / 60000;
                return error_reply(429, "Too many wrong passwords from this computer. Try again in " +
                                            std::to_string(mins) + (mins == 1 ? " minute." : " minutes."));
            }
        }
        const std::string hash = stored_hash();
        if (hash.empty())
            return error_reply(403, "No remote desktop password is set on the console yet. Set one in Settings.");
        auto v = json::parse(body);
        const std::string pw = v && v->is_object() ? (*v)["password"].str() : std::string();
        if (pw.empty() || pw.size() > 256)
            return error_reply(400, "Type the password.");
        bool ok;
        {
            std::lock_guard<std::mutex> l(check_m);
            ok = check_password(pw, hash);
        }
        if (!ok) {
            bool locked = false;
            {
                std::lock_guard<std::mutex> l(auth_m);
                Fails& f = fails[ip];
                if (++f.count >= kMaxFails) {
                    f.count = 0;
                    f.until_ms = now + kLockMs;
                    locked = true;
                }
            }
            if (locked) {
                note("warning", "Remote desktop: " + std::to_string(kMaxFails) + " wrong passwords from " + ip_text(ip) +
                                    ", so it is locked out for 5 minutes.");
                return error_reply(429, "Too many wrong passwords from this computer. Try again in 5 minutes.");
            }
            return error_reply(401, "That password isn't right.");
        }
        const std::string token = hex_token();
        if (token.empty())
            return error_reply(503, "The console couldn't make a session.");
        {
            std::lock_guard<std::mutex> l(auth_m);
            fails.erase(ip);
            while (sessions.size() >= kMaxSessions) {
                auto oldest = std::min_element(sessions.begin(), sessions.end(), [](const auto& a, const auto& b) {
                    return a.second.created_ms < b.second.created_ms;
                });
                sessions.erase(oldest);
            }
            sessions[token] = Session{now, sha256_hex(hash), ip};
        }
        note("info", "Remote desktop: signed in from " + ip_text(ip) + ".");
        json::Value o = json::Value::object();
        o["ok"] = true;
        return json_reply(200, o,
                          "Set-Cookie: pp_remote=" + token + "; Path=/; HttpOnly; SameSite=Strict; Max-Age=" +
                              std::to_string(kSessionMs / 1000) + "\r\n");
    }

    std::string logout(const std::string& head) {
        if (header_of(head, "X-PlayPlay") != "1")
            return error_reply(403, "missing X-PlayPlay header");
        std::string token;
        if (signed_in(head, &token)) {
            std::lock_guard<std::mutex> l(auth_m);
            sessions.erase(token);
        }
        json::Value o = json::Value::object();
        o["ok"] = true;
        return json_reply(200, o, "Set-Cookie: pp_remote=; Path=/; HttpOnly; SameSite=Strict; Max-Age=0\r\n");
    }

    void on_event(const std::string& text) {
        auto v = json::parse(text);
        if (!v || !v->is_object())
            return;
        const std::string t = (*v)["t"].str();
        RemoteInput in;
        std::lock_guard<std::mutex> l(in_m);
        if (inputs.size() >= 512)
            return;
        if (t == "m") {
            const double x = std::clamp((*v)["x"].as_number(-1), 0.0, 1.0);
            const double y = std::clamp((*v)["y"].as_number(-1), 0.0, 1.0);
            in.kind = RemoteInput::Kind::Move;
            in.x = std::int32_t(x * double(screen_w ? screen_w - 1 : 0) + 0.5);
            in.y = std::int32_t(y * double(screen_h ? screen_h - 1 : 0) + 0.5);
        } else if (t == "b") {
            in.kind = RemoteInput::Kind::Button;
            in.down = (*v)["d"].as_bool();
            in.secondary = (*v)["r"].as_bool();
        } else if (t == "k") {
            const std::int64_t code = (*v)["c"].as_int();
            if (code < 1 || code > 255)
                return;
            in.kind = RemoteInput::Kind::Key;
            in.key.code = int(code);
            in.key.shift = (*v)["s"].as_bool();
            in.key.ctrl = (*v)["C"].as_bool();
            in.key.alt = (*v)["a"].as_bool();
            in.key.repeat = (*v)["r"].as_bool();
        } else {
            return;
        }
        inputs.push_back(in);
    }

    /// The WebSocket: frames out, events in, until it closes or the session
    /// ends.
    void viewer(int c, const std::string& token) {
        std::string buf;
        std::uint64_t sent = 0;
        std::int64_t checked = wall_ms();
        bool open = true;
        while (open && !stop) {
            pollfd p{c, POLLIN, 0};
            const int pr = ::poll(&p, 1, 20);
            if (pr > 0 && (p.revents & (POLLERR | POLLHUP | POLLNVAL)) && !(p.revents & POLLIN))
                break;
            if (pr > 0 && (p.revents & POLLIN)) {
                char tmp[4096];
                const ssize_t n = ::recv(c, tmp, sizeof tmp, MSG_DONTWAIT);
                if (n <= 0)
                    break;
                buf.append(tmp, std::size_t(n));
                if (buf.size() > 65536)
                    break;
                // Whole frames only; browsers always mask theirs.
                while (buf.size() >= 2) {
                    const auto b0 = static_cast<unsigned char>(buf[0]), b1 = static_cast<unsigned char>(buf[1]);
                    const int op = b0 & 0x0F;
                    if (!(b1 & 0x80)) {
                        open = false;
                        break;
                    }
                    std::size_t len = b1 & 0x7F, at = 2;
                    if (len == 126) {
                        if (buf.size() < 4)
                            break;
                        len = (std::size_t(static_cast<unsigned char>(buf[2])) << 8) | static_cast<unsigned char>(buf[3]);
                        at = 4;
                    } else if (len == 127) {
                        open = false; // nothing we take is that big
                        break;
                    }
                    if (len > 8192) {
                        open = false;
                        break;
                    }
                    if (buf.size() < at + 4 + len)
                        break;
                    const char* mask = buf.data() + at;
                    std::string payload = buf.substr(at + 4, len);
                    for (std::size_t i = 0; i < payload.size(); ++i)
                        payload[i] = static_cast<char>(payload[i] ^ mask[i % 4]);
                    buf.erase(0, at + 4 + len);
                    if (op == 0x1 && (b0 & 0x80)) {
                        on_event(payload);
                    } else if (op == 0x8) {
                        const std::string bye = ws_frame(0x8, payload.data(), std::min<std::size_t>(payload.size(), 2));
                        send_all(c, bye);
                        open = false;
                        break;
                    } else if (op == 0x9) {
                        send_all(c, ws_frame(0xA, payload.data(), payload.size()));
                    }
                }
            }
            std::shared_ptr<const std::string> frame;
            {
                std::lock_guard<std::mutex> l(pic_m);
                if (out_seq != sent && out) {
                    frame = out;
                    sent = out_seq;
                }
            }
            if (frame && !send_all(c, ws_frame(0x2, frame->data(), frame->size())))
                break;
            if (wall_ms() - checked > 2000) {
                checked = wall_ms();
                if (!still_signed_in(token)) {
                    const char code[2] = {char(0x0F), char(0xA0)}; // 4000: signed out
                    send_all(c, ws_frame(0x8, code, 2));
                    break;
                }
            }
        }
    }

    std::mutex brand_m;
    std::map<std::string, std::string> brand_cache;

    std::string brand_png(const std::string& name) {
        std::lock_guard<std::mutex> l(brand_m);
        auto it = brand_cache.find(name);
        if (it != brand_cache.end())
            return it->second;
        std::string data;
        const std::string dir = brand_dir();
        if (!dir.empty()) {
            std::ifstream in(dir + "/" + name, std::ios::binary);
            data.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
            if (data.size() > (16u << 20) || data.compare(0, 8, "\x89PNG\r\n\x1a\n") != 0)
                data.clear();
        }
        brand_cache[name] = data;
        return data;
    }

    std::string page_head(int code) {
        // The page's own script and style only; pictures come as blobs.
        return std::string("HTTP/1.1 ") + std::to_string(code) + " " + status_text(code) +
               "\r\nContent-Type: text/html; charset=utf-8\r\nCache-Control: no-store\r\n"
               "X-Content-Type-Options: nosniff\r\nX-Frame-Options: DENY\r\nReferrer-Policy: no-referrer\r\n"
               "Content-Security-Policy: default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; "
               "img-src blob: 'self'; connect-src 'self' ws: wss:; frame-ancestors 'none'; form-action 'none'\r\n"
               "Connection: close\r\n";
    }

    void serve(int c, std::uint32_t ip) {
        timeval tv{5, 0};
        ::setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        tv = timeval{10, 0};
        ::setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
        if (cfg.lan_only && !lan_address(ip)) {
            send_all(c, reply(403, "text/plain", "Remote desktop is for the station's own network only.\n"));
            return;
        }
        std::string req;
        char tmp[4096];
        while (req.size() < 16384 && req.find("\r\n\r\n") == std::string::npos) {
            const ssize_t n = ::recv(c, tmp, sizeof tmp, 0);
            if (n <= 0)
                return;
            req.append(tmp, std::size_t(n));
        }
        const std::size_t hend = req.find("\r\n\r\n");
        if (hend == std::string::npos) {
            send_all(c, reply(413, "text/plain", "headers too large\n"));
            return;
        }
        const std::string head = req.substr(0, hend + 2);
        std::string body = req.substr(hend + 4);
        const std::string len = header_of(head, "Content-Length");
        const std::size_t want = len.empty() ? 0 : std::size_t(std::strtoul(len.c_str(), nullptr, 10));
        if (want > 4096) {
            send_all(c, reply(413, "text/plain", "body too large\n"));
            return;
        }
        while (body.size() < want) {
            const ssize_t n = ::recv(c, tmp, sizeof tmp, 0);
            if (n <= 0)
                break;
            body.append(tmp, std::size_t(n));
        }
        body.resize(std::min(body.size(), want));
        const std::size_t eol = head.find("\r\n");
        const std::string line = head.substr(0, eol);
        const std::size_t s1 = line.find(' '), s2 = line.find(' ', s1 == std::string::npos ? 0 : s1 + 1);
        if (s1 == std::string::npos || s2 == std::string::npos) {
            send_all(c, reply(400, "text/plain", "bad request\n"));
            return;
        }
        const std::string method = line.substr(0, s1);
        std::string path = line.substr(s1 + 1, s2 - s1 - 1);
        path = path.substr(0, path.find('?'));

        if (method == "GET" && (path == "/" || path == "/index.html")) {
            const std::string page = kRemotePage;
            send_all(c, page_head(200) + "Content-Length: " + std::to_string(page.size()) + "\r\n\r\n" + page);
            return;
        }
        if (method == "GET" && (path == "/brand/login.png" || path == "/brand/logo.png")) {
            // The Titanium sign-in picture and logo: fixed names only, read
            // from the artwork folder, nothing taken from the request.
            const std::string png = brand_png(path.substr(7));
            if (png.empty()) {
                send_all(c, reply(404, "text/plain", "not found\n"));
                return;
            }
            send_all(c, std::string("HTTP/1.1 200 OK\r\nContent-Type: image/png\r\nCache-Control: max-age=3600\r\n"
                                    "X-Content-Type-Options: nosniff\r\nConnection: close\r\nContent-Length: ") +
                            std::to_string(png.size()) + "\r\n\r\n" + png);
            return;
        }
        if (method == "GET" && path == "/session") {
            json::Value o = json::Value::object();
            o["signed_in"] = signed_in(head);
            o["password_set"] = !stored_hash().empty();
            send_all(c, json_reply(200, o));
            return;
        }
        if (path == "/login" || path == "/logout") {
            if (method != "POST") {
                send_all(c, reply(405, "text/plain", "use POST\n", "Allow: POST\r\n"));
                return;
            }
            send_all(c, path == "/login" ? login(ip, head, body) : logout(head));
            return;
        }
        if (method == "GET" && path == "/ws") {
            std::string token;
            if (!signed_in(head, &token)) {
                send_all(c, error_reply(401, "Sign in first."));
                return;
            }
            // A page from another site can open a WebSocket here with our
            // cookie; the Origin header gives it away.
            const std::string origin = header_of(head, "Origin"), hostname = header_of(head, "Host");
            if (hostname.empty() || (origin != "http://" + hostname && origin != "https://" + hostname)) {
                send_all(c, error_reply(403, "This page has to come from the console itself."));
                return;
            }
            const std::string key = header_of(head, "Sec-WebSocket-Key");
            if (lower(header_of(head, "Upgrade")) != "websocket" || key.size() < 16 || key.size() > 64) {
                send_all(c, error_reply(400, "Expected a WebSocket."));
                return;
            }
            if (viewers.fetch_add(1) >= kMaxViewers) {
                viewers.fetch_sub(1);
                send_all(c, error_reply(503, "Four people are watching already."));
                return;
            }
            const std::string ok = "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                                   "Sec-WebSocket-Accept: " +
                                   websocket_accept(key) + "\r\n\r\n";
            if (send_all(c, ok)) {
                const int one = 1;
                ::setsockopt(c, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
                // Send the newest picture straight away.
                next_frame_ns = 0;
                {
                    std::lock_guard<std::mutex> l(pic_m);
                    out_cv.notify_all();
                }
                viewer(c, token);
            }
            viewers.fetch_sub(1);
            return;
        }
        send_all(c, reply(404, "text/plain", "not found\n"));
    }

    void accept_loop() {
        while (!stop) {
            pollfd p{fd, POLLIN, 0};
            if (::poll(&p, 1, 200) <= 0)
                continue;
            sockaddr_in a{};
            socklen_t al = sizeof a;
            const int c = ::accept4(fd, reinterpret_cast<sockaddr*>(&a), &al, SOCK_CLOEXEC);
            if (c < 0)
                continue;
            {
                std::lock_guard<std::mutex> l(conn_m);
                if (conns >= 16) {
                    send_all(c, reply(503, "text/plain", "busy, try again\n"));
                    ::close(c);
                    continue;
                }
                ++conns;
            }
            const std::uint32_t ip = a.sin_family == AF_INET ? ntohl(a.sin_addr.s_addr) : 0;
            std::thread([this, c, ip] {
                playplay::core::set_thread_tier(playplay::core::Tier::Ui);
                serve(c, ip);
                ::close(c);
                std::lock_guard<std::mutex> l(conn_m);
                --conns;
                conn_cv.notify_all();
            }).detach();
        }
    }

    void encode_loop() {
        Encoder enc;
        std::vector<std::uint8_t> px;
        while (true) {
            std::uint32_t w, h;
            {
                std::unique_lock<std::mutex> l(pic_m);
                pic_cv.wait(l, [this] { return stop || raw_new; });
                if (stop)
                    return;
                px.swap(raw);
                w = raw_w;
                h = raw_h;
                raw_new = false;
            }
            auto encoded = std::make_shared<const std::string>(enc.encode(px.data(), w, h));
            std::lock_guard<std::mutex> l(pic_m);
            if (!encoded->empty()) {
                out = std::move(encoded);
                ++out_seq;
            }
        }
    }
};

RemoteDesktop::RemoteDesktop(RemoteConfig cfg) : d_(std::make_unique<Impl>()) {
    d_->cfg = std::move(cfg);
    d_->fps = std::clamp(d_->cfg.fps, 1, 60);
}

RemoteDesktop::~RemoteDesktop() { stop(); }

bool RemoteDesktop::start(std::string* error) {
    if (running())
        return true;
    const std::string& listen = d_->cfg.listen;
    const std::size_t colon = listen.rfind(':');
    const std::string host = colon == std::string::npos ? "0.0.0.0" : listen.substr(0, colon);
    const int port = std::atoi(colon == std::string::npos ? listen.c_str() : listen.c_str() + colon + 1);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(static_cast<std::uint16_t>(port));
    if (port < 0 || port > 65535 || inet_pton(AF_INET, host.c_str(), &a.sin_addr) != 1) {
        if (error)
            *error = "bad listen address: " + listen;
        return false;
    }
    d_->fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    const int one = 1;
    if (d_->fd >= 0)
        ::setsockopt(d_->fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    if (d_->fd < 0 || ::bind(d_->fd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 || ::listen(d_->fd, 16) != 0) {
        if (error)
            *error = "cannot listen on " + listen + ": " + std::strerror(errno);
        if (d_->fd >= 0)
            ::close(d_->fd);
        d_->fd = -1;
        return false;
    }
    socklen_t al = sizeof a;
    ::getsockname(d_->fd, reinterpret_cast<sockaddr*>(&a), &al);
    d_->port = ntohs(a.sin_port);
    d_->host = ntohl(a.sin_addr.s_addr);
    d_->stop = false;
    d_->accept_th = std::thread([this] { playplay::core::set_thread_tier(playplay::core::Tier::Ui); d_->accept_loop(); });
    d_->encode_th = std::thread([this] { playplay::core::set_thread_tier(playplay::core::Tier::Ui); d_->encode_loop(); });
    return true;
}

void RemoteDesktop::stop() {
    if (d_->stop.exchange(true))
        return;
    {
        std::lock_guard<std::mutex> l(d_->pic_m);
        d_->pic_cv.notify_all();
    }
    if (d_->accept_th.joinable())
        d_->accept_th.join();
    if (d_->encode_th.joinable())
        d_->encode_th.join();
    {
        std::unique_lock<std::mutex> l(d_->conn_m);
        d_->conn_cv.wait_for(l, std::chrono::seconds(15), [this] { return d_->conns == 0; });
    }
    if (d_->fd >= 0)
        ::close(d_->fd);
    d_->fd = -1;
}

bool RemoteDesktop::running() const noexcept { return !d_->stop; }
const RemoteConfig& RemoteDesktop::config() const noexcept { return d_->cfg; }
void RemoteDesktop::set_fps(int fps) noexcept {
    d_->cfg.fps = std::clamp(fps, 1, 60);
    d_->fps = d_->cfg.fps;
}
int RemoteDesktop::viewers() const noexcept { return d_->viewers; }

bool RemoteDesktop::frame_due(std::int64_t now_ns) const noexcept {
    return d_->viewers > 0 && now_ns >= d_->next_frame_ns;
}

void RemoteDesktop::offer(const core::Frame& screen, std::int64_t now_ns) {
    if (!screen.data || screen.desc.width == 0 || screen.desc.height == 0)
        return;
    d_->next_frame_ns = now_ns + 1'000'000'000LL / d_->fps;
    const std::uint32_t sw = screen.desc.width, sh = screen.desc.height;
    std::uint32_t w = sw, h = sh;
#ifndef PLAYPLAY_CONSOLE_HAVE_MJPEG
    const std::uint32_t cap = std::min<std::uint32_t>(d_->cfg.max_width, 960); // BMP is big
#else
    const std::uint32_t cap = d_->cfg.max_width;
#endif
    if (w > cap) {
        h = std::max<std::uint32_t>(2, std::uint32_t(std::uint64_t(sh) * cap / sw));
        w = cap;
    }
    {
        std::lock_guard<std::mutex> l(d_->in_m);
        d_->screen_w = sw;
        d_->screen_h = sh;
    }
    std::lock_guard<std::mutex> l(d_->pic_m);
    d_->raw.resize(std::size_t(w) * h * 4);
    if (w == sw && h == sh) {
        for (std::uint32_t y = 0; y < h; ++y)
            std::memcpy(d_->raw.data() + std::size_t(y) * w * 4,
                        reinterpret_cast<const std::uint8_t*>(screen.data) + std::size_t(y) * screen.stride,
                        std::size_t(w) * 4);
    } else {
        core::Frame dst;
        dst.desc = {w, h, core::PixelFormat::BGRA8};
        dst.data = reinterpret_cast<std::byte*>(d_->raw.data());
        dst.stride = w * 4;
        blit_scaled(screen, dst, {0, 0, w, h});
    }
    d_->raw_w = w;
    d_->raw_h = h;
    d_->raw_new = true;
    d_->pic_cv.notify_one();
}

std::vector<RemoteInput> RemoteDesktop::take_input() {
    std::lock_guard<std::mutex> l(d_->in_m);
    std::vector<RemoteInput> o;
    o.swap(d_->inputs);
    return o;
}

std::vector<RemoteDesktop::Note> RemoteDesktop::take_notes() {
    std::lock_guard<std::mutex> l(d_->in_m);
    std::vector<Note> o;
    o.swap(d_->notes);
    return o;
}

void RemoteDesktop::sign_out_all() {
    std::lock_guard<std::mutex> l(d_->auth_m);
    d_->sessions.clear();
}

std::vector<std::string> RemoteDesktop::addresses() const {
    std::vector<std::string> out;
    const std::string port = std::to_string(d_->port ? d_->port : 8091);
    if (d_->host != 0) {
        out.push_back("http://" + ip_text(d_->host) + ":" + port + "/");
        return out;
    }
    ifaddrs* ifs = nullptr;
    if (::getifaddrs(&ifs) != 0)
        return out;
    for (ifaddrs* i = ifs; i; i = i->ifa_next) {
        if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || (i->ifa_flags & IFF_LOOPBACK) || !(i->ifa_flags & IFF_UP))
            continue;
        const std::uint32_t ip = ntohl(reinterpret_cast<const sockaddr_in*>(i->ifa_addr)->sin_addr.s_addr);
        if (!d_->cfg.lan_only || lan_address(ip))
            out.push_back("http://" + ip_text(ip) + ":" + port + "/");
    }
    ::freeifaddrs(ifs);
    return out;
}

std::string RemoteDesktop::websocket_accept(const std::string& key) {
    const auto d = sha1(key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11");
    return base64(d.data(), d.size());
}

bool RemoteDesktop::lan_address(std::uint32_t ip) noexcept {
    return (ip >> 24) == 10 || (ip >> 24) == 127 || (ip >> 20) == ((172u << 4) | 1u) || (ip >> 16) == ((192u << 8) | 168u) ||
           (ip >> 16) == ((169u << 8) | 254u);
}

} // namespace playplay::console
