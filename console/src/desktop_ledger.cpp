// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The station ledger on the console (docs/nhtv.md, phase 3): karend's event
// log, ad traffic, shifts and incidents as ledger.* actions, so the
// operator, the command line, the /control page and (later) the show's
// agents all write to the same ledger. A poller reads the box's sensors
// every 5 seconds; Gary's THROW_TO_WEATHER puts them on the weather card.
#include "playplay/console/desktop.hpp"

#include "desktop_parts.hpp"
#include "playplay/show/ledger.hpp"

#include <cmath>
#include <string>

namespace playplay::console {

using R = ActionResult;

namespace {

ActionParam P(std::string name, std::string type, std::string help, bool required = false,
              std::vector<std::string> choices = {}) {
    return ActionParam{std::move(name), std::move(type), std::move(help), required, std::move(choices)};
}

bool good_date(const std::string& d) {
    if (d.size() != 10 || d[4] != '-' || d[7] != '-')
        return false;
    for (std::size_t i = 0; i < d.size(); ++i)
        if (i != 4 && i != 7 && (d[i] < '0' || d[i] > '9'))
            return false;
    return true;
}

json::Value ad_json(const show::AdSlot& a, int fps) {
    json::Value o = json::Value::object();
    o["slot_id"] = a.slot_id;
    o["air_date"] = a.air_date;
    o["break_number"] = a.break_number;
    o["position"] = a.position;
    o["sponsor_name"] = a.sponsor;
    o["sales_rep"] = a.sales_rep;
    o["contract_verified"] = a.verified;
    if (a.start_frame >= 0) {
        o["start_frame"] = a.start_frame;
        o["seconds"] = double(a.duration_frames) / fps;
    }
    o["booked_by"] = a.booked_by;
    return o;
}

json::Value shift_json(const show::Shift& s) {
    json::Value o = json::Value::object();
    o["shift_id"] = s.shift_id;
    o["worker_id"] = s.worker;
    o["location"] = s.location;
    o["clock_in_utc"] = s.in_utc;
    o["clock_out_utc"] = s.out_utc.empty() ? json::Value() : json::Value(s.out_utc);
    return o;
}

std::vector<std::string> tag_choices() {
    std::vector<std::string> v;
    for (const char* t : show::kIncidentTags)
        v.emplace_back(t);
    return v;
}

} // namespace

void Desktop::ledger_setup() {
    const std::string archive = show_archive();
    if (archive.empty()) {
        ledger_error_ = "this console has no show archive folder";
        return;
    }
    auto l = std::make_unique<show::Ledger>();
    show::Ledger::Options o;
    o.archive = archive;
    o.fps = 60;
    if (!l->open(o, &ledger_error_))
        return;
    ledger_ = std::move(l);
    if (cfg_.show_sensors != "off") {
        const std::string root = cfg_.show_sensors;
        ledger_poll_ = std::make_unique<show::TelemetryPoller>(
            *ledger_, 5000, root.empty() ? "/sys" : root + "/sys", root.empty() ? "/proc" : root + "/proc",
            root.empty() ? "/usr/bin/nvidia-smi" : "");
    }
}

void Desktop::ledger_tick(std::int64_t now_ms) {
    if (!ledger_ || now_ms - ledger_tick_ms_ < 1000)
        return;
    ledger_tick_ms_ = now_ms;
    // Picks up lines anyone else added to the event log, and says when the
    // tagger has found something.
    const auto c = ledger_->counts();
    if (ledger_incidents_seen_ >= 0 && c.incidents > ledger_incidents_seen_) {
        const auto list = ledger_->incidents(ledger_->date());
        if (!list.empty())
            alert("info", "Station ledger: " + list.back().summary, "show");
    }
    ledger_incidents_seen_ = c.incidents;
}

json::Value Desktop::ledger_json() {
    json::Value o = json::Value::object();
    o["open"] = ledger_ != nullptr;
    if (!ledger_) {
        o["error"] = ledger_error_;
        return o;
    }
    const std::string d = ledger_->date();
    o["date"] = d;
    o["fps"] = ledger_->fps();
    o["frame_now"] = ledger_->frame_now();
    o["events_file"] = ledger_->events_path(d);
    o["database"] = show_archive() + "/karen_ledger.db";
    const auto c = ledger_->counts();
    json::Value t = json::Value::object();
    t["events"] = c.events;
    t["incidents"] = c.incidents;
    t["ads"] = c.ads;
    t["slot_collisions"] = c.collisions;
    t["duplicate_presence"] = c.duplicates;
    t["active_shifts"] = c.active_shifts;
    o["today"] = std::move(t);
    o["weather"] = ledger_->weather();
    o["sensors"] = ledger_poll_ != nullptr;
    return o;
}

void Desktop::register_ledger_actions() {
    Actions& A = *act_;
    auto need = [this]() -> std::optional<R> {
        if (ledger_)
            return std::nullopt;
        return R::fail("the station ledger isn't open: " + ledger_error_);
    };
    A.add({"ledger.status",
           "The station ledger (karend): today's date and frame (frames count from local midnight at 60 a "
           "second, the clock the ISO stems use), how many events, incidents, ads, slot collisions, duplicate "
           "shifts and open shifts there are today, and the box's temperatures as the weather card shows them.",
           Risk::Read,
           {},
           false},
          [this](const json::Value&) { return R::done(ledger_json()); });
    A.add({"ledger.event",
           "Writes a broadcast event to today's events.jsonl, keyed by frame_index (now, or the frame given). The "
           "incident tagger reads it at once: CAM_DROPOUT and CAM_RESTORE with data.cam (camera 3 down is "
           "CAM_3_ABANDONED), CALLER_HANGUP (data.caller), TALKBACK (data.speaker, data.level_db or "
           "data.distress), TAKE (data.line_id, data.character; a second take is SECOND_TAKE_REQUEST), "
           "BUDGET_SPEND (data.cents, data.item; past 42 cents is BUDGET_OVERRUN), SHOW_END. THROW_TO_WEATHER "
           "puts the box's real temperatures on the weather card.",
           Risk::Change,
           {P("type", "string", "capital letters, digits and _, like CAM_DROPOUT", true),
            P("data", "object", "the event's details"),
            P("frame", "integer", "the frame it happened on (default: now)")},
           false},
          [this, need](const json::Value& a) {
              if (auto r = need())
                  return *r;
              const std::string who = act_->caller();
              show::LedgerEvent e;
              std::string err;
              if (!ledger_->log(a["type"].str(), a["data"], who, a["frame"].is_number() ? a["frame"].as_int() : -1,
                                &err, &e))
                  return R::fail(err);
              if (e.type == "THROW_TO_WEATHER" && (!show_override_ || Actions::trusted(who))) {
                  // A weather graphic on the CG channel with these fields
                  // shows the box's real temperatures.
                  const json::Value w = ledger_->weather();
                  auto num = [](const json::Value& v) {
                      return v.is_number() ? std::to_string(std::lround(v.as_number())) : std::string("--");
                  };
                  out_.push_back({Op::CgField, 0, "cpu_c", num(w["cpu_c"])});
                  out_.push_back({Op::CgField, 0, "gpu_c", num(w["gpu_c"])});
                  out_.push_back({Op::CgField, 0, "forecast", w["forecast"].str()});
              }
              return R::done(show::event_to_json(e));
          });
    A.add({"ledger.ad.book",
           "Books an ad in a commercial break. There is no lock and no check first, so the sales team can "
           "double-book; any ad it overlaps in the same break is logged as a SLOT_COLLISION and becomes an "
           "incident with the overlapping frames. Without start_frame, ads collide when they share a position.",
           Risk::Change,
           {P("break_number", "integer", "the break, from 1", true), P("sponsor_name", "string", "", true),
            P("sales_rep", "string", "who sold it: Artie, Lena, Nia or Rosie", true),
            P("air_date", "string", "YYYY-MM-DD (default: today)"),
            P("position", "integer", "its place in the break (default 1)"),
            P("start_frame", "integer", "the frame it airs on, counted from midnight of air_date at 60 a second"),
            P("seconds", "number", "how long it runs (default 30)"),
            P("contract_verified", "boolean", "")},
           false},
          [this, need](const json::Value& a) {
              if (auto r = need())
                  return *r;
              show::AdSlot s;
              s.air_date = a["air_date"].str();
              if (!s.air_date.empty() && !good_date(s.air_date))
                  return R::fail("air_date is YYYY-MM-DD");
              s.break_number = int(a["break_number"].as_int());
              s.sponsor = a["sponsor_name"].str().substr(0, 120);
              s.sales_rep = a["sales_rep"].str().substr(0, 60);
              s.position = int(std::max<std::int64_t>(1, a["position"].as_int(1)));
              s.start_frame = a["start_frame"].is_number() ? std::max<std::int64_t>(0, a["start_frame"].as_int()) : -1;
              const double secs = a["seconds"].as_number(30);
              if (!std::isfinite(secs) || secs <= 0 || secs > 600)
                  return R::fail("an ad runs from a moment to 10 minutes");
              s.duration_frames = std::int64_t(std::llround(secs * ledger_->fps()));
              s.verified = a["contract_verified"].as_bool();
              std::vector<std::int64_t> hit;
              std::string err;
              if (!ledger_->book_ad(s, act_->caller(), &hit, &err))
                  return R::fail(err);
              json::Value o = json::Value::object();
              const auto list = ledger_->ads(s.air_date.empty() ? ledger_->date() : s.air_date);
              if (!list.empty())
                  o["slot"] = ad_json(list.back(), ledger_->fps());
              for (const auto& x : list)
                  if (x.slot_id > o["slot"]["slot_id"].as_int())
                      o["slot"] = ad_json(x, ledger_->fps());
              json::Value c = json::Value::array();
              for (std::int64_t id : hit)
                  c.push(json::Value(id));
              o["collides_with"] = std::move(c);
              return R::done(std::move(o));
          });
    A.add({"ledger.ads", "The ad traffic for a day, by break and position.", Risk::Read,
           {P("air_date", "string", "YYYY-MM-DD (default: today)")}, false},
          [this, need](const json::Value& a) {
              if (auto r = need())
                  return *r;
              std::string d = a["air_date"].str();
              if (d.empty())
                  d = ledger_->date();
              if (!good_date(d))
                  return R::fail("air_date is YYYY-MM-DD");
              json::Value l = json::Value::array();
              for (const auto& x : ledger_->ads(d))
                  l.push(ad_json(x, ledger_->fps()));
              return R::done(std::move(l));
          });
    A.add({"ledger.shift.in",
           "Clocks a worker in at a location. Nothing stops a worker being clocked in twice; a second open shift "
           "is logged as DUPLICATE_PRESENCE.",
           Risk::Change,
           {P("worker_id", "string", "like intern_17", true),
            P("location", "string", "like STUDIO_BOOTH or DOWN_THE_DIAL_RADIO", true)},
           false},
          [this, need](const json::Value& a) {
              if (auto r = need())
                  return *r;
              std::int64_t id = 0;
              std::vector<show::Shift> also;
              std::string err;
              if (!ledger_->clock_in(a["worker_id"].str().substr(0, 60), a["location"].str().substr(0, 60),
                                     act_->caller(), &id, &also, &err))
                  return R::fail(err);
              json::Value o = json::Value::object();
              o["shift_id"] = id;
              json::Value l = json::Value::array();
              for (const auto& s : also)
                  l.push(shift_json(s));
              o["also_on_shift"] = std::move(l);
              return R::done(std::move(o));
          });
    A.add({"ledger.shift.out", "Clocks a shift out.", Risk::Change,
           {P("shift_id", "integer", "", true)}, false},
          [this, need](const json::Value& a) {
              if (auto r = need())
                  return *r;
              std::string err;
              if (!ledger_->clock_out(a["shift_id"].as_int(), act_->caller(), &err))
                  return R::fail(err);
              return R::done();
          });
    A.add({"ledger.shifts", "The open shifts, or with all=true the last 200 shifts.", Risk::Read,
           {P("all", "boolean", "")}, false},
          [this, need](const json::Value& a) {
              if (auto r = need())
                  return *r;
              json::Value l = json::Value::array();
              for (const auto& s : ledger_->shifts(!a["all"].as_bool()))
                  l.push(shift_json(s));
              return R::done(std::move(l));
          });
    A.add({"ledger.incidents",
           "The incidents the tagger found on a day (the same list GET /incidents/today gives), each with its "
           "exact [start_frame, end_frame] clip window and the same window in seconds from midnight.",
           Risk::Read,
           {P("date", "string", "YYYY-MM-DD (default: today)"), P("tag", "string", "only this tag", false,
                                                                  tag_choices())},
           false},
          [this, need](const json::Value& a) {
              if (auto r = need())
                  return *r;
              std::string d = a["date"].str();
              if (d.empty())
                  d = ledger_->date();
              if (!good_date(d))
                  return R::fail("date is YYYY-MM-DD");
              json::Value o = json::Value::object();
              o["date"] = d;
              o["fps"] = ledger_->fps();
              json::Value l = json::Value::array();
              for (const auto& i : ledger_->incidents(d, a["tag"].str()))
                  l.push(show::incident_to_json(i, ledger_->fps()));
              o["incidents"] = std::move(l);
              return R::done(std::move(o));
          });
    A.add({"ledger.incident.set", "Marks an incident (its status, and the spin-off show it went to).",
           Risk::Change,
           {P("incident_id", "string", "", true), P("status", "string", "like PENDING, CLIPPED, AIRED, SKIPPED"),
            P("spinoff", "string", "the spin-off show, like the_morning_after_show")},
           false},
          [this, need](const json::Value& a) {
              if (auto r = need())
                  return *r;
              std::string err;
              if (!ledger_->set_incident(a["incident_id"].str(), a["status"].str().substr(0, 40),
                                         a["spinoff"].str().substr(0, 80), &err))
                  return R::fail(err);
              return R::done();
          });
    A.add({"ledger.retag", "Reads a day's event log again from the start and tags its incidents again.",
           Risk::Change, {P("date", "string", "YYYY-MM-DD", true)}, false},
          [this, need](const json::Value& a) {
              if (auto r = need())
                  return *r;
              const std::string d = a["date"].str();
              if (!good_date(d))
                  return R::fail("date is YYYY-MM-DD");
              json::Value o = json::Value::object();
              o["events"] = ledger_->retag(d);
              return R::done(std::move(o));
          });
}

} // namespace playplay::console
