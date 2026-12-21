// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The mesh config file, the share paths, and the index of what is shared.
#include "playplay/mesh/mesh.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

namespace fs = std::filesystem;

namespace playplay::mesh {

namespace {

std::string trim(std::string_view s) {
    std::size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a])))
        ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1])))
        --b;
    return std::string(s.substr(a, b - a));
}

bool to_int(const std::string& v, int lo, int hi, int& out) {
    if (v.empty() || v.size() > 9)
        return false;
    int n = 0;
    for (char ch : v) {
        if (ch < '0' || ch > '9')
            return false;
        n = n * 10 + (ch - '0');
    }
    if (n < lo || n > hi)
        return false;
    out = n;
    return true;
}

std::string read_small(const std::string& path, std::size_t cap = 4096) {
    std::ifstream f(path, std::ios::binary);
    std::string s;
    if (!f)
        return s;
    s.resize(cap);
    f.read(s.data(), static_cast<std::streamsize>(cap));
    s.resize(static_cast<std::size_t>(f.gcount()));
    return s;
}

bool inside(const std::string& real, const std::string& root) {
    if (real == root)
        return true;
    std::string r = root;
    if (r.empty() || r.back() != '/')
        r += '/';
    return real.compare(0, r.size(), r) == 0;
}

} // namespace

std::optional<Config> parse_config(std::string_view text, std::string* error) {
    Config c;
    std::istringstream in{std::string(text)};
    std::string line;
    int n = 0;
    auto fail = [&](const std::string& why) -> std::optional<Config> {
        if (error)
            *error = "line " + std::to_string(n) + ": " + why;
        return std::nullopt;
    };
    while (std::getline(in, line)) {
        ++n;
        std::string t = trim(line);
        if (t.empty() || t[0] == '#')
            continue;
        auto eq = t.find('=');
        if (eq == std::string::npos)
            return fail("expected key = value");
        std::string k = trim(std::string_view(t).substr(0, eq));
        std::string v = trim(std::string_view(t).substr(eq + 1));
        if (k == "node_id")
            c.node_id = v;
        else if (k == "name")
            c.name = v;
        else if (k == "listen")
            c.listen = v;
        else if (k == "port") {
            if (!to_int(v, 0, 65535, c.port))
                return fail("port must be 0 to 65535");
        } else if (k == "bridge")
            c.bridge = v;
        else if (k == "hub")
            c.hub = v;
        else if (k == "token")
            c.token = v;
        else if (k == "dropbox")
            c.dropbox = v;
        else if (k == "spool")
            c.spool = v;
        else if (k == "state")
            c.state = v;
        else if (k == "version")
            c.version = v;
        else if (k == "role")
            c.role = v;
        else if (k == "announce_s") {
            if (!to_int(v, 1, 3600, c.announce_s))
                return fail("announce_s must be 1 to 3600");
        } else if (k == "index_s") {
            if (!to_int(v, 10, 86400, c.index_s))
                return fail("index_s must be 10 to 86400");
        } else if (k == "checkin_s") {
            if (!to_int(v, 60, 86400, c.checkin_s))
                return fail("checkin_s must be 60 to 86400");
        } else if (k == "index_cap") {
            int cap = 0;
            if (!to_int(v, 1, 1000000, cap))
                return fail("index_cap must be 1 to 1000000");
            c.index_cap = static_cast<std::size_t>(cap);
        } else if (k == "node") {
            auto a = v.find(':');
            Node nd;
            if (a == std::string::npos || a == 0)
                return fail("node = NAME:http://host:port");
            nd.name = trim(std::string_view(v).substr(0, a));
            nd.url = trim(std::string_view(v).substr(a + 1));
            if (nd.url.rfind("http://", 0) != 0 && nd.url.rfind("https://", 0) != 0)
                return fail("a node's address must start with http://");
            c.nodes.push_back(std::move(nd));
        } else if (k == "sync") {
            std::string why;
            auto r = parse_sync(v, &why);
            if (!r)
                return fail(why);
            for (const auto& o : c.syncs)
                if (o.name == r->name)
                    return fail("two syncs are called " + r->name);
            c.syncs.push_back(std::move(*r));
        } else if (k == "beacon") {
            if (v == "on" || v == "yes" || v == "true")
                c.beacon = true;
            else if (v == "off" || v == "no" || v == "false")
                c.beacon = false;
            else
                return fail("beacon = on or off");
        } else if (k == "beacon_port") {
            if (!to_int(v, 1, 65535, c.beacon_port))
                return fail("beacon_port must be 1 to 65535");
        } else if (k == "share") {
            // NAME:PATH[:rw]
            auto a = v.find(':');
            if (a == std::string::npos || a == 0)
                return fail("share = NAME:PATH[:rw]");
            Share s;
            s.name = v.substr(0, a);
            std::string rest = v.substr(a + 1);
            if (rest.size() > 3 && (rest.compare(rest.size() - 3, 3, ":rw") == 0)) {
                s.writable = true;
                rest.resize(rest.size() - 3);
            } else if (rest.size() > 3 && rest.compare(rest.size() - 3, 3, ":ro") == 0) {
                rest.resize(rest.size() - 3);
            }
            s.path = rest;
            if (s.path.empty() || s.path[0] != '/')
                return fail("a share's path must be absolute");
            if (s.name.find('/') != std::string::npos || s.name == "." || s.name == "..")
                return fail("a share's name can't hold / or be . or ..");
            for (const auto& o : c.shares)
                if (o.name == s.name)
                    return fail("two shares are called " + s.name);
            c.shares.push_back(std::move(s));
        } else
            return fail("unknown key " + k);
    }
    return c;
}

