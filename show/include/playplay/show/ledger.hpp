// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The station ledger, karend (docs/nhtv.md, phase 3): the show's memory.
//
// Every broadcast event goes into <archive>/<date>/events.jsonl, one JSON
// line each, keyed by frame_index and UTC time. The ad traffic and shift
// tables take writes with no locks on purpose (the station's dysfunction is
// part of the show): overlapping ads come back as SLOT_COLLISION events and
// one worker clocked in twice as DUPLICATE_PRESENCE. The incident tagger
// reads the event log as it grows and writes incidents, each with the exact
// frames to cut a clip from, to <archive>/karen_ledger.db (SQLite, WAL).
//
// Frames: live, frame_index counts from local midnight at the ledger's fps,
// the same clock the ISO stems are stamped with, so frame f of a date is
// sample f * 48000 / fps of that date's stems. Batch callers give the frame.
#pragma once

#include "playplay/edit/json.hpp"

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

struct sqlite3;

namespace playplay::show {

/// The incident tags the tagger writes.
inline constexpr const char* kIncidentTags[] = {"CALLER_HANGUP",     "CAM_3_ABANDONED",     "SLOT_COLLISION",
                                                "TALKBACK_DISTRESS", "SECOND_TAKE_REQUEST", "BUDGET_OVERRUN"};

struct LedgerEvent {
    std::int64_t frame = 0;
    std::string utc;  ///< 2026-12-16T13:20:01.123Z
    std::string type; ///< CAM_DROPOUT, AD_BOOKED, ...
    std::string who;  ///< who logged it (operator, mcp, link:x, karend, ...)
    json::Value data = json::Value::object();
};

json::Value event_to_json(const LedgerEvent& e);
std::optional<LedgerEvent> event_from_json(const json::Value& v);

struct Incident {
    std::string id; ///< <date>-<TAG>-<start_frame>
    std::string date;
    std::string tag;
    std::int64_t start_frame = 0, end_frame = 0;
    std::vector<std::string> cast;
    std::string summary;
    std::string spinoff; ///< the spin-off show it went to, empty if none yet
    std::string status = "PENDING";
};

json::Value incident_to_json(const Incident& i, int fps);

struct AdSlot {
    std::int64_t slot_id = 0;
    std::string air_date; ///< YYYY-MM-DD
    int break_number = 0;
    std::string sponsor;
    std::string sales_rep; ///< 'Artie', 'Lena', 'Nia', 'Rosie'
    bool verified = false;
    int position = 1;                ///< place in the break
    std::int64_t start_frame = -1;   ///< when it airs (frame of air_date), -1 if not set
    std::int64_t duration_frames = 0; ///< 0 = 30 seconds
    std::string booked_by;
};

struct Shift {
    std::int64_t shift_id = 0;
    std::string worker; ///< intern_17
    std::string location; ///< STUDIO_BOOTH, DOWN_THE_DIAL_RADIO
    std::string in_utc, out_utc; ///< out empty while on shift
};

/// The host's temperatures and load, read from /sys and /proc.
struct Telemetry {
    double cpu_c = -1, gpu_c = -1; ///< -1 = no sensor
    double load1 = 0;
    int cpus = 1;
    std::int64_t ms = 0; ///< wall clock when read
};

/// Reads the host's sensors. `sys` and `proc` are the roots ("/sys", "/proc";
/// tests use a made-up tree). nvidia-smi is asked for a GPU temperature only
/// when `nvidia_smi` names a program that exists and no other GPU sensor does.
Telemetry read_telemetry(const std::string& sys = "/sys", const std::string& proc = "/proc",
                         const std::string& nvidia_smi = "");

/// The weather forecast for a temperature: MILD, WARM, HOT, THROTTLING.
std::string forecast_for(double celsius);

/// Turns a stream of events into incidents. Pure and in order, so the same
/// log always gives the same incidents. Incidents can grow (a second burst of
/// talkback distress lengthens the first), so the same id may come back with
/// a later end frame; callers keep the newest.
class IncidentTagger {
public:
    explicit IncidentTagger(int fps = 60, int budget_cents = 42) : fps_(fps), budget_cents_(budget_cents) {}
    std::vector<Incident> feed(const LedgerEvent& e, const std::string& date);
    void reset();

private:
    std::int64_t secs(double s) const { return std::int64_t(s * fps_); }
    int fps_, budget_cents_;
    struct Open {
        std::int64_t frame;
        std::string who;
    };
    std::map<std::string, Open> cam_down_;
    struct Takes {
        std::int64_t first = 0;
        int count = 0;
        std::string character;
        std::optional<Incident> inc;
    };
    std::map<std::string, Takes> takes_;
    std::optional<Incident> distress_;
    std::int64_t spent_cents_ = 0;
    bool overrun_ = false;
};

class Ledger {
public:
    struct Options {
        std::string archive; ///< <archive>/<date>/events.jsonl and <archive>/karen_ledger.db
        int fps = 60;        ///< 30 or 60
        /// The wall clock, in ms since 1970 (tests set it; empty = the real one).
        std::function<std::int64_t()> now_ms;
        int budget_cents = 42; ///< Karen.exe's show budget
        double warn_c = 85;    ///< a hardware warning at or above this temperature
        double warn_load = 0.9; ///< or at this load per CPU
    };

