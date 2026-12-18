// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The station ledger, karend: see ledger.hpp and docs/nhtv.md.
#include "playplay/show/ledger.hpp"

#include <sqlite3.h>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <utility>

namespace playplay::show {

namespace fs = std::filesystem;

namespace {

// A prepared statement that finalises itself.
class Stmt {
public:
    Stmt(sqlite3* db, const char* sql) {
        if (db && sqlite3_prepare_v2(db, sql, -1, &s_, nullptr) != SQLITE_OK)
            s_ = nullptr;
    }
    ~Stmt() { sqlite3_finalize(s_); }
    Stmt(const Stmt&) = delete;
    Stmt& operator=(const Stmt&) = delete;
    explicit operator bool() const { return s_ != nullptr; }
    Stmt& bind(int i, const std::string& v) {
        sqlite3_bind_text(s_, i, v.c_str(), int(v.size()), SQLITE_TRANSIENT);
        return *this;
    }
    Stmt& bind(int i, std::int64_t v) {
        sqlite3_bind_int64(s_, i, v);
        return *this;
    }
    Stmt& bind_null(int i) {
        sqlite3_bind_null(s_, i);
        return *this;
    }
    int step() { return s_ ? sqlite3_step(s_) : SQLITE_ERROR; }
    std::string text(int c) const {
        const unsigned char* t = sqlite3_column_text(s_, c);
        return t ? reinterpret_cast<const char*>(t) : "";
    }
    std::int64_t i64(int c) const { return sqlite3_column_int64(s_, c); }
    bool null(int c) const { return sqlite3_column_type(s_, c) == SQLITE_NULL; }

private:
    sqlite3_stmt* s_ = nullptr;
};

const char* kSchema = R"sql(
CREATE TABLE IF NOT EXISTS incidents (
    incident_id TEXT PRIMARY KEY,
    broadcast_date TEXT NOT NULL,
    tag TEXT NOT NULL,
    start_frame INTEGER NOT NULL,
    end_frame INTEGER NOT NULL,
    involved_cast TEXT NOT NULL,
    summary TEXT NOT NULL,
    spinoff_assigned TEXT,
    status TEXT DEFAULT 'PENDING'
);
CREATE TABLE IF NOT EXISTS ad_traffic (
    slot_id INTEGER PRIMARY KEY AUTOINCREMENT,
    air_date TEXT NOT NULL,
    break_number INTEGER NOT NULL,
    sponsor_name TEXT NOT NULL,
    sales_rep TEXT NOT NULL,
    contract_verified INTEGER DEFAULT 0,
    slot_position INTEGER DEFAULT 1,
    start_frame INTEGER DEFAULT -1,
    duration_frames INTEGER DEFAULT 0,
    booked_by TEXT DEFAULT ''
);
CREATE TABLE IF NOT EXISTS shift_ledger (
    shift_id INTEGER PRIMARY KEY AUTOINCREMENT,
    worker_id TEXT NOT NULL,
    location TEXT NOT NULL,
    clock_in_utc TEXT NOT NULL,
    clock_out_utc TEXT
);
CREATE INDEX IF NOT EXISTS incidents_by_date ON incidents(broadcast_date, start_frame);
CREATE INDEX IF NOT EXISTS ads_by_break ON ad_traffic(air_date, break_number);
CREATE INDEX IF NOT EXISTS shifts_open ON shift_ledger(worker_id, clock_out_utc);
)sql";

json::Value strings(const std::vector<std::string>& v) {
    json::Value a = json::Value::array();
    for (const auto& s : v)
        a.push(json::Value(s));
    return a;
}

std::vector<std::string> strings_of(const json::Value& v) {
    std::vector<std::string> out;
    for (const auto& x : v.items())
        if (x.is_string() && !x.str().empty())
            out.push_back(x.str());
    return out;
}

void add_unique(std::vector<std::string>& v, const std::string& s) {
    if (!s.empty() && std::find(v.begin(), v.end(), s) == v.end())
        v.push_back(s);
}

std::string seconds_text(std::int64_t frames, int fps) {
    char b[32];
    std::snprintf(b, sizeof b, "%.1f", double(frames) / fps);
    return b;
}

bool read_file(const std::string& p, std::string& out) {
    std::ifstream f(p);
    if (!f)
        return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return true;
}

double read_milli_c(const std::string& p) {
    std::string t;
    if (!read_file(p, t))
        return -1;
    try {
        const double v = std::stod(t);
        return v > 1000 ? v / 1000.0 : v;
    } catch (...) {
        return -1;
    }
}

std::string trim(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == ' ' || s.back() == '\r'))
        s.pop_back();
    return s;
}

} // namespace

// ---- events and incidents as JSON --------------------------------------

json::Value event_to_json(const LedgerEvent& e) {
    json::Value o = json::Value::object();
    o["frame_index"] = e.frame;
    o["utc"] = e.utc;
    o["type"] = e.type;
    o["who"] = e.who;
    o["data"] = e.data.is_object() ? e.data : json::Value::object();
    return o;
}

