// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/console/settings.hpp"
#include "playplay/console/links.hpp"
#include "playplay/edit/render.hpp"

#include <fcntl.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <vector>

namespace playplay::console {

namespace {

std::string trim(std::string s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r'))
        s.pop_back();
    std::size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t'))
        ++i;
    return s.substr(i);
}

std::string read_file(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

void make_dirs(const std::string& path) {
    std::string at;
    std::istringstream in(path);
    std::string part;
    if (!path.empty() && path[0] == '/')
        at = "";
    while (std::getline(in, part, '/')) {
        if (part.empty())
            continue;
        at += "/" + part;
        ::mkdir(at.c_str(), 0700);
    }
}

std::string hex(const std::uint8_t* p, std::size_t n) {
    static const char* d = "0123456789abcdef";
    std::string s;
    for (std::size_t i = 0; i < n; ++i) {
        s += d[p[i] >> 4];
        s += d[p[i] & 15];
    }
    return s;
}

std::vector<std::uint8_t> unhex(const std::string& s) {
    std::vector<std::uint8_t> out;
    auto v = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (std::size_t i = 0; i + 1 < s.size(); i += 2) {
        const int a = v(s[i]), b = v(s[i + 1]);
        if (a < 0 || b < 0)
            return {};
        out.push_back(std::uint8_t(a * 16 + b));
    }
    return out;
}

bool random_bytes(std::uint8_t* p, std::size_t n) {
    std::size_t got = 0;
    while (got < n) {
        const ssize_t r = ::getrandom(p + got, n - got, 0);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        got += std::size_t(r);
    }
    return true;
}

// --- SHA-256 (FIPS 180-4) -------------------------------------------------------------

struct Sha256 {
    std::array<std::uint32_t, 8> h{0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                   0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    std::uint8_t buf[64]{};
    std::size_t used = 0;
    std::uint64_t bits = 0;

    static std::uint32_t rotr(std::uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

    void block(const std::uint8_t* p) {
        static const std::uint32_t k[64] = {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
            0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
            0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
            0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
            0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
            0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
            0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
            0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
        std::uint32_t w[64];
        for (int i = 0; i < 16; ++i)
            w[i] = std::uint32_t(p[4 * i]) << 24 | std::uint32_t(p[4 * i + 1]) << 16 | std::uint32_t(p[4 * i + 2]) << 8 |
                   std::uint32_t(p[4 * i + 3]);
        for (int i = 16; i < 64; ++i) {
            const std::uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const std::uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        std::uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; ++i) {
            const std::uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            const std::uint32_t ch = (e & f) ^ (~e & g);
            const std::uint32_t t1 = hh + S1 + ch + k[i] + w[i];
            const std::uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            const std::uint32_t mj = (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t t2 = S0 + mj;
            hh = g;
            g = f;
            f = e;
            e = d + t1;
            d = c;
            c = b;
            b = a;
            a = t1 + t2;
        }
        h[0] += a;
        h[1] += b;
        h[2] += c;
        h[3] += d;
        h[4] += e;
        h[5] += f;
        h[6] += g;
        h[7] += hh;
    }
    void add(const std::uint8_t* p, std::size_t n) {
        bits += std::uint64_t(n) * 8;
        while (n) {
            const std::size_t take = std::min(n, 64 - used);
            std::memcpy(buf + used, p, take);
            used += take;
            p += take;
            n -= take;
            if (used == 64) {
                block(buf);
                used = 0;
            }
        }
    }
    std::array<std::uint8_t, 32> finish() {
        const std::uint64_t total = bits;
        const std::uint8_t one = 0x80, zero = 0;
        add(&one, 1);
        while (used != 56)
            add(&zero, 1);
        std::uint8_t len[8];
        for (int i = 0; i < 8; ++i)
            len[i] = std::uint8_t(total >> (56 - 8 * i));
        add(len, 8);
        std::array<std::uint8_t, 32> out{};
        for (int i = 0; i < 8; ++i)
            for (int j = 0; j < 4; ++j)
                out[std::size_t(4 * i + j)] = std::uint8_t(h[std::size_t(i)] >> (24 - 8 * j));
        return out;
    }
};

std::array<std::uint8_t, 32> hmac(const std::vector<std::uint8_t>& key, const std::uint8_t* msg, std::size_t n) {
    std::uint8_t k[64]{};
    if (key.size() > 64) {
        Sha256 s;
        s.add(key.data(), key.size());
        auto d = s.finish();
        std::memcpy(k, d.data(), 32);
    } else if (!key.empty()) {
        std::memcpy(k, key.data(), key.size());
    }
    std::uint8_t ipad[64], opad[64];
    for (int i = 0; i < 64; ++i) {
        ipad[i] = k[i] ^ 0x36;
        opad[i] = k[i] ^ 0x5c;
    }
    Sha256 in;
    in.add(ipad, 64);
    in.add(msg, n);
    auto inner = in.finish();
    Sha256 out;
    out.add(opad, 64);
    out.add(inner.data(), 32);
    return out.finish();
}

std::array<std::uint8_t, 32> pbkdf2(const std::string& pw, const std::vector<std::uint8_t>& salt, int rounds) {
    const std::vector<std::uint8_t> key(pw.begin(), pw.end());
    std::vector<std::uint8_t> s1 = salt;
    s1.insert(s1.end(), {0, 0, 0, 1});
    auto u = hmac(key, s1.data(), s1.size());
    auto t = u;
    for (int i = 1; i < rounds; ++i) {
        u = hmac(key, u.data(), u.size());
        for (std::size_t j = 0; j < 32; ++j)
            t[j] ^= u[j];
    }
    return t;
}

constexpr int kRounds = 60000;

} // namespace

std::string hmac_sha256_hex(const std::string& key, const std::string& msg) {
    const std::vector<std::uint8_t> k(key.begin(), key.end());
    auto d = hmac(k, reinterpret_cast<const std::uint8_t*>(msg.data()), msg.size());
    return hex(d.data(), d.size());
}

std::string random_hex(std::size_t bytes) {
    std::vector<std::uint8_t> b(bytes);
    if (bytes == 0 || !random_bytes(b.data(), b.size()))
        return {};
    return hex(b.data(), b.size());
}

std::string sha256_hex(const std::string& data) {
    Sha256 s;
    s.add(reinterpret_cast<const std::uint8_t*>(data.data()), data.size());
    auto d = s.finish();
    return hex(d.data(), d.size());
}

std::string hash_password(const std::string& password) {
    std::uint8_t salt[16];
    if (!random_bytes(salt, sizeof salt))
        return {};
    const std::vector<std::uint8_t> sv(salt, salt + 16);
    auto d = pbkdf2(password, sv, kRounds);
    return "pbkdf2-sha256$" + std::to_string(kRounds) + "$" + hex(salt, 16) + "$" + hex(d.data(), 32);
}

bool check_password(const std::string& password, const std::string& stored) {
    std::vector<std::string> parts;
    std::istringstream in(stored);
    std::string p;
    while (std::getline(in, p, '$'))
        parts.push_back(p);
    if (parts.size() != 4 || parts[0] != "pbkdf2-sha256")
        return false;
    const int rounds = std::atoi(parts[1].c_str());
    const auto salt = unhex(parts[2]);
    if (rounds < 1000 || rounds > 10'000'000 || salt.empty())
        return false;
    auto d = pbkdf2(password, salt, rounds);
    return same_secret(hex(d.data(), 32), parts[3]);
}

std::string state_dir() {
    std::string d;
    if (const char* s = std::getenv("STATE_DIRECTORY"); s && *s) {
        d = s;
        if (auto colon = d.find(':'); colon != std::string::npos)
            d = d.substr(0, colon); // several folders: the first
    } else if (const char* x = std::getenv("XDG_CONFIG_HOME"); x && *x) {
        d = std::string(x) + "/playplay";
    } else if (const char* h = std::getenv("HOME"); h && *h) {
        d = std::string(h) + "/.config/playplay";
    } else {
        d = "/tmp/playplay-" + std::to_string(::getuid());
    }
    make_dirs(d);
    return d;
}

bool write_private(const std::string& path, const std::string& text, std::string* error) {
    if (auto slash = path.rfind('/'); slash != std::string::npos && slash > 0)
        make_dirs(path.substr(0, slash));
    const std::string tmp = path + ".new";
    const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) {
        if (error)
            *error = "can't write " + path + ": " + std::strerror(errno);
        return false;
    }
    ::fchmod(fd, 0600);
    bool ok = ::write(fd, text.data(), text.size()) == ssize_t(text.size());
    ok = ::fsync(fd) == 0 && ok;
    ::close(fd);
    if (!ok || ::rename(tmp.c_str(), path.c_str()) != 0) {
        ::unlink(tmp.c_str());
        if (error)
            *error = "can't save " + path;
        return false;
    }
    return true;
}

std::string read_private(const std::string& path) {
    struct stat st{};
    if (::stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || (st.st_mode & 077) != 0 || st.st_uid != ::geteuid())
        return {};
    return read_file(path);
}

bool set_conf_value(const std::string& path, const std::string& key, const std::string& value, std::string* error) {
    if (key.empty() || key.find_first_of("=\n") != std::string::npos || value.find('\n') != std::string::npos) {
        if (error)
            *error = "a setting can't hold a line break";
        return false;
    }
    std::istringstream in(read_file(path));
    std::string line, out;
    bool done = false;
    while (std::getline(in, line)) {
        const std::string t = trim(line);
        const auto eq = t.find('=');
        if (!t.empty() && t[0] != '#' && eq != std::string::npos && trim(t.substr(0, eq)) == key) {
            if (!done && !value.empty())
                out += key + " = " + value + "\n";
            done = true;
            continue;
        }
        out += line + "\n";
    }
    if (!done && !value.empty())
        out += key + " = " + value + "\n";
    return write_private(path, out, error);
}

bool add_conf_line(const std::string& path, const std::string& key, const std::string& value, std::string* error) {
    if (key.empty() || value.empty() || key.find_first_of("=\n") != std::string::npos ||
        value.find('\n') != std::string::npos) {
        if (error)
            *error = "a setting can't be empty or hold a line break";
        return false;
    }
    std::string text = read_file(path);
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        const std::string t = trim(line);
        const auto eq = t.find('=');
        if (!t.empty() && t[0] != '#' && eq != std::string::npos && trim(t.substr(0, eq)) == key &&
            trim(t.substr(eq + 1)) == trim(value))
            return true;
    }
    if (!text.empty() && text.back() != '\n')
        text += '\n';
    text += key + " = " + value + "\n";
    return write_private(path, text, error);
}

std::string conf_value(const std::string& path, const std::string& key, bool secret) {
    std::istringstream in(secret ? read_private(path) : read_file(path));
    std::string line;
    while (std::getline(in, line)) {
        const std::string t = trim(line);
        const auto eq = t.find('=');
        if (!t.empty() && t[0] != '#' && eq != std::string::npos && trim(t.substr(0, eq)) == key)
            return trim(t.substr(eq + 1));
    }
    return {};
}

std::string api_token(const std::string& path, bool make_new) {
    if (!make_new) {
        std::string t = trim(read_private(path));
        while (!t.empty() && t.back() == '\n')
            t.pop_back();
        if (t.size() >= 32)
            return t;
    }
    std::uint8_t b[32];
    if (!random_bytes(b, sizeof b))
        return {};
    std::string t = "pp_" + hex(b, sizeof b);
    if (!write_private(path, t + "\n"))
        return {};
    return t;
}

bool same_secret(const std::string& a, const std::string& b) noexcept {
    unsigned diff = unsigned(a.size() ^ b.size());
    const std::size_t n = std::max(a.size(), b.size());
    for (std::size_t i = 0; i < n; ++i) {
        const unsigned char x = i < a.size() ? static_cast<unsigned char>(a[i]) : 0;
        const unsigned char y = i < b.size() ? static_cast<unsigned char>(b[i]) : 0;
        diff |= unsigned(x ^ y);
    }
    return diff == 0 && !a.empty();
}

std::string masked(const std::string& secret) {
    if (secret.empty())
        return "not set";
    if (secret.size() < 12)
        return "set";
    return "\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2" + secret.substr(secret.size() - 4);
}

bool whisper_file_ok(const std::string& name) {
    if (name.size() < 5 || name.size() > 64 || name.compare(name.size() - 4, 4, ".bin") != 0 || name[0] == '.')
        return false;
    for (const char c : name)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_'))
            return false;
    return true;
}

ConsoleSettings ConsoleSettings::load(const std::string& path) {
    ConsoleSettings s;
    std::istringstream in(read_file(path));
    std::string line;
    while (std::getline(in, line)) {
        const std::string t = trim(line);
        const auto eq = t.find('=');
        if (t.empty() || t[0] == '#' || eq == std::string::npos)
            continue;
        const std::string k = trim(t.substr(0, eq)), v = trim(t.substr(eq + 1));
        const bool yes = v == "yes" || v == "true" || v == "1" || v == "on";
        const int n = std::atoi(v.c_str());
        const double d = std::strtod(v.c_str(), nullptr);
        if (k == "clock_24h") s.clock_24h = yes;
        else if (k == "clock_seconds") s.clock_seconds = yes;
        else if (k == "clock_date") s.clock_date = yes;
        else if (k == "ai_on_air") s.ai_on_air = yes;
        else if (k == "ai_remove") s.ai_remove = yes;
        else if (k == "ai_route" && !v.empty()) s.ai_route = v;
        else if (k == "api_listen" && !v.empty()) s.api_listen = v;
        else if (k == "remote") s.remote = yes;
        else if (k == "remote_listen" && !v.empty()) s.remote_listen = v;
        else if (k == "remote_fps" && n >= 1 && n <= 60) s.remote_fps = n;
        else if (k == "link_server") s.link_server = yes;
        else if (k == "link_listen" && !v.empty()) s.link_listen = v;
        else if (k == "cpu_alert_pct" && n >= 10 && n <= 100) s.cpu_alert_pct = n;
        else if (k == "disk_alert_pct" && n >= 10 && n <= 100) s.disk_alert_pct = n;
        else if (k == "heal") s.heal = yes;
        else if (k == "heal_nosignal_s" && n >= 0 && n <= 600) s.heal_nosignal_s = n;
        else if (k == "heal_black_s" && n >= 0 && n <= 600) s.heal_black_s = n;
        else if (k == "heal_freeze_s" && n >= 0 && n <= 3600) s.heal_freeze_s = n;
        else if (k == "heal_recover_s" && n >= 1 && n <= 60) s.heal_recover_s = n;
        else if (k == "heal_text" && v.size() <= 80) s.heal_text = v;
        else if (k == "aircheck") s.aircheck = yes;
        else if (k == "playout_follow") s.playout_follow = yes;
        else if (k == "playout_mirror" && (v.empty() || link_name_ok(v))) s.playout_mirror = v;
        else if (k == "aircheck_keep_h" && n >= 1 && n <= 2160) s.aircheck_keep_h = n;
        else if (k == "aircheck_segment_s" && n >= 10 && n <= 600) s.aircheck_segment_s = n;
        else if (k == "aircheck_max_gb" && d >= 0.1 && d <= 100000) s.aircheck_max_gb = d;
        else if (k == "aircheck_min_free_gb" && d >= 0 && d <= 1000) s.aircheck_min_free_gb = d;
        else if (k == "aircheck_kbps" && n >= 500 && n <= 50000) s.aircheck_kbps = n;
        else if (k == "share") s.share = yes;
        else if (k == "render_scaler" && edit::render::known_scaler(v)) s.render_scaler = v;
        else if (k == "render_rate" && edit::render::known_render_rate(v)) s.render_rate = v;
        else if (k == "render_retime" && edit::render::known_retimer(v)) s.render_retime = v;
        else if (k == "whisper_model" && whisper_file_ok(v)) s.whisper_model = v;
    }
    return s;
}

bool ConsoleSettings::save(const std::string& path, std::string* error) const {
    auto yn = [](bool b) { return b ? "yes" : "no"; };
    std::string t = "# PlayPlay console settings (the Settings window writes this file)\n";
    t += std::string("clock_24h = ") + yn(clock_24h) + "\n";
    t += std::string("clock_seconds = ") + yn(clock_seconds) + "\n";
    t += std::string("clock_date = ") + yn(clock_date) + "\n";
    t += std::string("ai_on_air = ") + yn(ai_on_air) + "\n";
    t += std::string("ai_remove = ") + yn(ai_remove) + "\n";
    t += "ai_route = " + ai_route + "\n";
    t += "api_listen = " + api_listen + "\n";
    t += std::string("remote = ") + yn(remote) + "\n";
    t += "remote_listen = " + remote_listen + "\n";
    t += "remote_fps = " + std::to_string(remote_fps) + "\n";
    t += std::string("link_server = ") + yn(link_server) + "\n";
    t += "link_listen = " + link_listen + "\n";
    t += "cpu_alert_pct = " + std::to_string(cpu_alert_pct) + "\n";
    t += "disk_alert_pct = " + std::to_string(disk_alert_pct) + "\n";
    t += std::string("heal = ") + yn(heal) + "\n";
    t += "heal_nosignal_s = " + std::to_string(heal_nosignal_s) + "\n";
    t += "heal_black_s = " + std::to_string(heal_black_s) + "\n";
    t += "heal_freeze_s = " + std::to_string(heal_freeze_s) + "\n";
    t += "heal_recover_s = " + std::to_string(heal_recover_s) + "\n";
    t += "heal_text = " + heal_text + "\n";
    auto num = [](double x) {
        char b[32];
        std::snprintf(b, sizeof b, "%g", x);
        return std::string(b);
    };
    t += std::string("aircheck = ") + yn(aircheck) + "\n";
    t += std::string("playout_follow = ") + yn(playout_follow) + "\n";
    t += "playout_mirror = " + playout_mirror + "\n";
    t += "aircheck_keep_h = " + std::to_string(aircheck_keep_h) + "\n";
    t += "aircheck_segment_s = " + std::to_string(aircheck_segment_s) + "\n";
    t += "aircheck_max_gb = " + num(aircheck_max_gb) + "\n";
    t += "aircheck_min_free_gb = " + num(aircheck_min_free_gb) + "\n";
    t += "aircheck_kbps = " + std::to_string(aircheck_kbps) + "\n";
    t += std::string("share = ") + yn(share) + "\n";
    t += "render_scaler = " + render_scaler + "\n";
    if (!render_rate.empty())
        t += "render_rate = " + render_rate + "\n";
    t += "render_retime = " + render_retime + "\n";
    if (!whisper_model.empty())
        t += "whisper_model = " + whisper_model + "\n";
    return write_private(path, t, error);
}

} // namespace playplay::console