    Ledger();
    ~Ledger();
    Ledger(const Ledger&) = delete;
    Ledger& operator=(const Ledger&) = delete;

    /// Opens the database and catches up on today's event log.
    bool open(Options o, std::string* error = nullptr);
    bool is_open() const;
    int fps() const { return opt_.fps; }

    std::string date() const;          ///< the broadcast date now, YYYY-MM-DD local
    std::int64_t frame_now() const;    ///< frames since local midnight
    std::string events_path(const std::string& date) const;

    /// Writes an event. frame < 0 means now. Events the ledger reacts to
    /// (THROW_TO_WEATHER) add their own events after it.
    bool log(const std::string& type, const json::Value& data, const std::string& who, std::int64_t frame = -1,
             std::string* error = nullptr, LedgerEvent* out = nullptr);

    /// Books an ad with no lock and no checks, then looks for the slots it
    /// overlaps in the same break; each one is logged as a SLOT_COLLISION.
    bool book_ad(AdSlot slot, const std::string& who, std::vector<std::int64_t>* collides_with,
                 std::string* error = nullptr);
    std::vector<AdSlot> ads(const std::string& air_date);

    /// Clocks a worker in, even if they are on shift somewhere else already;
    /// that is logged as DUPLICATE_PRESENCE with the other shifts.
    bool clock_in(const std::string& worker, const std::string& location, const std::string& who,
                  std::int64_t* shift_id, std::vector<Shift>* also_on, std::string* error = nullptr);
    bool clock_out(std::int64_t shift_id, const std::string& who, std::string* error = nullptr);
    std::vector<Shift> shifts(bool active_only);

    /// Reads what was added to today's events.jsonl since the last read (by
    /// the ledger or anyone else) and tags it. Returns how many lines.
    int tail();
    /// Tags a whole day's log again from the start.
    int retag(const std::string& date);
    std::vector<Incident> incidents(const std::string& date, const std::string& tag = "");
    std::optional<Incident> incident(const std::string& id);
    bool set_incident(const std::string& id, const std::string& status, const std::string& spinoff,
                      std::string* error = nullptr);

    /// The newest sensor reading. Logs HARDWARE_WARNING when it runs hot or
    /// busy (at most once a minute).
    void telemetry(const Telemetry& t);
    Telemetry last_telemetry() const;
    /// The weather card's fields from the newest reading.
    json::Value weather() const;

    struct Counts {
        std::int64_t events = 0, incidents = 0, ads = 0, active_shifts = 0, collisions = 0, duplicates = 0;
    };
    Counts counts();

private:
    bool log_locked(const std::string& type, const json::Value& data, const std::string& who, std::int64_t frame,
                    std::string* error, LedgerEvent* out);
    int tail_locked();
    void save_incident_locked(const Incident& i);
    std::int64_t now_ms() const;
    std::string date_of_ms(std::int64_t ms) const;
    std::string utc_of_ms(std::int64_t ms) const;
    bool exec(const char* sql, std::string* error);

    mutable std::mutex mu_;
    Options opt_;
    sqlite3* db_ = nullptr;
    IncidentTagger tagger_;
    std::string tail_date_;
    std::uint64_t tail_offset_ = 0;
    std::string tail_partial_;
    std::int64_t events_today_ = 0, collisions_today_ = 0, duplicates_today_ = 0;
    Telemetry last_{};
    std::int64_t last_warning_ms_ = -1;
    std::string reacting_; ///< stops an event's reaction from reacting again
};

/// Reads the host's sensors on its own thread every interval and hands them
/// to the ledger (5 s for karend). Stops when destroyed.
class TelemetryPoller {
public:
    explicit TelemetryPoller(Ledger& ledger, int interval_ms = 5000, std::string sys = "/sys",
                             std::string proc = "/proc", std::string nvidia_smi = "/usr/bin/nvidia-smi");
    ~TelemetryPoller();
    TelemetryPoller(const TelemetryPoller&) = delete;
    TelemetryPoller& operator=(const TelemetryPoller&) = delete;
    std::uint64_t reads() const;

private:
    Ledger& ledger_;
    mutable std::mutex mu_;
    std::condition_variable cv_;
    bool stop_ = false;
    std::uint64_t reads_ = 0;
    std::thread th_;
};

} // namespace playplay::show
