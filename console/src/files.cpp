// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "files.hpp"

#include "playplay/console/settings.hpp"
#include "playplay/core/tiers.hpp"
#include "playplay/edit/probe.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <utility>

#include <sys/stat.h>

namespace fs = std::filesystem;

namespace playplay::console::detail {

namespace {

std::string lower(std::string s) {
    for (auto& ch : s)
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return s;
}

bool good_leaf(const std::string& n) {
    return !n.empty() && n.size() <= 255 && n != "." && n != ".." && n.find('/') == std::string::npos &&
           n.find('\0') == std::string::npos;
}

bool under(const std::string& path, const std::string& root) {
    std::error_code ec;
    auto a = fs::weakly_canonical(path, ec).string();
    auto b = fs::weakly_canonical(root, ec).string();
    if (b.empty())
        return false;
    if (b.back() != '/')
        b += '/';
    return a.compare(0, b.size(), b) == 0;
}

std::int64_t ms_of(const fs::path& p) {
    struct stat st{};
    if (::stat(p.c_str(), &st) != 0)
        return 0;
    return static_cast<std::int64_t>(st.st_mtim.tv_sec) * 1000 + st.st_mtim.tv_nsec / 1000000;
}

/// "2026-12-15T21:38:17.000Z" or a number of milliseconds.
std::int64_t when_of(const json::Value& v) {
    if (v.is_number())
        return v.as_int();
    const std::string& s = v.as_string();
    std::tm tm{};
    if (s.size() < 19 || std::sscanf(s.c_str(), "%d-%d-%dT%d:%d:%d", &tm.tm_year, &tm.tm_mon, &tm.tm_mday, &tm.tm_hour,
                                     &tm.tm_min, &tm.tm_sec) != 6)
        return 0;
    tm.tm_year -= 1900;
    tm.tm_mon -= 1;
    return static_cast<std::int64_t>(timegm(&tm)) * 1000;
}

std::string leaf_of(const std::string& path) {
    auto s = path.find_last_of("/\\");
    return s == std::string::npos ? path : path.substr(s + 1);
}

/// The folder above a node's path, either slash; "" for a disk's top.
std::string remote_parent(std::string p) {
    while (p.size() > 1 && (p.back() == '/' || p.back() == '\\'))
        p.pop_back();
    if (p.size() <= 3 && p.size() >= 2 && p[1] == ':')
        return {}; // "C:" or "C:\"
    auto s = p.find_last_of("/\\");
    if (s == std::string::npos || p == "/")
        return {};
    if (s == 0)
        return "/";
    std::string up = p.substr(0, s);
    if (up.size() == 2 && up[1] == ':')
        up += '\\';
    return up;
}

} // namespace

std::string asset_id_for(const std::string& file_name) {
    std::string stem = fs::path(file_name).stem().string();
    std::string id;
    for (char ch : stem) {
        auto c = static_cast<unsigned char>(ch);
        if (std::isalnum(c))
            id += static_cast<char>(std::tolower(c));
        else if (!id.empty() && id.back() != '-')
            id += '-';
    }
    while (!id.empty() && id.back() == '-')
        id.pop_back();
    return id.empty() ? "file" : id;
}

struct Files::Job {
    enum class Kind : std::uint8_t { Copy, Pull, Send, AddOnly };
    Kind kind = Kind::Copy;
    Transfer t;
    std::string src;       ///< local path, or the node's path for a pull
    std::string peer;      ///< pulls and sends
    std::string dst_dir;   ///< local folder, or the node's folder for a send
    bool ingest = false;
    std::string category;
};

struct Files::Listing {
    std::mutex m;
    bool done = false;
    std::vector<FileRow> rows;
    std::vector<Place> nodes;
    std::string dir, error;
};

Files::Files(FilesSetup s) : setup_(std::move(s)) {
    home_ = setup_.home;
    if (home_.empty()) {
        const char* h = std::getenv("HOME");
        home_ = h && *h ? h : "/tmp";
    }
    media_ = setup_.media.empty() ? home_ + "/Media" : setup_.media;
    std::error_code ec;
    fs::create_directories(media_ + "/Incoming", ec);
    std::string cfg = setup_.mesh_config.empty() ? "/var/lib/playplay/mesh.conf" : setup_.mesh_config;
    std::string why;
    mesh_path_ = cfg;
    if (auto c = mesh::load_config(cfg, &why)) {
        mesh_ = mesh::resolved(std::move(*c));
        mesh_ok_ = true;
        for (const auto& n : mesh_.nodes)
            nodes_.push_back({n.name, "", n.url, false, ""});
    }
    thread_ = std::thread([this] { playplay::core::set_thread_tier(playplay::core::Tier::Background); worker(); });
    place_ = places().front();
    dir_ = place_.path;
    list_local();
}

Files::~Files() {
    {
        std::lock_guard lock(m_);
        stop_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable())
        thread_.join();
}

std::vector<Place> Files::places() const {
    std::vector<Place> p;
    p.push_back({"Media", media_, "", false, ""});
    std::error_code ec;
    if (!setup_.spots.empty() && fs::is_directory(setup_.spots, ec))
        p.push_back({"Spots", setup_.spots, "", false, ""});
    if (!setup_.edits.empty() && fs::is_directory(setup_.edits, ec))
        p.push_back({"Star Edit", setup_.edits, "", false, ""});
    p.push_back({"Home", home_, "", false, ""});
    if (mesh_ok_)
        for (const auto& s : mesh_.shares)
            if (s.path != media_)
                p.push_back({"Shared: " + s.name, s.path, "", false, ""});
    for (const auto& n : nodes_)
        p.push_back(n);
    return p;
}

bool Files::listing() const {
    if (!pending_)
        return false;
    std::lock_guard lock(pending_->m);
    return !pending_->done;
}

void Files::go(const Place& p, const std::string& dir) {
    if (!(p.name == place_.name && p.peer == place_.peer && dir == dir_))
        history_.push_back({place_, dir_});
    if (history_.size() > 50)
        history_.erase(history_.begin());
    place_ = p;
    dir_ = dir;
    picked.clear();
    if (p.mesh())
        list_remote();
    else
        list_local();
}

void Files::go_path(const std::string& typed) {
    std::string t = typed;
    while (!t.empty() && t.back() == ' ')
        t.pop_back();
    while (!t.empty() && t.front() == ' ')
        t.erase(t.begin());
    if (t.empty())
        return;
    if (place_.mesh()) {
        go(place_, t);
        return;
    }
    std::error_code ec;
    if (!fs::is_directory(t, ec)) {
        status = "No folder at " + t;
        return;
    }
    go(place_, t);
}

void Files::open(const FileRow& r) {
    if (r.dir)
        go(place_, r.path);
}

void Files::up() {
    if (place_.mesh()) {
        if (!dir_.empty())
            go(place_, remote_parent(dir_));
        return;
    }
    fs::path p(dir_);
    if (p.has_parent_path() && p.parent_path() != p)
        go(place_, p.parent_path().string());
}

void Files::back() {
    if (history_.empty())
        return;
    auto [p, d] = history_.back();
    history_.pop_back();
    place_ = p;
    dir_ = d;
    picked.clear();
    if (p.mesh())
        list_remote();
    else
        list_local();
}

void Files::refresh() {
    if (place_.mesh())
        list_remote();
    else
        list_local();
}

void Files::list_local() {
    rows_.clear();
    std::error_code ec;
    if (!fs::is_directory(dir_, ec)) {
        status = "Can't open " + dir_;
        return;
    }
    for (fs::directory_iterator it(dir_, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end;
         it.increment(ec)) {
        FileRow r;
        r.name = it->path().filename().string();
        if (r.name.empty() || r.name[0] == '.')
            continue;
        r.path = it->path().string();
        r.dir = it->is_directory(ec);
        if (!r.dir) {
            auto sz = it->file_size(ec);
            r.size = ec ? 0 : sz;
        }
        r.mtime_ms = ms_of(it->path());
        r.kind = r.dir ? "folder" : edit::media_kind(r.name);
        rows_.push_back(std::move(r));
    }
    status = std::to_string(rows_.size()) + (rows_.size() == 1 ? " item" : " items") + " in " + dir_;
}

static std::vector<FileRow> to_rows(const json::Value& v, bool drives) {
    std::vector<FileRow> out;
    if (drives) {
        for (const auto& d : v["drives"].items()) {
            FileRow r;
            const std::string letter = d["letter"].str();
            const std::string name = d["name"].str();
            r.name = name.empty() || name == letter ? letter : name + " (" + letter + ")";
            r.path = letter;
            r.dir = true;
            r.kind = "folder";
            r.size = static_cast<std::uint64_t>(std::max<std::int64_t>(0, d["free"].as_int()));
            if (!letter.empty())
                out.push_back(std::move(r));
        }
        return out;
    }
    for (const auto& it : v["items"].items()) {
        FileRow r;
        r.name = it["name"].str();
        r.path = it["path"].str();
        r.dir = it["isDirectory"].as_bool();
        r.size = static_cast<std::uint64_t>(std::max<std::int64_t>(0, it["size"].as_int()));
        r.mtime_ms = it["mtimeMs"].is_number() ? it["mtimeMs"].as_int() : when_of(it["mtime"]);
        r.kind = r.dir ? "folder" : edit::media_kind(r.name);
        if (!r.name.empty() && !r.path.empty())
            out.push_back(std::move(r));
    }
    return out;
}

void Files::list_remote() {
    rows_.clear();
    if (place_.relay) {
        status = place_.name + " is reachable only through the bridge, so it can't be opened from here";
        pending_.reset();
        return;
    }
    if (!mesh_ok_) {
        status = "Set up the mesh config to reach other nodes";
        pending_.reset();
        return;
    }
    auto L = std::make_shared<Listing>();
    pending_ = L;
    status = "Opening " + place_.name + "...";
    std::thread([L, peer = place_.peer, token = mesh_.token, dir = dir_] {
        playplay::core::set_thread_tier(playplay::core::Tier::Background);
        std::string err;
        std::optional<json::Value> v = dir.empty() ? mesh::drives(peer, token, &err) : mesh::browse(peer, token, dir, &err);
        std::lock_guard lock(L->m);
        if (v) {
            L->rows = to_rows(*v, dir.empty());
            L->dir = dir.empty() ? dir : (*v)["currentPath"].str(dir);
        } else {
            L->error = err;
            L->dir = dir;
        }
        L->done = true;
    }).detach();
}

void Files::find_nodes() {
    nodes_.clear();
    if (mesh_ok_)
        for (const auto& n : mesh_.nodes)
            nodes_.push_back({n.name, "", n.url, false, ""});
    if (!mesh_ok_ || mesh_.bridge.empty()) {
        status = mesh_ok_ ? "No bridge in the mesh config; showing the nodes it names"
                          : "Set up the mesh config to see other nodes";
        return;
    }
    auto L = std::make_shared<Listing>();
    nodes_pending_ = L;
    status = "Asking the bridge for its nodes...";
    std::thread([L, bridge = mesh_.bridge, token = mesh_.token, me = lower(mesh_.name)] {
        playplay::core::set_thread_tier(playplay::core::Tier::Background);
        std::string err;
        auto v = mesh::nodes(bridge, token, &err);
        std::lock_guard lock(L->m);
        if (!v) {
            L->error = err;
        } else {
            const json::Value& list = v->is_array() ? *v : (*v)["nodes"];
            for (const auto& n : list.items()) {
                if (!n["online"].as_bool(true))
                    continue;
                Place p;
                std::string host = n["machineName"].str(n["hostname"].str());
                if (n["isLocal"].as_bool()) {
                    p.name = "Bridge";
                    p.peer = bridge;
                } else {
                    if (lower(n["hostname"].str()) == me || lower(host) == me)
                        continue;
                    std::string ip = n["callbackIp"].str(n["ip"].str());
                    if (ip.empty())
                        continue;
                    std::int64_t port = n["port"].as_int(8899);
                    p.name = host.empty() ? ip : host;
                    p.peer = "http://" + ip + ":" + std::to_string(port);
                    p.relay = n["relay"].as_bool();
                }
                p.dropbox = n["dropboxPath"].str();
                L->nodes.push_back(std::move(p));
            }
        }
        L->done = true;
    }).detach();
}

std::vector<std::size_t> Files::shown() const {
    std::vector<std::size_t> idx;
    const std::string f = lower(filter);
    for (std::size_t i = 0; i < rows_.size(); ++i)
        if (f.empty() || lower(rows_[i].name).find(f) != std::string::npos)
            idx.push_back(i);
    std::sort(idx.begin(), idx.end(), [&](std::size_t a, std::size_t b) {
        const FileRow& x = rows_[a];
        const FileRow& y = rows_[b];
        if (x.dir != y.dir)
            return x.dir;
        bool less = false, same = false;
        switch (sort) {
        case SortBy::Name: {
            auto lx = lower(x.name), ly = lower(y.name);
            less = lx < ly;
            same = lx == ly;
            break;
        }
        case SortBy::Size: less = x.size < y.size; same = x.size == y.size; break;
        case SortBy::Date: less = x.mtime_ms < y.mtime_ms; same = x.mtime_ms == y.mtime_ms; break;
        }
        if (same)
            return lower(x.name) < lower(y.name);
        return descending ? !less : less;
    });
    return idx;
}

void Files::pick_only(const std::string& path) {
    picked.clear();
    picked.insert(path);
}

void Files::toggle_pick(const std::string& path) {
    if (!picked.erase(path))
        picked.insert(path);
}

std::vector<FileRow> Files::picked_rows() const {
    std::vector<FileRow> out;
    for (const auto& r : rows_)
        if (picked.count(r.path))
            out.push_back(r);
    return out;
}

bool Files::new_folder(const std::string& name) {
    if (place_.mesh()) {
        status = "Make new folders on this box; other nodes keep their own";
        return false;
    }
    if (!good_leaf(name)) {
        status = "Type a name for the new folder first";
        return false;
    }
    std::error_code ec;
    fs::path p = fs::path(dir_) / name;
    if (fs::exists(p, ec)) {
        status = name + " is already here";
        return false;
    }
    if (!fs::create_directory(p, ec)) {
        status = "Couldn't make " + name;
        return false;
    }
    list_local();
    status = "Made the folder " + name;
    return true;
}

bool Files::rename(const std::string& path, const std::string& to) {
    if (place_.mesh()) {
        status = "Rename files on the node they are on";
        return false;
    }
    if (!good_leaf(to)) {
        status = "Type the new name first";
        return false;
    }
    std::error_code ec;
    fs::path dst = fs::path(path).parent_path() / to;
    if (fs::exists(dst, ec)) {
        status = to + " is already there";
        return false;
    }
    fs::rename(path, dst, ec);
    if (ec) {
        status = "Couldn't rename " + leaf_of(path);
        return false;
    }
    picked.clear();
    picked.insert(dst.string());
    list_local();
    status = "Renamed to " + to;
    return true;
}

bool Files::to_trash(const std::string& path) {
    if (place_.mesh()) {
        status = "Files on other nodes are never removed from here";
        return false;
    }
    std::string root = under(path, media_) ? media_ : home_;
    std::error_code ec;
    fs::path bin = fs::path(root) / ".trash";
    fs::create_directories(bin, ec);
    std::string dst = mesh::free_name((bin / leaf_of(path)).string(), "rename");
    fs::rename(path, dst, ec);
    if (ec) {
        status = "Couldn't move " + leaf_of(path) + " to the trash (it may be on another disk)";
        return false;
    }
    picked.erase(path);
    list_local();
    status = "Moved " + leaf_of(path) + " to the trash folder in " + root;
    return true;
}

void Files::enqueue(std::shared_ptr<Job> j) {
    {
        std::lock_guard lock(m_);
        j->t.id = next_id_++;
        jobs_.push_back(j);
        if (jobs_.size() > 40)
            jobs_.erase(jobs_.begin());
        queue_.push_back(std::move(j));
    }
    cv_.notify_all();
}

void Files::ingest(const std::string& category) {
    int n = 0;
    for (const auto& r : picked_rows()) {
        if (r.dir)
            continue;
        auto j = std::make_shared<Job>();
        j->ingest = true;
        j->category = category;
        j->src = r.path;
        j->dst_dir = media_;
        if (place_.mesh()) {
            j->kind = Job::Kind::Pull;
            j->peer = place_.peer;
            j->t.what = "Ingest " + r.name + " from " + place_.name;
        } else if (under(r.path, media_)) {
            j->kind = Job::Kind::AddOnly;
            j->t.what = "Ingest " + r.name;
        } else {
            j->kind = Job::Kind::Copy;
            j->t.what = "Ingest " + r.name;
        }
        j->t.total = r.size;
        enqueue(j);
        ++n;
    }
    status = n ? "Ingesting " + std::to_string(n) + (n == 1 ? " file" : " files") + " as " + category
               : "Pick files to ingest first";
}

void Files::add_to_library(const std::string& category) {
    if (place_.mesh()) {
        ingest(category);
        return;
    }
    int n = 0;
    for (const auto& r : picked_rows()) {
        if (r.dir)
            continue;
        auto j = std::make_shared<Job>();
        j->kind = Job::Kind::AddOnly;
        j->ingest = true;
        j->category = category;
        j->src = r.path;
        j->t.what = "Add " + r.name + " to the library";
        enqueue(j);
        ++n;
    }
    status = n ? "Adding " + std::to_string(n) + (n == 1 ? " file" : " files") + " to the library as " + category
               : "Pick files to add first";
}

void Files::copy_here() {
    if (!place_.mesh()) {
        status = "These files are on this box already";
        return;
    }
    int n = 0;
    for (const auto& r : picked_rows()) {
        if (r.dir)
            continue;
        auto j = std::make_shared<Job>();
        j->kind = Job::Kind::Pull;
        j->peer = place_.peer;
        j->src = r.path;
        j->dst_dir = media_;
        j->t.what = "Copy " + r.name + " from " + place_.name;
        j->t.total = r.size;
        enqueue(j);
        ++n;
    }
    status = n ? "Copying " + std::to_string(n) + (n == 1 ? " file" : " files") + " into " + media_
               : "Pick files to copy first";
}

bool Files::keep_in_sync(int every_s) {
    if (!place_.mesh() || place_.relay) {
        status = place_.relay ? place_.name + " is reachable only through the bridge, so it can't be synced from here"
                              : "Open a folder on another node first";
        return false;
    }
    std::string folder = dir_, leaf;
    for (const auto& r : picked_rows())
        if (r.dir) {
            folder = r.path;
            break;
        }
    if (folder.empty()) {
        status = "Open or pick a folder on " + place_.name + " first";
        return false;
    }
    {
        std::string f = folder;
        while (!f.empty() && (f.back() == '/' || f.back() == '\\'))
            f.pop_back();
        const auto cut = f.find_last_of("/\\");
        leaf = cut == std::string::npos ? f : f.substr(cut + 1);
    }
    auto plain = [](const std::string& s) {
        std::string o;
        for (char c : s)
            o += std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == ' ' ? c : '_';
        while (!o.empty() && o.back() == ' ')
            o.pop_back();
        return o.empty() ? std::string("folder") : o;
    };
    if (folder.find('|') != std::string::npos) {
        status = "That folder's name has a | in it, which a sync rule can't hold";
        return false;
    }
    mesh::SyncRule r;
    r.name = plain(place_.name) + " - " + plain(leaf);
    if (r.name.size() > 64)
        r.name.resize(64);
    r.peer = place_.peer;
    r.remote = folder;
    r.local = (fs::path(media_) / plain(place_.name) / plain(leaf)).string();
    r.every_s = every_s;
    // The files must land in a writable share, or the mesh service would
    // refuse the whole config.
    const mesh::Shares shares(mesh_.shares);
    if (!mesh_ok_ || !shares.resolve(media_, true)) {
        status = "The media folder isn't a writable mesh share, so synced files would have nowhere to land. "
                 "Add it as a writable share in the mesh config first.";
        return false;
    }
    std::string err;
    for (const auto& s : mesh_.syncs)
        if (s.name == r.name) {
            status = place_.name + "'s " + leaf + " is already kept in sync here";
            return false;
        }
    const std::string line = mesh::sync_line(r);
    if (!mesh::parse_sync(line, &err) || !add_conf_line(mesh_path_, "sync", line, &err)) {
        status = "Couldn't add the sync: " + err;
        return false;
    }
    mesh_.syncs.push_back(r);
    status = "Keeping " + place_.name + "'s " + leaf + " in sync into " + r.local +
             " every " + std::to_string(every_s / 60) + " minutes. New files are copied in; nothing here is removed.";
    return true;
}

void Files::send_to(const Place& node) {
    if (place_.mesh()) {
        status = "Send files that are on this box; copy these here first";
        return;
    }
    if (!node.mesh() || node.relay) {
        status = node.relay ? node.name + " is reachable only through the bridge" : "Pick a node to send to";
        return;
    }
    int n = 0;
    for (const auto& r : picked_rows()) {
        if (r.dir)
            continue;
        auto j = std::make_shared<Job>();
        j->kind = Job::Kind::Send;
        j->peer = node.peer;
        j->src = r.path;
        j->dst_dir = node.dropbox;
        j->t.what = "Send " + r.name + " to " + node.name;
        j->t.total = r.size;
        enqueue(j);
        ++n;
    }
    status = n ? "Sending " + std::to_string(n) + (n == 1 ? " file" : " files") + " to " + node.name
               : "Pick files to send first";
}

void Files::worker() {
    for (;;) {
        std::shared_ptr<Job> j;
        {
            std::unique_lock lock(m_);
            cv_.wait(lock, [&] { return stop_ || !queue_.empty(); });
            if (stop_)
                return;
            j = queue_.front();
            queue_.pop_front();
            busy_ = true;
            j->t.state = Transfer::State::Running;
        }
        run(*j);
        {
            std::lock_guard lock(m_);
            busy_ = false;
            changed_ = true;
        }
        cv_.notify_all();
    }
}

void Files::run(Job& j) {
    auto progress = [&](std::uint64_t done, std::uint64_t total) {
        std::lock_guard lock(m_);
        j.t.done = done;
        if (total)
            j.t.total = total;
        return !stop_.load();
    };
    auto finish = [&](Transfer::State s, const std::string& note) {
        std::lock_guard lock(m_);
        j.t.state = s;
        j.t.note = note;
    };
    std::string local = j.src; // where the file is on this box at the end
    std::error_code ec;
    switch (j.kind) {
    case Job::Kind::Copy: {
        fs::create_directories(j.dst_dir, ec);
        std::string dst = mesh::free_name((fs::path(j.dst_dir) / leaf_of(j.src)).string(), "rename");
        std::string tmp = (fs::path(j.dst_dir) / ("." + leaf_of(dst) + ".part")).string();
        std::ifstream in(j.src, std::ios::binary);
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        auto total = fs::file_size(j.src, ec);
        std::vector<char> buf(4u << 20);
        std::uint64_t done = 0;
        bool ok = in && out;
        while (ok && in) {
            in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
            auto got = in.gcount();
            if (got <= 0)
                break;
            out.write(buf.data(), got);
            ok = static_cast<bool>(out);
            done += static_cast<std::uint64_t>(got);
            if (!progress(done, total))
                ok = false;
        }
        out.close();
        if (ok)
            fs::rename(tmp, dst, ec);
        if (!ok || ec) {
            fs::remove(tmp, ec);
            finish(Transfer::State::Failed, "The copy didn't finish");
            return;
        }
        local = dst;
        break;
    }
    case Job::Kind::Pull: {
        fs::create_directories(j.dst_dir, ec);
        std::string dst = mesh::free_name((fs::path(j.dst_dir) / leaf_of(j.src)).string(), "rename");
        std::string err;
        if (!mesh::pull(j.peer, mesh_.token, j.src, dst, progress, &err)) {
            finish(Transfer::State::Failed, err);
            return;
        }
        local = dst;
        break;
    }
    case Job::Kind::Send: {
        std::string err;
        auto where = mesh::push(j.peer, mesh_.token, j.src, j.dst_dir, "rename", progress, &err);
        if (!where)
            finish(Transfer::State::Failed, err);
        else
            finish(Transfer::State::Done, where->empty() ? "A file with that name was already there" : "Saved as " + *where);
        return;
    }
    case Job::Kind::AddOnly:
        break;
    }
    if (!j.ingest) {
        finish(Transfer::State::Done, "Saved as " + local);
        return;
    }
    const auto pr = edit::probe_media(local);
    if (pr.length_ms <= 0) {
        finish(Transfer::State::Done, j.kind == Job::Kind::AddOnly
                                          ? "Its length couldn't be read, so it isn't in the library"
                                          : "Copied, but its length couldn't be read, so it isn't in the library");
        return;
    }
    sched::Asset a;
    a.id = asset_id_for(leaf_of(local));
    a.title = fs::path(local).stem().string();
    a.category = j.category;
    a.folder = lower(fs::path(local).parent_path().filename().string());
    if (a.folder.empty())
        a.folder = "media";
    a.length = pr.length_ms;
    a.file = local; // where the media cache finds it
    {
        std::lock_guard lock(m_);
        assets_.push_back(a);
    }
    char len[32];
    std::snprintf(len, sizeof len, "%lld:%02lld", static_cast<long long>(pr.length_ms / 60000),
                  static_cast<long long>(pr.length_ms / 1000 % 60));
    finish(Transfer::State::Done, "In the library as " + j.category + ", " + len);
}

std::vector<Transfer> Files::transfers() const {
    std::lock_guard lock(m_);
    std::vector<Transfer> out;
    for (const auto& j : jobs_)
        out.push_back(j->t);
    return out;
}

std::vector<sched::Asset> Files::take_assets() {
    std::lock_guard lock(m_);
    return std::exchange(assets_, {});
}

bool Files::poll() {
    bool any = false;
    if (pending_) {
        std::lock_guard lock(pending_->m);
        if (pending_->done) {
            if (pending_->error.empty()) {
                rows_ = std::move(pending_->rows);
                dir_ = pending_->dir;
                status = std::to_string(rows_.size()) + " items on " + place_.name +
                         (dir_.empty() ? std::string() : " in " + dir_);
            } else {
                status = place_.name + ": " + pending_->error;
            }
            any = true;
        }
    }
    if (any)
        pending_.reset();
    if (nodes_pending_) {
        bool done = false;
        {
            std::lock_guard lock(nodes_pending_->m);
            if (nodes_pending_->done) {
                done = true;
                if (nodes_pending_->error.empty()) {
                    for (auto& n : nodes_pending_->nodes) {
                        bool dup = std::any_of(nodes_.begin(), nodes_.end(), [&](const Place& p) { return p.peer == n.peer; });
                        if (!dup)
                            nodes_.push_back(std::move(n));
                    }
                    status = std::to_string(nodes_.size()) + " nodes on the mesh";
                } else {
                    status = "The bridge: " + nodes_pending_->error;
                }
            }
        }
        if (done) {
            nodes_pending_.reset();
            any = true;
        }
    }
    bool jobs = false;
    {
        std::lock_guard lock(m_);
        jobs = std::exchange(changed_, false);
    }
    if (jobs) {
        if (!place_.mesh() && !pending_)
            list_local();
        any = true;
    }
    return any;
}

void Files::wait() {
    for (int i = 0; i < 6000; ++i) {
        bool idle = false;
        {
            std::lock_guard lock(m_);
            idle = queue_.empty() && !busy_;
        }
        bool lists = true;
        for (auto* L : {pending_.get(), nodes_pending_.get()})
            if (L) {
                std::lock_guard lock(L->m);
                lists = lists && L->done;
            }
        if (idle && lists)
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    poll();
}

std::string Files::watch_dir() const {
    if (mesh_ok_ && !mesh_.dropbox.empty())
        return mesh_.dropbox;
    return media_ + "/Incoming";
}

void Files::tick(std::int64_t now_ms) {
    if (!auto_ingest || now_ms < next_watch_)
        return;
    next_watch_ = now_ms + 2000;
    std::error_code ec;
    const std::string dir = watch_dir();
    std::vector<std::pair<std::string, std::uint64_t>> now;
    for (fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end;
         it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (name.empty() || name[0] == '.' || !it->is_regular_file(ec))
            continue;
        const std::string path = it->path().string();
        if (taken_.count(path))
            continue;
        const std::string kind = edit::media_kind(name);
        if (kind != "video" && kind != "audio")
            continue;
        auto size = it->file_size(ec);
        now.push_back({path, size});
        auto was = std::find_if(seen_.begin(), seen_.end(), [&](const auto& s) { return s.first == path; });
        if (was == seen_.end() || was->second != size || size == 0)
            continue;
        // It stopped growing: take it.
        taken_.insert(path);
        auto j = std::make_shared<Job>();
        j->ingest = true;
        j->category = watch_category;
        j->src = path;
        j->dst_dir = media_;
        j->kind = under(path, media_) ? Job::Kind::AddOnly : Job::Kind::Copy;
        j->t.what = "Ingest " + name + " (arrived)";
        j->t.total = size;
        enqueue(j);
    }
    seen_ = std::move(now);
}

} // namespace playplay::console::detail
