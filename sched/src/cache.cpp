// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/sched/cache.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>

namespace playplay::sched {

namespace fs = std::filesystem;

namespace {

std::int64_t steady_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

bool is_mesh(const std::string& file) { return file.rfind("mesh://", 0) == 0; }

bool under(const std::string& path, const std::string& root) {
    if (root.empty())
        return false;
    std::string r = root;
    if (r.back() != '/')
        r += '/';
    return path.rfind(r, 0) == 0;
}

/// A network or user-space file system, whose files may vanish or stall.
bool network_fs(const std::string& path) {
    struct statfs sf {};
    if (::statfs(path.c_str(), &sf) != 0)
        return true;
    switch (static_cast<unsigned long>(sf.f_type)) {
    case 0x6969UL:     // NFS
    case 0x517BUL:     // SMB
    case 0xFF534D42UL: // CIFS
    case 0xFE534D42UL: // SMB2
    case 0x65735546UL: // FUSE
    case 0x00C36400UL: // Ceph
    case 0x01021997UL: // 9P
    case 0x5346414FUL: // AFS
    case 0x73757245UL: // Coda
    case 0x564CUL:     // NCP
        return true;
    default:
        return false;
    }
}

std::string safe_name(const std::string& id, const std::string& file) {
    std::string out;
    for (char c : id)
        out += (std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' || c == '_') ? c : '_';
    if (out.size() > 80)
        out.resize(80);
    std::uint32_t h = 2166136261u; // FNV-1a, so two ids that clean up alike don't collide
    for (char c : id)
        h = (h ^ static_cast<unsigned char>(c)) * 16777619u;
    char tag[16];
    std::snprintf(tag, sizeof tag, "-%08x", h);
    out += tag;
    std::string ext = fs::path(file).extension().string();
    if (ext.size() > 9 || ext.find_first_of("/\\") != std::string::npos)
        ext.clear();
    for (char& c : ext)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out + ext;
}

std::string hhmm(std::int64_t station_s) {
    const std::int64_t day = ((station_s % 86400) + 86400) % 86400;
    char b[8];
    std::snprintf(b, sizeof b, "%02d:%02d", int(day / 3600), int(day / 60 % 60));
    return b;
}

std::vector<std::string> split_tabs(const std::string& line) {
    std::vector<std::string> f;
    std::size_t at = 0;
    for (;;) {
        const std::size_t t = line.find('\t', at);
        f.push_back(line.substr(at, t == std::string::npos ? std::string::npos : t - at));
        if (t == std::string::npos)
            return f;
        at = t + 1;
    }
}

bool clean(const std::string& s) { return s.find_first_of("\t\r\n") == std::string::npos; }

} // namespace

// --- what airs soon ----------------------------------------------------------

std::vector<CacheNeed> upcoming(const std::vector<Hour>& plan, std::int64_t now, std::int64_t lookahead_s) {
    std::vector<CacheNeed> out;
    std::set<std::string> seen;
    const std::int64_t end = now + lookahead_s;
    for (const Hour& h : plan) {
        const std::int64_t hour_at = station_seconds(h.date, h.hour);
        if (hour_at + 3600 <= now || hour_at >= end)
            continue;
        for (const Item& it : h.items) {
            if (!it.asset)
                continue;
            const std::int64_t at = hour_at + it.start / 1000;
            const std::int64_t until = hour_at + (it.start + it.length + 999) / 1000;
            if (until <= now || at >= end)
                continue;
            if (!seen.insert(it.asset->id).second)
                continue;
            out.push_back({it.asset->id, it.asset->title, it.asset->file, at});
        }
    }
    std::stable_sort(out.begin(), out.end(), [](const CacheNeed& a, const CacheNeed& b) { return a.air_at < b.air_at; });
    return out;
}

const char* cache_state_name(CacheState s) noexcept {
    switch (s) {
    case CacheState::Ready: return "ready";
    case CacheState::Copying: return "copying";
    case CacheState::Waiting: return "waiting";
    case CacheState::Missing: return "missing";
    case CacheState::Failed: return "failed";
    }
    return "?";
}

std::string CacheReport::summary() const {
    std::string s;
    auto add = [&](int n, const char* what) {
        if (!n)
            return;
        if (!s.empty())
            s += ", ";
        s += std::to_string(n) + " " + what;
    };
    add(ready, "ready");
    add(copying, "copying");
    add(waiting, "waiting");
    add(missing, "missing");
    add(failed, "failed");
    return s.empty() ? "nothing scheduled" : s;
}

// --- the cache ---------------------------------------------------------------

struct MediaCache::Probe {
    bool exists = false, local = false;
    std::uint64_t size = 0;
    std::int64_t mtime = 0;
    bool copy_ok = false; ///< the cached copy is there at its recorded size
};

MediaCache::MediaCache(CacheOptions o, Fetch remote) : o_(std::move(o)), remote_(std::move(remote)) {
    std::error_code ec;
    if (!o_.dir.empty())
        fs::create_directories(o_.dir, ec);
    load_manifest();
}

MediaCache::~MediaCache() { stop(); }

void MediaCache::load_manifest() {
    std::ifstream in(o_.dir + "/.cache-manifest");
    std::string line;
    while (std::getline(in, line)) {
        const auto f = split_tabs(line);
        if (f.size() != 7)
            continue;
        Copy c;
        c.file = f[1];
        c.path = f[2];
        try {
            c.size = std::stoull(f[3]);
            c.master_size = std::stoull(f[4]);
            c.master_mtime = std::stoll(f[5]);
            c.last_air = std::stoll(f[6]);
        } catch (...) {
            continue;
        }
        // Only copies in our own folder, still whole.
        struct stat st {};
        if (!under(c.path, o_.dir) || ::stat(c.path.c_str(), &st) != 0 || std::uint64_t(st.st_size) != c.size)
            continue;
        copies_[f[0]] = std::move(c);
    }
}

void MediaCache::save_manifest() const {
    const std::string path = o_.dir + "/.cache-manifest";
    {
        std::ofstream out(path + ".new", std::ios::trunc);
        for (const auto& [id, c] : copies_)
            out << id << '\t' << c.file << '\t' << c.path << '\t' << c.size << '\t' << c.master_size << '\t'
                << c.master_mtime << '\t' << c.last_air << '\n';
        if (!out)
            return;
    }
    std::error_code ec;
    fs::rename(path + ".new", path, ec);
}

std::uint64_t MediaCache::used() const {
    std::uint64_t n = 0;
    for (const auto& [id, c] : copies_)
        n += c.size;
    return n;
}

bool MediaCache::fits(std::uint64_t need) const {
    if (o_.quota && used() + need > o_.quota)
        return false;
    struct statvfs sv {};
    if (::statvfs(o_.dir.c_str(), &sv) != 0)
        return false;
    const std::uint64_t free_bytes = std::uint64_t(sv.f_bavail) * std::uint64_t(sv.f_frsize);
    return free_bytes >= need + o_.keep_free;
}

void MediaCache::want(std::vector<CacheNeed> needs) {
    std::lock_guard lock(m_);
    std::map<std::string, Item> old;
    for (auto& it : items_)
        old[it.need.id] = std::move(it);
    items_.clear();
    for (auto& n : needs) {
        if (!clean(n.id) || !clean(n.file))
            continue;
        Item it;
        if (auto o = old.find(n.id); o != old.end() && o->second.need.file == n.file)
            it = std::move(o->second); // keeps progress and any wait after a failure
        it.need = std::move(n);
        if (auto c = copies_.find(it.need.id); c != copies_.end())
            c->second.last_air = std::max(c->second.last_air, it.need.air_at);
        items_.push_back(std::move(it));
    }
    std::stable_sort(items_.begin(), items_.end(),
                     [](const Item& a, const Item& b) { return a.need.air_at < b.need.air_at; });
    dirty_ = true;
}

bool MediaCache::check_pass(bool force) {
    struct Job {
        std::string id, file, copy;
        std::uint64_t copy_size = 0;
    };
    std::vector<Job> jobs;
    {
        std::lock_guard lock(m_);
        if (!force && !dirty_ && steady_ms() - last_pass_ < std::int64_t(o_.recheck_s) * 1000)
            return false;
        dirty_ = false;
        last_pass_ = steady_ms();
        for (const auto& it : items_) {
            Job j{it.need.id, it.need.file, {}, 0};
            if (auto c = copies_.find(it.need.id); c != copies_.end() && c->second.file == it.need.file) {
                j.copy = c->second.path;
                j.copy_size = c->second.size;
            }
            jobs.push_back(std::move(j));
        }
    }
    // Looking at files on a share can stall, so it happens with nothing locked.
    std::map<std::string, Probe> probes;
    for (const auto& j : jobs) {
        Probe p;
        if (!j.file.empty() && !is_mesh(j.file)) {
            struct stat st {};
            if (::stat(j.file.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
                p.exists = true;
                p.size = std::uint64_t(st.st_size);
                p.mtime = std::int64_t(st.st_mtime);
                bool copy_it = network_fs(j.file);
                for (const auto& root : o_.copy_from)
                    copy_it = copy_it || under(j.file, root);
                p.local = !copy_it;
            }
        } else if (is_mesh(j.file)) {
            p.exists = true;
        }
        if (!j.copy.empty()) {
            struct stat st {};
            p.copy_ok = ::stat(j.copy.c_str(), &st) == 0 && std::uint64_t(st.st_size) == j.copy_size;
        }
        probes[j.id] = p;
    }
    std::lock_guard lock(m_);
    for (auto& it : items_) {
        auto pr = probes.find(it.need.id);
        if (pr == probes.end())
            continue; // wanted after the pass started; the next pass sees it
        const Probe& p = pr->second;
        it.checked = true;
        const auto c = copies_.find(it.need.id);
        const bool have_copy = p.copy_ok && c != copies_.end() && c->second.file == it.need.file;
        it.in_place = false;
        it.needs_copy = false;
        it.master_size = p.size;
        it.master_mtime = p.mtime;
        const std::string failed_note = std::move(it.note);
        it.note.clear();
        if (it.need.file.empty()) {
            it.state = CacheState::Missing;
            it.note = "it has no file in the library";
            it.path.clear();
            continue;
        }
        if (p.exists && p.local) {
            it.state = CacheState::Ready;
            it.in_place = true;
            it.path = it.need.file;
            continue;
        }
        if (have_copy) {
            it.state = CacheState::Ready;
            it.path = c->second.path;
            // A changed master is copied again; this copy plays meanwhile.
            it.needs_copy = p.exists && !is_mesh(it.need.file) &&
                            (p.size != c->second.master_size || p.mtime != c->second.master_mtime);
            continue;
        }
        it.path.clear();
        if (!p.exists) {
            it.state = CacheState::Missing;
            it.note = "its file isn't where the library says";
            continue;
        }
        it.needs_copy = true;
        if (it.copying)
            it.state = CacheState::Copying;
        else if (it.state == CacheState::Failed && it.retry_at > steady_ms())
            it.note = failed_note; // still waiting to try again
        else
            it.state = CacheState::Waiting;
    }
    return true;
}

int MediaCache::make_room_locked(std::uint64_t need) {
    std::set<std::string> wanted;
    for (const auto& it : items_)
        wanted.insert(it.need.id);
    std::vector<std::pair<std::int64_t, std::string>> spare; // least recently aired first
    for (const auto& [id, c] : copies_)
        if (!wanted.count(id))
            spare.push_back({c.last_air, id});
    std::sort(spare.begin(), spare.end());
    int removed = 0;
    for (const auto& [when, id] : spare) {
        if (fits(need))
            break;
        const Copy& c = copies_[id];
        if (under(c.path, o_.dir) && ::unlink(c.path.c_str()) == 0) // only our own copy
            ++removed;
        copies_.erase(id);
    }
    if (removed)
        save_manifest();
    return removed;
}

int MediaCache::make_room(std::uint64_t need) {
    std::lock_guard lock(m_);
    return make_room_locked(need);
}

bool MediaCache::copy_one(bool ignore_retry) {
    std::string id, file, dest, part;
    std::uint64_t size = 0, msize = 0;
    std::int64_t mtime = 0, air_at = 0;
    {
        std::lock_guard lock(m_);
        const std::int64_t now = steady_ms();
        Item* pick = nullptr;
        for (auto& it : items_)
            if (it.needs_copy && !it.copying && (ignore_retry || it.retry_at <= now)) {
                pick = &it;
                break;
            }
        if (!pick)
            return false;
        id = pick->need.id;
        file = pick->need.file;
        air_at = pick->need.air_at;
        msize = pick->master_size;
        mtime = pick->master_mtime;
        size = msize;
        dest = o_.dir + "/" + safe_name(id, file);
        part = dest + ".part";
        if (!fits(size))
            make_room_locked(size);
        if (!fits(size)) {
            pick->state = pick->path.empty() ? CacheState::Failed : pick->state;
            pick->note = "there's no room for it in the cache";
            pick->retry_at = now + std::int64_t(o_.retry_s) * 1000;
            return true;
        }
        pick->copying = true;
        if (pick->path.empty())
            pick->state = CacheState::Copying;
        pick->done = 0;
        pick->total = size;
    }

    // The copy, with nothing locked.
    const std::int64_t started = steady_ms();
    Progress progress = [&](std::uint64_t done, std::uint64_t total) {
        {
            std::lock_guard lock(m_);
            for (auto& it : items_)
                if (it.need.id == id) {
                    it.done = done;
                    if (total)
                        it.total = total;
                }
        }
        if (o_.rate) { // hold to the speed cap
            const std::int64_t due = started + std::int64_t(done * 1000 / o_.rate);
            while (!stopping_ && steady_ms() < due)
                std::this_thread::sleep_for(std::chrono::milliseconds(
                    std::min<std::int64_t>(100, due - steady_ms())));
        }
        return !stopping_.load();
    };
    std::string err;
    bool ok = false;
    if (is_mesh(file)) {
        if (!remote_)
            err = "files on other nodes can't be fetched here";
        else
            ok = remote_(file, part, progress, &err);
    } else {
        const int in = ::open(file.c_str(), O_RDONLY | O_CLOEXEC);
        const int out = in < 0 ? -1 : ::open(part.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if (in < 0 || out < 0) {
            err = std::string("couldn't open it: ") + std::strerror(errno);
        } else {
            std::vector<char> buf(1 << 20);
            std::uint64_t done = 0;
            ok = true;
            for (;;) {
                const ssize_t n = ::read(in, buf.data(), buf.size());
                if (n == 0)
                    break;
                if (n < 0) {
                    if (errno == EINTR)
                        continue;
                    err = std::string("reading stopped: ") + std::strerror(errno);
                    ok = false;
                    break;
                }
                ssize_t off = 0;
                while (off < n) {
                    const ssize_t w = ::write(out, buf.data() + off, std::size_t(n - off));
                    if (w < 0 && errno == EINTR)
                        continue;
                    if (w <= 0) {
                        err = std::string("writing stopped: ") + std::strerror(errno);
                        ok = false;
                        break;
                    }
                    off += w;
                }
                if (!ok)
                    break;
                done += std::uint64_t(n);
                if (!progress(done, size)) {
                    err = "stopped";
                    ok = false;
                    break;
                }
            }
            if (ok && ::fsync(out) != 0) {
                err = std::string("couldn't save it: ") + std::strerror(errno);
                ok = false;
            }
        }
        if (in >= 0)
            ::close(in);
        if (out >= 0)
            ::close(out);
    }
    struct stat st {};
    if (ok && ::stat(part.c_str(), &st) != 0) {
        ok = false;
        err = "the copy vanished";
    }
    if (ok && !is_mesh(file) && std::uint64_t(st.st_size) != size) {
        ok = false;
        err = "the copy came out a different size; the file may have changed while it copied";
    }
    if (ok && ::rename(part.c_str(), dest.c_str()) != 0) {
        ok = false;
        err = std::string("couldn't finish the copy: ") + std::strerror(errno);
    }
    if (!ok)
        ::unlink(part.c_str()); // our own half copy

    std::lock_guard lock(m_);
    Item* it = nullptr;
    for (auto& x : items_)
        if (x.need.id == id)
            it = &x;
    if (ok) {
        Copy& c = copies_[id];
        if (!c.path.empty() && c.path != dest && under(c.path, o_.dir))
            ::unlink(c.path.c_str()); // the older copy under another name
        c.file = file;
        c.path = dest;
        c.size = std::uint64_t(st.st_size);
        c.master_size = msize;
        c.master_mtime = mtime;
        c.last_air = std::max(c.last_air, air_at);
        save_manifest();
    }
    if (it) {
        it->copying = false;
        if (ok) {
            it->state = CacheState::Ready;
            it->path = dest;
            it->needs_copy = false;
            it->note.clear();
            it->done = it->total = std::uint64_t(st.st_size);
        } else if (!stopping_) {
            if (it->path.empty())
                it->state = CacheState::Failed;
            it->note = err;
            it->retry_at = steady_ms() + std::int64_t(o_.retry_s) * 1000;
        } else if (it->path.empty()) {
            it->state = CacheState::Waiting;
        }
    }
    return true;
}

bool MediaCache::step(bool ignore_retry) {
    const bool checked = check_pass(false);
    const bool copied = copy_one(ignore_retry);
    return checked || copied;
}

void MediaCache::start(std::function<void()> tier) {
    if (run_.exchange(true))
        return;
    stopping_ = false;
    worker_ = std::thread([this, tier = std::move(tier)] {
        if (tier)
            tier();
        while (run_) {
            if (!step())
                for (int i = 0; i < 20 && run_; ++i)
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    });
}

void MediaCache::stop() {
    stopping_ = true;
    run_ = false;
    if (worker_.joinable())
        worker_.join();
    stopping_ = false;
}

std::optional<std::string> MediaCache::play_path(const std::string& id) const {
    std::lock_guard lock(m_);
    for (const auto& it : items_)
        if (it.need.id == id && it.state == CacheState::Ready)
            return it.path;
    if (auto c = copies_.find(id); c != copies_.end())
        return c->second.path;
    return std::nullopt;
}

CacheReport MediaCache::report(std::int64_t now) const {
    std::lock_guard lock(m_);
    CacheReport r;
    r.used = used();
    r.quota = o_.quota;
    for (const auto& it : items_) {
        CacheEntry e;
        e.id = it.need.id;
        e.title = it.need.title;
        e.file = it.need.file;
        e.air_at = it.need.air_at;
        e.state = it.state;
        e.path = it.path;
        e.in_place = it.in_place;
        e.done = it.done;
        e.total = it.total;
        e.note = it.note;
        switch (it.state) {
        case CacheState::Ready: ++r.ready; break;
        case CacheState::Copying: ++r.copying; break;
        case CacheState::Waiting: ++r.waiting; break;
        case CacheState::Missing: ++r.missing; break;
        case CacheState::Failed: ++r.failed; break;
        }
        // An asset the library names no file for isn't the cache's to warn
        // about (nothing plays it from a file); one whose file is gone is.
        if (it.checked && it.state != CacheState::Ready && !it.need.file.empty() &&
            it.need.air_at - now <= o_.warn_s) {
            e.alert = true;
            const std::string name = it.need.title.empty() ? it.need.id : it.need.title;
            std::string why;
            switch (it.state) {
            case CacheState::Copying:
                why = "is still copying" +
                      (it.total ? " (" + std::to_string(it.done * 100 / it.total) + "%)" : std::string());
                break;
            case CacheState::Waiting: why = "isn't copied to this box yet"; break;
            case CacheState::Missing: why = "can't air: " + it.note; break;
            case CacheState::Failed: why = "couldn't be copied: " + it.note; break;
            case CacheState::Ready: break;
            }
            r.alerts.push_back(name + (it.need.air_at <= now ? " is on air now and " : " airs at " +
                                                                                        hhmm(it.need.air_at) + " and ") +
                               why);
        }
        r.entries.push_back(std::move(e));
    }
    return r;
}

} // namespace playplay::sched
