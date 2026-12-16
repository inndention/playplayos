// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/console/agent.hpp"
#include "playplay/core/tiers.hpp"

#include "playplay/console/settings.hpp"

#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <sstream>
#include <thread>

namespace playplay::console {

namespace {

std::int64_t wall_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::string clip(std::string s, std::size_t n) {
    if (s.size() > n) {
        s.resize(n);
        s += "...";
    }
    return s;
}

} // namespace

// --- the assistant ---------------------------------------------------------------

struct Assistant::Flight {
    std::mutex m;
    bool done = false;
    std::string text, error;
};

Assistant::Assistant(Actions& a, ModelCall model) : a_(a), model_(std::move(model)) {}

Assistant::~Assistant() = default;

void Assistant::add(const std::string& who, std::string text, json::Value widget) {
    std::lock_guard<std::mutex> l(m_);
    active_ms_ = wall_ms();
    lines_.push_back({who, std::move(text), ++seq_, std::move(widget)});
    if (lines_.size() > 400)
        lines_.erase(lines_.begin(), lines_.begin() + 100);
}

bool Assistant::ask(const std::string& text, bool unattended, const std::string& who) {
    if (running_ || text.empty())
        return false;
    if (!model_) {
        add("error", "No model is set up. Add a key in Settings.");
        return false;
    }
    unattended_ = unattended;
    who_ = who;
    steps_ = 0;
    running_ = true;
    add("you", text);
    {
        std::lock_guard<std::mutex> l(m_);
        // Keep the conversation from growing without end.
        while (msgs_.size() > 40)
            msgs_.erase(msgs_.begin(), msgs_.begin() + 2);
        msgs_.push_back({"user", text});
    }
    start_model();
    return true;
}

void Assistant::start_model() {
    if (steps_ >= max_steps) {
        add("note", "Stopped after " + std::to_string(max_steps) + " steps. Ask again to carry on.");
        running_ = false;
        return;
    }
    ++steps_;
    const std::string system = agent_system_prompt(a_, extra_prompt);
    std::vector<std::pair<std::string, std::string>> msgs;
    {
        std::lock_guard<std::mutex> l(m_);
        msgs = msgs_;
    }
    auto flight = std::make_shared<Flight>();
    ModelCall call = model_;
    std::thread([flight, call, system, msgs] {
        playplay::core::set_thread_tier(playplay::core::Tier::Ui);
        std::string err;
        std::string text;
        try {
            text = call(system, msgs, &err);
        } catch (const std::exception& e) {
            err = e.what();
        }
        std::lock_guard<std::mutex> l(flight->m);
        flight->text = std::move(text);
        flight->error = std::move(err);
        flight->done = true;
    }).detach();
    std::lock_guard<std::mutex> l(m_);
    flight_ = flight;
}

void Assistant::tick() {
    if (!running_)
        return;
    if (waiting_)
        return; // the operator decides
    if (!todo_.empty()) {
        run_calls();
        return;
    }
    std::shared_ptr<Flight> f;
    {
        std::lock_guard<std::mutex> l(m_);
        f = flight_;
    }
    if (!f)
        return;
    std::string text, err;
    {
        std::lock_guard<std::mutex> l(f->m);
        if (!f->done)
            return;
        text = f->text;
        err = f->error;
    }
    {
        std::lock_guard<std::mutex> l(m_);
        flight_.reset();
    }
    if (text.empty()) {
        add("error", "No model answered" + (err.empty() ? std::string() : ": " + err));
        running_ = false;
        return;
    }
    AgentReply r = parse_agent_reply(text);
    {
        std::lock_guard<std::mutex> l(m_);
        msgs_.push_back({"assistant", text});
    }
    if (!r.say.empty())
        add("assistant", r.parsed ? r.say : clip(r.say, 2000));
    if (r.calls.empty()) {
        running_ = false;
        return;
    }
    todo_ = std::move(r.calls);
    results_ = json::Value::array();
    finished_after_calls_ = r.done;
    run_calls();
}

void Assistant::run_calls() {
    while (!todo_.empty()) {
        AgentReply::Call c = todo_.front();
        const auto spec = a_.spec(c.action);
        if (spec && !may_run(spec->risk)) {
            if (unattended_) {
                todo_.erase(todo_.begin());
                json::Value r = json::Value::object();
                r["action"] = c.action;
                r["ok"] = false;
                r["error"] = std::string("refused: ") + to_string(spec->risk) +
                             " actions need the operator, and nobody is here to allow it";
                results_.push(std::move(r));
                add("error", "Refused " + c.action + ": nobody is here to allow it");
                continue;
            }
            std::lock_guard<std::mutex> l(m_);
            waiting_ = c;
            return;
        }
        todo_.erase(todo_.begin());
        run_one(c, "");
    }
    // All calls done: tell the model, unless it said it was finished.
    if (finished_after_calls_) {
        running_ = false;
        return;
    }
    {
        std::lock_guard<std::mutex> l(m_);
        std::string dumped = json::dump(results_);
        if (dumped.size() > 24000)
            dumped = clip(dumped, 24000);
        msgs_.push_back({"user", "Results: " + dumped});
    }
    start_model();
}

void Assistant::run_one(const AgentReply::Call& c, const char* note) {
    add("action", c.action + " " + clip(json::dump(c.args), 300) + note);
    ActionResult res = a_.call(c.action, c.args, who_);
    json::Value r = json::Value::object();
    r["action"] = c.action;
    r["ok"] = res.ok;
    if (res.ok)
        r["value"] = res.value;
    else
        r["error"] = res.error;
    add(res.ok ? "result" : "error", res.ok ? clip(json::dump(res.value), 600) : res.error);
    results_.push(std::move(r));
    if (res.ok && widget_for) {
        json::Value w = widget_for(c.action, c.args, res.value);
        if (w.is_object())
            add("widget", w["title"].str(), std::move(w));
    }
}

bool Assistant::busy() const { return running_; }

std::optional<AgentReply::Call> Assistant::waiting() const {
    std::lock_guard<std::mutex> l(m_);
    return waiting_;
}

void Assistant::allow() {
    std::optional<AgentReply::Call> c;
    {
        std::lock_guard<std::mutex> l(m_);
        c = waiting_;
        waiting_.reset();
    }
    if (!c || todo_.empty())
        return;
    todo_.erase(todo_.begin());
    run_one(*c, " (allowed)");
    run_calls();
}

void Assistant::deny() {
    std::optional<AgentReply::Call> c;
    {
        std::lock_guard<std::mutex> l(m_);
        c = waiting_;
        waiting_.reset();
    }
    if (!c)
        return;
    // Refuse this call and the rest of the reply; the model hears why.
    add("note", "You said no to " + c->action);
    json::Value r = json::Value::object();
    r["action"] = c->action;
    r["ok"] = false;
    r["error"] = "the operator said no; stop and ask what they want instead";
    results_.push(std::move(r));
    todo_.clear();
    finished_after_calls_ = false;
    run_calls();
}

void Assistant::stop() {
    {
        std::lock_guard<std::mutex> l(m_);
        flight_.reset(); // its answer is dropped when it comes
        waiting_.reset();
    }
    todo_.clear();
    if (running_)
        add("note", "Stopped");
    running_ = false;
}

void Assistant::clear() {
    stop();
    std::lock_guard<std::mutex> l(m_);
    lines_.clear();
    msgs_.clear();
}

std::vector<Assistant::Line> Assistant::transcript() const {
    std::lock_guard<std::mutex> l(m_);
    return lines_;
}

std::vector<Assistant::Line> Assistant::transcript_since(std::uint64_t after) const {
    std::lock_guard<std::mutex> l(m_);
    std::vector<Line> out;
    for (const Line& x : lines_)
        if (x.n > after)
            out.push_back(x);
    return out;
}

std::int64_t Assistant::last_active_ms() const {
    std::lock_guard<std::mutex> l(m_);
    return active_ms_;
}

void Assistant::run_until_idle(int timeout_ms) {
    const std::int64_t end = wall_ms() + timeout_ms;
    while (running_ && !waiting() && wall_ms() < end) {
        a_.pump();
        tick();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

// --- automations -----------------------------------------------------------------

Trigger parse_trigger(const std::string& when) {
    Trigger t;
    std::istringstream in(when);
    std::string word, rest;
    in >> word >> rest;
    if (word == "every") {
        if (rest.empty())
            return t;
        char* end = nullptr;
        const long n = std::strtol(rest.c_str(), &end, 10);
        if (n <= 0)
            return t;
        const std::string unit = end;
        std::int64_t s = 0;
        if (unit == "s" || unit == "sec")
            s = n;
        else if (unit == "m" || unit == "min" || unit.empty())
            s = n * 60;
        else if (unit == "h" || unit == "hr")
            s = n * 3600;
        else
            return t;
        if (s < 10)
            return t;
        t.kind = "every";
        t.every_s = s;
    } else if (word == "at") {
        int h = -1, m = -1;
        if (std::sscanf(rest.c_str(), "%d:%d", &h, &m) != 2 || h < 0 || h > 23 || m < 0 || m > 59)
            return t;
        t.kind = "at";
        t.hour = h;
        t.minute = m;
    } else if (word == "on") {
        if (rest.empty() || rest.size() > 64)
            return t;
        for (char c : rest)
            if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '_' || c == '-'))
                return t;
        t.kind = "on";
        t.event = rest;
    }
    return t;
}

json::Value to_json(const Automation& a) {
    json::Value o = json::Value::object();
    o["name"] = a.name;
    o["on"] = a.on;
    o["when"] = a.when;
    if (a.calls.size())
        o["calls"] = a.calls;
    if (!a.prompt.empty())
        o["prompt"] = a.prompt;
    o["last_ms"] = a.last_ms;
    o["last"] = a.last;
    return o;
}

std::optional<Automation> automation_from_json(const json::Value& v, std::string* error) {
    auto fail = [&](const std::string& why) -> std::optional<Automation> {
        if (error)
            *error = why;
        return std::nullopt;
    };
    if (!v.is_object())
        return fail("an automation is an object");
    Automation a;
    a.name = v["name"].str();
    if (a.name.empty() || a.name.size() > 60)
        return fail("give it a name (up to 60 characters)");
    a.on = v["on"].as_bool(true);
    a.when = v["when"].str();
    if (parse_trigger(a.when).kind.empty())
        return fail("when should be like \"every 15m\", \"at 06:00\" or \"on files.ingested\"");
    if (v["calls"].is_array())
        a.calls = v["calls"];
    a.prompt = v["prompt"].str();
    if (!a.calls.size() && a.prompt.empty())
        return fail("give it calls (actions to run) or a prompt for the assistant");
    for (const auto& c : a.calls.items())
        if (!c.is_object() || c["action"].str().empty())
            return fail("each call is {\"action\": NAME, \"args\": {...}}");
    a.last_ms = v["last_ms"].as_int(0);
    a.last = v["last"].str();
    return a;
}

Automations::Automations(Actions& a, std::string path) : a_(a), path_(std::move(path)) {}

bool Automations::load(std::string* error) {
    if (path_.empty())
        return true;
    std::ifstream f(path_);
    if (!f)
        return true; // none yet
    std::stringstream ss;
    ss << f.rdbuf();
    auto v = json::parse(ss.str());
    if (!v || !v->is_array()) {
        if (error)
            *error = "the automations file is not a JSON list";
        return false;
    }
    items_.clear();
    for (const auto& x : v->items())
        if (auto a = automation_from_json(x))
            items_.push_back(std::move(*a));
    return true;
}

bool Automations::save(std::string* error) const {
    if (path_.empty())
        return true;
    json::Value out = json::Value::array();
    for (const auto& a : items_)
        out.push(to_json(a));
    return write_private(path_, json::dump(out) + "\n", error);
}

std::string Automations::add(Automation a) {
    json::Value v = to_json(a);
    std::string why;
    if (!automation_from_json(v, &why))
        return why;
    for (auto& x : items_)
        if (x.name == a.name) {
            x = std::move(a);
            save();
            return {};
        }
    if (items_.size() >= 200)
        return "there are already 200 automations";
    items_.push_back(std::move(a));
    save();
    return {};
}

bool Automations::remove(const std::string& name) {
    for (auto it = items_.begin(); it != items_.end(); ++it)
        if (it->name == name) {
            items_.erase(it);
            save();
            return true;
        }
    return false;
}

bool Automations::enable(const std::string& name, bool on) {
    for (auto& x : items_)
        if (x.name == name) {
            x.on = on;
            save();
            return true;
        }
    return false;
}

bool Automations::run(const std::string& name) {
    for (auto& x : items_) {
        if (x.name != name)
            continue;
        const std::string who = "automation:" + x.name;
        x.last_ms = wall_ms();
        if (x.calls.size()) {
            int ok = 0, n = 0;
            std::string first_error;
            for (const auto& c : x.calls.items()) {
                ++n;
                ActionResult r = a_.call(c["action"].str(), c["args"], who);
                if (r.ok)
                    ++ok;
                else if (first_error.empty())
                    first_error = r.error;
            }
            x.last = std::to_string(ok) + " of " + std::to_string(n) + " actions ran" +
                     (first_error.empty() ? std::string() : "; " + first_error);
        }
        if (!x.prompt.empty()) {
            if (ask && ask(x.prompt, who))
                x.last = (x.calls.size() ? x.last + "; " : std::string()) + "gave the assistant its job";
            else
                x.last = (x.calls.size() ? x.last + "; " : std::string()) +
                         "the assistant was busy or has no model, so the job did not start";
        }
        json::Value d = json::Value::object();
        d["name"] = x.name;
        d["result"] = x.last;
        a_.emit("automation.ran", std::move(d));
        save();
        return true;
    }
    return false;
}

void Automations::tick(std::int64_t now_ms) {
    // Event automations that fired since the last tick.
    std::vector<std::string> fired;
    fired.swap(fired_);
    for (const auto& n : fired)
        run(n);
    if (now_ms / 1000 == last_tick_ms_ / 1000)
        return; // the rest is checked once a second
    const std::int64_t prev = last_tick_ms_ ? last_tick_ms_ : now_ms;
    last_tick_ms_ = now_ms;
    std::vector<std::string> due;
    for (const auto& x : items_) {
        if (!x.on)
            continue;
        const Trigger t = parse_trigger(x.when);
        if (t.kind == "every") {
            const std::int64_t gap = t.every_s * 1000;
            if (x.last_ms == 0 || now_ms - x.last_ms >= gap)
                due.push_back(x.name);
        } else if (t.kind == "at") {
            // Did the clock pass HH:MM between the last tick and this one?
            const std::time_t now_s = std::time_t(now_ms / 1000);
            std::tm tm{};
            localtime_r(&now_s, &tm);
            tm.tm_hour = t.hour;
            tm.tm_min = t.minute;
            tm.tm_sec = 0;
            const std::int64_t at = std::int64_t(std::mktime(&tm)) * 1000;
            if (at > prev && at <= now_ms && now_ms - x.last_ms > 60'000)
                due.push_back(x.name);
        }
    }
    for (const auto& n : due)
        run(n);
}

void Automations::attach() {
    a_.listen([this](const ActionEvent& e) {
        const std::string who = e.data["who"].str();
        for (const auto& x : items_) {
            if (!x.on)
                continue;
            const Trigger t = parse_trigger(x.when);
            if (t.kind != "on" || t.event != e.name)
                continue;
            if (who == "automation:" + x.name)
                continue; // never set itself off
            if (wall_ms() - x.last_ms < 2000)
                continue; // at most once every two seconds
            fired_.push_back(x.name);
        }
    });

    auto obj_ok = [](json::Value v) { return ActionResult::done(std::move(v)); };
    a_.add({"automation.list", "List the automations: name, on, when, what they do and how the last run went.",
            Risk::Read, {}},
           [this, obj_ok](const json::Value&) {
               json::Value out = json::Value::array();
               for (const auto& a : items_)
                   out.push(to_json(a));
               return obj_ok(std::move(out));
           });
    a_.add({"automation.add",
            "Add or replace an automation. when: \"every 15m\", \"every 2h\", \"at 06:00\" (daily) or \"on EVENT\" "
            "(files.ingested, alert, automation.ran, action.done). Give calls (actions to run in order) and/or a "
            "prompt (a job for the assistant; on-air steps are refused when nobody is there). An automation acts "
            "later with nobody watching, so adding one counts as on-air.",
            Risk::OnAir,
            {{"name", "string", "a short name", true, {}},
             {"when", "string", "the trigger", true, {}},
             {"calls", "array", "[{\"action\": NAME, \"args\": {...}}]", false, {}},
             {"prompt", "string", "a job for the assistant", false, {}},
             {"on", "boolean", "start switched on (default true)", false, {}}}},
           [this](const json::Value& args) {
               json::Value v = args;
               std::string why;
               auto a = automation_from_json(v, &why);
               if (!a)
                   return ActionResult::fail(why);
               a->last_ms = 0;
               a->last.clear();
               for (const auto& c : a->calls.items())
                   if (!a_.has(c["action"].str()))
                       return ActionResult::fail("no action called " + c["action"].str());
               if (std::string e = add(*a); !e.empty())
                   return ActionResult::fail(e);
               return ActionResult::done(to_json(*a));
           });
    a_.add({"automation.remove", "Delete an automation.", Risk::Remove, {{"name", "string", "", true, {}}}},
           [this](const json::Value& args) {
               return remove(args["name"].str()) ? ActionResult::done()
                                                 : ActionResult::fail("no automation called " + args["name"].str());
           });
    a_.add({"automation.enable",
            "Switch an automation on or off (on counts as on-air: it will act by itself).",
            Risk::OnAir,
            {{"name", "string", "", true, {}}, {"on", "boolean", "", true, {}}}},
           [this](const json::Value& args) {
               return enable(args["name"].str(), args["on"].as_bool())
                          ? ActionResult::done()
                          : ActionResult::fail("no automation called " + args["name"].str());
           });
    a_.add({"automation.run", "Run an automation now (its actions may change what goes out).", Risk::OnAir, {{"name", "string", "", true, {}}}},
           [this](const json::Value& args) {
               const std::string n = args["name"].str();
               for (const auto& x : items_)
                   if (x.name == n) {
                       // Its own actions are checked when they run.
                       run(n);
                       for (const auto& y : items_)
                           if (y.name == n)
                               return ActionResult::done(json::Value(y.last));
                   }
               return ActionResult::fail("no automation called " + n);
           });
}

} // namespace playplay::console
