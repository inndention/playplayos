// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The command layer. Everything the operator can do on the desktop is also
// an action: a name, a short description, typed parameters and a risk. The
// windows, the HTTP API, the MCP endpoint for outside agents, the built-in
// assistant, automations and the playplayctl command all go through the
// same actions, so anything the screen can do, a script or a model can do.
//
// Actions run on the console's own thread. Other threads queue a call and
// wait for pump(), which the main loop runs once a frame.
#pragma once

#include "playplay/edit/json.hpp"

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace playplay::console {

namespace json = playplay::json;

/// How much an action can change. The assistant asks the operator before
/// an OnAir or Remove action unless the operator allowed that in Settings.
enum class Risk : std::uint8_t {
    Read,   ///< looks only
    Change, ///< changes something that is not on air (a schedule, a file, a setting)
    OnAir,  ///< changes what goes out (program, keys, casts, outputs)
    Remove, ///< moves things to the trash, overwrites, or forgets them
};
const char* to_string(Risk r) noexcept;

struct ActionParam {
    std::string name;
    std::string type = "string"; ///< string, integer, number, boolean, object or array
    std::string help;
    bool required = false;
    std::vector<std::string> choices; ///< for strings: the only values allowed
};

struct ActionSpec {
    std::string name; ///< group.verb, e.g. "switcher.cut"
    std::string help;
    Risk risk = Risk::Read;
    std::vector<ActionParam> params;
    /// Plumbing for the command line and the desktop (driving an assistant
    /// conversation, allowing its steps). Left out of list(), the catalog,
    /// MCP and the assistant's prompt, and refused unless the caller is the
    /// operator or the API (so neither a model nor an automation can allow
    /// its own steps).
    bool internal = false;
};

struct ActionResult {
    bool ok = false;
    json::Value value;
    std::string error;
    static ActionResult done(json::Value v = json::Value(true)) {
        ActionResult r;
        r.ok = true;
        r.value = std::move(v);
        return r;
    }
    static ActionResult fail(std::string why) {
        ActionResult r;
        r.error = std::move(why);
        return r;
    }
};

using ActionFn = std::function<ActionResult(const json::Value& args)>;

/// Something that happened, for automations and listeners.
struct ActionEvent {
    std::uint64_t seq = 0;
    std::string name; ///< e.g. "files.ingested", "alert", "action.done"
    json::Value data;
    std::int64_t at_ms = 0; ///< wall clock
};

/// One call, as the activity log keeps it.
struct ActionLogLine {
    std::int64_t at_ms = 0;
    std::string who;  ///< "operator", "api", "mcp", "assistant", "automation:NAME", "cli"
    std::string name;
    bool ok = false;
    std::string error;
};

/// Checks arguments against a spec: an object, the required ones present,
/// the right types, strings inside their choices, nothing unknown. Empty
/// when they are fine.
std::string check_args(const ActionSpec& s, const json::Value& args);

/// The spec as a JSON Schema object for its parameters (MCP's inputSchema).
json::Value input_schema(const ActionSpec& s);

class Actions {
  public:
    Actions();
    ~Actions();
    Actions(const Actions&) = delete;
    Actions& operator=(const Actions&) = delete;

    /// Adds an action (at start-up, on the owner thread). A second action
    /// with the same name replaces the first.
    void add(ActionSpec spec, ActionFn fn);
    std::vector<ActionSpec> list() const; ///< the public actions (not internal ones)
    bool has(const std::string& name) const;
    std::optional<ActionSpec> spec(const std::string& name) const;
    /// The catalog as JSON: [{name, help, risk, params:[...]}].
    json::Value catalog() const;

    /// Runs an action now. Only on the owner thread (or before the main
    /// loop starts).
    ActionResult call(const std::string& name, const json::Value& args, const std::string& who);
    /// From any other thread: queues the call and waits for pump() to run
    /// it, at most `timeout_ms`.
    ActionResult call_wait(const std::string& name, const json::Value& args, const std::string& who,
                           int timeout_ms = 15000);
    /// Runs the queued calls (owner thread, once a frame).
    void pump();
    /// Marks the calling thread as the owner (call() from elsewhere is queued).
    void own();

    /// Events. emit() from the owner thread; listeners run on it too.
    void emit(const std::string& name, json::Value data = json::Value::object());
    void listen(std::function<void(const ActionEvent&)> f);
    /// Events after `seq` (at most the last 200 are kept).
    std::vector<ActionEvent> events_since(std::uint64_t seq) const;
    std::vector<ActionLogLine> log() const; ///< the last 200 calls, oldest first

    /// A check every call passes through after its arguments, on the owner
    /// thread: it returns why the call is refused ("" lets it run). Used for
    /// the show's operator override, which no agent can get past.
    using Gate = std::function<std::string(const std::string& name, const ActionSpec& spec, const std::string& who)>;
    void set_gate(Gate g);
    /// Whether `who` is a person: the operator at the console, or the command
    /// line and API with the token. Agents, automations, links and MCP aren't.
    static bool trusted(const std::string& who) noexcept;
    /// Who made the call running now (owner thread, inside an action); empty
    /// outside one.
    const std::string& caller() const noexcept { return caller_; }

  private:
    struct Entry {
        ActionSpec spec;
        ActionFn fn;
    };
    struct Pending;
    mutable std::mutex m_;
    std::map<std::string, Entry> table_;
    std::deque<std::shared_ptr<Pending>> queue_;
    std::deque<ActionEvent> events_;
    std::deque<ActionLogLine> log_;
    std::vector<std::function<void(const ActionEvent&)>> listeners_;
    std::uint64_t seq_ = 0;
    std::thread::id owner_;
    int depth_ = 0; ///< calls inside calls (a listener calling an action)
    Gate gate_;
    std::string caller_;
};

/// The model's side of a conversation with the assistant protocol: a reply
/// holds JSON {"say": "...", "calls": [{"action": "...", "args": {...}}],
/// "done": true|false}. The first JSON object in the text is used; text
/// around it is ignored.
struct AgentReply {
    std::string say;
    struct Call {
        std::string action;
        json::Value args;
    };
    std::vector<Call> calls;
    bool done = true;
    bool parsed = false; ///< false: no JSON object; `say` holds the whole text
};
AgentReply parse_agent_reply(const std::string& text);
/// The system prompt that teaches a model the protocol and lists the actions.
std::string agent_system_prompt(const Actions& a, const std::string& extra = {});

/// MCP (Model Context Protocol) over HTTP: one JSON-RPC 2.0 message (or a
/// batch) in, the response out; "" for notifications only. Tools are the
/// actions; calls run through call_wait() as `who`.
std::string mcp_handle(Actions& a, const std::string& body, const std::string& who = "mcp");

} // namespace playplay::console
