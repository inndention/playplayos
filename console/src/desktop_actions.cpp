// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Every desktop function as an action. Each one does what the matching
// button or box does, so a script, an outside agent over MCP, the built-in
// assistant or an automation can run the console the way an operator does.
// What goes out (program, keys, casts) only ever changes through Commands,
// exactly as a click would.
#include "desktop_parts.hpp"
#include "files.hpp"
#include "spot_lab.hpp"
#include "star_edit.hpp"

#include <sys/statvfs.h>
#include <sys/utsname.h>
#include <unistd.h>

#include <algorithm>
#include <filesystem>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <sstream>

namespace playplay::console {

using namespace desk;

namespace {

struct AppId {
    App app;
    const char* id;
};
constexpr AppId kAppIds[] = {
    {App::Multiviewer, "multiviewer"},
    {App::Switcher, "switcher"},
    {App::Graphics, "graphics"},
    {App::BrowserInputs, "browser_inputs"},
    {App::WebPage, "web_page"},
    {App::Health, "health"},
    {App::Cast, "cast"},
    {App::Grid, "grid"},
    {App::HourLog, "hour_log"},
    {App::Recipes, "recipes"},
    {App::StarEdit, "star_edit"},
    {App::SpotLab, "spot_lab"},
    {App::Files, "files"},
    {App::Assistant, "assistant"},
    {App::Automations, "automations"},
    {App::Settings, "settings"},
    {App::IO, "io"},
    {App::CG, "cg"},
    {App::OnAir, "onair"},
};
static_assert(sizeof kAppIds / sizeof kAppIds[0] == kAppCount, "every app needs an id");

std::vector<std::string> app_ids() {
    std::vector<std::string> out;
    for (const auto& a : kAppIds)
        out.push_back(a.id);
    return out;
}
std::optional<App> app_of(const std::string& id) {
    for (const auto& a : kAppIds)
        if (id == a.id)
            return a.app;
    return std::nullopt;
}
const char* id_of(App app) {
    for (const auto& a : kAppIds)
        if (a.app == app)
            return a.id;
    return "";
}

const std::vector<std::string>& day_names() {
    static const std::vector<std::string> d = {"monday", "tuesday",  "wednesday", "thursday",
                                               "friday", "saturday", "sunday"};
    return d;
}
int day_of(const json::Value& a) {
    const auto& d = day_names();
    return int(std::find(d.begin(), d.end(), a["day"].str()) - d.begin());
}

std::string date_text(sched::Date d) {
    char b[24];
    std::snprintf(b, sizeof b, "%04d-%02d-%02d", d.year, d.month, d.day);
    return b;
}
std::optional<sched::Date> parse_date(const std::string& s) {
    sched::Date d;
    if (std::sscanf(s.c_str(), "%d-%d-%d", &d.year, &d.month, &d.day) != 3 || d.month < 1 || d.month > 12 ||
        d.day < 1 || d.day > 31)
        return std::nullopt;
    return d;
}

std::string first_line(const char* path) {
    std::ifstream f(path);
    std::string s;
    std::getline(f, s);
    return s;
}

json::Value file_row(const detail::FileRow& r) {
    json::Value o = json::Value::object();
    o["name"] = r.name;
    o["path"] = r.path;
    o["folder"] = r.dir;
    o["size"] = std::int64_t(r.size);
    o["modified_ms"] = r.mtime_ms;
    o["kind"] = r.kind;
    return o;
}

ActionParam P(std::string name, std::string type, std::string help, bool required = false,
              std::vector<std::string> choices = {}) {
    return ActionParam{std::move(name), std::move(type), std::move(help), required, std::move(choices)};
}

const std::vector<std::string> kCategories = {"program", "promo", "ad", "psa", "music", "id"};

} // namespace

void Desktop::register_actions() {
    Actions& A = *act_;
    using R = ActionResult;
    auto push = [this](Op op, std::uint32_t value = 0, std::string t = {}, std::string t2 = {}) {
        out_.push_back({op, value, std::move(t), std::move(t2)});
    };
    auto source_index = [this](const json::Value& args, std::uint32_t& out) -> std::string {
        const json::Value& s = args["source"];
        if (s.is_number()) {
            const std::int64_t i = s.as_int(-1);
            if (i < 0 || std::size_t(i) >= st_.sources.size())
                return "no source " + std::to_string(i) + " (there are " + std::to_string(st_.sources.size()) + ")";
            out = std::uint32_t(i);
            return {};
        }
        const std::string name = s.str();
        for (std::size_t i = 0; i < st_.sources.size(); ++i)
            if (st_.sources[i] == name) {
                out = std::uint32_t(i);
                return {};
            }
        return "no source called " + name + "; console.state lists them";
    };
    const ActionParam src = P("source", "any", "source name, or its number in console.state (0 = first)", true);
    const ActionParam app = P("app", "string", "which window", true, app_ids());

    // --- the console as a whole -------------------------------------------------
    A.add({"console.state",
           "What is on air now: sources, program, preview, lower third, crawl, browser input, casting, format and "
           "timing.",
           Risk::Read, {}},
          [this](const json::Value&) {
              const State& s = st_;
              json::Value o = json::Value::object();
              json::Value list = json::Value::array();
              for (const auto& n : s.sources)
                  list.push(n);
              o["sources"] = std::move(list);
              auto name = [&](std::uint32_t i) { return i < s.sources.size() ? s.sources[i] : std::string(); };
              o["program"] = name(s.program);
              o["program_index"] = int(s.program);
              o["preview"] = name(s.preview);
              o["preview_index"] = int(s.preview);
              o["in_transition"] = s.in_transition;
              o["lower_third"] = s.lower_third;
              o["lower_third_name"] = s.l3_name;
              o["lower_third_title"] = s.l3_title;
              o["crawl"] = s.crawl;
              o["crawl_text"] = s.crawl_text;
              o["format"] = s.format;
              o["browser"] = s.browser;
              o["browser_url"] = s.browser_url;
              o["selftest"] = s.selftest;
              o["frames"] = std::int64_t(s.frames);
              o["late_frames"] = std::int64_t(s.late);
              o["tick_us"] = s.tick_us;
              o["cast"] = s.cast;
              return R::done(std::move(o));
          });
    A.add({"console.windows", "The open windows, bottom to top, and which one is in front.", Risk::Read, {}},
          [this](const json::Value&) {
              json::Value out = json::Value::array();
              for (const auto& w : windows()) {
                  json::Value o = json::Value::object();
                  o["app"] = id_of(w.app);
                  o["title"] = app_name(w.app);
                  o["minimized"] = w.minimized;
                  o["maximized"] = w.maximized;
                  o["focused"] = w.focused;
                  out.push(std::move(o));
              }
              return R::done(std::move(out));
          });
    A.add({"window.open", "Open a window (or bring it to the front).", Risk::Change, {app}},
          [this](const json::Value& a) {
              open(*app_of(a["app"].str()));
              return R::done();
          });
    A.add({"window.close", "Close a window.", Risk::Change, {app}}, [this](const json::Value& a) {
        close(*app_of(a["app"].str()));
        return R::done();
    });
    A.add({"window.minimize", "Minimise a window to the taskbar.", Risk::Change, {app}},
          [this](const json::Value& a) {
              minimize(*app_of(a["app"].str()));
              return R::done();
          });
    A.add({"console.log", "The last calls made through the command layer: who, what, and whether they worked.",
           Risk::Read, {}},
          [this](const json::Value&) {
              json::Value out = json::Value::array();
              for (const auto& l : act_->log()) {
                  json::Value o = json::Value::object();
                  o["at_ms"] = l.at_ms;
                  o["who"] = l.who;
                  o["action"] = l.name;
                  o["ok"] = l.ok;
                  if (!l.error.empty())
                      o["error"] = l.error;
                  out.push(std::move(o));
              }
              return R::done(std::move(out));
          });
    A.add({"console.events", "Events after a sequence number (0 = all kept): alerts, finished actions, ingests.",
           Risk::Read, {P("after", "integer", "sequence number to start after")}},
          [this](const json::Value& a) {
              json::Value out = json::Value::array();
              const auto after = std::uint64_t(std::max<std::int64_t>(0, a["after"].as_int(0)));
              for (const auto& e : act_->events_since(after)) {
                  json::Value o = json::Value::object();
                  o["seq"] = std::int64_t(e.seq);
                  o["name"] = e.name;
                  o["data"] = e.data;
                  o["at_ms"] = e.at_ms;
                  out.push(std::move(o));
              }
              return R::done(std::move(out));
          });
    A.add({"system.info", "This box: name, kernel, uptime, load, CPU, GPU and memory use (percent, -1 unknown) "
                          "and free disk space.", Risk::Read, {}},
          [this](const json::Value&) {
              json::Value o = json::Value::object();
              o["cpu_pct"] = std::int64_t(load_->cpu());
              o["gpu_pct"] = std::int64_t(load_->gpu());
              o["mem_pct"] = std::int64_t(load_->mem());
              utsname u{};
              if (uname(&u) == 0) {
                  o["host"] = std::string(u.nodename);
                  o["kernel"] = std::string(u.sysname) + " " + u.release;
              }
              o["cpus"] = std::int64_t(sysconf(_SC_NPROCESSORS_ONLN));
              o["load"] = first_line("/proc/loadavg");
              double up = 0;
              std::sscanf(first_line("/proc/uptime").c_str(), "%lf", &up);
              o["uptime_s"] = std::int64_t(up);
              std::ifstream mi("/proc/meminfo");
              std::string key, unit;
              std::int64_t kb = 0;
              while (mi >> key >> kb >> unit) {
                  if (key == "MemTotal:")
                      o["memory_total_mb"] = kb / 1024;
                  else if (key == "MemAvailable:")
                      o["memory_free_mb"] = kb / 1024;
              }
              json::Value disks = json::Value::array();
              for (const char* p : {"/", "/var/lib/playplay", "/home"}) {
                  struct statvfs sv{};
                  if (statvfs(p, &sv) != 0)
                      continue;
                  json::Value d = json::Value::object();
                  d["path"] = p;
                  d["size_gb"] = double(sv.f_blocks) * double(sv.f_frsize) / 1e9;
                  d["free_gb"] = double(sv.f_bavail) * double(sv.f_frsize) / 1e9;
                  disks.push(std::move(d));
              }
              o["disks"] = std::move(disks);
              return R::done(std::move(o));
          });

    // --- alerts -------------------------------------------------------------------
    A.add({"alert.list", "The alerts in the tray, oldest first.", Risk::Read, {}}, [this](const json::Value&) {
        json::Value out = json::Value::array();
        for (const auto& a : alerts_) {
            json::Value o = json::Value::object();
            o["at_ms"] = a.at_ms;
            o["level"] = a.level;
            o["text"] = a.text;
            o["from"] = a.from;
            out.push(std::move(o));
        }
        return R::done(std::move(out));
    });
    A.add({"alert.raise", "Put an alert in the tray for the operator.", Risk::Change,
           {P("text", "string", "what to tell them", true),
            P("level", "string", "", false, {"info", "warning", "error"})}},
          [this](const json::Value& a) {
              const std::string text = a["text"].str().substr(0, 300);
              if (text.empty())
                  return R::fail("say what the alert is");
              alert(a["level"].str("info"), text, "action");
              return R::done();
          });
    A.add({"alert.clear", "Clear the tray's alerts.", Risk::Change, {}}, [this](const json::Value&) {
        clear_alerts();
        return R::done();
    });

    // --- the switcher and keyers (on air) ------------------------------------------
    A.add({"switcher.preview", "Put a source on preview (not on air yet).", Risk::Change, {src}},
          [push, source_index](const json::Value& a) {
              std::uint32_t i = 0;
              if (std::string e = source_index(a, i); !e.empty())
                  return R::fail(e);
              push(Op::Preview, i);
              return R::done();
          });
    A.add({"switcher.take", "Put a source straight on air with a cut.", Risk::OnAir, {src}},
          [push, source_index](const json::Value& a) {
              std::uint32_t i = 0;
              if (std::string e = source_index(a, i); !e.empty())
                  return R::fail(e);
              push(Op::Preview, i);
              push(Op::Cut);
              return R::done();
          });
    A.add({"switcher.transition", "Take preview to air with a cut, a dissolve (auto) or a wipe.", Risk::OnAir,
           {P("kind", "string", "", true, {"cut", "auto", "wipe"})}},
          [push](const json::Value& a) {
              const std::string k = a["kind"].str();
              push(k == "cut" ? Op::Cut : k == "auto" ? Op::Auto : Op::Wipe);
              return R::done();
          });
    A.add({"graphics.lower_third",
           "Set the lower third's text and/or put it up or take it down. New text while it is up changes on air.",
           Risk::OnAir,
           {P("name", "string", "the top line"), P("title", "string", "the second line"),
            P("show", "boolean", "true = up, false = down; leave out to keep it as it is")}},
          [this, push](const json::Value& a) {
              if (a.find("name") || a.find("title")) {
                  const std::string n = a.find("name") ? a["name"].str() : st_.l3_name;
                  const std::string t = a.find("title") ? a["title"].str() : st_.l3_title;
                  push(Op::SetLowerThird, 0, n.substr(0, 200), t.substr(0, 200));
                  fields_[L3Name] = n;
                  fields_[L3Title] = t;
              }
              if (a["show"].is_bool()) {
                  const bool now = want_l3_ ? *want_l3_ : st_.lower_third;
                  if (a["show"].as_bool() != now) {
                      push(Op::LowerThird);
                      want_l3_ = a["show"].as_bool();
                  }
              }
              return R::done();
          });
    A.add({"graphics.crawl", "Set the crawl's text and/or turn it on or off.", Risk::OnAir,
           {P("text", "string", "what scrolls"), P("show", "boolean", "true = on, false = off; leave out to keep")}},
          [this, push](const json::Value& a) {
              if (a.find("text")) {
                  const std::string t = a["text"].str().substr(0, 2000);
                  if (t.empty())
                      return R::fail("the crawl text is empty");
                  push(Op::SetCrawl, 0, t + "  \xE2\x80\xA2  ");
                  fields_[CrawlText] = t;
              }
              if (a["show"].is_bool()) {
                  const bool now = want_crawl_ ? *want_crawl_ : st_.crawl;
                  if (a["show"].as_bool() != now) {
                      push(Op::Crawl);
                      want_crawl_ = a["show"].as_bool();
                  }
              }
              return R::done();
          });
    A.add({"browser_input.load", "Load a web page into the browser input (a source that may be on air).",
           Risk::OnAir, {P("url", "string", "an http:// or https:// address", true)}},
          [this, push](const json::Value& a) {
              const std::string url = a["url"].str();
              if (url.rfind("http://", 0) != 0 && url.rfind("https://", 0) != 0)
                  return R::fail("give an http:// or https:// address");
              fields_[BrowserUrl] = url;
              push(Op::BrowserUrl, 0, url);
              return R::done();
          });
    A.add({"browser_input.reload", "Reload the browser input's page.", Risk::OnAir, {}},
          [push](const json::Value&) {
              push(Op::BrowserReload);
              return R::done();
          });

    // --- casting --------------------------------------------------------------------
    A.add({"cast.screens", "Screens found on the network and whether program is being sent to each.", Risk::Read, {}},
          [this](const json::Value&) {
              json::Value out = json::Value::array();
              for (const auto& c : st_.screens) {
                  json::Value o = json::Value::object();
                  o["id"] = c.id;
                  o["name"] = c.name;
                  o["kind"] = c.kind;
                  o["model"] = c.model;
                  o["state"] = c.state;
                  o["casting"] = c.casting;
                  out.push(std::move(o));
              }
              return R::done(std::move(out));
          });
    A.add({"cast.scan", "Look for screens on the network now.", Risk::Change, {}}, [push](const json::Value&) {
        push(Op::CastScan);
        return R::done();
    });
    A.add({"cast.start", "Send program to a screen (cast.screens gives the ids).", Risk::OnAir,
           {P("id", "string", "screen id", true)}},
          [push](const json::Value& a) {
              push(Op::CastStart, 0, a["id"].str());
              return R::done();
          });
    A.add({"cast.stop", "Stop sending to a screen.", Risk::OnAir, {P("id", "string", "screen id", true)}},
          [push](const json::Value& a) {
              push(Op::CastStop, 0, a["id"].str());
              return R::done();
          });

    // --- the schedule ----------------------------------------------------------------
    A.add({"schedule.week", "The week grid: which recipe each hour of each day uses.", Risk::Read, {}},
          [this](const json::Value&) {
              json::Value o = json::Value::object();
              o["monday"] = date_text(sc_->monday);
              o["file"] = sc_->path;
              o["unsaved"] = sc_->unsaved;
              json::Value days = json::Value::object();
              for (int d = 0; d < 7; ++d) {
                  json::Value hours = json::Value::array();
                  for (int h = 0; h < 24; ++h)
                      hours.push(sc_->s.grid.week[std::size_t(d)][std::size_t(h)]);
                  days[day_names()[std::size_t(d)]] = std::move(hours);
              }
              o["days"] = std::move(days);
              return R::done(std::move(o));
          });
    A.add({"schedule.hour", "What is planned in one hour of the shown week, item by item.", Risk::Read,
           {P("day", "string", "", true, day_names()), P("hour", "integer", "0 to 23", true)}},
          [this](const json::Value& a) {
              const int h = int(a["hour"].as_int(-1));
              if (h < 0 || h > 23)
                  return R::fail("hour is 0 to 23");
              const sched::Hour* hr = sc_->at(day_of(a), h);
              if (!hr)
                  return R::fail("nothing planned there");
              json::Value o = json::Value::object();
              o["date"] = date_text(hr->date);
              o["hour"] = hr->hour;
              o["recipe"] = hr->recipe;
              o["filled_ms"] = std::int64_t(hr->filled);
              o["gap_ms"] = std::int64_t(hr->gap);
              json::Value items = json::Value::array();
              for (const auto& it : hr->items) {
                  json::Value x = json::Value::object();
                  x["start_ms"] = std::int64_t(it.start);
                  x["length_ms"] = std::int64_t(it.length);
                  if (it.asset) {
                      x["id"] = it.asset->id;
                      x["title"] = it.asset->title;
                      x["category"] = it.asset->category;
                  }
                  items.push(std::move(x));
              }
              o["items"] = std::move(items);
              json::Value warn = json::Value::array();
              for (const auto& w : hr->warnings)
                  warn.push(w);
              o["warnings"] = std::move(warn);
              return R::done(std::move(o));
          });
    A.add({"schedule.set_hour", "Give an hour of the week grid a recipe (an empty recipe clears it).", Risk::Change,
           {P("day", "string", "", true, day_names()), P("hour", "integer", "0 to 23", true),
            P("recipe", "string", "a name from schedule.recipes", true)}},
          [this](const json::Value& a) {
              const int h = int(a["hour"].as_int(-1));
              const std::string r = a["recipe"].str();
              if (h < 0 || h > 23)
                  return R::fail("hour is 0 to 23");
              if (!r.empty() && !sc_->s.recipe(r))
                  return R::fail("no recipe called " + r);
              sc_->s.grid.week[std::size_t(day_of(a))][std::size_t(h)] = r;
              sc_->changed();
              return R::done();
          });
    A.add({"schedule.fill", "Fill every empty hour of the week with a recipe.", Risk::Change,
           {P("recipe", "string", "", true)}},
          [this](const json::Value& a) {
              const std::string r = a["recipe"].str();
              if (!sc_->s.recipe(r))
                  return R::fail("no recipe called " + r);
              sc_->s.grid.autofill(r);
              sc_->changed();
              return R::done();
          });
    A.add({"schedule.show_week", "Show the week holding a date (YYYY-MM-DD), or this week.", Risk::Change,
           {P("date", "string", "YYYY-MM-DD; leave out for this week")}},
          [this](const json::Value& a) {
              sched::Date d = sc_->today;
              if (a.find("date")) {
                  auto p = parse_date(a["date"].str());
                  if (!p)
                      return R::fail("the date should look like 2026-12-31");
                  d = *p;
              }
              sc_->monday = sched::civil_from_days(sched::days_from_civil(d) - sched::weekday(d));
              sc_->dirty = true;
              return R::done(json::Value(date_text(sc_->monday)));
          });
    A.add({"schedule.recipes", "The hour recipes and their parts.", Risk::Read, {}}, [this](const json::Value&) {
        json::Value out = json::Value::array();
        for (const auto& [name, r] : sc_->s.recipes) {
            json::Value o = json::Value::object();
            o["name"] = name;
            o["title"] = r.title;
            o["turns"] = r.cycles;
            o["fill"] = r.fill;
            json::Value parts = json::Value::array();
            for (const auto& p : r.parts) {
                json::Value x = json::Value::object();
                x["kind"] = p.kind == sched::PartKind::Category ? "category"
                            : p.kind == sched::PartKind::Folder ? "folder"
                                                                : "asset";
                x["value"] = p.value;
                x["count"] = p.count;
                parts.push(std::move(x));
            }
            o["parts"] = std::move(parts);
            out.push(std::move(o));
        }
        return R::done(std::move(out));
    });
    A.add({"schedule.library", "The media library the schedule plans from (up to 500 items).", Risk::Read,
           {P("category", "string", "only this category")}},
          [this](const json::Value& a) {
              const std::string cat = a["category"].str();
              json::Value o = json::Value::object();
              json::Value cats = json::Value::array();
              for (const auto& c : sc_->s.library.categories())
                  cats.push(c);
              o["categories"] = std::move(cats);
              json::Value items = json::Value::array();
              std::size_t n = 0;
              for (const auto& x : sc_->s.library.assets()) {
                  if (!cat.empty() && x.category != cat)
                      continue;
                  if (++n > 500)
                      break;
                  json::Value i = json::Value::object();
                  i["id"] = x.id;
                  i["title"] = x.title;
                  i["category"] = x.category;
                  i["length_ms"] = std::int64_t(x.length);
                  items.push(std::move(i));
              }
              o["items"] = std::move(items);
              o["total"] = std::int64_t(sc_->s.library.assets().size());
              return R::done(std::move(o));
          });
    A.add({"schedule.save", "Save the schedule to its file.", Risk::Change, {}}, [this](const json::Value&) {
        std::string err;
        if (!save_schedule(&err))
            return R::fail(err);
        return R::done();
    });

    // --- Star Edit --------------------------------------------------------------------
    A.add({"edit.status", "Star Edit: the project, its media, tracks and clips, markers, the playhead and the last message.",
           Risk::Read, {}},
          [this](const json::Value&) {
              const auto& p = se_->editor.project();
              json::Value o = json::Value::object();
              o["title"] = p.title;
              o["file"] = se_->path;
              o["playhead_us"] = se_->playhead;
              o["duration_us"] = p.duration();
              o["status"] = se_->status;
              json::Value tracks = json::Value::array();
              for (const auto& t : p.tracks) {
                  json::Value tr = json::Value::object();
                  tr["name"] = t.name;
                  tr["mute"] = t.mute;
                  tr["locked"] = t.locked;
                  json::Value clips = json::Value::array();
                  for (const auto& c : t.clips) {
                      json::Value x = json::Value::object();
                      x["id"] = std::int64_t(c.id);
                      x["media"] = c.media;
                      x["start_us"] = c.start;
                      x["length_us"] = c.length;
                      if (c.card)
                          x["card"] = true;
                      clips.push(std::move(x));
                  }
                  tr["clips"] = std::move(clips);
                  tracks.push(std::move(tr));
              }
              o["tracks"] = std::move(tracks);
              json::Value media = json::Value::array();
              for (const auto& m : p.media) {
                  json::Value x = json::Value::object();
                  x["id"] = m.id;
                  x["name"] = m.name;
                  x["path"] = m.path;
                  x["length_us"] = m.length;
                  media.push(std::move(x));
              }
              o["media"] = std::move(media);
              json::Value markers = json::Value::array(); // review notes come in as markers (review.import)
              for (const auto& m : p.markers) {
                  json::Value x = json::Value::object();
                  x["at_us"] = m.at;
                  x["label"] = m.label;
                  markers.push(std::move(x));
              }
              o["markers"] = std::move(markers);
              return R::done(std::move(o));
          });
    A.add({"edit.open", "Open a project (.starproj) or add a media file to Star Edit.", Risk::Change,
           {P("path", "string", "a file on this box", true)}},
          [this](const json::Value& a) {
              se_->open_path(a["path"].str());
              open(App::StarEdit);
              return R::done(json::Value(se_->status));
          });
    A.add({"edit.save", "Save the Star Edit project.", Risk::Change, {}}, [this](const json::Value&) {
        return se_->save() ? R::done(json::Value(se_->status)) : R::fail(se_->status);
    });
    A.add({"edit.seek", "Move Star Edit's playhead.", Risk::Change,
           {P("us", "integer", "microseconds from the start", true)}},
          [this](const json::Value& a) {
              se_->seek(a["us"].as_int(0));
              return R::done();
          });
    A.add({"edit.do", "A Star Edit command at the playhead or on the picked clip, as its buttons do.", Risk::Change,
           {P("what", "string", "", true,
              {"split", "razor", "delete", "ripple_delete", "undo", "redo", "add_title", "add_lower_third", "marker",
               "play", "stop", "add_picked_media", "fade_in", "fade_out", "dissolve", "dip", "wipe", "cut"})}},
          [this](const json::Value& a) {
              detail::StarEdit& E = *se_;
              const std::string w = a["what"].str();
              if (w == "split") E.split();
              else if (w == "razor") E.razor();
              else if (w == "delete") E.remove(false);
              else if (w == "ripple_delete") E.remove(true);
              else if (w == "undo") E.undo();
              else if (w == "redo") E.redo();
              else if (w == "add_title") E.add_card(false, {});
              else if (w == "add_lower_third") E.add_card(true, {});
              else if (w == "marker") E.toggle_marker();
              else if (w == "play") E.play(1);
              else if (w == "stop") E.play(0);
              else if (w == "add_picked_media") E.add_picked_media();
              else if (w == "fade_in") E.toggle_fade(true);
              else if (w == "fade_out") E.toggle_fade(false);
              else if (w == "dissolve") E.set_transition(edit::TransitionKind::Dissolve);
              else if (w == "dip") E.set_transition(edit::TransitionKind::Dip);
              else if (w == "wipe") E.set_transition(edit::TransitionKind::Wipe);
              else if (w == "cut") E.set_transition(edit::TransitionKind::Cut);
              return R::done(json::Value(E.status));
          });
    A.add({"edit.pick_clip", "Pick a clip in Star Edit by id (edit.status lists them).", Risk::Change,
           {P("id", "integer", "", true)}},
          [this](const json::Value& a) {
              int t = 0;
              const auto id = std::uint64_t(a["id"].as_int(0));
              if (!se_->editor.project().find(id, &t))
                  return R::fail("no clip " + std::to_string(id));
              se_->selected = id;
              se_->track = t;
              return R::done();
          });
    A.add({"edit.scene",
           "Change the picked clip's scene in PlayPlay Studio and re-render it in place (the clip must come from a "
           "studio render). Saves the project first; the re-render runs in the background and the project reopens "
           "when it is done, with every trim kept. Changes: relight 0-1 (0 night, 1 day), regrade "
           "warmer|cooler|punchy|flat|mono, push, pull, pan left|right, fx fire|sparks|embers|smoke|rain|snow|"
           "lightning|glow [x y w h], nofx, retime SECONDS, speed X, swap OLD_ASSET NEW_ASSET, undo, redo.",
           Risk::Change,
           {P("change", "string", "the change, as words: \"regrade warmer\", \"relight 0.2\", \"undo\"", true),
            P("id", "integer", "the clip; the picked clip when left out")}},
          [this](const json::Value& a) {
              if (const auto id = std::uint64_t(a["id"].as_int(0))) {
                  int t = 0;
                  if (!se_->editor.project().find(id, &t))
                      return R::fail("no clip " + std::to_string(id));
                  se_->selected = id;
                  se_->track = t;
              }
              const auto link = se_->picked_scene();
              if (!link)
                  return R::fail("that clip wasn't rendered by PlayPlay Studio");
              std::vector<std::string> words;
              std::string w;
              for (char ch : a["change"].str() + " ") {
                  if (ch == ' ') {
                      if (!w.empty())
                          words.push_back(std::move(w));
                      w.clear();
                  } else {
                      w.push_back(ch);
                  }
              }
              if (words.empty())
                  return R::fail("say what to change");
              se_->scene_change(words);
              json::Value o = json::Value::object();
              o["status"] = se_->status;
              o["shot"] = link->shot;
              o["studio"] = link->studio;
              return R::done(std::move(o));
          });
    // Precise building, for the assistant and pp: put a piece of media or a
    // card at a time on a track, and mark the part to render.
    auto track_of = [this](const json::Value& v, bool audio) -> int {
        auto lower = [](std::string x) {
            for (char& ch : x)
                ch = char(std::tolower(static_cast<unsigned char>(ch)));
            return x;
        };
        const auto& tracks = se_->editor.project().tracks;
        if (v.is_number()) {
            const auto i = v.as_int(-1);
            return i >= 0 && std::size_t(i) < tracks.size() ? int(i) : -1;
        }
        const std::string want = lower(v.str());
        for (std::size_t i = 0; i < tracks.size(); ++i)
            if (want.empty() ? (audio ? tracks[i].kind == edit::TrackKind::Music
                                      : tracks[i].kind == edit::TrackKind::Video)
                             : lower(tracks[i].name) == want)
                return int(i);
        return -1;
    };
    A.add({"edit.place",
           "Put a piece of the project's media on a Star Edit track at a time (overwriting what is there).",
           Risk::Change,
           {P("media", "string", "the media's id or name (edit.status lists them)", true),
            P("track", "any", "the track's name (V1, V2, Voice, Music, FX) or number; V1 or Music when left out"),
            P("at_us", "integer", "where on the timeline, microseconds; the playhead when left out"),
            P("length_us", "integer", "how long; all of it when left out"),
            P("insert", "boolean", "push later clips right instead of covering them")}},
          [this, track_of](const json::Value& a) {
              const auto& p = se_->editor.project();
              const std::string want = a["media"].str();
              const edit::Media* m = p.find_media(want);
              for (const auto& x : p.media) // by name, with or without its ending
                  if (!m && (x.name == want || std::filesystem::path(x.name).stem().string() == want))
                      m = &x;
              if (!m)
                  return R::fail("no media " + want + " in the project (edit.open adds a file)");
              const int t = track_of(a["track"], m->kind == edit::MediaKind::Audio);
              if (t < 0)
                  return R::fail("no such track");
              const edit::Us at = a.find("at_us") ? std::max<std::int64_t>(0, a["at_us"].as_int(0)) : se_->playhead;
              const std::string id = m->id;
              const std::uint64_t c = se_->editor.add_media(t, id, p.format.to_frame(at), a["length_us"].as_int(0),
                                                            a["insert"].as_bool() ? edit::Place::Insert
                                                                                  : edit::Place::Overwrite);
              if (!c)
                  return R::fail("that track can't take it there (locked, or the wrong kind of track)");
              se_->selected = c;
              se_->status = "Placed " + m->name;
              return R::done(json::Value(std::int64_t(c)));
          });
    A.add({"edit.card", "Put a title, lower third, colour card or caption on Star Edit's graphics track.",
           Risk::Change,
           {P("text", "string", "the main words", true), P("sub", "string", "the second line"),
            P("style", "string", "", false, {"title", "lower-third", "colour", "caption"}),
            P("colour", "string", "the background, #rrggbb"),
            P("track", "any", "the track's name or number; CG when left out"),
            P("at_us", "integer", "where; the playhead when left out"),
            P("length_us", "integer", "how long; five seconds when left out")}},
          [this, track_of](const json::Value& a) {
              const auto& p = se_->editor.project();
              edit::Card c;
              c.text = a["text"].str();
              c.sub = a["sub"].str();
              if (a.find("style"))
                  c.style = a["style"].str();
              if (const std::string col = a["colour"].str(); !col.empty()) {
                  if (col.size() != 7 || col[0] != '#' ||
                      col.find_first_not_of("0123456789abcdefABCDEF", 1) != std::string::npos)
                      return R::fail("colour is #rrggbb");
                  c.colour = std::uint32_t(std::strtoul(col.c_str() + 1, nullptr, 16));
              }
              int t = -1;
              if (a.find("track"))
                  t = track_of(a["track"], false);
              else
                  for (std::size_t i = 0; i < p.tracks.size() && t < 0; ++i)
                      if (p.tracks[i].kind == edit::TrackKind::Overlay)
                          t = int(i);
              if (t < 0 || edit::is_audio(p.tracks[std::size_t(t)].kind))
                  return R::fail("no picture track like that");
              const edit::Us at = a.find("at_us") ? std::max<std::int64_t>(0, a["at_us"].as_int(0)) : se_->playhead;
              const edit::Us len = a["length_us"].as_int(5 * edit::kSecond);
              if (len <= 0)
                  return R::fail("length_us must be more than 0");
              const std::uint64_t id = se_->editor.add_card(t, c, p.format.to_frame(at), len);
              if (!id)
                  return R::fail("something is already on that track there");
              se_->selected = id;
              se_->status = "Card added";
              return R::done(json::Value(std::int64_t(id)));
          });
    A.add({"edit.in_out", "Mark the part of Star Edit's timeline to render (-1 clears a mark).", Risk::Change,
           {P("in_us", "integer", "", true), P("out_us", "integer", "", true)}},
          [this](const json::Value& a) {
              const auto in = a["in_us"].as_int(-1), out = a["out_us"].as_int(-1);
              if (in >= 0 && out >= 0 && out <= in)
                  return R::fail("out must come after in");
              se_->editor.set_in_out(in, out);
              return R::done();
          });
    A.add({"edit.ask", "Give Star Edit's own model a job on the project (it plans and makes the edit).",
           Risk::Change, {P("text", "string", "what to do", true)}},
          [this](const json::Value& a) {
              se_->ask(a["text"].str());
              return R::done(json::Value(se_->status));
          });

    // --- Spot Lab -----------------------------------------------------------------------
    A.add({"spot.status", "Spot Lab: the spot's brief and where each stage stands.", Risk::Read, {}},
          [this](const json::Value&) {
              const spot::Job& j = sl_->job();
              json::Value o = json::Value::object();
              o["folder"] = j.folder();
              o["brief"] = spot::to_json(j.brief());
              json::Value st = json::Value::array();
              for (int i = 0; i < spot::kStageCount; ++i) {
                  const auto info = j.info(spot::Stage(i));
                  json::Value x = json::Value::object();
                  x["stage"] = spot::to_string(spot::Stage(i));
                  x["state"] = spot::to_string(info.state);
                  x["note"] = info.note;
                  st.push(std::move(x));
              }
              o["stages"] = std::move(st);
              o["status"] = sl_->status;
              o["busy"] = sl_->busy();
              json::Value saved = json::Value::array();
              for (const auto& s : sl_->saved())
                  saved.push(s);
              o["saved"] = std::move(saved);
              return R::done(std::move(o));
          });
    A.add({"spot.brief", "Change the spot's brief. Fields left out stay as they are.", Risk::Change,
           {P("name", "string", "the business, show or cause"), P("headline", "string", ""),
            P("points", "array", "selling points, each a string"), P("action", "string", "call to action"),
            P("contact", "string", "phone, web address or place"), P("seconds", "integer", "15, 30, 60 ..."),
            P("kind", "string", "ad, promo, psa ..."), P("mood", "string", ""),
            P("writer", "string", "", false, {"rules", "model"})}},
          [this](const json::Value& a) {
              json::Value b = spot::to_json(sl_->job().brief());
              for (const auto& [k, v] : a.members())
                  b[k] = v;
              if (!sl_->edit_brief(spot::brief_from_json(b)))
                  return R::fail(sl_->status);
              spot_fields();
              return R::done(json::Value(sl_->status));
          });
    A.add({"spot.run", "Make the spot: one stage, or every stage that isn't done.", Risk::Change,
           {P("stage", "string", "leave out for all", false,
              {"material", "script", "voice", "music", "look", "finish", "review", "airing"})}},
          [this](const json::Value& a) {
              if (sl_->busy())
                  return R::fail("Spot Lab is still working");
              if (!a.find("stage")) {
                  sl_->run();
                  return R::done(json::Value(sl_->status));
              }
              for (int i = 0; i < spot::kStageCount; ++i) {
                  std::string n = spot::to_string(spot::Stage(i));
                  for (char& c : n)
                      c = char(std::tolower(static_cast<unsigned char>(c)));
                  if (n == a["stage"].str()) {
                      sl_->run(spot::Stage(i));
                      return R::done(json::Value(sl_->status));
                  }
              }
              return R::fail("no stage called " + a["stage"].str());
          });
    A.add({"spot.approve", "Approve the finished spot.", Risk::Change, {}}, [this](const json::Value&) {
        sl_->approve();
        return R::done(json::Value(sl_->status));
    });
    A.add({"spot.schedule", "Put the approved spot in the library so the schedule can play it.", Risk::Change, {}},
          [this](const json::Value&) {
              if (!sl_->air(sc_->s))
                  return R::fail(sl_->status);
              sc_->changed();
              return R::done(json::Value(sl_->status));
          });
    A.add({"spot.new", "Start a new spot.", Risk::Change, {}}, [this](const json::Value&) {
        sl_->new_spot();
        spot_fields();
        return R::done();
    });

    // --- files and the mesh ------------------------------------------------------------
    A.add({"files.list", "List a folder on this box (or the one the Files window shows), as the window sorts it.",
           Risk::Read, {P("path", "string", "a folder; leave out for the one shown")}},
          [this](const json::Value& a) {
              if (a.find("path")) {
                  fm_->go_path(a["path"].str());
                  files_top_ = 0;
                  fm_->wait();
              }
              json::Value o = json::Value::object();
              o["place"] = fm_->place().name;
              o["folder"] = fm_->dir();
              json::Value rows = json::Value::array();
              std::size_t n = 0;
              for (std::size_t i : fm_->shown()) {
                  if (++n > 500)
                      break;
                  rows.push(file_row(fm_->rows()[i]));
              }
              o["files"] = std::move(rows);
              o["status"] = fm_->status;
              return R::done(std::move(o));
          });
    A.add({"files.pick", "Pick files in the shown folder by name (what ingest and send work on).", Risk::Change,
           {P("names", "array", "file names in the shown folder", true)}},
          [this](const json::Value& a) {
              fm_->picked.clear();
              int n = 0;
              for (const auto& nm : a["names"].items())
                  for (const auto& r : fm_->rows())
                      if (r.name == nm.str()) {
                          fm_->toggle_pick(r.path);
                          ++n;
                      }
              return n ? R::done(json::Value(n)) : R::fail("none of those names are in the shown folder");
          });
    A.add({"files.ingest", "Copy the picked files into the media folder and add them to the library.", Risk::Change,
           {P("category", "string", "what they are", true, kCategories)}},
          [this](const json::Value& a) {
              if (fm_->picked_rows().empty())
                  return R::fail("pick files first (files.pick)");
              fm_->ingest(a["category"].str());
              return R::done(json::Value(fm_->status));
          });
    A.add({"files.new_folder", "Make a folder in the shown folder.", Risk::Change, {P("name", "string", "", true)}},
          [this](const json::Value& a) {
              return fm_->new_folder(a["name"].str()) ? R::done() : R::fail(fm_->status);
          });
    A.add({"files.rename", "Rename a file or folder in the shown folder.", Risk::Change,
           {P("name", "string", "", true), P("to", "string", "", true)}},
          [this](const json::Value& a) {
              for (const auto& r : fm_->rows())
                  if (r.name == a["name"].str())
                      return fm_->rename(r.path, a["to"].str()) ? R::done() : R::fail(fm_->status);
              return R::fail("no " + a["name"].str() + " in the shown folder");
          });
    A.add({"files.trash", "Move a file or folder in the shown folder to the trash folder (nothing is deleted).",
           Risk::Remove, {P("name", "string", "", true)}},
          [this](const json::Value& a) {
              for (const auto& r : fm_->rows())
                  if (r.name == a["name"].str())
                      return fm_->to_trash(r.path) ? R::done(json::Value(fm_->status)) : R::fail(fm_->status);
              return R::fail("no " + a["name"].str() + " in the shown folder");
          });
    A.add({"files.watch", "Watch the drop folder and ingest new video and sound as they arrive.", Risk::Change,
           {P("on", "boolean", "", true), P("category", "string", "", false, kCategories)}},
          [this](const json::Value& a) {
              fm_->auto_ingest = a["on"].as_bool();
              if (a.find("category"))
                  fm_->watch_category = a["category"].str();
              return R::done(json::Value(fm_->watch_dir()));
          });
    A.add({"files.transfers", "Copies, sends and ingests: running and finished.", Risk::Read, {}},
          [this](const json::Value&) {
              json::Value out = json::Value::array();
              for (const auto& t : fm_->transfers()) {
                  json::Value o = json::Value::object();
                  o["what"] = t.what;
                  o["done"] = std::int64_t(t.done);
                  o["total"] = std::int64_t(t.total);
                  using S = detail::Transfer::State;
                  o["state"] = t.state == S::Done      ? "done"
                               : t.state == S::Failed  ? "failed"
                               : t.state == S::Running ? "running"
                                                       : "waiting";
                  o["note"] = t.note;
                  out.push(std::move(o));
              }
              return R::done(std::move(out));
          });
    A.add({"mesh.nodes", "The other PlayPlay boxes on the mesh.", Risk::Read, {}}, [this](const json::Value&) {
        json::Value out = json::Value::array();
        for (const auto& p : fm_->places())
            if (p.mesh()) {
                json::Value o = json::Value::object();
                o["name"] = p.name;
                o["relay"] = p.relay;
                out.push(std::move(o));
            }
        return R::done(std::move(out));
    });
    A.add({"mesh.find", "Ask the mesh for its nodes again.", Risk::Change, {}}, [this](const json::Value&) {
        fm_->find_nodes();
        return R::done(json::Value(fm_->status));
    });
    A.add({"mesh.nearby",
           "PlayPlay boxes saying hello on this network (from the mesh service), whether or not they are nodes yet. "
           "Adding one as a node is done by the operator in Settings.",
           Risk::Read, {}},
          [this](const json::Value&) {
              refresh_settings_view();
              json::Value out = json::Value::array();
              for (const auto& n : sv_->nearby) {
                  json::Value o = json::Value::object();
                  o["name"] = n.name;
                  o["url"] = n.url;
                  o["on_mesh"] = n.on_mesh;
                  out.push(std::move(o));
              }
              return R::done(std::move(out));
          });
    A.add({"mesh.syncs",
           "The folders kept in sync from other nodes, and how each one's last pass went. Sync rules are added "
           "by the operator (Files: Keep in sync here).",
           Risk::Read, {}},
          [this](const json::Value&) {
              refresh_settings_view();
              json::Value out = json::Value::array();
              for (const auto& s : sv_->syncs)
                  out.push(s);
              if (!sv_->mesh_running)
                  return R::fail("the mesh service isn't running");
              return R::done(std::move(out));
          });
    A.add({"mesh.sync_now", "Ask the mesh service to run every sync rule now (it only copies in; it never removes).",
           Risk::Change, {}},
          [this](const json::Value&) {
              std::string note;
              mesh_sync_now(&note);
              return R::done(json::Value(note));
          });
    A.add({"files.send", "Send the picked files to another node's drop folder.", Risk::Change,
           {P("node", "string", "a node name from mesh.nodes", true)}},
          [this](const json::Value& a) {
              if (fm_->picked_rows().empty())
                  return R::fail("pick files first (files.pick)");
              for (const auto& p : fm_->places())
                  if (p.mesh() && p.name == a["node"].str()) {
                      fm_->send_to(p);
                      return R::done(json::Value(fm_->status));
                  }
              return R::fail("no node called " + a["node"].str());
          });

    // --- settings that are not secrets ---------------------------------------------------
    A.add({"settings.get",
           "The console's settings (clock, alerts, the assistant's model route). Keys and passwords never show.",
           Risk::Read, {}},
          [this](const json::Value&) {
              json::Value o = json::Value::object();
              o["clock_24h"] = set_.clock_24h;
              o["clock_seconds"] = set_.clock_seconds;
              o["clock_date"] = set_.clock_date;
              o["cpu_alert_pct"] = set_.cpu_alert_pct;
              o["disk_alert_pct"] = set_.disk_alert_pct;
              o["ai_route"] = set_.ai_route;
              o["assistant_may_change_air"] = set_.ai_on_air;
              o["assistant_may_trash"] = set_.ai_remove;
              return R::done(std::move(o));
          });
    A.add({"settings.set",
           "Change a display setting. The assistant's own permissions, keys and passwords change only in the "
           "Settings window, by the operator.",
           Risk::Change,
           {P("key", "string", "", true, {"clock_24h", "clock_seconds", "clock_date", "cpu_alert_pct", "disk_alert_pct"}),
            P("value", "any", "true/false, or a percentage", true)}},
          [this](const json::Value& a) {
              const std::string k = a["key"].str();
              const json::Value& v = a["value"];
              auto flag = [&](bool& into) {
                  if (!v.is_bool())
                      return false;
                  into = v.as_bool();
                  return true;
              };
              auto pct = [&](int& into) {
                  const std::int64_t n = v.as_int(-1);
                  if (!v.is_number() || n < 1 || n > 100)
                      return false;
                  into = int(n);
                  return true;
              };
              bool ok = false;
              if (k == "clock_24h") ok = flag(set_.clock_24h);
              else if (k == "clock_seconds") ok = flag(set_.clock_seconds);
              else if (k == "clock_date") ok = flag(set_.clock_date);
              else if (k == "cpu_alert_pct") ok = pct(set_.cpu_alert_pct);
              else if (k == "disk_alert_pct") ok = pct(set_.disk_alert_pct);
              if (!ok)
                  return R::fail("that value doesn't fit " + k);
              if (!cfg_.state_dir.empty()) {
                  std::string err;
                  if (!set_.save(cfg_.state_dir + "/console.conf", &err))
                      return R::fail(err);
              }
              return R::done();
          });
}

} // namespace playplay::console