std::optional<SyncRule> parse_sync(std::string_view value, std::string* error) {
    auto fail = [&](const std::string& why) -> std::optional<SyncRule> {
        if (error)
            *error = why;
        return std::nullopt;
    };
    std::vector<std::string> parts;
    std::string cur;
    for (char ch : value) {
        if (ch == '|') {
            parts.push_back(trim(cur));
            cur.clear();
        } else {
            cur += ch;
        }
    }
    parts.push_back(trim(cur));
    if (parts.size() < 4)
        return fail("sync = NAME | http://host:port | REMOTE_FOLDER | LOCAL_FOLDER [| every=300] [| types=mp4,mov] "
                    "[| changed=keep|replace]");
    SyncRule r;
    r.name = parts[0];
    r.peer = parts[1];
    r.remote = parts[2];
    r.local = parts[3];
    if (r.name.empty() || r.name.size() > 64)
        return fail("a sync needs a name of 1 to 64 characters");
    if (r.peer.rfind("http://", 0) != 0 && r.peer.rfind("https://", 0) != 0)
        return fail("a sync's node must start with http://");
    if (r.remote.empty())
        return fail("a sync needs the folder on the other node");
    if (r.local.empty() || r.local[0] != '/')
        return fail("a sync's folder here must be absolute");
    for (const auto& seg : fs::path(r.local))
        if (seg == "..")
            return fail("a sync's folder here can't hold ..");
    while (r.local.size() > 1 && r.local.back() == '/')
        r.local.pop_back();
    for (std::size_t i = 4; i < parts.size(); ++i) {
        const std::string& o = parts[i];
        if (o.rfind("every=", 0) == 0) {
            if (!to_int(o.substr(6), 30, 86400, r.every_s))
                return fail("a sync's every= must be 30 to 86400 seconds");
        } else if (o.rfind("types=", 0) == 0) {
            std::string t;
            for (char ch : o.substr(6) + ",") {
                if (ch == ',') {
                    t = trim(t);
                    if (!t.empty() && t[0] == '.')
                        t.erase(0, 1);
                    if (!t.empty())
                        r.types.push_back(t);
                    t.clear();
                } else {
                    t += static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                }
            }
        } else if (o == "changed=keep") {
            r.replace = false;
        } else if (o == "changed=replace") {
            r.replace = true;
        } else if (!o.empty()) {
            return fail("a sync doesn't know " + o);
        }
    }
    return r;
}

std::string sync_line(const SyncRule& r) {
    std::string s = r.name + " | " + r.peer + " | " + r.remote + " | " + r.local + " | every=" + std::to_string(r.every_s);
    if (!r.types.empty()) {
        s += " | types=";
        for (std::size_t i = 0; i < r.types.size(); ++i)
            s += (i ? "," : "") + r.types[i];
    }
    s += r.replace ? " | changed=replace" : " | changed=keep";
    return s;
}

std::optional<Config> load_config(const std::string& path, std::string* error) {
    struct stat st{};
    if (::stat(path.c_str(), &st) != 0) {
        if (error)
            *error = "no mesh config at " + path;
        return std::nullopt;
    }
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        if (error)
            *error = "can't read " + path;
        return std::nullopt;
    }
    std::stringstream ss;
    ss << f.rdbuf();
    auto c = parse_config(ss.str(), error);
    if (!c)
        return c;
    // The token lets anyone on the mesh into every share: only the file's
    // owner may be able to read it.
    if (!c->token.empty() && (st.st_mode & (S_IRWXG | S_IRWXO)) != 0) {
        if (error)
            *error = path + " holds the mesh token, so only its owner may read it (chmod 600)";
        return std::nullopt;
    }
    return c;
}

