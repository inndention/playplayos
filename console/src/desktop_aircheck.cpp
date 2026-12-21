// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The aircheck in the desktop: its line in System health and the
// aircheck.* actions (status, save a clip, change its settings).
#include "playplay/console/desktop.hpp"

#include "desktop_parts.hpp"

#include "playplay/console/io.hpp"

#include <cstdio>
#include <ctime>

namespace playplay::console {

using R = ActionResult;

namespace {

ActionParam P(std::string name, std::string type, std::string help, bool required = false,
              std::vector<std::string> choices = {}) {
    return ActionParam{std::move(name), std::move(type), std::move(help), required, std::move(choices)};
}

AircheckConfig aircheck_config(const ConsoleSettings& s) {
    AircheckConfig c;
    c.on = s.aircheck;
    c.keep_h = s.aircheck_keep_h;
    c.segment_s = s.aircheck_segment_s;
    c.max_gb = s.aircheck_max_gb;
    c.min_free_gb = s.aircheck_min_free_gb;
    c.kbps = s.aircheck_kbps;
    return c;
}

std::string span_text(std::int64_t s) {
    if (s < 60)
        return std::to_string(std::max<std::int64_t>(s, 0)) + " s";
    const std::int64_t h = s / 3600, m = s / 60 % 60;
    if (h == 0)
        return std::to_string(m) + " min";
    return std::to_string(h) + " h " + std::to_string(m) + " min";
}

std::string gb_text(std::uint64_t bytes) {
    char b[32];
    std::snprintf(b, sizeof b, "%.1f GB", double(bytes) / 1e9);
    return b;
}

std::string local_text(std::int64_t t) {
    const std::time_t tt = static_cast<std::time_t>(t);
    std::tm tm{};
    localtime_r(&tt, &tm);
    char b[32];
    std::strftime(b, sizeof b, "%Y-%m-%d %H:%M", &tm);
    return b;
}

/// "YYYY-MM-DD HH:MM" or "HH:MM" (the last time that clock read it) in
/// local time, to Unix seconds.
bool parse_local(const std::string& v, std::int64_t now, std::int64_t* out) {
    int y = 0, mo = 0, d = 0, h = 0, mi = 0;
    char tail = 0;
    std::tm tm{};
    if (std::sscanf(v.c_str(), "%4d-%2d-%2d %2d:%2d%c", &y, &mo, &d, &h, &mi, &tail) == 5) {
        tm.tm_year = y - 1900;
        tm.tm_mon = mo - 1;
        tm.tm_mday = d;
    } else if (std::sscanf(v.c_str(), "%2d:%2d%c", &h, &mi, &tail) == 2) {
        const std::time_t tt = static_cast<std::time_t>(now);
        localtime_r(&tt, &tm);
    } else {
        return false;
    }
    if (mo < 0 || mo > 12 || d < 0 || d > 31 || h < 0 || h > 23 || mi < 0 || mi > 59)
        return false;
    tm.tm_hour = h;
    tm.tm_min = mi;
    tm.tm_sec = 0;
    tm.tm_isdst = -1;
    std::int64_t t = static_cast<std::int64_t>(std::mktime(&tm));
    if (t < 0)
        return false;
    if (y == 0 && t > now) // a clock time still to come today means yesterday
        t -= 86400;
    *out = t;
    return true;
}

} // namespace

void Desktop::start_aircheck() {
    if (!io_)
        return;
    std::string err;
    if (!io_->set_aircheck(aircheck_config(set_), &err) && set_.aircheck)
        alert("warning", "The aircheck isn't recording: " + err, "aircheck");
    next_aircheck_ms_ = 0;
}

void Desktop::aircheck_tick(std::int64_t now_ms) {
    if (now_ms < next_aircheck_ms_)
        return;
    next_aircheck_ms_ = now_ms + 5'000;
    if (!io_) {
        aircheck_line_ = "off";
        return;
    }
    const IoHub::AircheckStatus st = io_->aircheck();
    if (!st.on) {
        aircheck_line_ = "off";
        return;
    }
    if (st.state != "recording") {
        aircheck_line_ = st.state;
        return;
    }
    std::string line = "recording";
    if (st.pieces)
        line += ", last " + span_text(st.to - st.from) + " kept (" + gb_text(st.bytes) + ", " +
                gb_text(st.disk_free) + " free)";
    if (!st.saving.empty())
        line += ", saving " + st.saving;
    aircheck_line_ = line;
}

void Desktop::register_aircheck_actions() {
    Actions& A = *act_;
    A.add({"aircheck.status",
           "The aircheck, a rolling recording of everything that went to air: whether it's recording, the "
           "stretch of time it holds, how much disk it uses, and its settings.",
           Risk::Read, {}},
          [this](const json::Value&) {
              json::Value o = json::Value::object();
              if (!io_) {
                  o["on"] = false;
                  o["state"] = std::string("off");
                  return R::done(std::move(o));
              }
              const IoHub::AircheckStatus st = io_->aircheck();
              o["on"] = st.on;
              o["state"] = st.state;
              o["pieces"] = std::int64_t(st.pieces);
              if (st.pieces) {
                  o["from"] = local_text(st.from);
                  o["to"] = local_text(st.to);
                  o["kept"] = span_text(st.to - st.from);
              }
              o["bytes"] = std::int64_t(st.bytes);
              o["disk_free_bytes"] = std::int64_t(st.disk_free);
              if (!st.saving.empty())
                  o["saving"] = st.saving;
              json::Value set = json::Value::object();
              set["keep_h"] = std::int64_t(st.cfg.keep_h);
              set["segment_s"] = std::int64_t(st.cfg.segment_s);
              set["max_gb"] = st.cfg.max_gb;
              set["min_free_gb"] = st.cfg.min_free_gb;
              set["kbps"] = std::int64_t(st.cfg.kbps);
              o["settings"] = std::move(set);
              return R::done(std::move(o));
          });
    A.add({"aircheck.save",
           "Save a stretch of the aircheck as one file in Recordings: the last N minutes, or from one local "
           "time to another (\"YYYY-MM-DD HH:MM\", or \"HH:MM\" for the last time the clock read it). It saves "
           "whole pieces, so the clip may start and end up to a minute wide. An alert says when it's ready.",
           Risk::Change,
           {P("minutes", "integer", "the last N minutes (1-720)"),
            P("from", "string", "start, local time"),
            P("to", "string", "end, local time (default now)")}},
          [this](const json::Value& a) {
              if (!io_)
                  return R::fail("the aircheck isn't running in this console");
              const std::int64_t now = static_cast<std::int64_t>(std::time(nullptr));
              std::int64_t from = 0, to = now;
              if (a.find("minutes")) {
                  const std::int64_t m = a["minutes"].as_int(-1);
                  if (m < 1 || m > 720)
                      return R::fail("minutes is 1 to 720");
                  from = now - m * 60;
              } else if (a.find("from")) {
                  if (!parse_local(a["from"].str(), now, &from))
                      return R::fail("give from as YYYY-MM-DD HH:MM or HH:MM");
                  if (a.find("to") && !parse_local(a["to"].str(), now, &to))
                      return R::fail("give to as YYYY-MM-DD HH:MM or HH:MM");
                  if (to <= from)
                      return R::fail("the end is before the start");
                  if (to - from > 12 * 3600)
                      return R::fail("a clip is 12 hours at most");
              } else {
                  return R::fail("give minutes, or from (and to)");
              }
              std::string name, err;
              if (!io_->save_aircheck(from, to, &name, &err))
                  return R::fail(err);
              json::Value o = json::Value::object();
              o["file"] = name;
              o["from"] = local_text(from);
              o["to"] = local_text(to);
              return R::done(std::move(o));
          });
    A.add({"aircheck.set",
           "Change the aircheck: turn it on or off, how many hours it keeps, its size limit, how much disk it "
           "leaves free, and its bit rate. Turning it off, or keeping less, deletes older recordings, so this "
           "counts as removing. Saved for next time.",
           Risk::Remove,
           {P("on", "boolean", "recording on or off"),
            P("keep_h", "integer", "hours kept (1-2160)"),
            P("max_gb", "number", "the most disk it may use, in GB (0.1-100000)"),
            P("min_free_gb", "number", "disk it always leaves free, in GB (0-1000)"),
            P("kbps", "integer", "H.264 bit rate when no output sets one (500-50000)")}},
          [this](const json::Value& a) {
              ConsoleSettings s = set_;
              if (a.find("on"))
                  s.aircheck = a["on"].as_bool();
              if (a.find("keep_h")) {
                  const std::int64_t v = a["keep_h"].as_int(-1);
                  if (v < 1 || v > 2160)
                      return R::fail("keep_h is 1 to 2160");
                  s.aircheck_keep_h = int(v);
              }
              if (a.find("kbps")) {
                  const std::int64_t v = a["kbps"].as_int(-1);
                  if (v < 500 || v > 50000)
                      return R::fail("kbps is 500 to 50000");
                  s.aircheck_kbps = int(v);
              }
              if (a.find("max_gb")) {
                  const double v = a["max_gb"].as_number(-1);
                  if (v < 0.1 || v > 100000)
                      return R::fail("max_gb is 0.1 to 100000");
                  s.aircheck_max_gb = v;
              }
              if (a.find("min_free_gb")) {
                  const double v = a["min_free_gb"].as_number(-1);
                  if (v < 0 || v > 1000)
                      return R::fail("min_free_gb is 0 to 1000");
                  s.aircheck_min_free_gb = v;
              }
              std::string err;
              if (!cfg_.state_dir.empty() && !s.save(cfg_.state_dir + "/console.conf", &err))
                  return R::fail("couldn't save the settings: " + err);
              set_ = s;
              if (io_ && !io_->set_aircheck(aircheck_config(set_), &err) && set_.aircheck)
                  return R::fail("saved, but the aircheck isn't recording: " + err);
              next_aircheck_ms_ = 0;
              return R::done();
          });
}

} // namespace playplay::console
