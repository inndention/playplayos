// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The peer: this box's shares over HTTP, in the file mesh's wire format.
//
// Every /api call needs the mesh token. Paths are checked against the
// shares after links are resolved, upload ids are checked before they touch
// a path, and remote commands are refused outright.
#include "playplay/mesh/mesh.hpp"
#include "playplay/core/tiers.hpp"

#include <algorithm>
#include <arpa/inet.h>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <random>
#include <sys/sendfile.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <thread>
#include <unistd.h>

namespace fs = std::filesystem;

namespace playplay::mesh {

namespace {

constexpr std::size_t kMaxHead = 16 * 1024;
constexpr std::size_t kMaxJson = 64 * 1024;
constexpr std::size_t kMaxChunk = 20u * 1024 * 1024 + 1024;
constexpr std::size_t kMaxText = 204800;
constexpr std::size_t kMaxWalk = 200000;
constexpr int kMaxConns = 32;
constexpr int kIdleMs = 30000;

// --- small helpers --------------------------------------------------------------------

std::string lower(std::string s) {
    for (auto& ch : s)
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return s;
}

/// Bytes as valid UTF-8 (bad bytes become U+FFFD), so names from the disk
/// can always go into JSON.
std::string utf8(std::string_view s) {
    std::string o;
    o.reserve(s.size());
    std::size_t i = 0;
    while (i < s.size()) {
        auto c = static_cast<unsigned char>(s[i]);
        std::size_t n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
        bool ok = n > 0 && i + n <= s.size();
        for (std::size_t k = 1; ok && k < n; ++k)
            ok = (static_cast<unsigned char>(s[i + k]) >> 6) == 2;
        if (ok && n == 2 && c < 0xC2)
            ok = false;
        if (ok) {
            o.append(s.substr(i, n));
            i += n;
        } else {
            o += "\xEF\xBF\xBD";
            ++i;
        }
    }
    return o;
}

std::string iso_time(std::int64_t ms) {
    std::time_t t = static_cast<std::time_t>(ms / 1000);
    std::tm tm{};
    gmtime_r(&t, &tm);
    char buf[40];
    std::strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%S", &tm);
    char out[48];
    std::snprintf(out, sizeof out, "%s.%03dZ", buf, static_cast<int>(ms % 1000));
    return out;
}

std::int64_t stat_ms(const struct stat& st) {
    return static_cast<std::int64_t>(st.st_mtim.tv_sec) * 1000 + st.st_mtim.tv_nsec / 1000000;
}

bool good_leaf(const std::string& n) {
    return !n.empty() && n.size() <= 255 && n != "." && n != ".." && n.find('/') == std::string::npos &&
           n.find('\\') == std::string::npos && n.find('\0') == std::string::npos;
}

bool same_secret(const std::string& a, const std::string& b) {
    // Takes as long whatever the difference.
    std::size_t n = std::max(a.size(), b.size());
    unsigned char diff = static_cast<unsigned char>(a.size() != b.size());
    for (std::size_t i = 0; i < n; ++i) {
        unsigned char x = i < a.size() ? static_cast<unsigned char>(a[i]) : 0;
        unsigned char y = i < b.size() ? static_cast<unsigned char>(b[i]) : 0;
        diff = static_cast<unsigned char>(diff | (x ^ y));
    }
    return diff == 0 && !a.empty();
}

std::string mime_for(const std::string& path) {
    static const std::map<std::string, std::string> types = {
        {".mp4", "video/mp4"},        {".m4v", "video/mp4"},         {".mov", "video/quicktime"},
        {".mkv", "video/x-matroska"}, {".webm", "video/webm"},       {".ts", "video/mp2t"},
        {".mts", "video/mp2t"},       {".mxf", "application/mxf"},   {".mpg", "video/mpeg"},
        {".m2v", "video/mpeg"},       {".mp3", "audio/mpeg"},        {".wav", "audio/wav"},
        {".aac", "audio/aac"},        {".m4a", "audio/mp4"},         {".flac", "audio/flac"},
        {".ogg", "audio/ogg"},        {".png", "image/png"},         {".jpg", "image/jpeg"},
        {".jpeg", "image/jpeg"},      {".gif", "image/gif"},         {".webp", "image/webp"},
        {".svg", "image/svg+xml"},    {".txt", "text/plain; charset=utf-8"},
        {".json", "application/json"}, {".srt", "text/plain; charset=utf-8"},
        {".vtt", "text/vtt"},         {".pdf", "application/pdf"},
    };
    auto it = types.find(lower(fs::path(path).extension().string()));
    return it == types.end() ? "application/octet-stream" : it->second;
}

std::string hex64(std::string_view s) {
    std::uint64_t h = 1469598103934665603ULL;
    for (unsigned char ch : s) {
        h ^= ch;
        h *= 1099511628211ULL;
    }
    char buf[20];
    std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(h));
    return buf;
}

bool is_upload_id(const std::string& id) {
    return id.size() == 16 && std::all_of(id.begin(), id.end(), [](char ch) {
               return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
           });
}

bool parse_uint(std::string_view s, std::uint64_t& out, std::uint64_t max) {
    if (s.empty() || s.size() > 19)
        return false;
    std::uint64_t n = 0;
    for (char ch : s) {
        if (ch < '0' || ch > '9')
            return false;
        n = n * 10 + static_cast<std::uint64_t>(ch - '0');
    }
    if (n > max)
        return false;
    out = n;
    return true;
}

std::string temp_beside(const fs::path& dst) {
    static std::mutex m;
    static std::mt19937_64 rng{std::random_device{}()};
    std::lock_guard lock(m);
    char buf[20];
    std::snprintf(buf, sizeof buf, "%08llx", static_cast<unsigned long long>(rng() & 0xffffffffULL));
    return (dst.parent_path() / ("." + dst.filename().string() + ".part-" + buf)).string();
}

// --- one connection -------------------------------------------------------------------

struct Request {
    std::string method, target, path;
    std::map<std::string, std::string> query, headers;
    std::string header(const std::string& k) const {
        auto it = headers.find(k);
        return it == headers.end() ? std::string() : it->second;
    }
    std::string q(const std::string& k) const {
        auto it = query.find(k);
        return it == query.end() ? std::string() : it->second;
    }
};

class Conn {
  public:
    Conn(int fd, PeerStats& st) : fd_(fd), st_(st) {}
    ~Conn() { ::close(fd_); }