std::vector<std::string> validate(const Config& c) {
    std::vector<std::string> why;
    if (c.token.size() < 16)
        why.push_back("the mesh token is missing or shorter than 16 characters");
    if (c.shares.empty())
        why.push_back("nothing is shared (add a share = NAME:PATH line)");
    for (const auto& s : c.shares) {
        std::error_code ec;
        if (!fs::is_directory(s.path, ec))
            why.push_back("the share " + s.name + " is not a folder on this box");
    }
    for (const auto& r : c.syncs) {
        // The folder may not exist yet; its share must, and must take files.
        bool in_rw = false;
        for (const auto& s : c.shares)
            if (s.writable && inside(r.local, s.path))
                in_rw = true;
        if (!in_rw)
            why.push_back("the sync " + r.name + " copies into " + r.local + ", which is not in a share marked rw");
    }
    for (const auto* u : {&c.bridge, &c.hub})
        if (!u->empty() && u->rfind("http://", 0) != 0 && u->rfind("https://", 0) != 0)
            why.push_back(*u + " must start with http:// or https://");
    return why;
}

Config resolved(Config c) {
    if (c.name.empty()) {
        char host[256] = {};
        if (::gethostname(host, sizeof host - 1) == 0)
            c.name = host;
        if (c.name.empty())
            c.name = "playplay";
    }
    if (c.node_id.empty()) {
        std::string id = trim(read_small("/etc/machine-id"));
        c.node_id = id.empty() ? c.name : "pp-" + id.substr(0, 16);
    }
    if (c.spool.empty())
        c.spool = "/var/lib/playplay/mesh/spool";
    if (c.state.empty())
        c.state = "/run/playplay-mesh/state.json";
    if (c.dropbox.empty())
        for (const auto& s : c.shares)
            if (s.writable) {
                c.dropbox = s.path;
                break;
            }
    if (c.version.empty()) {
        std::string os = read_small("/etc/os-release", 8192);
        auto p = os.find("IMAGE_VERSION=");
        if (p != std::string::npos) {
            auto e = os.find('\n', p);
            c.version = trim(os.substr(p + 14, e == std::string::npos ? std::string::npos : e - p - 14));
            c.version.erase(std::remove(c.version.begin(), c.version.end(), '"'), c.version.end());
        }
    }
    return c;
}

// --- paths ---------------------------------------------------------------------------

Shares::Shares(std::vector<Share> s) : s_(std::move(s)) {
    for (const auto& sh : s_) {
        std::error_code ec;
        auto r = fs::weakly_canonical(sh.path, ec);
        roots_.push_back(ec ? sh.path : r.string());
    }
}

std::optional<std::string> Shares::resolve(std::string_view p, bool write) const {
    if (p.empty() || p.size() > 4096 || p.find('\0') != std::string_view::npos)
        return std::nullopt;
    std::string path(p);
    std::replace(path.begin(), path.end(), '\\', '/');
    if (path[0] != '/') {
        // "SHARE/rest": the share's name first.
        auto slash = path.find('/');
        std::string name = path.substr(0, slash);
        const Share* hit = nullptr;
        for (const auto& s : s_)
            if (s.name == name)
                hit = &s;
        if (!hit)
            return std::nullopt;
        path = hit->path + (slash == std::string::npos ? "" : path.substr(slash));
    }
    std::error_code ec;
    fs::path want = fs::path(path).lexically_normal();
    fs::path real;
    if (fs::exists(fs::symlink_status(want, ec))) {
        real = fs::canonical(want, ec);
        if (ec)
            return std::nullopt;
    } else {
        if (!write)
            return std::nullopt;
        // A new file: its folder must exist and be inside.
        auto parent = fs::canonical(want.parent_path(), ec);
        if (ec || want.filename().empty())
            return std::nullopt;
        std::string leaf = want.filename().string();
        if (leaf == "." || leaf == "..")
            return std::nullopt;
        real = parent / leaf;
    }
    std::string r = real.string();
    for (std::size_t i = 0; i < roots_.size(); ++i)
        if (inside(r, roots_[i])) {
            if (write && !s_[i].writable)
                return std::nullopt;
            return r;
        }
    return std::nullopt;
}

const Share* Shares::share_of(const std::string& real) const {
    for (std::size_t i = 0; i < roots_.size(); ++i)
        if (inside(real, roots_[i]))
            return &s_[i];
    return nullptr;
}

