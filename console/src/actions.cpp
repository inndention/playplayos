// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/console/actions.hpp"

#include <chrono>
#include <cmath>
#include <utility>

namespace playplay::console {

namespace {

std::int64_t wall_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
        .count();
}

constexpr std::size_t kKeep = 200;

bool type_fits(const std::string& type, const json::Value& v) {
    if (type == "string")
        return v.is_string();
    if (type == "boolean")
        return v.is_bool();
    if (type == "number")
        return v.is_number();
    if (type == "integer")
        return v.is_number() && std::floor(v.as_number()) == v.as_number();
    if (type == "object")
        return v.is_object();
    if (type == "array")
        return v.is_array();
    return true;
}

} // namespace

const char* to_string(Risk r) noexcept {
    switch (r) {
    case Risk::Read: return "read";
    case Risk::Change: return "change";
    case Risk::OnAir: return "on-air";
    case Risk::Remove: return "remove";
    }
    return "?";
}

std::string check_args(const ActionSpec& s, const json::Value& args) {
    if (!args.is_null() && !args.is_object())
        return "arguments must be a JSON object";
    for (const auto& p : s.params) {
        const json::Value* v = args.is_object() ? args.find(p.name) : nullptr;
        if (!v || v->is_null()) {
            if (p.required)
                return "missing " + p.name;
            continue;
        }
        if (!type_fits(p.type, *v))
            return p.name + " must be a " + p.type;
        if (!p.choices.empty() && v->is_string()) {
            bool ok = false;
            for (const auto& c : p.choices)
                ok = ok || c == v->as_string();
            if (!ok) {
                std::string list;
                for (const auto& c : p.choices)
                    list += (list.empty() ? "" : ", ") + c;
                return p.name + " must be one of " + list;
            }
        }
    }
    if (args.is_object())
        for (const auto& [k, v] : args.members()) {
            bool known = false;
            for (const auto& p : s.params)
                known = known || p.name == k;
            if (!known)
                return "unknown argument " + k;
        }
    return {};
}

json::Value input_schema(const ActionSpec& s) {
    json::Value o = json::Value::object();
    o["type"] = "object";
    json::Value props = json::Value::object();
    json::Value req = json::Value::array();
    for (const auto& p : s.params) {
        json::Value d = json::Value::object();
        if (p.type != "any")
            d["type"] = p.type; // "any": a number or a name, say
        if (!p.help.empty())
            d["description"] = p.help;
        if (!p.choices.empty()) {
            json::Value e = json::Value::array();
            for (const auto& c : p.choices)
                e.push(c);
            d["enum"] = std::move(e);
        }
        props[p.name] = std::move(d);
        if (p.required)
            req.push(p.name);
    }
    o["properties"] = std::move(props);
    if (req.size())
        o["required"] = std::move(req);
    o["additionalProperties"] = false;
    return o;
}

struct Actions::Pending {
    std::string name, who;
    json::Value args;
    ActionResult result;
    bool done = false;
    std::mutex m;
    std::condition_variable cv;
};

Actions::Actions() : owner_(std::this_thread::get_id()) {}
Actions::~Actions() {
    // Wake anyone still waiting.
    std::lock_guard<std::mutex> l(m_);
    for (auto& p : queue_) {
        std::lock_guard<std::mutex> pl(p->m);
        p->result = ActionResult::fail("the console is stopping");
        p->done = true;
        p->cv.notify_all();
    }
}

void Actions::own() {
    std::lock_guard<std::mutex> l(m_);
    owner_ = std::this_thread::get_id();
}

void Actions::add(ActionSpec spec, ActionFn fn) {
    std::lock_guard<std::mutex> l(m_);
    const std::string name = spec.name;
    table_[name] = Entry{std::move(spec), std::move(fn)};
}

std::vector<ActionSpec> Actions::list() const {
    std::lock_guard<std::mutex> l(m_);
    std::vector<ActionSpec> out;
    for (const auto& [n, e] : table_)
        if (!e.spec.internal)
            out.push_back(e.spec);
    return out;
}

bool Actions::has(const std::string& name) const {
    std::lock_guard<std::mutex> l(m_);
    return table_.count(name) != 0;
}

std::optional<ActionSpec> Actions::spec(const std::string& name) const {
    std::lock_guard<std::mutex> l(m_);
    auto it = table_.find(name);
    if (it == table_.end())
        return std::nullopt;
    return it->second.spec;
}