std::optional<LedgerEvent> event_from_json(const json::Value& v) {
    if (!v.is_object() || !v["frame_index"].is_number() || !v["type"].is_string() || v["type"].str().empty())
        return std::nullopt;
    LedgerEvent e;
    e.frame = v["frame_index"].as_int();
    e.utc = v["utc"].str();
    e.type = v["type"].str();
    e.who = v["who"].str();
    if (v["data"].is_object())
        e.data = v["data"];
    return e;
}

json::Value incident_to_json(const Incident& i, int fps) {
    json::Value o = json::Value::object();
    o["incident_id"] = i.id;
    o["broadcast_date"] = i.date;
    o["tag"] = i.tag;
    o["start_frame"] = i.start_frame;
    o["end_frame"] = i.end_frame;
    o["involved_cast"] = strings(i.cast);
    o["summary"] = i.summary;
    o["spinoff_assigned"] = i.spinoff.empty() ? json::Value() : json::Value(i.spinoff);
    o["status"] = i.status;
    if (fps > 0) {
        // The clip window in seconds since local midnight of the date, for
        // cutting it out of that date's stems and program recording.
        o["start_seconds"] = double(i.start_frame) / fps;
        o["end_seconds"] = double(i.end_frame) / fps;
    }
    return o;
}

// ---- the incident tagger -------------------------------------------------

void IncidentTagger::reset() {
    cam_down_.clear();
    takes_.clear();
    distress_.reset();
    spent_cents_ = 0;
    overrun_ = false;
}

std::vector<Incident> IncidentTagger::feed(const LedgerEvent& e, const std::string& date) {
    std::vector<Incident> out;
    const json::Value& d = e.data;
    const std::int64_t f = e.frame;
    auto make = [&](const std::string& tag, std::int64_t start, std::int64_t end) {
        Incident i;
        i.date = date;
        i.tag = tag;
        i.start_frame = std::max<std::int64_t>(0, start);
        i.end_frame = std::max(i.start_frame, end);
        i.id = date + "-" + tag + "-" + std::to_string(i.start_frame);
        return i;
    };
    if (e.type == "SLOT_COLLISION") {
        const std::string air = d["air_date"].str(date);
        std::int64_t s = d["start_frame"].as_int(f), en = d["end_frame"].as_int(f + secs(30));
        Incident i = make("SLOT_COLLISION", s, en);
        i.date = air;
        i.id = air + "-SLOT_COLLISION-" + std::to_string(i.start_frame) + "-" +
               std::to_string(d["slot_ids"].items().empty() ? 0 : d["slot_ids"].items().back().as_int());
        i.cast = strings_of(d["reps"]);
        const auto sponsors = strings_of(d["sponsors"]);
        std::string who;
        for (std::size_t k = 0; k < sponsors.size(); ++k) {
            if (k)
                who += k + 1 == sponsors.size() ? " and " : ", ";
            who += sponsors[k];
            if (k < i.cast.size())
                who += " (" + i.cast[k] + ")";
        }
        i.summary = "Break " + std::to_string(d["break_number"].as_int()) + " double-booked: " + who;
        out.push_back(std::move(i));
    } else if (e.type == "CAM_DROPOUT") {
        const std::string cam = d["cam"].str();
        if (!cam.empty() && !cam_down_.count(cam))
            cam_down_[cam] = Open{f, e.who};
    } else if (e.type == "CAM_RESTORE" || e.type == "SHOW_END") {
        for (auto it = cam_down_.begin(); it != cam_down_.end();) {
            const bool match = e.type == "SHOW_END" || it->first == d["cam"].str();
            if (!match) {
                ++it;
                continue;
            }
            if (it->first.rfind("CAM_3", 0) == 0) {
                Incident i = make("CAM_3_ABANDONED", it->second.frame, f);
                i.cast = strings_of(d["cast"]);
                i.summary = "Camera 3 (" + it->first + ") was down for " +
                            seconds_text(i.end_frame - i.start_frame, fps_) + " s" +
                            (e.type == "SHOW_END" ? " and never came back" : "");
                out.push_back(std::move(i));
            }
            it = cam_down_.erase(it);
        }
    } else if (e.type == "CALLER_HANGUP") {
        Incident i = make("CALLER_HANGUP", f - secs(10), f + secs(2));
        const std::string caller = d["caller"].str();
        i.cast = strings_of(d["cast"]);
        add_unique(i.cast, caller);
        i.summary = (caller.empty() ? std::string("A caller") : "Caller " + caller) + " hung up";
        if (const std::string r = d["reason"].str(); !r.empty())
            i.summary += " (" + r + ")";
        out.push_back(std::move(i));
    } else if (e.type == "TALKBACK") {
        const bool distress = d["distress"].as_bool() || (d["level_db"].is_number() && d["level_db"].as_number() >= -3);
        if (distress) {
            const std::string who = d["speaker"].str(e.who);
            if (distress_ && f <= distress_->end_frame + secs(10)) {
                distress_->end_frame = std::max(distress_->end_frame, f + secs(5));
                add_unique(distress_->cast, who);
            } else {
                distress_ = make("TALKBACK_DISTRESS", f - secs(5), f + secs(5));
                distress_->cast = {};
                add_unique(distress_->cast, who);
            }
            distress_->summary = "Distress on talkback from " + distress_->cast.front() +
                                 (distress_->cast.size() > 1 ? " and others" : "");
            out.push_back(*distress_);
        }
    } else if (e.type == "TAKE") {
        const std::string line = d["line_id"].str();
        if (!line.empty()) {
            Takes& t = takes_[line];
            if (t.count++ == 0) {
                t.first = f;
                t.character = d["character"].str();
            } else {
                if (!t.inc)
                    t.inc = make("SECOND_TAKE_REQUEST", t.first, f + secs(5));
                t.inc->end_frame = std::max(t.inc->end_frame, f + secs(5));
                add_unique(t.inc->cast, t.character);
                add_unique(t.inc->cast, d["requested_by"].str());
                t.inc->summary = "Line " + line + " needed " + std::to_string(t.count) + " takes";
                out.push_back(*t.inc);
            }
        }
    } else if (e.type == "BUDGET_SPEND") {
        spent_cents_ += d["cents"].as_int();
        if (!overrun_ && spent_cents_ > budget_cents_) {
            overrun_ = true;
            Incident i = make("BUDGET_OVERRUN", f - secs(5), f + secs(5));
            i.cast = {"karen"};
            add_unique(i.cast, d["by"].str());
            i.summary = "Spent " + std::to_string(spent_cents_) + "\xc2\xa2 of a " + std::to_string(budget_cents_) +
                        "\xc2\xa2 budget";
            if (const std::string item = d["item"].str(); !item.empty())
                i.summary += ", the last on " + item;
            out.push_back(std::move(i));
        }
    }
    return out;
}