std::string safe_rel(std::string_view rel) {
    std::string out;
    std::string part;
    auto flush = [&] {
        bool drive = part.size() == 2 && part[1] == ':' && std::isalpha(static_cast<unsigned char>(part[0]));
        if (!part.empty() && part != "." && part != ".." && !drive && part.find('\0') == std::string::npos) {
            if (!out.empty())
                out += '/';
            out += part;
        }
        part.clear();
    };
    for (char ch : rel) {
        if (ch == '/' || ch == '\\')
            flush();
        else
            part += ch;
    }
    flush();
    return out;
}

std::string free_name(const std::string& path, std::string_view conflict) {
    std::error_code ec;
    if (!fs::exists(fs::symlink_status(path, ec)) || conflict == "overwrite")
        return path;
    if (conflict == "skip")
        return {};
    fs::path p(path);
    std::string stem = p.stem().string(), ext = p.extension().string();
    for (int i = 1; i < 10000; ++i) {
        fs::path q = p.parent_path() / (stem + " (" + std::to_string(i) + ")" + ext);
        if (!fs::exists(fs::symlink_status(q, ec)))
            return q.string();
    }
    return {};
}

// --- the index -----------------------------------------------------------------------

namespace {
std::int64_t mtime_ms(const fs::directory_entry& e) {
    struct stat st{};
    if (::lstat(e.path().c_str(), &st) != 0)
        return 0;
    return static_cast<std::int64_t>(st.st_mtim.tv_sec) * 1000 + st.st_mtim.tv_nsec / 1000000;
}
} // namespace

std::vector<Entry> scan(const Shares& s, std::size_t cap, bool* truncated) {
    std::vector<Entry> out;
    if (truncated)
        *truncated = false;
    for (const auto& sh : s.list()) {
        std::error_code ec;
        fs::recursive_directory_iterator it(sh.path, fs::directory_options::skip_permission_denied, ec), end;
        for (; !ec && it != end; it.increment(ec)) {
            const auto& e = *it;
            std::string name = e.path().filename().string();
            if (!name.empty() && name[0] == '.') {
                if (e.is_directory(ec))
                    it.disable_recursion_pending();
                continue;
            }
            if (out.size() >= cap) {
                if (truncated)
                    *truncated = true;
                return out;
            }
            Entry en;
            en.path = e.path().string();
            en.dir = e.is_directory(ec) && !e.is_symlink(ec);
            if (e.is_symlink(ec)) {
                // Listed, never followed.
                en.dir = false;
            } else if (!en.dir) {
                auto sz = e.file_size(ec);
                en.size = ec ? 0 : sz;
            }
            en.mtime_ms = mtime_ms(e);
            out.push_back(std::move(en));
        }
    }
    return out;
}

std::string fingerprint(const std::vector<Entry>& e) {
    // FNV-1a over everything that can change.
    std::uint64_t h = 1469598103934665603ULL;
    auto mix = [&](const void* p, std::size_t n) {
        const auto* b = static_cast<const unsigned char*>(p);
        for (std::size_t i = 0; i < n; ++i) {
            h ^= b[i];
            h *= 1099511628211ULL;
        }
    };
    for (const auto& x : e) {
        mix(x.path.data(), x.path.size());
        mix(&x.dir, sizeof x.dir);
        mix(&x.size, sizeof x.size);
        mix(&x.mtime_ms, sizeof x.mtime_ms);
    }
    char buf[32];
    std::snprintf(buf, sizeof buf, "%016llx-%zu", static_cast<unsigned long long>(h), e.size());
    return buf;
}

// --- url encoding --------------------------------------------------------------------

std::string url_encode(std::string_view s) {
    static const char* hex = "0123456789ABCDEF";
    std::string o;
    for (unsigned char ch : s) {
        if (std::isalnum(ch) || ch == '-' || ch == '_' || ch == '.' || ch == '~')
            o += static_cast<char>(ch);
        else {
            o += '%';
            o += hex[ch >> 4];
            o += hex[ch & 15];
        }
    }
    return o;
}

std::string url_decode(std::string_view s) {
    auto val = [](char ch) -> int {
        if (ch >= '0' && ch <= '9')
            return ch - '0';
        if (ch >= 'a' && ch <= 'f')
            return ch - 'a' + 10;
        if (ch >= 'A' && ch <= 'F')
            return ch - 'A' + 10;
        return -1;
    };
    std::string o;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size() && val(s[i + 1]) >= 0 && val(s[i + 2]) >= 0) {
            o += static_cast<char>(val(s[i + 1]) * 16 + val(s[i + 2]));
            i += 2;
        } else if (s[i] == '+')
            o += ' ';
        else
            o += s[i];
    }
    return o;
}

} // namespace playplay::mesh
