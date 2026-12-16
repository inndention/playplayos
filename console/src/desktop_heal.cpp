// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Self-healing in the console: the healer's alerts, its line in System
// health, the standby engine's line, and the heal.* actions.
#include "playplay/console/desktop.hpp"

#include "desktop_parts.hpp"

#include <cstdio>

namespace playplay::console {

using R = ActionResult;

namespace {

ActionParam P(std::string name, std::string type, std::string help, bool required = false,
              std::vector<std::string> choices = {}) {
    return ActionParam{std::move(name), std::move(type), std::move(help), required, std::move(choices)};
}

std::int64_t mono_ms() { return core::monotonic_ns() / 1'000'000; }

HealConfig heal_config(const ConsoleSettings& s) {
    HealConfig c;
    c.on = s.heal;
    c.nosignal_s = s.heal_nosignal_s;
    c.black_s = s.heal_black_s;
    c.freeze_s = s.heal_freeze_s;
    c.recover_s = s.heal_recover_s;
    c.text = s.heal_text;
    return c;
}

} // namespace

void Desktop::attach_heal(Healer* h, core::AirLink* link) {
    heal_ = h;
    air_ = link;
    if (heal_)
        heal_->configure(heal_config(set_));
}

void Desktop::heal_tick() {
    if (!heal_)
        return;
    for (const HealEvent& e : heal_->take_events())
        alert(e.filler ? "error" : "info", e.text, "heal");
}

std::string Desktop::heal_summary() const {
    return heal_ ? heal_->status(mono_ms()).summary : "off";
}

std::string Desktop::standby_summary() const {
    if (!air_ || !air_->ok())
        return "not linked";
    const std::int64_t now = core::monotonic_ns();
    if (!air_->standby_alive(now))
        return "not running";
    const std::uint64_t n = air_->standby_takeovers();
    std::string s = air_->hold_outputs(now) ? "sending filler, handing back" : "ready";
    if (n)
        s += ", took over " + std::to_string(n) + (n == 1 ? " time" : " times");
    return s;
}

void Desktop::register_heal_actions() {
    Actions& A = *act_;
    A.add({"heal.status",
           "Self-healing: whether filler is on air in program's place and why, what is being watched, its "
           "settings, and the standby engine that covers the outputs if the console stops.",
           Risk::Read, {}},
          [this](const json::Value&) {
              json::Value o = json::Value::object();
              o["enabled"] = heal_ != nullptr;
              if (heal_) {
                  const HealStatus s = heal_->status(mono_ms());
                  const HealConfig& c = heal_->config();
                  o["on"] = s.on;
                  o["filler"] = s.filler;
                  o["by_hand"] = s.forced;
                  o["fault"] = std::string(heal_fault_name(s.fault));
                  o["source"] = s.source;
                  o["fault_seconds"] = std::int64_t(s.fault_s);
                  o["filler_seconds"] = std::int64_t(s.filler_s);
                  o["times_filler_went_up"] = std::int64_t(s.takes);
                  o["summary"] = s.summary;
                  json::Value set = json::Value::object();
                  set["nosignal_s"] = std::int64_t(c.nosignal_s);
                  set["black_s"] = std::int64_t(c.black_s);
                  set["freeze_s"] = std::int64_t(c.freeze_s);
                  set["recover_s"] = std::int64_t(c.recover_s);
                  set["text"] = c.text;
                  o["settings"] = std::move(set);
              }
              o["standby"] = standby_summary();
              return R::done(std::move(o));
          });
    A.add({"heal.filler",
           "Put filler on air in program's place by hand, or take it down (and let program back on air).",
           Risk::OnAir,
           {P("on", "boolean", "true = filler up, false = filler down", true)}},
          [this](const json::Value& a) {
              if (!heal_)
                  return R::fail("self-healing isn't running in this console");
              heal_->force(a["on"].as_bool(), mono_ms());
              return R::done();
          });
    A.add({"heal.set",
           "Change self-healing: turn it on or off, how many seconds of no signal, black or a frozen picture put "
           "filler up (0 = don't watch for it), how many clean seconds take it down, and the filler's line of "
           "text. Saved for next time.",
           Risk::OnAir,
           {P("on", "boolean", "self-healing on or off"),
            P("nosignal_s", "integer", "seconds of no signal (0-600; 0 = off)"),
            P("black_s", "integer", "seconds of black (0-600; 0 = off)"),
            P("freeze_s", "integer", "seconds of a frozen picture (0-3600; 0 = off)"),
            P("recover_s", "integer", "clean seconds before cutting back (1-60)"),
            P("text", "string", "the filler's line of text (up to 80 characters)")}},
          [this](const json::Value& a) {
              ConsoleSettings s = set_;
              if (a.find("on"))
                  s.heal = a["on"].as_bool();
              auto num = [&](const char* k, int lo, int hi, int& out) -> std::string {
                  if (!a.find(k))
                      return {};
                  const std::int64_t v = a[k].as_int(-1);
                  if (v < lo || v > hi)
                      return std::string(k) + " is " + std::to_string(lo) + " to " + std::to_string(hi);
                  out = int(v);
                  return {};
              };
              for (const std::string& e : {num("nosignal_s", 0, 600, s.heal_nosignal_s),
                                           num("black_s", 0, 600, s.heal_black_s),
                                           num("freeze_s", 0, 3600, s.heal_freeze_s),
                                           num("recover_s", 1, 60, s.heal_recover_s)})
                  if (!e.empty())
                      return R::fail(e);
              if (a.find("text")) {
                  const std::string t = a["text"].str();
                  if (t.size() > 80)
                      return R::fail("the filler's text is 80 characters at most");
                  for (const char ch : t)
                      if (static_cast<unsigned char>(ch) < 0x20 || ch == 0x7f)
                          return R::fail("the filler's text is one line");
                  s.heal_text = t;
              }
              std::string err;
              if (!cfg_.state_dir.empty() && !s.save(cfg_.state_dir + "/console.conf", &err))
                  return R::fail("couldn't save the settings: " + err);
              set_ = s;
              if (heal_)
                  heal_->configure(heal_config(set_));
              return R::done();
          });
}

} // namespace playplay::console