    bool wait_readable() {
        pollfd p{fd_, POLLIN, 0};
        return ::poll(&p, 1, kIdleMs) > 0;
    }
    /// Up to `n` bytes, from what is buffered first. 0 at the end or on error.
    std::size_t read_some(char* dst, std::size_t n) {
        if (pos_ < buf_.size()) {
            std::size_t k = std::min(n, buf_.size() - pos_);
            std::memcpy(dst, buf_.data() + pos_, k);
            pos_ += k;
            return k;
        }
        if (!wait_readable())
            return 0;
        ssize_t r = ::recv(fd_, dst, n, 0);
        if (r <= 0)
            return 0;
        st_.bytes_in += static_cast<std::uint64_t>(r);
        return static_cast<std::size_t>(r);
    }
    bool fill() {
        if (pos_ > 0) {
            buf_.erase(0, pos_);
            pos_ = 0;
        }
        if (!wait_readable())
            return false;
        char tmp[16384];
        ssize_t r = ::recv(fd_, tmp, sizeof tmp, 0);
        if (r <= 0)
            return false;
        st_.bytes_in += static_cast<std::uint64_t>(r);
        buf_.append(tmp, static_cast<std::size_t>(r));
        return true;
    }
    bool read_line(std::string& line, std::size_t max) {
        for (;;) {
            auto e = buf_.find("\r\n", pos_);
            if (e != std::string::npos) {
                line = buf_.substr(pos_, e - pos_);
                pos_ = e + 2;
                return true;
            }
            if (buf_.size() - pos_ > max)
                return false;
            if (!fill())
                return false;
        }
    }
    bool read_request(Request& r) {
        std::string line;
        if (!read_line(line, kMaxHead))
            return false;
        auto a = line.find(' '), b = line.rfind(' ');
        if (a == std::string::npos || b == a)
            return false;
        r.method = line.substr(0, a);
        r.target = line.substr(a + 1, b - a - 1);
        std::size_t total = line.size();
        for (;;) {
            if (!read_line(line, kMaxHead))
                return false;
            total += line.size();
            if (total > kMaxHead)
                return false;
            if (line.empty())
                break;
            auto c = line.find(':');
            if (c == std::string::npos)
                continue;
            std::string k = lower(line.substr(0, c));
            std::size_t v = c + 1;
            while (v < line.size() && (line[v] == ' ' || line[v] == '\t'))
                ++v;
            r.headers[k] = line.substr(v);
        }
        auto qm = r.target.find('?');
        r.path = url_decode(r.target.substr(0, qm));
        if (qm != std::string::npos) {
            std::string_view qs = std::string_view(r.target).substr(qm + 1);
            while (!qs.empty()) {
                auto amp = qs.find('&');
                auto kv = qs.substr(0, amp);
                auto eq = kv.find('=');
                std::string k = url_decode(kv.substr(0, eq));
                std::string v = eq == std::string_view::npos ? std::string() : url_decode(kv.substr(eq + 1));
                if (!k.empty())
                    r.query[k] = v;
                if (amp == std::string_view::npos)
                    break;
                qs.remove_prefix(amp + 1);
            }
        }
        return true;
    }

