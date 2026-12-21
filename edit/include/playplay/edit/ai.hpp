// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Star Edit's model harness: every model call goes through a route, a
// ladder of steps tried in order (OpenRouter, the Anthropic API, the Gemini
// command line, then a model on this box). A step without a key is skipped;
// a step that fails (no credit, rate limit, refused key, server error,
// timeout, empty answer) hands over to the next one, and each hand-over is
// logged. Keys come from the environment or the box's key file and are
// never written into a log or an error.
#pragma once

#include "playplay/edit/http.hpp"
#include "playplay/edit/json.hpp"

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace playplay::edit::ai {

enum class Provider { OpenRouter, Anthropic, GeminiCli, Local };
const char* to_string(Provider p) noexcept;

struct Step {
    Provider provider = Provider::OpenRouter;
    std::string model;
    friend bool operator==(const Step&, const Step&) = default;
};
/// "openrouter:anthropic/claude-sonnet-5.5", "anthropic:claude-sonnet-5-5",
/// "gemini-cli:default", "local:qwen3:1.7b".
std::optional<Step> parse_step(const std::string& s);
std::string to_string(const Step& s);

struct Route {
    std::string name;
    std::vector<Step> steps;
};
/// haiku (cleanup, tagging, describe), sonnet (agent, script, storyboard,
/// vision) and plan (planning; the Sonnet ladder until the key file names a
/// larger model with ROUTE_plan=...).
std::vector<Route> default_routes();

struct Message {
    std::string role; ///< user or assistant
    std::string text;
};

struct Request {
    std::string route = "sonnet";
    std::string system;
    std::vector<Message> messages;
    int max_tokens = 4096;
    bool think = false;
    std::string effort; ///< "", low, medium or high
    bool vision = false;  ///< needs pictures (skips the Gemini CLI step)
};

struct Attempt {
    Step step;
    bool skipped = false;
    int status = 0; ///< HTTP status; 0 when no answer came
    std::string error;
    long ms = 0;
};

struct Result {
    bool ok = false;
    std::string text;
    Step answered_by;
    std::vector<Attempt> attempts;
    std::string error; ///< when no step answered
};

struct Settings {
    std::string openrouter_key;
    std::string anthropic_key;
    std::string gemini_key;
    std::string openrouter_base = "https://openrouter.ai/api/v1";
    std::string anthropic_base = "https://api.anthropic.com";
    std::string local_base = "http://127.0.0.1:11434/v1"; ///< an OpenAI-style server here (Ollama)
    std::string gemini_cli = "gemini";                   ///< the Gemini command
    std::string log_path;                                ///< hand-overs are appended here
    int timeout_ms = 120000;
    std::vector<Route> routes = default_routes();

    /// OPENROUTER_API_KEY, ANTHROPIC_API_KEY, GEMINI_API_KEY, then the key
    /// file (if given and only readable by its owner), PP_*_BASE overrides,
    /// PP_GEMINI_CLI.
    static Settings from_env(const std::string& key_file = {});
};

/// Writes the keys file (KEY=value lines) readable only by its owner.
bool save_keys(const std::string& path, const Settings& s, std::string* error = nullptr);

/// The request bodies, exposed for the self-test.
json::Value anthropic_body(const Step& s, const Request& r);
json::Value openai_body(const Step& s, const Request& r);
/// Whether an Anthropic model takes adaptive thinking (Claude 4.6 and
/// later, and the 5 family); those must never get temperature or
/// budget_tokens.
bool adaptive_model(const std::string& model);

/// Runs a command with `input` on stdin; returns its stdout, or nothing.
using Runner = std::function<std::optional<std::string>(const std::vector<std::string>& argv,
                                                         const std::vector<std::string>& env,
                                                         const std::string& input, int timeout_ms,
                                                         std::string* error)>;

class Harness {
  public:
    explicit Harness(Settings s);
    /// Replaces the network (tests).
    void set_http(std::function<http::Response(const http::Request&)> f) { http_ = std::move(f); }
    void set_runner(Runner r) { run_ = std::move(r); }

    Result complete(const Request& r) const;
    /// Which steps of a route are ready (have a key) right now.
    std::vector<std::pair<Step, bool>> readiness(const std::string& route) const;
    const Settings& settings() const noexcept { return s_; }

  private:
    Attempt try_step(const Step& st, const Request& r, std::string& text) const;
    std::string scrub(std::string s) const;
    void log(const std::string& route, const Attempt& a) const;
    Settings s_;
    std::function<http::Response(const http::Request&)> http_;
    Runner run_;
};

/// The real command runner (fork, pipes, a deadline).
std::optional<std::string> run_command(const std::vector<std::string>& argv, const std::vector<std::string>& env,
                                       const std::string& input, int timeout_ms, std::string* error);

} // namespace playplay::edit::ai