// ---- sensors -------------------------------------------------------------

std::string forecast_for(double c) {
    if (c < 0)
        return "UNKNOWN";
    if (c < 55)
        return "MILD";
    if (c < 70)
        return "WARM";
    if (c < 80)
        return "HOT";
    return "THROTTLING";
}

Telemetry read_telemetry(const std::string& sys, const std::string& proc, const std::string& nvidia_smi) {
    Telemetry t;
    t.ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
               .count();
    std::error_code ec;
    // Thermal zones: the package sensor first, then anything named for the
    // CPU, then the hottest of the rest.
    double pkg = -1, cpuish = -1, other = -1;
    for (const auto& z : fs::directory_iterator(sys + "/class/thermal", ec)) {
        const std::string n = z.path().filename().string();
        if (n.rfind("thermal_zone", 0) != 0)
            continue;
        std::string type;
        read_file(z.path().string() + "/type", type);
        type = trim(type);
        const double c = read_milli_c(z.path().string() + "/temp");
        if (c < 0)
            continue;
        if (type == "x86_pkg_temp")
            pkg = std::max(pkg, c);
        else if (type.find("cpu") != std::string::npos || type.find("soc") != std::string::npos)
            cpuish = std::max(cpuish, c);
        else
            other = std::max(other, c);
    }
    double hw_cpu = -1;
    for (const auto& h : fs::directory_iterator(sys + "/class/hwmon", ec)) {
        std::string name;
        read_file(h.path().string() + "/name", name);
        name = trim(name);
        const double c = read_milli_c(h.path().string() + "/temp1_input");
        if (c < 0)
            continue;
        if (name == "coretemp" || name == "k10temp" || name == "zenpower" || name == "cpu_thermal")
            hw_cpu = std::max(hw_cpu, c);
        else if (name == "amdgpu" || name == "nouveau" || name == "radeon")
            t.gpu_c = std::max(t.gpu_c, c);
    }
    t.cpu_c = pkg >= 0 ? pkg : hw_cpu >= 0 ? hw_cpu : cpuish >= 0 ? cpuish : other;
    if (t.gpu_c < 0 && !nvidia_smi.empty() && ::access(nvidia_smi.c_str(), X_OK) == 0) {
        const std::string cmd = nvidia_smi + " --query-gpu=temperature.gpu --format=csv,noheader,nounits 2>/dev/null";
        if (FILE* p = ::popen(cmd.c_str(), "r")) {
            char b[64] = {};
            if (std::fgets(b, sizeof b, p)) {
                try {
                    t.gpu_c = std::stod(b);
                } catch (...) {
                }
            }
            ::pclose(p);
        }
    }
    std::string la;
    if (read_file(proc + "/loadavg", la)) {
        try {
            t.load1 = std::stod(la);
        } catch (...) {
        }
    }
    std::string st;
    int cpus = 0;
    if (read_file(proc + "/stat", st)) {
        std::istringstream in(st);
        std::string line;
        while (std::getline(in, line))
            if (line.size() > 3 && line.rfind("cpu", 0) == 0 && std::isdigit(static_cast<unsigned char>(line[3])))
                ++cpus;
    }
    t.cpus = std::max(1, cpus);
    return t;
}

// ---- the ledger ------------------------------------------------------------

Ledger::Ledger() = default;

Ledger::~Ledger() {
    if (db_)
        sqlite3_close(db_);
}

bool Ledger::exec(const char* sql, std::string* error) {
    char* msg = nullptr;
    if (sqlite3_exec(db_, sql, nullptr, nullptr, &msg) != SQLITE_OK) {
        if (error)
            *error = std::string("ledger database: ") + (msg ? msg : "error");
        sqlite3_free(msg);
        return false;
    }
    return true;
}