    /// The body, piece by piece, by Content-Length or chunked. False when it
    /// is longer than `max`, broken, or the sink says stop.
    bool body(const Request& r, std::uint64_t max, const std::function<bool(const char*, std::size_t)>& sink) {
        std::string te = lower(r.header("transfer-encoding"));
        char tmp[65536];
        if (te.find("chunked") != std::string::npos) {
            std::uint64_t total = 0;
            for (;;) {
                std::string line;
                if (!read_line(line, 256))
                    return false;
                auto semi = line.find(';');
                std::uint64_t n = 0;
                std::string hx = line.substr(0, semi);
                if (hx.empty() || hx.size() > 15)
                    return false;
                for (char ch : hx) {
                    int d = std::isdigit(static_cast<unsigned char>(ch)) ? ch - '0'
                            : (ch >= 'a' && ch <= 'f') ? ch - 'a' + 10
                            : (ch >= 'A' && ch <= 'F') ? ch - 'A' + 10
                                                       : -1;
                    if (d < 0)
                        return false;
                    n = n * 16 + static_cast<std::uint64_t>(d);
                }
                if (n == 0) {
                    // Trailers, then the blank line.
                    while (read_line(line, kMaxHead) && !line.empty()) {
                    }
                    return true;
                }
                total += n;
                if (total > max)
                    return false;
                while (n > 0) {
                    std::size_t k = read_some(tmp, static_cast<std::size_t>(std::min<std::uint64_t>(n, sizeof tmp)));
                    if (k == 0 || !sink(tmp, k))
                        return false;
                    n -= k;
                }
                if (!read_line(line, 2) || !line.empty())
                    return false;
            }
        }
        std::string cl = r.header("content-length");
        std::uint64_t n = 0;
        if (cl.empty())
            return true;
        if (!parse_uint(cl, n, max))
            return false;
        while (n > 0) {
            std::size_t k = read_some(tmp, static_cast<std::size_t>(std::min<std::uint64_t>(n, sizeof tmp)));
            if (k == 0 || !sink(tmp, k))
                return false;
            n -= k;
        }
        return true;
    }
    bool body_string(const Request& r, std::size_t max, std::string& out) {
        return body(r, max, [&](const char* p, std::size_t n) {
            out.append(p, n);
            return true;
        });
    }

    bool write_all(const char* p, std::size_t n) {
        while (n > 0) {
            ssize_t w = ::send(fd_, p, n, MSG_NOSIGNAL);
            if (w <= 0)
                return false;
            st_.bytes_out += static_cast<std::uint64_t>(w);
            p += w;
            n -= static_cast<std::size_t>(w);
        }
        return true;
    }
    void respond(int status, const std::string& type, const std::string& body,
                 const std::vector<std::pair<std::string, std::string>>& extra = {}) {
        std::string h = "HTTP/1.1 " + std::to_string(status) + " " + reason(status) + "\r\n";
        h += "Content-Type: " + type + "\r\nContent-Length: " + std::to_string(body.size()) + "\r\n";
        for (const auto& [k, v] : extra)
            h += k + ": " + v + "\r\n";
        h += "Cache-Control: no-store\r\nConnection: close\r\n\r\n";
        if (write_all(h.data(), h.size()))
            write_all(body.data(), body.size());
    }
    void json(int status, const json::Value& v) { respond(status, "application/json", json::dump(v)); }
    void error(int status, const std::string& why) {
        json::Value v = json::Value::object();
        v["error"] = why;
        json(status, v);
    }
    /// A file, whole or a byte range of it.
    void file(const Request& r, const std::string& path, bool attachment) {
        int f = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
        struct stat st{};
        if (f < 0 || ::fstat(f, &st) != 0 || !S_ISREG(st.st_mode)) {
            if (f >= 0)
                ::close(f);
            error(404, "no such file");
            return;
        }
        auto size = static_cast<std::uint64_t>(st.st_size);
        std::uint64_t from = 0, to = size ? size - 1 : 0;
        bool partial = false;
        std::string range = r.header("range");
        if (range.rfind("bytes=", 0) == 0 && range.find(',') == std::string::npos) {
            std::string spec = range.substr(6);
            auto dash = spec.find('-');
            std::uint64_t a = 0, b = 0;
            bool ok = dash != std::string::npos;
            if (ok && dash == 0) { // the last n bytes
                ok = parse_uint(spec.substr(1), b, UINT64_MAX / 2) && b > 0;
                if (ok) {
                    from = b >= size ? 0 : size - b;
                    partial = true;
                }
            } else if (ok) {
                ok = parse_uint(spec.substr(0, dash), a, UINT64_MAX / 2);
                if (ok && dash + 1 < spec.size())
                    ok = parse_uint(spec.substr(dash + 1), b, UINT64_MAX / 2) && b >= a;
                else
                    b = size ? size - 1 : 0;
                if (ok && a >= size) {
                    ::close(f);
                    respond(416, "text/plain", "", {{"Content-Range", "bytes */" + std::to_string(size)}});
                    return;
                }
                if (ok) {
                    from = a;
                    to = std::min(b, size - 1);
                    partial = true;
                }
            }
        }
        std::uint64_t len = size == 0 ? 0 : to - from + 1;
        std::string name = fs::path(path).filename().string();
        std::string h = std::string("HTTP/1.1 ") + (partial ? "206 Partial Content" : "200 OK") + "\r\n";
        h += "Content-Type: " + mime_for(path) + "\r\n";
        h += "Content-Length: " + std::to_string(len) + "\r\nAccept-Ranges: bytes\r\n";
        if (partial)
            h += "Content-Range: bytes " + std::to_string(from) + "-" + std::to_string(to) + "/" +
                 std::to_string(size) + "\r\n";
        h += std::string("Content-Disposition: ") + (attachment ? "attachment" : "inline") +
             "; filename*=UTF-8''" + url_encode(name) + "\r\n";
        h += "Last-Modified-Ms: " + std::to_string(stat_ms(st)) + "\r\nConnection: close\r\n\r\n";
        if (!write_all(h.data(), h.size()) || r.method == "HEAD") {
            ::close(f);
            return;
        }
        off_t off = static_cast<off_t>(from);
        while (len > 0) {
            ssize_t w = ::sendfile(fd_, f, &off, static_cast<std::size_t>(std::min<std::uint64_t>(len, 1u << 24)));
            if (w <= 0) {
                if (w < 0 && errno == EAGAIN) {
                    pollfd p{fd_, POLLOUT, 0};
                    if (::poll(&p, 1, kIdleMs) > 0)
                        continue;
                }
                break;
            }
            st_.bytes_out += static_cast<std::uint64_t>(w);
            len -= static_cast<std::uint64_t>(w);
        }
        ::close(f);
    }

