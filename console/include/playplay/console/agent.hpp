// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The assistant and automations, both on top of the command layer.
//
// The assistant holds a conversation with a model (through Star Edit's
// harness, so every provider works, including the Gemini command line and a
// model on this box). Each reply asks for actions; they run on the console
// thread and their results go back to the model until it says it is done.
// On-air and remove actions wait for the operator to allow them unless the
// operator turned that off in Settings; with nobody there (an automation),
// they are refused instead.
//
// Automations run a list of actions, or give the assistant a job, on a
// trigger: "every 15m", "at 06:00" (each day, local time) or "on EVENT"
// (an event name such as files.ingested, or alert).
#pragma once

#include "playplay/console/actions.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace playplay::console {

/// One turn of the model: system prompt and messages (role "user" or
/// "assistant") in, its text out. Runs on a worker thread. Empty text and
/// `error` set when no model answered.
using ModelCall = std::function<std::string(const std::string& system,
                                            const std::vector<std::pair<std::string, std::string>>& messages,
                                            std::string* error)>;

class Assistant {
  public:
    Assistant(Actions& a, ModelCall model);
    ~Assistant();
    Assistant(const Assistant&) = delete;
    Assistant& operator=(const Assistant&) = delete;

    struct Line {
        std::string who; ///< you, assistant, action, result, error, note, widget
        std::string text;
        std::uint64_t n = 0;  ///< counts up from 1 for the whole conversation
        json::Value widget;   ///< for "widget" lines: what the card shows
    };

    /// Starts a job (or continues the conversation). `unattended`: nobody
    /// is watching, so calls that would need the operator are refused.
    /// False when a job is still running.
    bool ask(const std::string& text, bool unattended = false, const std::string& who = "assistant");
    /// Owner thread, once a frame: takes the model's answer and runs its calls.
    void tick();
    bool busy() const;
    /// A call waiting for the operator, if any.
    std::optional<AgentReply::Call> waiting() const;
    void allow();
    void deny();
    void stop();  ///< ends the job (a model call in flight is dropped)
    void clear(); ///< forgets the conversation
    std::vector<Line> transcript() const;
    /// Adds a line of the operator's own (a card's button pressed, say).
    void note(const std::string& who, std::string text, json::Value widget = json::Value()) {
        add(who, std::move(text), std::move(widget));
    }
    /// The lines after number `after` (what a client polling it hasn't seen).
    std::vector<Line> transcript_since(std::uint64_t after) const;
    /// Wall clock of the last thing that happened (for tidying idle ones up).
    std::int64_t last_active_ms() const;
    /// Waits for the model and runs calls until the job ends or needs the
    /// operator (tests and scripts). Gives up after `timeout_ms`.
    void run_until_idle(int timeout_ms = 30000);

    /// Whether a call of this risk may run without asking. Default: Read
    /// and Change only.
    std::function<bool(Risk)> may_run = [](Risk r) { return r == Risk::Read || r == Risk::Change; };
    int max_steps = 12;          ///< model turns per job
    std::string extra_prompt;    ///< added to the system prompt (the time, the station's own notes)
    /// After each call that worked: a card to show for it in the chat (a
    /// schedule, a transfer, a preview, a render), or null for none.
    std::function<json::Value(const std::string& action, const json::Value& args, const json::Value& value)>
        widget_for;

  private:
    void start_model();
    void run_calls();
    void add(const std::string& who, std::string text, json::Value widget = json::Value());
    void run_one(const AgentReply::Call& c, const char* note);

    Actions& a_;
    ModelCall model_;
    mutable std::mutex m_;
    std::vector<Line> lines_;
    std::vector<std::pair<std::string, std::string>> msgs_;
    std::vector<AgentReply::Call> todo_;
    json::Value results_ = json::Value::array();
    std::optional<AgentReply::Call> waiting_;
    std::string who_ = "assistant";
    bool unattended_ = false, running_ = false, finished_after_calls_ = false;
    int steps_ = 0;
    std::uint64_t seq_ = 0;
    std::int64_t active_ms_ = 0;
    // The model call in flight (its worker keeps its own copy, so a slow
    // answer can be dropped without waiting for it).
    struct Flight;
    std::shared_ptr<Flight> flight_;
};

struct Automation {
    std::string name;
    bool on = true;
    std::string when;      ///< "every 15m", "every 2h", "at 06:00", "on files.ingested"
    json::Value calls = json::Value::array(); ///< [{"action": ..., "args": {...}}]
    std::string prompt;    ///< or a job for the assistant
    std::int64_t last_ms = 0;
    std::string last;      ///< what happened last time
};

/// A parsed trigger. Empty `kind` when the text doesn't make sense.
struct Trigger {
    std::string kind; ///< every, at, on
    std::int64_t every_s = 0;
    int hour = 0, minute = 0;
    std::string event;
};
Trigger parse_trigger(const std::string& when);

class Automations {
  public:
    /// `path`: the JSON file they are kept in ("" = not saved).
    Automations(Actions& a, std::string path);
    /// Adds automation.* actions to `a`, and listens for events.
    void attach();
    /// Owner thread, once a frame (or once a second): runs what is due.
    /// `now_ms` is the wall clock; the local time comes from it.
    void tick(std::int64_t now_ms);
    /// Runs one now. False when there is no such automation.
    bool run(const std::string& name);

    std::vector<Automation> list() const { return items_; }
    std::string add(Automation a); ///< "" or why not
    bool remove(const std::string& name);
    bool enable(const std::string& name, bool on);
    bool load(std::string* error = nullptr);
    bool save(std::string* error = nullptr) const;

    /// Gives a job to the assistant (set by the desktop). With none, prompt
    /// automations only log that they could not run.
    std::function<bool(const std::string& prompt, const std::string& who)> ask;

  private:
    Actions& a_;
    std::string path_;
    std::vector<Automation> items_;
    std::vector<std::string> fired_; ///< event automations to run on the next tick
    std::int64_t last_tick_ms_ = 0;
};

json::Value to_json(const Automation& a);
std::optional<Automation> automation_from_json(const json::Value& v, std::string* error = nullptr);

} // namespace playplay::console
