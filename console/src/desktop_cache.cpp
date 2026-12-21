// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The media cache in the desktop: once a minute the next 24 hours of the
// schedule tell the cache which files to have on this box; a file that will
// air within half an hour and isn't ready raises an alert in the tray, once
// per file. System health shows the summary, and cache.status gives the
// whole list to the assistant, pp and the HTTP API.
//
// Files on other mesh nodes (mesh://NODE/path) come straight from that node
// with the mesh's own token, read from the mesh config each time and never
// shown anywhere.
#include "playplay/console/desktop.hpp"

#include "desktop_parts.hpp"

#include "playplay/core/tiers.hpp"
#include "playplay/mesh/mesh.hpp"

#include <ctime>

namespace playplay::console {

namespace {

sched::Date local_today(std::int64_t* seconds_into_day) {
    const std::time_t t = std::time(nullptr);
    std::tm tm{};
    localtime_r(&t, &tm);
    *seconds_into_day = tm.tm_hour * 3600 + tm.tm_min * 60 + tm.tm_sec;
    return {tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday};
}

std::string hhmm(std::int64_t station_s) {
    const std::int64_t day = ((station_s % 86400) + 86400) % 86400;
    char b[8];
    std::snprintf(b, sizeof b, "%02d:%02d", int(day / 3600), int(day / 60 % 60));
    return b;
}

} // namespace

void Desktop::cache_setup() {
    if (cfg_.media_cache == "off")
        return;
    const std::string dir = !cfg_.media_cache.empty() ? cfg_.media_cache
                            : !cfg_.state_dir.empty() ? cfg_.state_dir + "/media-cache"
                                                      : std::string();
    if (dir.empty())
        return;
    sched::CacheOptions o;
    o.dir = dir;
    const std::string mesh_conf = cfg_.mesh_config.empty() ? "/var/lib/playplay/mesh.conf" : cfg_.mesh_config;
    auto fetch = [mesh_conf](const std::string& file, const std::string& dest,
                             const sched::MediaCache::Progress& progress, std::string* error) {
        // mesh://NODE/the/path/as/the/node/names/it
        const std::string rest = file.substr(7);
        const std::size_t slash = rest.find('/');
        if (slash == std::string::npos || slash == 0) {
            *error = "a mesh file needs a node name and a path";
            return false;
        }
        const std::string node = rest.substr(0, slash), remote = rest.substr(slash);
        std::string why;
        const auto cfg = mesh::load_config(mesh_conf, &why);
        if (!cfg) {
            *error = "the mesh isn't set up on this box";
            return false;
        }
        for (const auto& n : cfg->nodes)
            if (n.name == node)
                return mesh::pull(n.url, cfg->token, remote, dest, progress, error);
        *error = "the mesh config doesn't name a node called " + node;
        return false;
    };
    cache_ = std::make_unique<sched::MediaCache>(std::move(o), std::move(fetch));
    cache_->start([] { core::set_thread_tier(core::Tier::Background); });
}

void Desktop::cache_tick(std::int64_t now_ms) {
    if (!cache_)
        return;
    std::int64_t into_day = 0;
    const sched::Date today = local_today(&into_day);
    const std::int64_t now = sched::station_seconds(today, 0) + into_day;
    if (now_ms >= next_cache_ms_ || sc_->version != cache_version_) {
        next_cache_ms_ = now_ms + 60'000;
        cache_version_ = sc_->version;
        // Two weeks from this week's Monday: the same picks the grid shows,
        // and enough to see past Sunday night.
        sched::Rotation rot;
        const sched::Date monday =
            sched::civil_from_days(sched::days_from_civil(today) - sched::weekday(today));
        // The demo schedule (no schedule file) never airs, so it needs nothing.
        if (cfg_.schedule_path.empty())
            cache_->want({});
        else
            cache_->want(sched::upcoming(sched::plan_days(sc_->s, rot, monday, 14), now, 24 * 3600));
    }
    if (now_ms < next_cache_report_ms_)
        return;
    next_cache_report_ms_ = now_ms + 1'000;
    cache_report_ = cache_->report(now);
    std::set<std::string> still;
    for (const auto& e : cache_report_.entries) {
        if (!e.alert)
            continue;
        // Once per file and kind of problem: a copy that then fails alerts again.
        const std::string key = e.id + (e.state == sched::CacheState::Missing  ? "|missing"
                                        : e.state == sched::CacheState::Failed ? "|failed"
                                                                               : "|late");
        still.insert(key);
        if (cache_alerted_.count(key))
            continue;
        const std::string name = e.title.empty() ? e.id : e.title;
        std::string why;
        switch (e.state) {
        case sched::CacheState::Missing: why = "can't air: " + e.note; break;
        case sched::CacheState::Failed: why = "couldn't be copied to this box: " + e.note; break;
        default: why = "isn't on this box yet"; break;
        }
        alert("warning", name + " airs at " + hhmm(e.air_at) + " and " + why, "media");
    }
    cache_alerted_ = std::move(still); // ready again: a later problem alerts again
}

void Desktop::register_cache_actions() {
    Actions& A = *act_;
    A.add({"cache.status",
           "The media cache: every file the schedule airs in the next 24 hours, soonest first, and whether it's "
           "ready on this box, copying, waiting, missing or failed.",
           Risk::Read, {}},
          [this](const json::Value&) {
              json::Value o = json::Value::object();
              o["enabled"] = cache_ != nullptr;
              const sched::CacheReport& r = cache_report_;
              o["summary"] = cache_ ? r.summary() : std::string("off");
              o["used_bytes"] = std::int64_t(r.used);
              o["quota_bytes"] = std::int64_t(r.quota);
              json::Value items = json::Value::array();
              for (const auto& e : r.entries) {
                  json::Value i = json::Value::object();
                  i["id"] = e.id;
                  i["title"] = e.title;
                  i["airs_at"] = hhmm(e.air_at);
                  i["state"] = sched::cache_state_name(e.state);
                  i["in_place"] = e.in_place;
                  if (e.total)
                      i["percent"] = std::int64_t(e.done * 100 / e.total);
                  if (!e.note.empty())
                      i["note"] = e.note;
                  i["alert"] = e.alert;
                  items.push(std::move(i));
              }
              o["items"] = std::move(items);
              return ActionResult::done(std::move(o));
          });
}

} // namespace playplay::console