  private:
    static const char* reason(int s) {
        switch (s) {
        case 200: return "OK";
        case 206: return "Partial Content";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 409: return "Conflict";
        case 413: return "Payload Too Large";
        case 416: return "Range Not Satisfiable";
        case 500: return "Internal Server Error";
        case 501: return "Not Implemented";
        case 503: return "Service Unavailable";
        default: return "Status";
        }
    }
    int fd_;
    PeerStats& st_;
    std::string buf_;
    std::size_t pos_ = 0;
};

json::Value item_of(const fs::path& p) {
    struct stat st{};
    json::Value v = json::Value::object();
    bool have = ::lstat(p.c_str(), &st) == 0;
    bool dir = have && S_ISDIR(st.st_mode);
    v["name"] = utf8(p.filename().string());
    v["path"] = utf8(p.string());
    v["isDirectory"] = dir;
    v["size"] = static_cast<std::int64_t>(have && !dir ? st.st_size : 0);
    std::int64_t ms = have ? stat_ms(st) : 0;
    v["mtime"] = iso_time(ms);
    v["mtimeMs"] = ms;
    v["ext"] = dir ? std::string() : lower(p.extension().string());
    if (have && S_ISLNK(st.st_mode))
        v["link"] = true;
    return v;
}

json::Value disk_of(const Share& s) {
    json::Value d = json::Value::object();
    struct statvfs vs{};
    std::int64_t size = 0, free = 0;
    if (::statvfs(s.path.c_str(), &vs) == 0) {
        size = static_cast<std::int64_t>(vs.f_blocks) * static_cast<std::int64_t>(vs.f_frsize);
        free = static_cast<std::int64_t>(vs.f_bavail) * static_cast<std::int64_t>(vs.f_frsize);
    }
    d["letter"] = utf8(s.path);
    d["name"] = utf8(s.name);
    d["size"] = size;
    d["free"] = free;
    d["used"] = size - free;
    d["writable"] = s.writable;
    return d;
}

} // namespace

// --- the server ----------------------------------------------------------------------

struct Peer::Impl {
    Config cfg;
    Shares shares;
    Peer* owner = nullptr;
    int lfd = -1;
    std::thread acceptor;
    std::atomic<bool> running{false};
    std::mutex m;
    std::condition_variable cv;
    int active = 0;

    Impl(Config c, Peer* o) : cfg(std::move(c)), shares(cfg.shares), owner(o) {}

    void serve(int fd) {
        Conn c(fd, owner->stats_);
        Request r;
        if (!c.read_request(r)) {
            c.error(400, "bad request");
            return;
        }
        ++owner->stats_.requests;
        handle(c, r);
    }