bool Ledger::open(Options o, std::string* error) {
    std::lock_guard lk(mu_);
    if (o.archive.empty()) {
        if (error)
            *error = "the ledger has no archive folder";
        return false;
    }
    if (o.fps != 30 && o.fps != 60) {
        if (error)
            *error = "the ledger runs at 30 or 60 frames a second";
        return false;
    }
    std::error_code ec;
    fs::create_directories(o.archive, ec);
    if (db_) {
        sqlite3_close(db_);
        db_ = nullptr;
    }
    opt_ = std::move(o);
    tagger_ = IncidentTagger(opt_.fps, opt_.budget_cents);
    const std::string path = opt_.archive + "/karen_ledger.db";
    if (sqlite3_open_v2(path.c_str(), &db_, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX,
                        nullptr) != SQLITE_OK) {
        if (error)
            *error = "can't open " + path + ": " + (db_ ? sqlite3_errmsg(db_) : "out of memory");
        sqlite3_close(db_);
        db_ = nullptr;
        return false;
    }
    sqlite3_busy_timeout(db_, 2000);
    if (!exec("PRAGMA journal_mode=WAL;", error) || !exec("PRAGMA synchronous=NORMAL;", error) ||
        !exec(kSchema, error)) {
        sqlite3_close(db_);
        db_ = nullptr;
        return false;
    }
    tail_date_.clear();
    tail_offset_ = 0;
    tail_partial_.clear();
    tail_locked();
    return true;
}

bool Ledger::is_open() const {
    std::lock_guard lk(mu_);
    return db_ != nullptr;
}