json::Value Actions::catalog() const {
    json::Value out = json::Value::array();
    for (const ActionSpec& s : list()) {
        json::Value o = json::Value::object();
        o["name"] = s.name;
        o["help"] = s.help;
        o["risk"] = to_string(s.risk);
        o["input_schema"] = input_schema(s);
        out.push(std::move(o));
    }
    return out;
}

bool Actions::trusted(const std::string& who) noexcept {
    return who == "operator" || who == "api" || who.rfind("api:", 0) == 0;
}

void Actions::set_gate(Gate g) {
    std::lock_guard<std::mutex> l(m_);
    gate_ = std::move(g);
}

ActionResult Actions::call(const std::string& name, const json::Value& args, const std::string& who) {
    {
        std::unique_lock<std::mutex> l(m_);
        const bool mine = std::this_thread::get_id() == owner_;
        l.unlock();
        if (!mine)
            return call_wait(name, args, who);
    }
    ActionFn fn;
    ActionSpec spec;
    {
        std::lock_guard<std::mutex> l(m_);
        auto it = table_.find(name);
        if (it == table_.end())
            return ActionResult::fail("no action called " + name);
        fn = it->second.fn;
        spec = it->second.spec;
    }
    Gate gate;
    {
        std::lock_guard<std::mutex> l(m_);
        gate = gate_;
    }
    ActionResult r;
    std::string gated;
    if (spec.internal && !trusted(who)) {
        r = ActionResult::fail(name + " is only for the operator and the command line");
    } else if (std::string why = check_args(spec, args); !why.empty()) {
        r = ActionResult::fail(name + ": " + why);
    } else if (gate && !(gated = gate(name, spec, who)).empty()) {
        r = ActionResult::fail(gated);
    } else if (depth_ > 8) {
        r = ActionResult::fail("actions are calling each other too deeply");
    } else {
        ++depth_;
        std::string outer = std::exchange(caller_, who);
        try {
            r = fn(args.is_null() ? json::Value::object() : args);
        } catch (const std::exception& e) {
            r = ActionResult::fail(name + " failed: " + e.what());
        } catch (...) {
            r = ActionResult::fail(name + " failed");
        }
        caller_ = std::move(outer);
        --depth_;
    }
    // The command line's polling (internal reads) would bury everything else.
    if (!(spec.internal && spec.risk == Risk::Read && r.ok)) {
        std::lock_guard<std::mutex> l(m_);
        log_.push_back({wall_ms(), who, name, r.ok, r.error});
        while (log_.size() > kKeep)
            log_.pop_front();
    }
    if (spec.risk != Risk::Read) {
        json::Value d = json::Value::object();
        d["action"] = name;
        d["who"] = who;
        d["ok"] = r.ok;
        if (!r.ok)
            d["error"] = r.error;
        emit("action.done", std::move(d));
    }
    return r;
}

ActionResult Actions::call_wait(const std::string& name, const json::Value& args, const std::string& who,
                                int timeout_ms) {
    {
        std::unique_lock<std::mutex> l(m_);
        const bool mine = std::this_thread::get_id() == owner_;
        l.unlock();
        if (mine)
            return call(name, args, who); // on the owner thread: nobody else would pump it
    }
    auto p = std::make_shared<Pending>();
    p->name = name;
    p->args = args;
    p->who = who;
    {
        std::lock_guard<std::mutex> l(m_);
        if (queue_.size() > 64)
            return ActionResult::fail("too many calls waiting; try again");
        queue_.push_back(p);
    }
    std::unique_lock<std::mutex> pl(p->m);
    if (!p->cv.wait_for(pl, std::chrono::milliseconds(timeout_ms), [&] { return p->done; })) {
        // Take it back out if it never started.
        std::lock_guard<std::mutex> l(m_);
        for (auto it = queue_.begin(); it != queue_.end(); ++it)
            if (*it == p) {
                queue_.erase(it);
                return ActionResult::fail("the console did not get to " + name + " in time");
            }
        // It is running now: wait for it to finish.
        p->cv.wait(pl, [&] { return p->done; });
    }
    return p->result;
}