    bool authorised(const Request& r) const {
        std::string t = r.header("x-agent-auth");
        if (t.empty())
            t = r.q("auth");
        return same_secret(t, cfg.token);
    }

    void handle(Conn& c, const Request& r) {
        if (r.path == "/" || r.path == "/health") {
            json::Value v = json::Value::object();
            v["service"] = "playplay-meshd";
            v["ok"] = true;
            c.json(200, v);
            return;
        }
        if (r.path.rfind("/api/", 0) != 0) {
            c.error(404, "not found");
            return;
        }
        if (!authorised(r)) {
            ++owner->stats_.refused;
            c.error(401, "the mesh token is missing or wrong");
            return;
        }
        const std::string& p = r.path;
        bool get = r.method == "GET" || r.method == "HEAD", post = r.method == "POST";
        if (get && p == "/api/drives")
            return drives(c);
        if (p == "/api/shares") {
            if (get)
                return share_list(c);
            return c.error(403, "shares are set in the mesh config on the box");
        }
        if (p.rfind("/api/shares/", 0) == 0)
            return c.error(403, "shares are set in the mesh config on the box");
        if (get && (p == "/api/browse" || p == "/api/browse-pick"))
            return browse(c, r, p == "/api/browse-pick");
        if (get && (p == "/api/download" || p == "/api/preview-media")) {
            auto real = shares.resolve(r.q("path"));
            if (!real)
                return c.error(404, "not in a share");
            return c.file(r, *real, p == "/api/download");
        }
        if (get && p == "/api/download-dir")
            return c.error(501, "use walk, then download each file");
        if (get && p == "/api/dropbox") {
            json::Value v = json::Value::object();
            v["path"] = utf8(cfg.dropbox);
            return c.json(200, v);
        }
        if (p == "/api/exec")
            return c.error(403, "PlayPlay OS does not run remote commands");
        if (get && p == "/api/exec/status") {
            json::Value v = json::Value::object();
            v["enabled"] = false;
            v["elevated"] = false;
            return c.json(200, v);
        }
        if (get && p == "/api/preview-text")
            return preview_text(c, r);
        if (get && p == "/api/setup")
            return setup(c);
        if (get && p == "/api/walk")
            return walk(c, r);
        if (post && p == "/api/config")
            return c.error(403, "the mesh config is a file on the box");
        if (post && p == "/api/create-folder")
            return create_folder(c, r);
        if (post && p == "/api/upload/init")
            return upload_init(c, r);
        if (post && p == "/api/upload/chunk")
            return upload_chunk(c, r);
        if (post && p == "/api/upload/complete")
            return upload_complete(c, r);
        if ((post || r.method == "PUT") && p == "/api/transfer-receive")
            return transfer_receive(c, r);
        c.error(404, "not found");
    }

    void drives(Conn& c) {
        json::Value v = json::Value::object();
        auto& list = v["drives"];
        list = json::Value::array();
        for (const auto& s : shares.list())
            list.push(disk_of(s));
        c.json(200, v);
    }

    void share_list(Conn& c) {
        json::Value v = json::Value::object();
        auto& list = v["shares"];
        list = json::Value::array();
        for (const auto& s : shares.list()) {
            json::Value e = json::Value::object();
            e["id"] = utf8(s.name);
            e["name"] = utf8(s.name);
            e["path"] = utf8(s.path);
            e["writable"] = s.writable;
            list.push(std::move(e));
        }
        c.json(200, v);
    }

    void browse(Conn& c, const Request& r, bool folders_only) {
        std::string want = r.q("path");
        if (want.empty() && !shares.list().empty())
            want = shares.list().front().path;
        auto real = shares.resolve(want);
        std::error_code ec;
        if (!real || !fs::is_directory(*real, ec))
            return c.error(404, "not a folder in a share");
        std::vector<json::Value> dirs, files;
        for (fs::directory_iterator it(*real, fs::directory_options::skip_permission_denied, ec), end;
             !ec && it != end; it.increment(ec)) {
            std::string name = it->path().filename().string();
            if (name.empty() || name[0] == '.' || name == "node_modules")
                continue;
            json::Value item = item_of(it->path());
            bool dir = item["isDirectory"].as_bool();
            if (folders_only && !dir)
                continue;
            (dir ? dirs : files).push_back(std::move(item));
        }
        auto by_name = [](const json::Value& a, const json::Value& b) {
            return lower(a["name"].as_string()) < lower(b["name"].as_string());
        };
        std::sort(dirs.begin(), dirs.end(), by_name);
        std::sort(files.begin(), files.end(), by_name);
        json::Value v = json::Value::object();
        v["currentPath"] = utf8(*real);
        fs::path parent = fs::path(*real).parent_path();
        auto up = shares.resolve(parent.string());
        v["parentPath"] = up && *up != *real ? json::Value(utf8(*up)) : json::Value();
        if (const Share* s = shares.share_of(*real)) {
            v["share"] = utf8(s->name);
            v["writable"] = s->writable;
        }
        auto& items = v["items"];
        items = json::Value::array();
        for (auto& d : dirs)
            items.push(std::move(d));
        for (auto& f : files)
            items.push(std::move(f));
        c.json(200, v);
    }

