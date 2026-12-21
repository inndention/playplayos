// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Conversations with the assistant beyond the Assistant window, and the cards
// they show.
//
// The window has its own conversation ("desk"); the pp command line starts
// others. They all run on the console thread and use the same actions, the
// same model route and the same Settings for what needs the operator's yes.
//
// After an action works, the conversation may show a card for it: an hour of
// the schedule, the week grid, transfers with their progress, a picture of
// program or preview, a CG graphic. A card holds only what it is about (an
// hour, a source, a graphic's name); what it shows is looked up when it is
// drawn, so it stays current. ui.show lets the model put one up on purpose.
// A card's buttons are made here, never by the model, and run as the
// operator, because the operator presses them.
//
// The agent.* actions are internal: only the operator and the API can call
// them, so a model or an automation can't allow its own steps.
#include "cg_edit.hpp"
#include "desktop_parts.hpp"
#include "files.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>

namespace playplay::console {

using namespace desk;

namespace {

using R = ActionResult;

ActionParam P(std::string name, std::string type, std::string help, bool required = false,
              std::vector<std::string> choices = {}) {
    return {std::move(name), std::move(type), std::move(help), required, std::move(choices)};
}

const char* const kDays[7] = {"monday", "tuesday", "wednesday", "thursday", "friday", "saturday", "sunday"};

int day_index(const std::string& d) {
    for (int i = 0; i < 7; ++i)
        if (d == kDays[i])
            return i;
    return -1;
}

std::string clock_of(std::int64_t ms) {
    const std::int64_t s = ms / 1000;
    char b[24];
    std::snprintf(b, sizeof b, "%02lld:%02lld:%02lld", static_cast<long long>(s / 3600),
                  static_cast<long long>(s / 60 % 60), static_cast<long long>(s % 60));
    return b;
}

std::string date_of(sched::Date d) {
    char b[24];
    std::snprintf(b, sizeof b, "%04d-%02d-%02d", d.year, d.month, d.day);
    return b;
}

json::Value card(const char* kind, std::string title) {
    json::Value w = json::Value::object();
    w["kind"] = kind;
    w["title"] = std::move(title);
    return w;
}

std::string title_case(std::string s) {
    if (!s.empty() && s[0] >= 'a' && s[0] <= 'z')
        s[0] = char(s[0] - 'a' + 'A');
    return s;
}

/// A session name from outside: short, plain.
bool good_session(const std::string& s) {
    if (s.empty() || s.size() > 40)
        return false;
    for (char c : s)
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_'))
            return false;
    return true;
}

json::Value line_json(const Assistant::Line& l, const json::Value& live) {
    json::Value o = json::Value::object();
    o["n"] = std::int64_t(l.n);
    o["who"] = l.who;
    o["text"] = l.text;
    if (l.widget.is_object())
        o["widget"] = live;
    return o;
}

} // namespace

// --- conversations -----------------------------------------------------------------

void Desktop::setup_chat(Assistant& a) {
    a.may_run = [this](Risk r) {
        return r == Risk::Read || r == Risk::Change || (r == Risk::OnAir && set_.ai_on_air) ||
               (r == Risk::Remove && set_.ai_remove);
    };
    a.widget_for = [this](const std::string& action, const json::Value& args, const json::Value& value) {
        return widget_for(action, args, value);
    };
    if (ai_ && &a != ai_.get())
        a.extra_prompt = ai_->extra_prompt;
}

Assistant* Desktop::chat(const std::string& session, bool make) {
    if (session.empty() || session == "desk")
        return ai_.get();
    auto it = chats_.find(session);
    if (it != chats_.end())
        return it->second.get();
    if (!make || !good_session(session))
        return nullptr;
    if (chats_.size() >= 8) {
        // Make room by letting the longest-idle one go, if it isn't working.
        auto old = chats_.end();
        for (auto i = chats_.begin(); i != chats_.end(); ++i)
            if (!i->second->busy() && (old == chats_.end() || i->second->last_active_ms() < old->second->last_active_ms()))
                old = i;
        if (old == chats_.end())
            return nullptr;
        chats_.erase(old);
    }
    auto a = std::make_unique<Assistant>(*act_, model_);
    setup_chat(*a);
    Assistant* p = a.get();
    chats_[session] = std::move(a);
    return p;
}

// --- cards ---------------------------------------------------------------------------

json::Value Desktop::widget_for(const std::string& action, const json::Value& args, const json::Value& value) {
    if (action == "ui.show")
        return value.is_object() && value["kind"].is_string() ? value : json::Value();
    if (action == "schedule.hour" || action == "schedule.set_hour") {
        const int d = day_index(args["day"].str());
        const auto h = args["hour"].as_int(-1);
        if (d < 0 || h < 0 || h > 23)
            return {};
        json::Value w = card("schedule", title_case(kDays[d]) + " " + clock_of(h * 3600000).substr(0, 5));
        w["day"] = kDays[d];
        w["hour"] = h;
        return w;
    }
    if (action == "schedule.week" || action == "schedule.fill" || action == "schedule.show_week")
        return card("week", "The week grid");
    if (action == "switcher.take" || action == "switcher.transition" || action == "graphics.lower_third" ||
        action == "graphics.crawl") {
        json::Value w = card("preview", "Program");
        w["source"] = "program";
        return w;
    }
    if (action == "switcher.preview") {
        json::Value w = card("preview", "Preview");
        w["source"] = "preview";
        return w;
    }
    if (action == "cg.generate" || action == "cg.get" || action == "cg.take_in" || action == "cg.save") {
        std::string name = args["name"].str();
        if (action == "cg.generate" || action == "cg.get")
            name = value["name"].str();
        if (name.empty() && cg_)
            name = cg_->g.name;
        json::Value w = card("graphic", "Graphic: " + name);
        w["name"] = name;
        // The graphic as it was then (the editor's may change later).
        if (action == "cg.generate" || action == "cg.get")
            w["graphic"] = value;
        else if (cg_)
            w["graphic"] = cg::to_json(cg_->g);
        return w;
    }
    if (action == "files.send" || action == "files.ingest" || action == "files.transfers" ||
        action == "mesh.sync_now")
        return card("transfers", "Transfers");
    if (action.rfind("render.", 0) == 0 && action != "render.status")
        return card("render", "Render jobs");
    return {};
}

json::Value Desktop::widget_live(const json::Value& widget) {
    json::Value w = widget;
    const std::string kind = w["kind"].str();
    if (kind == "schedule" && sc_) {
        const int d = day_index(w["day"].str());
        const auto h = w["hour"].as_int(-1);
        const sched::Hour* hr = d >= 0 && h >= 0 && h < 24 ? sc_->at(d, int(h)) : nullptr;
        json::Value rows = json::Value::array();
        if (hr) {
            w["date"] = date_of(hr->date);
            w["recipe"] = hr->recipe;
            w["gap_ms"] = std::int64_t(hr->gap);
            for (const auto& it : hr->items) {
                if (rows.size() >= 40)
                    break;
                json::Value x = json::Value::object();
                x["at"] = clock_of(std::int64_t(hr->hour) * 3600000 + std::int64_t(it.start));
                x["length"] = clock_of(std::int64_t(it.length));
                x["title"] = it.asset ? it.asset->title : std::string("(empty)");
                x["category"] = it.asset ? it.asset->category : std::string();
                rows.push(std::move(x));
            }
            json::Value warn = json::Value::array();
            for (const auto& x : hr->warnings)
                warn.push(x);
            w["warnings"] = std::move(warn);
        }
        w["rows"] = std::move(rows);
    } else if (kind == "week" && sc_) {
        w["monday"] = date_of(sc_->monday);
        json::Value days = json::Value::array();
        for (int d = 0; d < 7; ++d) {
            json::Value o = json::Value::object();
            o["day"] = kDays[d];
            json::Value hours = json::Value::array();
            for (const auto& r : sc_->s.grid.week[std::size_t(d)])
                hours.push(r);
            o["hours"] = std::move(hours);
            days.push(std::move(o));
        }
        w["days"] = std::move(days);
    } else if (kind == "preview") {
        const std::string src = w["source"].str();
        auto name_of = [&](std::size_t i) {
            return i < st_.sources.size() ? st_.sources[i] : std::string("?");
        };
        if (src == "program")
            w["showing"] = name_of(st_.program);
        else if (src == "preview")
            w["showing"] = name_of(st_.preview);
        else
            w["showing"] = src;
        w["program"] = name_of(st_.program);
        w["preview"] = name_of(st_.preview);
        w["lower_third"] = st_.lower_third;
        w["crawl"] = st_.crawl;
        w["cg"] = st_.cg_name;
        w["cg_phase"] = st_.cg_phase.empty() ? std::string("off") : st_.cg_phase;
    } else if (kind == "graphic") {
        const bool aired = !st_.cg_name.empty() && st_.cg_name == w["name"].str();
        w["phase"] = aired && !st_.cg_phase.empty() ? st_.cg_phase : std::string("off");
    } else if (kind == "transfers" && fm_) {
        const auto all = fm_->transfers();
        json::Value items = json::Value::array();
        const std::size_t first = all.size() > 6 ? all.size() - 6 : 0;
        for (std::size_t i = first; i < all.size(); ++i) {
            const auto& t = all[i];
            json::Value o = json::Value::object();
            o["what"] = t.what;
            o["done"] = std::int64_t(t.done);
            o["total"] = std::int64_t(t.total);
            using S = detail::Transfer::State;
            o["state"] = t.state == S::Done ? "done" : t.state == S::Failed ? "failed" : t.state == S::Running ? "running" : "waiting";
            o["note"] = t.note;
            items.push(std::move(o));
        }
        w["items"] = std::move(items);
    } else if (kind == "render") {
        // Filled in by the render queue when there is one.
        if (act_->has("render.jobs")) {
            const auto r = act_->call("render.jobs", json::Value::object(), "operator");
            if (r.ok)
                w["items"] = r.value;
        }
    }
    return w;
}

ActionResult Desktop::call_to_chat(const std::string& action, const json::Value& args) {
    ActionResult r = act_->call(action, args, "operator");
    if (!r.ok) {
        ai_->note("error", action + ": " + r.error);
        return r;
    }
    ai_->note("action", action + " " + json::dump(args));
    json::Value w = widget_for(action, args, r.value);
    if (w.is_object())
        ai_->note("widget", w["title"].str(), std::move(w));
    return r;
}

void Desktop::chat_press(std::uint32_t i) {
    if (i >= chat_btns_.size())
        return;
    const ChatButton b = chat_btns_[i];
    if (b.action == "window.open.hourlog") {
        // Open the hour log on the card's hour.
        const int d = day_index(b.args["day"].str());
        const auto h = b.args["hour"].as_int(-1);
        if (sc_ && d >= 0 && h >= 0 && h < 24) {
            sc_->dow = d;
            sc_->hour = int(h);
        }
        open(App::HourLog);
        return;
    }
    if (b.action == "cg.edit") {
        // Open the card's graphic in the CG editor as a new, unsaved copy.
        std::string err;
        auto g = cg::from_json(b.args, &err);
        if (!g) {
            ai_->note("error", "That graphic can't be opened: " + err);
            return;
        }
        cg_->g = std::move(*g);
        cg_->file.clear();
        cg_->sel = 0;
        cg_->changed();
        cg_->status = "Opened from the chat. Save it to keep it.";
        cg_fields();
        open(App::CG);
        return;
    }
    const ActionResult r = act_->call(b.action, b.args, "operator");
    ai_->note(r.ok ? "note" : "error", r.ok ? "You pressed " + b.label : b.label + ": " + r.error);
}

// --- actions -------------------------------------------------------------------------

void Desktop::register_agent_actions() {
    Actions& A = *act_;

    A.add({"ui.show",
           "Show the operator a card in the chat: kind schedule (needs day, hour), week, preview (source: program, "
           "preview), graphic (name from cg.list), transfers or render. Use it to show what you did or found.",
           Risk::Read,
           {P("kind", "string", "", true, {"schedule", "week", "preview", "graphic", "transfers", "render"}),
            P("day", "string", "for schedule", false, std::vector<std::string>(kDays, kDays + 7)),
            P("hour", "integer", "for schedule: 0 to 23"),
            P("source", "string", "for preview", false, {"program", "preview"}),
            P("name", "string", "for graphic: a library graphic")}},
          [this](const json::Value& a) {
              const std::string kind = a["kind"].str();
              if (kind == "schedule") {
                  const auto h = a["hour"].as_int(-1);
                  if (day_index(a["day"].str()) < 0 || h < 0 || h > 23)
                      return R::fail("a schedule card needs day and hour (0 to 23)");
                  return R::done(widget_live(widget_for("schedule.hour", a, json::Value())));
              }
              if (kind == "week")
                  return R::done(widget_live(card("week", "The week grid")));
              if (kind == "preview") {
                  const std::string src = a["source"].str().empty() ? std::string("program") : a["source"].str();
                  json::Value w = card("preview", title_case(src));
                  w["source"] = src;
                  return R::done(widget_live(std::move(w)));
              }
              if (kind == "graphic") {
                  const std::string name = a["name"].str();
                  if (name.empty())
                      return R::fail("a graphic card needs a name from cg.list");
                  auto g = cg::load(cg_->path_for(name));
                  if (!g)
                      return R::fail("no graphic called " + name + " in the library");
                  json::Value w = card("graphic", "Graphic: " + name);
                  w["name"] = g->name;
                  w["graphic"] = cg::to_json(*g);
                  return R::done(widget_live(std::move(w)));
              }
              if (kind == "transfers")
                  return R::done(widget_live(card("transfers", "Transfers")));
              return R::done(widget_live(card("render", "Render jobs")));
          });

    auto internal = [](ActionSpec s) {
        s.internal = true;
        return s;
    };
    auto session = P("session", "string", "the conversation: desk (the Assistant window) or a name of your own");

    A.add(internal({"agent.ask", "Give a conversation a job (starts it if it's new).", Risk::Change,
                    {P("text", "string", "what to do", true), session}}),
          [this](const json::Value& a) {
              const std::string s = a["session"].str();
              Assistant* c = chat(s, true);
              if (!c)
                  return R::fail(good_session(s) ? "no room for another conversation; try again soon"
                                                 : "a session name is letters, digits, - and _ (40 at most)");
              const std::string text = a["text"].str().substr(0, 8000);
              if (c->busy())
                  return R::fail("that conversation is still working (stop it, or wait)");
              if (!c->ask(text, false, s.empty() || s == "desk" ? "assistant" : "assistant:" + s))
                  return R::fail("the assistant couldn't start: is a model key set in Settings?");
              json::Value o = json::Value::object();
              o["session"] = s.empty() ? std::string("desk") : s;
              o["busy"] = c->busy();
              return R::done(std::move(o));
          });

    A.add(internal({"agent.poll", "A conversation's new lines, and whether a step waits for a yes.", Risk::Read,
                    {session, P("after", "integer", "the last line number already seen")}}),
          [this](const json::Value& a) {
              const std::string s = a["session"].str();
              Assistant* c = chat(s, false);
              if (!c)
                  return R::fail("no conversation called " + s);
              const auto after = std::uint64_t(std::max<std::int64_t>(0, a["after"].as_int(0)));
              json::Value o = json::Value::object();
              o["session"] = s.empty() ? std::string("desk") : s;
              o["busy"] = c->busy();
              if (const auto w = c->waiting()) {
                  json::Value x = json::Value::object();
                  x["action"] = w->action;
                  x["args"] = w->args;
                  if (const auto sp = act_->spec(w->action)) {
                      x["risk"] = to_string(sp->risk);
                      x["help"] = sp->help;
                  }
                  o["waiting"] = std::move(x);
              } else {
                  o["waiting"] = json::Value();
              }
              json::Value lines = json::Value::array();
              std::int64_t last = std::int64_t(after);
              for (const auto& l : c->transcript_since(after)) {
                  lines.push(line_json(l, l.widget.is_object() ? widget_live(l.widget) : json::Value()));
                  last = std::max(last, std::int64_t(l.n));
              }
              o["lines"] = std::move(lines);
              o["last"] = last;
              return R::done(std::move(o));
          });

    A.add(internal({"agent.card", "A card from a conversation, as it is now (for live progress).", Risk::Read,
                    {session, P("n", "integer", "the card's line number", true)}}),
          [this](const json::Value& a) {
              Assistant* c = chat(a["session"].str(), false);
              if (!c)
                  return R::fail("no conversation called " + a["session"].str());
              const auto n = std::uint64_t(std::max<std::int64_t>(0, a["n"].as_int(0)));
              for (const auto& l : c->transcript_since(n > 0 ? n - 1 : 0))
                  if (l.n == n && l.widget.is_object())
                      return R::done(widget_live(l.widget));
              return R::fail("no card there");
          });

    auto simple = [this, &A, internal, session](const char* name, const char* help, Risk risk,
                                                std::function<void(Assistant&)> f) {
        A.add(internal({name, help, risk, {session}}), [this, f](const json::Value& a) {
            Assistant* c = chat(a["session"].str(), false);
            if (!c)
                return R::fail("no conversation called " + a["session"].str());
            f(*c);
            return R::done();
        });
    };
    simple("agent.allow", "Allow the step the conversation is waiting on.", Risk::OnAir,
           [](Assistant& c) { c.allow(); });
    simple("agent.deny", "Say no to the step the conversation is waiting on.", Risk::Change,
           [](Assistant& c) { c.deny(); });
    simple("agent.stop", "Stop the conversation's job.", Risk::Change, [](Assistant& c) { c.stop(); });
    simple("agent.clear", "Forget the conversation.", Risk::Change, [](Assistant& c) { c.clear(); });

    A.add(internal({"agent.sessions", "The conversations there are, and what each is doing.", Risk::Read, {}}),
          [this](const json::Value&) {
              json::Value out = json::Value::array();
              auto one = [&](const std::string& name, const Assistant& c) {
                  json::Value o = json::Value::object();
                  o["session"] = name;
                  o["busy"] = c.busy();
                  o["waiting"] = c.waiting().has_value();
                  o["last_active_ms"] = c.last_active_ms();
                  out.push(std::move(o));
              };
              one("desk", *ai_);
              for (const auto& [n, c] : chats_)
                  one(n, *c);
              return R::done(std::move(out));
          });
}

} // namespace playplay::console