void Actions::pump() {
    for (int n = 0; n < 32; ++n) {
        std::shared_ptr<Pending> p;
        {
            std::lock_guard<std::mutex> l(m_);
            if (queue_.empty())
                return;
            p = queue_.front();
            queue_.pop_front();
        }
        ActionResult r = call(p->name, p->args, p->who);
        std::lock_guard<std::mutex> pl(p->m);
        p->result = std::move(r);
        p->done = true;
        p->cv.notify_all();
    }
}

void Actions::emit(const std::string& name, json::Value data) {
    ActionEvent e;
    std::vector<std::function<void(const ActionEvent&)>> ls;
    {
        std::lock_guard<std::mutex> l(m_);
        e.seq = ++seq_;
        e.name = name;
        e.data = std::move(data);
        e.at_ms = wall_ms();
        events_.push_back(e);
        while (events_.size() > kKeep)
            events_.pop_front();
        ls = listeners_;
    }
    for (auto& f : ls)
        f(e);
}

void Actions::listen(std::function<void(const ActionEvent&)> f) {
    std::lock_guard<std::mutex> l(m_);
    listeners_.push_back(std::move(f));
}

std::vector<ActionEvent> Actions::events_since(std::uint64_t seq) const {
    std::lock_guard<std::mutex> l(m_);
    std::vector<ActionEvent> out;
    for (const auto& e : events_)
        if (e.seq > seq)
            out.push_back(e);
    return out;
}

std::vector<ActionLogLine> Actions::log() const {
    std::lock_guard<std::mutex> l(m_);
    return {log_.begin(), log_.end()};
}

// --- the assistant protocol ------------------------------------------------------

AgentReply parse_agent_reply(const std::string& text) {
    AgentReply r;
    // The first balanced {...} that parses as JSON, skipping braces in strings.
    for (std::size_t start = text.find('{'); start != std::string::npos; start = text.find('{', start + 1)) {
        int depth = 0;
        bool in_str = false, esc = false;
        std::size_t end = std::string::npos;
        for (std::size_t i = start; i < text.size(); ++i) {
            const char c = text[i];
            if (in_str) {
                if (esc)
                    esc = false;
                else if (c == '\\')
                    esc = true;
                else if (c == '"')
                    in_str = false;
                continue;
            }
            if (c == '"')
                in_str = true;
            else if (c == '{')
                ++depth;
            else if (c == '}' && --depth == 0) {
                end = i;
                break;
            }
        }
        if (end == std::string::npos)
            break;
        // Const: reading a missing member must not add it (that would move
        // the members while we hold one).
        const auto v = json::parse(std::string_view(text).substr(start, end - start + 1));
        if (!v || !v->is_object())
            continue;
        if (!v->find("say") && !v->find("calls") && !v->find("done"))
            continue;
        r.parsed = true;
        r.say = (*v)["say"].str();
        r.done = (*v)["done"].as_bool(!(*v)["calls"].size());
        for (const auto& c : (*v)["calls"].items()) {
            AgentReply::Call call;
            call.action = c["action"].str();
            if (call.action.empty())
                call.action = c["name"].str();
            call.args = c["args"].is_object() ? c["args"] : json::Value::object();
            if (!call.action.empty())
                r.calls.push_back(std::move(call));
        }
        if (!r.calls.empty() && !(*v)["done"].is_bool())
            r.done = false;
        return r;
    }
    r.say = text;
    r.done = true;
    return r;
}

std::string agent_system_prompt(const Actions& a, const std::string& extra) {
    std::string p =
        "You are the assistant built into PlayPlay OS, a broadcast operating system. You run the station's "
        "tools for the operator by calling actions. Every reply is ONE JSON object and nothing else:\n"
        "{\"say\": \"what you tell the operator\", \"calls\": [{\"action\": \"name\", \"args\": {...}}], "
        "\"done\": false}\n"
        "Calls run in order; their results come back in the next message, and you continue. Set \"done\": true "
        "with no calls when the job is finished or you need the operator. Read before you change things. "
        "Never guess names, ids or paths: look them up with an action. Actions marked on-air change what goes "
        "out and remove actions move things to the trash; the operator may be asked to allow them, and a "
        "refusal means stop and say so. Keep \"say\" short and plain.\n\nActions (name(params) - what it does "
        "[risk]); params marked * are required:\n";
    for (const ActionSpec& s : a.list()) {
        p += s.name + "(";
        for (std::size_t i = 0; i < s.params.size(); ++i) {
            const auto& q = s.params[i];
            p += (i ? ", " : "") + q.name + (q.required ? "*" : "") + ":" + q.type;
            if (!q.choices.empty()) {
                p += "{";
                for (std::size_t c = 0; c < q.choices.size(); ++c)
                    p += (c ? "|" : "") + q.choices[c];
                p += "}";
            }
        }
        p += ") - " + s.help + " [" + to_string(s.risk) + "]\n";
    }
    if (!extra.empty())
        p += "\n" + extra + "\n";
    return p;
}