    void preview_text(Conn& c, const Request& r) {
        auto real = shares.resolve(r.q("path"));
        std::error_code ec;
        if (!real || !fs::is_regular_file(*real, ec))
            return c.error(404, "no such file");
        auto size = fs::file_size(*real, ec);
        std::ifstream f(*real, std::ios::binary);
        std::string s(std::min<std::uintmax_t>(size, kMaxText), '\0');
        f.read(s.data(), static_cast<std::streamsize>(s.size()));
        s.resize(static_cast<std::size_t>(f.gcount()));
        json::Value v = json::Value::object();
        v["content"] = utf8(s);
        v["truncated"] = size > kMaxText;
        v["size"] = static_cast<std::int64_t>(size);
        c.json(200, v);
    }

    void setup(Conn& c) {
        json::Value v = json::Value::object();
        v["name"] = utf8(cfg.name);
        v["nodeId"] = utf8(cfg.node_id);
        v["platform"] = "linux";
        v["os"] = "PlayPlay OS";
        v["version"] = utf8(cfg.version);
        v["elevated"] = false;
        v["exec"] = false;
        v["dropboxPath"] = utf8(cfg.dropbox);
        c.json(200, v);
    }

    void walk(Conn& c, const Request& r) {
        auto real = shares.resolve(r.q("path"));
        std::error_code ec;
        if (!real)
            return c.error(404, "not in a share");
        json::Value v = json::Value::object();
        v["root"] = utf8(*real);
        v["name"] = utf8(fs::path(*real).filename().string());
        bool dir = fs::is_directory(fs::symlink_status(*real, ec));
        v["isDir"] = dir;
        auto& files = v["files"];
        files = json::Value::array();
        std::int64_t total = 0, count = 0;
        bool cut = false;
        auto add = [&](const fs::path& p, const std::string& rel) {
            json::Value f = json::Value::object();
            auto sz = fs::file_size(p, ec);
            f["rel"] = utf8(rel);
            f["name"] = utf8(p.filename().string());
            f["size"] = static_cast<std::int64_t>(ec ? 0 : sz);
            total += ec ? 0 : static_cast<std::int64_t>(sz);
            const auto mt = fs::last_write_time(p, ec);
            if (!ec)
                f["mtimeMs"] = static_cast<std::int64_t>(
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::file_clock::to_sys(mt).time_since_epoch())
                        .count());
            ++count;
            files.push(std::move(f));
        };
        if (!dir) {
            add(*real, fs::path(*real).filename().string());
        } else {
            for (fs::recursive_directory_iterator it(*real, fs::directory_options::skip_permission_denied, ec), end;
                 !ec && it != end; it.increment(ec)) {
                std::string name = it->path().filename().string();
                if (!name.empty() && name[0] == '.') {
                    if (it->is_directory(ec))
                        it.disable_recursion_pending();
                    continue;
                }
                if (it->is_symlink(ec) || !it->is_regular_file(ec))
                    continue;
                if (static_cast<std::size_t>(count) >= kMaxWalk) {
                    cut = true;
                    break;
                }
                add(it->path(), it->path().lexically_relative(*real).generic_string());
            }
        }
        v["totalBytes"] = total;
        v["fileCount"] = count;
        v["truncated"] = cut;
        c.json(200, v);
    }

    std::optional<json::Value> json_body(Conn& c, const Request& r) {
        std::string s;
        if (!c.body_string(r, kMaxJson, s)) {
            c.error(413, "body too large or broken");
            return std::nullopt;
        }
        auto v = json::parse(s);
        if (!v || !v->is_object()) {
            c.error(400, "expected a JSON object");
            return std::nullopt;
        }
        return v;
    }

    std::optional<std::string> writable_dir(const std::string& dir) {
        std::string d = dir.empty() ? cfg.dropbox : dir;
        auto real = shares.resolve(d, true);
        std::error_code ec;
        if (!real || !fs::is_directory(*real, ec))
            return std::nullopt;
        return real;
    }

    void arrived(const std::string& path) {
        if (owner->arrived_)
            owner->arrived_(path);
    }

    void create_folder(Conn& c, const Request& r) {
        auto b = json_body(c, r);
        if (!b)
            return;
        std::string name = (*b)["name"].str();
        auto dir = writable_dir((*b)["parentPath"].str());
        if (!dir || !good_leaf(name))
            return c.error(403, "can't make a folder there");
        fs::path p = fs::path(*dir) / name;
        std::error_code ec;
        fs::create_directory(p, ec);
        if (ec && !fs::is_directory(p))
            return c.error(500, "couldn't make the folder");
        json::Value v = json::Value::object();
        v["success"] = true;
        v["path"] = utf8(p.string());
        c.json(200, v);
    }

    std::string spool_of(const std::string& id) const { return (fs::path(cfg.spool) / id).string(); }

    void upload_init(Conn& c, const Request& r) {
        auto b = json_body(c, r);
        if (!b)
            return;
        std::string name = (*b)["name"].str(), target = (*b)["targetDir"].str();
        std::string file_id = (*b)["fileId"].is_string() ? (*b)["fileId"].str()
                                                         : std::to_string((*b)["fileId"].as_int());
        if (!good_leaf(name) || !writable_dir(target))
            return c.error(403, "can't upload there");
        std::string id = hex64(file_id + "\n" + name + "\n" + target);
        std::error_code ec;
        fs::create_directories(spool_of(id), ec);
        if (ec)
            return c.error(500, "no room to take uploads");
        json::Value v = json::Value::object();
        v["uploadId"] = id;
        auto& have = v["uploadedChunks"];
        have = json::Value::array();
        std::vector<std::int64_t> idx;
        for (fs::directory_iterator it(spool_of(id), ec), end; !ec && it != end; it.increment(ec)) {
            std::uint64_t n = 0;
            if (parse_uint(it->path().filename().string(), n, 1000000))
                idx.push_back(static_cast<std::int64_t>(n));
        }
        std::sort(idx.begin(), idx.end());
        for (auto n : idx)
            have.push(n);
        c.json(200, v);
    }

    void upload_chunk(Conn& c, const Request& r) {
        std::string id = r.header("x-upload-id");
        std::uint64_t index = 0;
        if (!is_upload_id(id) || !parse_uint(r.header("x-chunk-index"), index, 1000000))
            return c.error(400, "bad upload id or chunk number");
        std::error_code ec;
        if (!fs::is_directory(spool_of(id), ec))
            return c.error(404, "start the upload first");
        std::string dst = (fs::path(spool_of(id)) / std::to_string(index)).string();
        std::string tmp = dst + ".part";
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        bool ok = f && c.body(r, kMaxChunk, [&](const char* p, std::size_t n) {
            f.write(p, static_cast<std::streamsize>(n));
            return static_cast<bool>(f);
        });
        f.close();
        if (!ok) {
            fs::remove(tmp, ec);
            return c.error(413, "the chunk was too large or broken");
        }
        fs::rename(tmp, dst, ec);
        json::Value v = json::Value::object();
        v["success"] = !ec;
        c.json(ec ? 500 : 200, v);
    }

    void upload_complete(Conn& c, const Request& r) {
        auto b = json_body(c, r);
        if (!b)
            return;
        std::string id = (*b)["uploadId"].str(), name = (*b)["name"].str();
        std::int64_t total = (*b)["totalChunks"].as_int(-1);
        auto dir = writable_dir((*b)["targetDir"].str());
        if (!is_upload_id(id) || !good_leaf(name) || !dir || total < 0 || total > 1000000)
            return c.error(400, "bad upload");
        std::error_code ec;
        fs::path final_path = fs::path(*dir) / name;
        std::string tmp = temp_beside(final_path);
        {
            std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
            for (std::int64_t i = 0; out && i < total; ++i) {
                std::ifstream in(fs::path(spool_of(id)) / std::to_string(i), std::ios::binary);
                if (!in) {
                    out.close();
                    fs::remove(tmp, ec);
                    return c.error(409, "chunk " + std::to_string(i) + " never arrived");
                }
                out << in.rdbuf();
            }
            if (!out) {
                fs::remove(tmp, ec);
                return c.error(500, "couldn't write the file");
            }
        }
        std::string dst = free_name(final_path.string(), "rename");
        fs::rename(tmp, dst, ec);
        if (ec) {
            fs::remove(tmp, ec);
            return c.error(500, "couldn't put the file in place");
        }
        fs::remove_all(spool_of(id), ec);
        arrived(dst);
        json::Value v = json::Value::object();
        v["success"] = true;
        v["path"] = utf8(dst);
        c.json(200, v);
    }

    void transfer_receive(Conn& c, const Request& r) {
        std::string conflict = r.q("conflict");
        if (conflict.empty())
            conflict = "rename";
        if (conflict != "rename" && conflict != "overwrite" && conflict != "skip")
            return c.error(400, "conflict is rename, overwrite or skip");
        std::string file = r.q("fileName");
        std::string rel = safe_rel(r.q("relPath"));
        auto base = writable_dir(r.q("dstDir"));
        if (!base)
            return c.error(403, "can't write there");
        // relPath may name the file itself or the folders above it.
        fs::path dir = *base;
        std::string leaf = file;
        if (!rel.empty()) {
            fs::path rp(rel);
            if (leaf.empty() || rp.filename().string() == leaf) {
                leaf = rp.filename().string();
                if (rp.has_parent_path())
                    dir /= rp.parent_path();
            } else {
                dir /= rp;
            }
        }
        if (!good_leaf(leaf))
            return c.error(400, "bad file name");
        std::error_code ec;
        fs::create_directories(dir, ec);
        auto real_dir = shares.resolve(dir.string(), true);
        if (!real_dir || !fs::is_directory(*real_dir, ec))
            return c.error(403, "can't write there");
        std::string want = (fs::path(*real_dir) / leaf).string();
        if (free_name(want, conflict).empty()) {
            // Read what was sent so the sender sees a clean answer.
            c.body(r, UINT64_MAX / 2, [](const char*, std::size_t) { return true; });
            json::Value v = json::Value::object();
            v["success"] = true;
            v["skipped"] = true;
            return c.json(200, v);
        }
        std::string tmp = temp_beside(want);
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        bool ok = f && c.body(r, UINT64_MAX / 2, [&](const char* p, std::size_t n) {
            f.write(p, static_cast<std::streamsize>(n));
            return static_cast<bool>(f);
        });
        f.close();
        if (!ok) {
            fs::remove(tmp, ec);
            return c.error(400, "the file didn't arrive whole");
        }
        std::string dst = free_name(want, conflict);
        fs::rename(tmp, dst, ec);
        if (ec) {
            fs::remove(tmp, ec);
            return c.error(500, "couldn't put the file in place");
        }
        arrived(dst);
        json::Value v = json::Value::object();
        v["success"] = true;
        v["path"] = utf8(dst);
        c.json(200, v);
    }

    void accept_loop() {
        while (running) {
            pollfd p{lfd, POLLIN, 0};
            if (::poll(&p, 1, 200) <= 0)
                continue;
            int fd = ::accept4(lfd, nullptr, nullptr, SOCK_CLOEXEC);
            if (fd < 0)
                continue;
            timeval tv{kIdleMs / 1000, 0};
            ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
            int one = 1;
            ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
            {
                std::lock_guard lock(m);
                if (active >= kMaxConns) {
                    static const char busy[] =
                        "HTTP/1.1 503 Service Unavailable\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
                    (void)::send(fd, busy, sizeof busy - 1, MSG_NOSIGNAL);
                    ::close(fd);
                    continue;
                }
                ++active;
            }
            std::thread([this, fd] {
                playplay::core::set_thread_tier(playplay::core::Tier::Background);
                serve(fd);
                std::lock_guard lock(m);
                --active;
                cv.notify_all();
            }).detach();
        }
    }
};