std::int64_t Ledger::now_ms() const {
    if (opt_.now_ms)
        return opt_.now_ms();
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::string Ledger::date_of_ms(std::int64_t ms) const {
    const std::time_t t = std::time_t(ms / 1000);
    std::tm tm{};
    ::localtime_r(&t, &tm);
    char b[16];
    std::strftime(b, sizeof b, "%Y-%m-%d", &tm);
    return b;
}

std::string Ledger::utc_of_ms(std::int64_t ms) const {
    const std::time_t t = std::time_t(ms / 1000);
    std::tm tm{};
    ::gmtime_r(&t, &tm);
    char b[40];
    std::strftime(b, sizeof b, "%Y-%m-%dT%H:%M:%S", &tm);
    char out[48];
    std::snprintf(out, sizeof out, "%s.%03dZ", b, int(ms % 1000));
    return out;
}

std::string Ledger::date() const {
    std::lock_guard lk(mu_);
    return date_of_ms(now_ms());
}

std::int64_t Ledger::frame_now() const {
    std::lock_guard lk(mu_);
    const std::int64_t ms = now_ms();
    const std::time_t t = std::time_t(ms / 1000);
    std::tm tm{};
    ::localtime_r(&t, &tm);
    const std::int64_t since = (std::int64_t(tm.tm_hour) * 3600 + tm.tm_min * 60 + tm.tm_sec) * 1000 + ms % 1000;
    return since * opt_.fps / 1000;
}

std::string Ledger::events_path(const std::string& date) const { return opt_.archive + "/" + date + "/events.jsonl"; }

bool Ledger::log(const std::string& type, const json::Value& data, const std::string& who, std::int64_t frame,
                 std::string* error, LedgerEvent* out) {
    std::lock_guard lk(mu_);
    return log_locked(type, data, who, frame, error, out);
}

bool Ledger::log_locked(const std::string& type, const json::Value& data, const std::string& who,
                        std::int64_t frame, std::string* error, LedgerEvent* out) {
    if (!db_) {
        if (error)
            *error = "the station ledger isn't open";
        return false;
    }
    if (type.empty() || type.size() > 64 ||
        !std::all_of(type.begin(), type.end(), [](char c) { return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'; })) {
        if (error)
            *error = "an event type is up to 64 capital letters, digits and _ (like CAM_DROPOUT)";
        return false;
    }
    const std::int64_t ms = now_ms();
    LedgerEvent e;
    if (frame < 0) {
        const std::time_t t = std::time_t(ms / 1000);
        std::tm tm{};
        ::localtime_r(&t, &tm);
        frame = ((std::int64_t(tm.tm_hour) * 3600 + tm.tm_min * 60 + tm.tm_sec) * 1000 + ms % 1000) * opt_.fps / 1000;
    }
    e.frame = frame;
    e.utc = utc_of_ms(ms);
    e.type = type;
    e.who = who;
    e.data = data.is_object() ? data : json::Value::object();
    const std::string date = date_of_ms(ms);
    std::error_code ec;
    fs::create_directories(opt_.archive + "/" + date, ec);
    const std::string line = json::dump(event_to_json(e)) + "\n";
    const std::string path = events_path(date);
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    if (fd < 0) {
        if (error)
            *error = "can't write " + path;
        return false;
    }
    const ssize_t n = ::write(fd, line.data(), line.size());
    ::close(fd);
    if (n != ssize_t(line.size())) {
        if (error)
            *error = "can't write " + path;
        return false;
    }
    if (out)
        *out = e;
    tail_locked();
    // Gary's throw to the weather puts the box's real temperatures on the
    // weather card and in the log.
    if (type == "THROW_TO_WEATHER" && reacting_.empty()) {
        reacting_ = type;
        json::Value w = json::Value::object();
        w["cpu_c"] = last_.cpu_c < 0 ? json::Value() : json::Value(std::round(last_.cpu_c));
        w["gpu_c"] = last_.gpu_c < 0 ? json::Value() : json::Value(std::round(last_.gpu_c));
        w["forecast"] = forecast_for(std::max(last_.cpu_c, last_.gpu_c));
        log_locked("WEATHER_TELEMETRY", w, "karend", frame, nullptr, nullptr);
        reacting_.clear();
    }
    return true;
}

void Ledger::save_incident_locked(const Incident& i) {
    Stmt s(db_, "INSERT INTO incidents (incident_id, broadcast_date, tag, start_frame, end_frame, involved_cast, "
                "summary) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7) ON CONFLICT(incident_id) DO UPDATE SET "
                "end_frame = excluded.end_frame, involved_cast = excluded.involved_cast, summary = excluded.summary");
    if (!s)
        return;
    s.bind(1, i.id).bind(2, i.date).bind(3, i.tag).bind(4, i.start_frame).bind(5, i.end_frame);
    s.bind(6, json::dump(strings(i.cast))).bind(7, i.summary);
    s.step();
}

int Ledger::tail() {
    std::lock_guard lk(mu_);
    return tail_locked();
}

int Ledger::tail_locked() {
    if (!db_)
        return 0;
    const std::string d = date_of_ms(now_ms());
    if (d != tail_date_) {
        tail_date_ = d;
        tail_offset_ = 0;
        tail_partial_.clear();
        tagger_.reset();
        events_today_ = collisions_today_ = duplicates_today_ = 0;
    }
    const std::string path = events_path(d);
    std::ifstream f(path, std::ios::binary);
    if (!f)
        return 0;
    f.seekg(0, std::ios::end);
    const auto size = std::uint64_t(f.tellg());
    if (size < tail_offset_) { // written over: start again
        tail_offset_ = 0;
        tail_partial_.clear();
        tagger_.reset();
        events_today_ = collisions_today_ = duplicates_today_ = 0;
    }
    if (size == tail_offset_)
        return 0;
    f.seekg(std::streamoff(tail_offset_));
    std::string chunk(std::size_t(size - tail_offset_), '\0');
    f.read(chunk.data(), std::streamsize(chunk.size()));
    tail_offset_ = size;
    tail_partial_ += chunk;
    int lines = 0;
    std::size_t start = 0;
    exec("BEGIN", nullptr);
    for (std::size_t nl; (nl = tail_partial_.find('\n', start)) != std::string::npos; start = nl + 1) {
        const std::string_view line(tail_partial_.data() + start, nl - start);
        if (line.empty())
            continue;
        const auto v = json::parse(line);
        if (!v)
            continue;
        const auto e = event_from_json(*v);
        if (!e)
            continue;
        ++lines;
        ++events_today_;
        if (e->type == "SLOT_COLLISION")
            ++collisions_today_;
        else if (e->type == "DUPLICATE_PRESENCE")
            ++duplicates_today_;
        for (const Incident& i : tagger_.feed(*e, d))
            save_incident_locked(i);
    }
    exec("COMMIT", nullptr);
    tail_partial_.erase(0, start);
    return lines;
}

int Ledger::retag(const std::string& date) {
    std::lock_guard lk(mu_);
    if (!db_)
        return 0;
    if (date == date_of_ms(now_ms())) {
        tail_date_.clear();
        return tail_locked();
    }
    IncidentTagger t(opt_.fps, opt_.budget_cents);
    std::ifstream f(events_path(date));
    std::string line;
    int lines = 0;
    exec("BEGIN", nullptr);
    while (std::getline(f, line)) {
        const auto v = json::parse(line);
        if (!v)
            continue;
        if (const auto e = event_from_json(*v)) {
            ++lines;
            for (const Incident& i : t.feed(*e, date))
                save_incident_locked(i);
        }
    }
    exec("COMMIT", nullptr);
    return lines;
}

namespace {

Incident incident_row(Stmt& s) {
    Incident i;
    i.id = s.text(0);
    i.date = s.text(1);
    i.tag = s.text(2);
    i.start_frame = s.i64(3);
    i.end_frame = s.i64(4);
    if (const auto v = json::parse(s.text(5)))
        i.cast = strings_of(*v);
    i.summary = s.text(6);
    i.spinoff = s.null(7) ? "" : s.text(7);
    i.status = s.null(8) ? "PENDING" : s.text(8);
    return i;
}

constexpr const char* kIncidentCols = "incident_id, broadcast_date, tag, start_frame, end_frame, involved_cast, "
                                      "summary, spinoff_assigned, status";

} // namespace

std::vector<Incident> Ledger::incidents(const std::string& date, const std::string& tag) {
    std::lock_guard lk(mu_);
    tail_locked();
    std::vector<Incident> out;
    const std::string sql = std::string("SELECT ") + kIncidentCols +
                            " FROM incidents WHERE broadcast_date = ?1 AND (?2 = '' OR tag = ?2) "
                            "ORDER BY start_frame, incident_id";
    Stmt s(db_, sql.c_str());
    if (!s)
        return out;
    s.bind(1, date).bind(2, tag);
    while (s.step() == SQLITE_ROW)
        out.push_back(incident_row(s));
    return out;
}

std::optional<Incident> Ledger::incident(const std::string& id) {
    std::lock_guard lk(mu_);
    const std::string sql = std::string("SELECT ") + kIncidentCols + " FROM incidents WHERE incident_id = ?1";
    Stmt s(db_, sql.c_str());
    if (!s)
        return std::nullopt;
    s.bind(1, id);
    if (s.step() != SQLITE_ROW)
        return std::nullopt;
    return incident_row(s);
}

bool Ledger::set_incident(const std::string& id, const std::string& status, const std::string& spinoff,
                          std::string* error) {
    std::lock_guard lk(mu_);
    Stmt s(db_, "UPDATE incidents SET status = COALESCE(NULLIF(?2, ''), status), "
                "spinoff_assigned = COALESCE(NULLIF(?3, ''), spinoff_assigned) WHERE incident_id = ?1");
    if (!s) {
        if (error)
            *error = "the station ledger isn't open";
        return false;
    }
    s.bind(1, id).bind(2, status).bind(3, spinoff);
    s.step();
    if (sqlite3_changes(db_) == 0) {
        if (error)
            *error = "no incident " + id;
        return false;
    }
    return true;
}

bool Ledger::book_ad(AdSlot slot, const std::string& who, std::vector<std::int64_t>* collides_with,
                     std::string* error) {
    std::lock_guard lk(mu_);
    if (!db_) {
        if (error)
            *error = "the station ledger isn't open";
        return false;
    }
    if (slot.air_date.empty())
        slot.air_date = date_of_ms(now_ms());
    if (slot.air_date.size() != 10 || slot.air_date[4] != '-' || slot.air_date[7] != '-') {
        if (error)
            *error = "air_date is YYYY-MM-DD";
        return false;
    }
    if (slot.sponsor.empty() || slot.sales_rep.empty() || slot.break_number < 1) {
        if (error)
            *error = "an ad needs a sponsor, a sales rep and a break number from 1";
        return false;
    }
    if (slot.duration_frames <= 0)
        slot.duration_frames = std::int64_t(30) * opt_.fps;
    slot.booked_by = who;
    // No lock and no check before the write: the sales team writes over each
    // other, and the ledger only notices afterwards.
    {
        Stmt s(db_, "INSERT INTO ad_traffic (air_date, break_number, sponsor_name, sales_rep, contract_verified, "
                    "slot_position, start_frame, duration_frames, booked_by) VALUES (?1,?2,?3,?4,?5,?6,?7,?8,?9)");
        s.bind(1, slot.air_date).bind(2, std::int64_t(slot.break_number)).bind(3, slot.sponsor);
        s.bind(4, slot.sales_rep).bind(5, std::int64_t(slot.verified)).bind(6, std::int64_t(slot.position));
        s.bind(7, slot.start_frame).bind(8, slot.duration_frames).bind(9, who);
        if (s.step() != SQLITE_DONE) {
            if (error)
                *error = std::string("ledger database: ") + sqlite3_errmsg(db_);
            return false;
        }
    }
    slot.slot_id = sqlite3_last_insert_rowid(db_);
    json::Value booked = json::Value::object();
    booked["slot_id"] = slot.slot_id;
    booked["air_date"] = slot.air_date;
    booked["break_number"] = slot.break_number;
    booked["position"] = slot.position;
    booked["sponsor"] = slot.sponsor;
    booked["sales_rep"] = slot.sales_rep;
    if (slot.start_frame >= 0) {
        booked["start_frame"] = slot.start_frame;
        booked["duration_frames"] = slot.duration_frames;
    }
    log_locked("AD_BOOKED", booked, who, -1, nullptr, nullptr);

    struct Hit {
        std::int64_t id;
        std::string sponsor, rep;
        std::int64_t s, e;
    };
    std::vector<Hit> hits;
    {
        Stmt q(db_, "SELECT slot_id, sponsor_name, sales_rep, slot_position, start_frame, duration_frames FROM ad_traffic "
                    "WHERE air_date = ?1 AND break_number = ?2 AND slot_id <> ?3 ORDER BY slot_id");
        q.bind(1, slot.air_date).bind(2, std::int64_t(slot.break_number)).bind(3, slot.slot_id);
        while (q.step() == SQLITE_ROW) {
            const std::int64_t os = q.i64(4), od = q.i64(5) > 0 ? q.i64(5) : std::int64_t(30) * opt_.fps;
            const int opos = int(q.i64(3));
            std::int64_t s = -1, e = -1;
            if (slot.start_frame >= 0 && os >= 0) {
                s = std::max(slot.start_frame, os);
                e = std::min(slot.start_frame + slot.duration_frames, os + od);
                if (s >= e)
                    continue; // one after the other
            } else if (opos != slot.position) {
                continue;
            } else {
                s = slot.start_frame >= 0 ? slot.start_frame : os;
                e = s >= 0 ? s + std::min(slot.duration_frames, od) : -1;
            }
            hits.push_back({q.i64(0), q.text(1), q.text(2), s, e});
        }
    }
    for (const Hit& h : hits) {
        json::Value c = json::Value::object();
        c["air_date"] = slot.air_date;
        c["break_number"] = slot.break_number;
        json::Value ids = json::Value::array();
        ids.push(json::Value(h.id));
        ids.push(json::Value(slot.slot_id));
        c["slot_ids"] = std::move(ids);
        c["sponsors"] = strings({h.sponsor, slot.sponsor});
        c["reps"] = strings({h.rep, slot.sales_rep});
        if (h.s >= 0) {
            c["start_frame"] = h.s;
            c["end_frame"] = h.e;
        }
        log_locked("SLOT_COLLISION", c, "karend", -1, nullptr, nullptr);
        if (collides_with)
            collides_with->push_back(h.id);
    }
    return true;
}

std::vector<AdSlot> Ledger::ads(const std::string& air_date) {
    std::lock_guard lk(mu_);
    std::vector<AdSlot> out;
    Stmt s(db_, "SELECT slot_id, air_date, break_number, sponsor_name, sales_rep, contract_verified, slot_position, "
                "start_frame, duration_frames, booked_by FROM ad_traffic WHERE air_date = ?1 "
                "ORDER BY break_number, slot_position, slot_id");
    if (!s)
        return out;
    s.bind(1, air_date);
    while (s.step() == SQLITE_ROW) {
        AdSlot a;
        a.slot_id = s.i64(0);
        a.air_date = s.text(1);
        a.break_number = int(s.i64(2));
        a.sponsor = s.text(3);
        a.sales_rep = s.text(4);
        a.verified = s.i64(5) != 0;
        a.position = int(s.i64(6));
        a.start_frame = s.i64(7);
        a.duration_frames = s.i64(8);
        a.booked_by = s.text(9);
        out.push_back(std::move(a));
    }
    return out;
}

bool Ledger::clock_in(const std::string& worker, const std::string& location, const std::string& who,
                      std::int64_t* shift_id, std::vector<Shift>* also_on, std::string* error) {
    std::lock_guard lk(mu_);
    if (!db_) {
        if (error)
            *error = "the station ledger isn't open";
        return false;
    }
    if (worker.empty() || location.empty()) {
        if (error)
            *error = "a shift needs a worker and a location";
        return false;
    }
    std::vector<Shift> others;
    {
        Stmt q(db_, "SELECT shift_id, worker_id, location, clock_in_utc FROM shift_ledger WHERE worker_id = ?1 AND "
                    "clock_out_utc IS NULL ORDER BY shift_id");
        q.bind(1, worker);
        while (q.step() == SQLITE_ROW)
            others.push_back(Shift{q.i64(0), q.text(1), q.text(2), q.text(3), ""});
    }
    const std::string now = utc_of_ms(now_ms());
    Stmt s(db_, "INSERT INTO shift_ledger (worker_id, location, clock_in_utc) VALUES (?1, ?2, ?3)");
    s.bind(1, worker).bind(2, location).bind(3, now);
    if (s.step() != SQLITE_DONE) {
        if (error)
            *error = std::string("ledger database: ") + sqlite3_errmsg(db_);
        return false;
    }
    const std::int64_t id = sqlite3_last_insert_rowid(db_);
    if (shift_id)
        *shift_id = id;
    json::Value in = json::Value::object();
    in["shift_id"] = id;
    in["worker"] = worker;
    in["location"] = location;
    log_locked("SHIFT_IN", in, who, -1, nullptr, nullptr);
    if (!others.empty()) {
        json::Value dup = json::Value::object();
        dup["worker"] = worker;
        json::Value locs = json::Value::array(), ids = json::Value::array();
        for (const Shift& o : others) {
            locs.push(json::Value(o.location));
            ids.push(json::Value(o.shift_id));
        }
        locs.push(json::Value(location));
        ids.push(json::Value(id));
        dup["locations"] = std::move(locs);
        dup["shift_ids"] = std::move(ids);
        log_locked("DUPLICATE_PRESENCE", dup, "karend", -1, nullptr, nullptr);
    }
    if (also_on)
        *also_on = std::move(others);
    return true;
}

bool Ledger::clock_out(std::int64_t shift_id, const std::string& who, std::string* error) {
    std::lock_guard lk(mu_);
    if (!db_) {
        if (error)
            *error = "the station ledger isn't open";
        return false;
    }
    std::string worker, location;
    {
        Stmt q(db_, "SELECT worker_id, location FROM shift_ledger WHERE shift_id = ?1 AND clock_out_utc IS NULL");
        q.bind(1, shift_id);
        if (q.step() != SQLITE_ROW) {
            if (error)
                *error = "no open shift " + std::to_string(shift_id);
            return false;
        }
        worker = q.text(0);
        location = q.text(1);
    }
    Stmt s(db_, "UPDATE shift_ledger SET clock_out_utc = ?2 WHERE shift_id = ?1");
    s.bind(1, shift_id).bind(2, utc_of_ms(now_ms()));
    s.step();
    json::Value out = json::Value::object();
    out["shift_id"] = shift_id;
    out["worker"] = worker;
    out["location"] = location;
    log_locked("SHIFT_OUT", out, who, -1, nullptr, nullptr);
    return true;
}

std::vector<Shift> Ledger::shifts(bool active_only) {
    std::lock_guard lk(mu_);
    std::vector<Shift> out;
    Stmt s(db_, active_only ? "SELECT shift_id, worker_id, location, clock_in_utc, clock_out_utc FROM shift_ledger "
                              "WHERE clock_out_utc IS NULL ORDER BY shift_id"
                            : "SELECT shift_id, worker_id, location, clock_in_utc, clock_out_utc FROM shift_ledger "
                              "ORDER BY shift_id DESC LIMIT 200");
    if (!s)
        return out;
    while (s.step() == SQLITE_ROW)
        out.push_back(Shift{s.i64(0), s.text(1), s.text(2), s.text(3), s.null(4) ? "" : s.text(4)});
    return out;
}

void Ledger::telemetry(const Telemetry& t) {
    std::lock_guard lk(mu_);
    last_ = t;
    if (!db_)
        return;
    const double hottest = std::max(t.cpu_c, t.gpu_c);
    const double per_cpu = t.load1 / std::max(1, t.cpus);
    const bool hot = hottest >= opt_.warn_c, busy = per_cpu >= opt_.warn_load;
    if (!hot && !busy)
        return;
    const std::int64_t ms = now_ms();
    if (last_warning_ms_ >= 0 && ms - last_warning_ms_ < 60000)
        return;
    last_warning_ms_ = ms;
    json::Value w = json::Value::object();
    w["cpu_c"] = t.cpu_c < 0 ? json::Value() : json::Value(std::round(t.cpu_c * 10) / 10);
    w["gpu_c"] = t.gpu_c < 0 ? json::Value() : json::Value(std::round(t.gpu_c * 10) / 10);
    w["load1"] = std::round(t.load1 * 100) / 100;
    w["cpus"] = t.cpus;
    w["reason"] = hot ? "hot" : "busy";
    log_locked("HARDWARE_WARNING", w, "karend", -1, nullptr, nullptr);
}

Telemetry Ledger::last_telemetry() const {
    std::lock_guard lk(mu_);
    return last_;
}

json::Value Ledger::weather() const {
    std::lock_guard lk(mu_);
    json::Value w = json::Value::object();
    w["cpu_c"] = last_.cpu_c < 0 ? json::Value() : json::Value(std::round(last_.cpu_c));
    w["gpu_c"] = last_.gpu_c < 0 ? json::Value() : json::Value(std::round(last_.gpu_c));
    w["load_pct"] = std::round(100.0 * last_.load1 / std::max(1, last_.cpus));
    w["forecast"] = forecast_for(std::max(last_.cpu_c, last_.gpu_c));
    if (last_.ms > 0)
        w["read_ms"] = last_.ms;
    return w;
}

Ledger::Counts Ledger::counts() {
    std::lock_guard lk(mu_);
    tail_locked();
    Counts c;
    c.events = events_today_;
    c.collisions = collisions_today_;
    c.duplicates = duplicates_today_;
    const std::string d = date_of_ms(now_ms());
    {
        Stmt s(db_, "SELECT COUNT(*) FROM incidents WHERE broadcast_date = ?1");
        s.bind(1, d);
        if (s.step() == SQLITE_ROW)
            c.incidents = s.i64(0);
    }
    {
        Stmt s(db_, "SELECT COUNT(*) FROM ad_traffic WHERE air_date = ?1");
        s.bind(1, d);
        if (s.step() == SQLITE_ROW)
            c.ads = s.i64(0);
    }
    {
        Stmt s(db_, "SELECT COUNT(*) FROM shift_ledger WHERE clock_out_utc IS NULL");
        if (s.step() == SQLITE_ROW)
            c.active_shifts = s.i64(0);
    }
    return c;
}

TelemetryPoller::TelemetryPoller(Ledger& ledger, int interval_ms, std::string sys, std::string proc,
                                 std::string nvidia_smi)
    : ledger_(ledger) {
    const auto every = std::chrono::milliseconds(std::max(100, interval_ms));
    th_ = std::thread([this, every, sys = std::move(sys), proc = std::move(proc), nv = std::move(nvidia_smi)] {
        std::unique_lock lk(mu_);
        while (!stop_) {
            lk.unlock();
            const Telemetry t = read_telemetry(sys, proc, nv);
            ledger_.telemetry(t);
            lk.lock();
            ++reads_;
            cv_.wait_for(lk, every, [this] { return stop_; });
        }
    });
}

TelemetryPoller::~TelemetryPoller() {
    {
        std::lock_guard lk(mu_);
        stop_ = true;
    }
    cv_.notify_all();
    if (th_.joinable())
        th_.join();
}

std::uint64_t TelemetryPoller::reads() const {
    std::lock_guard lk(mu_);
    return reads_;
}

} // namespace playplay::show