// --- MCP ------------------------------------------------------------------------

namespace {

json::Value rpc_error(const json::Value& id, int code, const std::string& msg) {
    json::Value o = json::Value::object();
    o["jsonrpc"] = "2.0";
    o["id"] = id;
    json::Value e = json::Value::object();
    e["code"] = code;
    e["message"] = msg;
    o["error"] = std::move(e);
    return o;
}

json::Value rpc_result(const json::Value& id, json::Value result) {
    json::Value o = json::Value::object();
    o["jsonrpc"] = "2.0";
    o["id"] = id;
    o["result"] = std::move(result);
    return o;
}

std::optional<json::Value> mcp_one(Actions& a, const json::Value& msg, const std::string& who) {
    const json::Value* idp = msg.find("id");
    const bool note = !idp;
    const json::Value id = idp ? *idp : json::Value();
    if (!msg.is_object() || msg["jsonrpc"].str() != "2.0" || !msg["method"].is_string())
        return note ? std::nullopt : std::optional<json::Value>(rpc_error(id, -32600, "invalid request"));
    const std::string method = msg["method"].str();
    const json::Value& params = msg["params"];
    if (note)
        return std::nullopt; // notifications/initialized and the like
    if (method == "initialize") {
        json::Value r = json::Value::object();
        std::string version = params["protocolVersion"].str("2025-06-18");
        r["protocolVersion"] = version;
        json::Value caps = json::Value::object();
        caps["tools"] = json::Value::object();
        r["capabilities"] = std::move(caps);
        json::Value info = json::Value::object();
        info["name"] = "playplay-os";
        info["version"] = "0.1";
        r["serverInfo"] = std::move(info);
        r["instructions"] = "PlayPlay OS: every console function is a tool. Tools marked on-air change what "
                            "goes out; read first, then act.";
        return rpc_result(id, std::move(r));
    }
    if (method == "ping")
        return rpc_result(id, json::Value::object());
    if (method == "tools/list") {
        json::Value tools = json::Value::array();
        for (const ActionSpec& s : a.list()) {
            json::Value t = json::Value::object();
            t["name"] = s.name;
            t["description"] = s.help + " [" + to_string(s.risk) + "]";
            t["inputSchema"] = input_schema(s);
            json::Value ann = json::Value::object();
            ann["readOnlyHint"] = s.risk == Risk::Read;
            ann["destructiveHint"] = s.risk == Risk::Remove || s.risk == Risk::OnAir;
            t["annotations"] = std::move(ann);
            tools.push(std::move(t));
        }
        json::Value r = json::Value::object();
        r["tools"] = std::move(tools);
        return rpc_result(id, std::move(r));
    }
    if (method == "tools/call") {
        const std::string name = params["name"].str();
        if (!a.has(name))
            return rpc_error(id, -32602, "no tool called " + name);
        ActionResult res = a.call_wait(name, params["arguments"], who);
        json::Value content = json::Value::array();
        json::Value c = json::Value::object();
        c["type"] = "text";
        c["text"] = res.ok ? json::dump(res.value) : res.error;
        content.push(std::move(c));
        json::Value r = json::Value::object();
        r["content"] = std::move(content);
        r["isError"] = !res.ok;
        return rpc_result(id, std::move(r));
    }
    return rpc_error(id, -32601, "unknown method " + method);
}

} // namespace

std::string mcp_handle(Actions& a, const std::string& body, const std::string& who) {
    json::ParseError pe;
    auto v = json::parse(body, &pe);
    if (!v)
        return json::dump(rpc_error(json::Value(), -32700, "parse error"));
    if (v->is_array()) {
        json::Value out = json::Value::array();
        for (const auto& m : v->items())
            if (auto r = mcp_one(a, m, who))
                out.push(std::move(*r));
        return out.size() ? json::dump(out) : std::string();
    }
    auto r = mcp_one(a, *v, who);
    return r ? json::dump(*r) : std::string();
}

} // namespace playplay::console