Peer::Peer(Config c) : impl_(std::make_unique<Impl>(resolved(std::move(c)), this)) {}

Peer::~Peer() { stop(); }

bool Peer::start(std::string* error) {
    auto why = validate(impl_->cfg);
    if (!why.empty()) {
        if (error)
            *error = why.front();
        return false;
    }
    std::error_code ec;
    fs::create_directories(impl_->cfg.spool, ec);
    ::chmod(impl_->cfg.spool.c_str(), 0700);
    int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    int one = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(static_cast<std::uint16_t>(impl_->cfg.port));
    if (::inet_pton(AF_INET, impl_->cfg.listen.c_str(), &a.sin_addr) != 1) {
        ::close(fd);
        if (error)
            *error = "listen must be an IPv4 address";
        return false;
    }
    if (::bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 || ::listen(fd, 64) != 0) {
        if (error)
            *error = std::string("can't listen: ") + std::strerror(errno);
        ::close(fd);
        return false;
    }
    socklen_t len = sizeof a;
    ::getsockname(fd, reinterpret_cast<sockaddr*>(&a), &len);
    port_ = ntohs(a.sin_port);
    impl_->lfd = fd;
    impl_->running = true;
    impl_->acceptor = std::thread([this] { playplay::core::set_thread_tier(playplay::core::Tier::Background); impl_->accept_loop(); });
    return true;
}

void Peer::stop() {
    if (!impl_ || !impl_->running)
        return;
    impl_->running = false;
    if (impl_->acceptor.joinable())
        impl_->acceptor.join();
    ::close(impl_->lfd);
    impl_->lfd = -1;
    std::unique_lock lock(impl_->m);
    impl_->cv.wait_for(lock, std::chrono::seconds(35), [this] { return impl_->active == 0; });
}

} // namespace playplay::mesh
