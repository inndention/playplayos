// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/edit/ai.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fcntl.h>
#include <fstream>
#include <poll.h>
#include <sstream>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace playplay::edit::ai {

const char* to_string(Provider p) noexcept {
    switch (p) {
    case Provider::OpenRouter: return "openrouter";
    case Provider::Anthropic: return "anthropic";
    case Provider::GeminiCli: return "gemini-cli";
    case Provider::Local: return "local";
    }
    return "openrouter";
}

std::optional<Step> parse_step(const std::string& s) {
    auto colon = s.find(':');
    if (colon == std::string::npos || colon + 1 >= s.size()) return std::nullopt;
    std::string p = s.substr(0, colon);
    Step st;
    st.model = s.substr(colon + 1);
    if (p == "openrouter") st.provider = Provider::OpenRouter;
    else if (p == "anthropic") st.provider = Provider::Anthropic;
    else if (p == "gemini-cli") st.provider = Provider::GeminiCli;
    else if (p == "local") st.provider = Provider::Local;
    else return std::nullopt;
    for (char ch : st.model)
        if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '"') return std::nullopt;
    return st;
}

std::string to_string(const Step& s) { return std::string(to_string(s.provider)) + ":" + s.model; }

std::vector<Route> default_routes() {
    auto step = [](const char* s) { return *parse_step(s); };
    std::vector<Step> sonnet{step("openrouter:anthropic/claude-sonnet-5.5"), step("anthropic:claude-sonnet-5-5"),
                             step("gemini-cli:default"), step("local:qwen3:1.7b")};
    std::vector<Step> haiku{step("openrouter:anthropic/claude-haiku-5.5"), step("anthropic:claude-haiku-5-5"),
                            step("gemini-cli:default"), step("local:qwen3:1.7b")};
    // The planning route starts as the Sonnet ladder; the box's key file
    // can put a larger model first (ROUTE_plan=...).
    return {{"haiku", haiku}, {"sonnet", sonnet}, {"plan", sonnet}};
}

// --- settings and keys -------------------------------------------------------------------

namespace {

std::string env(const char* name) {
    const char* v = std::getenv(name);
    return v ? std::string(v) : std::string();
}

std::vector<std::string> words(const std::string& s) {
    std::vector<std::string> out;
    std::istringstream in(s);
    std::string w;
    while (in >> w) out.push_back(w);
    return out;
}

void set_route(Settings& s, const std::string& name, const std::string& steps) {
    Route r{name, {}};
    for (const auto& w : words(steps))
        if (auto st = parse_step(w)) r.steps.push_back(*st);
    if (r.steps.empty()) return;
    for (auto& old : s.routes)
        if (old.name == name) {
            old = std::move(r);
            return;
        }
    s.routes.push_back(std::move(r));
}

} // namespace

Settings Settings::from_env(const std::string& key_file) {
    Settings s;
    s.openrouter_key = env("OPENROUTER_API_KEY");
    s.anthropic_key = env("ANTHROPIC_API_KEY");
    s.gemini_key = env("GEMINI_API_KEY");
    if (!key_file.empty()) {
        struct stat st{};
        // only a file nobody else can read counts
        if (stat(key_file.c_str(), &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 077) == 0 &&
            st.st_uid == geteuid()) {
            std::ifstream f(key_file);
            std::string line;
            while (std::getline(f, line)) {
                if (line.empty() || line[0] == '#') continue;
                auto eq = line.find('=');
                if (eq == std::string::npos) continue;
                std::string k = line.substr(0, eq), v = line.substr(eq + 1);
                while (!v.empty() && (v.back() == '\r' || v.back() == ' ')) v.pop_back();
                if (k == "OPENROUTER_API_KEY" && s.openrouter_key.empty()) s.openrouter_key = v;
                else if (k == "ANTHROPIC_API_KEY" && s.anthropic_key.empty()) s.anthropic_key = v;
                else if (k == "GEMINI_API_KEY" && s.gemini_key.empty()) s.gemini_key = v;
                else if (k.rfind("ROUTE_", 0) == 0 && k.size() > 6) set_route(s, k.substr(6), v);
            }
        }
    }
    if (auto v = env("PP_OPENROUTER_BASE"); !v.empty()) s.openrouter_base = v;
    if (auto v = env("PP_ANTHROPIC_BASE"); !v.empty()) s.anthropic_base = v;
    if (auto v = env("PP_LOCAL_AI_BASE"); !v.empty()) s.local_base = v;
    if (auto v = env("PP_GEMINI_CLI"); !v.empty()) s.gemini_cli = v;
    return s;
}

bool save_keys(const std::string& path, const Settings& s, std::string* error) {
    std::string tmp = path + ".new";
    int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) {
        if (error) *error = "can't write " + tmp;
        return false;
    }
    fchmod(fd, 0600);
    std::string text = "# Star Edit model keys. Readable only by this user.\n";
    auto put = [&](const char* k, const std::string& v) {
        if (!v.empty() && v.find('\n') == std::string::npos) text += std::string(k) + "=" + v + "\n";
    };
    put("OPENROUTER_API_KEY", s.openrouter_key);
    put("ANTHROPIC_API_KEY", s.anthropic_key);
    put("GEMINI_API_KEY", s.gemini_key);
    Settings plain;
    for (const auto& r : s.routes) {
        bool is_default = false;
        for (const auto& d : plain.routes)
            if (d.name == r.name && d.steps == r.steps) is_default = true;
        if (is_default) continue;
        std::string line;
        for (const auto& st : r.steps) line += (line.empty() ? "" : " ") + to_string(st);
        text += "ROUTE_" + r.name + "=" + line + "\n";
    }
    bool ok = write(fd, text.data(), text.size()) == ssize_t(text.size());
    ok = fsync(fd) == 0 && ok;
    close(fd);
    if (!ok || rename(tmp.c_str(), path.c_str()) != 0) {
        unlink(tmp.c_str());
        if (error) *error = "can't save " + path;
        return false;
    }
    return true;
}

// --- request bodies -------------------------------------------------------------------

bool adaptive_model(const std::string& model) {
    // anthropic/claude-sonnet-5.5, claude-opus-4-6, claude-haiku-5-5-20261201 ...
    std::string m = model;
    if (auto slash = m.rfind('/'); slash != std::string::npos) m = m.substr(slash + 1);
    if (m.rfind("claude-", 0) != 0) return false;
    m = m.substr(7);
    static const char* families[] = {"opus-", "sonnet-", "haiku-", "fable-", "mythos-"}; // model families
    bool known = false;
    for (const char* f : families) {
        std::string fs = f;
        if (m.rfind(fs, 0) == 0) {
            m = m.substr(fs.size());
            known = true;
            break;
        }
    }
    if (!known) return false; // older names put the version first
    int major = 0, minor = 0;
    std::size_t i = 0;
    while (i < m.size() && m[i] >= '0' && m[i] <= '9') major = major * 10 + (m[i++] - '0');
    if (i == 0) return false;
    if (i < m.size() && (m[i] == '-' || m[i] == '.')) {
        std::size_t j = i + 1;
        // a minor version is one or two digits; eight digits is a date
        std::size_t k = j;
        while (k < m.size() && m[k] >= '0' && m[k] <= '9') ++k;
        if (k - j >= 1 && k - j <= 2)
            for (std::size_t q = j; q < k; ++q) minor = minor * 10 + (m[q] - '0');
    }
    return major > 4 || (major == 4 && minor >= 6);
}

json::Value anthropic_body(const Step& s, const Request& r) {
    json::Value b;
    b["model"] = s.model;
    int max_tokens = std::max(1, r.max_tokens);
    if (!r.system.empty()) b["system"] = r.system;
    json::Value& msgs = b["messages"];
    msgs = json::Value::array();
    for (const auto& m : r.messages) {
        json::Value j;
        j["role"] = m.role == "assistant" ? "assistant" : "user";
        j["content"] = m.text;
        msgs.push(std::move(j));
    }
    if (adaptive_model(s.model)) {
        if (r.think) {
            json::Value& t = b["thinking"];
            t["type"] = "adaptive";
            t["display"] = "summarized";
        }
        std::string effort = !r.effort.empty() ? r.effort : r.think ? "high" : "";
        if (!effort.empty()) b["output_config"]["effort"] = effort;
    } else if (r.think) {
        int budget = std::max(1024, max_tokens / 2);
        max_tokens = std::max(max_tokens, budget + 1024);
        json::Value& t = b["thinking"];
        t["type"] = "enabled";
        t["budget_tokens"] = budget;
    }
    b["max_tokens"] = max_tokens;
    return b;
}

json::Value openai_body(const Step& s, const Request& r) {
    json::Value b;
    b["model"] = s.model;
    json::Value& msgs = b["messages"];
    msgs = json::Value::array();
    if (!r.system.empty()) {
        json::Value j;
        j["role"] = "system";
        j["content"] = r.system;
        msgs.push(std::move(j));
    }
    for (const auto& m : r.messages) {
        json::Value j;
        j["role"] = m.role == "assistant" ? "assistant" : "user";
        j["content"] = m.text;
        msgs.push(std::move(j));
    }
    b["max_tokens"] = std::max(1, r.max_tokens);
    if (s.provider == Provider::OpenRouter && (r.think || !r.effort.empty()))
        b["reasoning"]["effort"] = r.effort.empty() ? "high" : r.effort;
    b["stream"] = false;
    return b;
}

// --- running a command ------------------------------------------------------------------

std::optional<std::string> run_command(const std::vector<std::string>& argv, const std::vector<std::string>& extra_env,
                                       const std::string& input, int timeout_ms, std::string* error) {
    auto fail = [&](std::string why) -> std::optional<std::string> {
        if (error) *error = std::move(why);
        return std::nullopt;
    };
    if (argv.empty()) return fail("no command");
    // an empty folder to run in, so the tool sees no files of ours
    char dir[] = "/tmp/pp-ai-XXXXXX";
    if (!mkdtemp(dir)) return fail("can't make a work folder");
    std::vector<std::string> envs;
    for (char** e = environ; e && *e; ++e) {
        std::string kv = *e;
        bool replaced = false;
        for (const auto& x : extra_env)
            if (kv.substr(0, kv.find('=') + 1) == x.substr(0, x.find('=') + 1)) replaced = true;
        if (!replaced) envs.push_back(kv);
    }
    envs.insert(envs.end(), extra_env.begin(), extra_env.end());
    std::vector<char*> av, ev;
    for (const auto& a : argv) av.push_back(const_cast<char*>(a.c_str()));
    av.push_back(nullptr);
    for (const auto& e : envs) ev.push_back(const_cast<char*>(e.c_str()));
    ev.push_back(nullptr);

    int in[2], out[2], err[2];
    if (pipe2(in, O_CLOEXEC) || pipe2(out, O_CLOEXEC) || pipe2(err, O_CLOEXEC)) {
        rmdir(dir);
        return fail("can't make pipes");
    }
    pid_t pid = fork();
    if (pid < 0) {
        rmdir(dir);
        return fail("can't start the command");
    }
    if (pid == 0) {
        dup2(in[0], 0);
        dup2(out[1], 1);
        dup2(err[1], 2);
        if (chdir(dir) != 0) _exit(126);
        execvpe(av[0], av.data(), ev.data());
        _exit(127);
    }
    close(in[0]);
    close(out[1]);
    close(err[1]);
    fcntl(in[1], F_SETFL, O_NONBLOCK);
    std::string so, se;
    std::size_t sent = 0;
    if (input.empty()) {
        close(in[1]);
        in[1] = -1;
    }
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    bool timed_out = false;
    int open_out = 2;
    while (open_out > 0) {
        auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
        if (left <= 0) {
            timed_out = true;
            break;
        }
        pollfd p[3] = {{out[0], POLLIN, 0}, {err[0], POLLIN, 0}, {in[1], POLLOUT, 0}};
        nfds_t n = in[1] >= 0 ? 3 : 2;
        if (poll(p, n, int(std::min<long long>(left, 1000))) < 0 && errno != EINTR) break;
        char buf[8192];
        for (int k = 0; k < 2; ++k) {
            int fd = k == 0 ? out[0] : err[0];
            if (fd < 0 || !(p[k].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            ssize_t r = read(fd, buf, sizeof buf);
            if (r > 0) {
                (k == 0 ? so : se).append(buf, std::size_t(r));
                if (so.size() > (16u << 20)) timed_out = true;
            } else if (r == 0 || errno != EAGAIN) {
                close(fd);
                (k == 0 ? out[0] : err[0]) = -1;
                --open_out;
            }
        }
        if (timed_out) break;
        if (in[1] >= 0 && (p[2].revents & (POLLOUT | POLLERR | POLLHUP))) {
            ssize_t w = write(in[1], input.data() + sent, input.size() - sent);
            if (w > 0) sent += std::size_t(w);
            if (w < 0 && errno != EAGAIN) sent = input.size();
            if (sent >= input.size()) {
                close(in[1]);
                in[1] = -1;
            }
        }
    }
    if (timed_out) kill(pid, SIGKILL);
    for (int fd : {in[1], out[0], err[0]})
        if (fd >= 0) close(fd);
    int status = 0;
    waitpid(pid, &status, 0);
    rmdir(dir);
    if (timed_out) return fail("timed out");
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        if (WIFEXITED(status) && WEXITSTATUS(status) == 127) return fail("command not found");
        std::string tail = se.size() > 300 ? se.substr(se.size() - 300) : se;
        return fail("the command failed" + (tail.empty() ? std::string() : ": " + tail));
    }
    return so;
}

// --- the harness ----------------------------------------------------------------------

Harness::Harness(Settings s) : s_(std::move(s)), http_(http::send), run_(run_command) {}

std::string Harness::scrub(std::string s) const {
    for (const std::string* k : {&s_.openrouter_key, &s_.anthropic_key, &s_.gemini_key}) {
        if (k->size() < 4) continue;
        for (auto at = s.find(*k); at != std::string::npos; at = s.find(*k, at)) s.replace(at, k->size(), "***");
    }
    for (char& ch : s)
        if (ch == '\n' || ch == '\r' || ch == '\t') ch = ' ';
    if (s.size() > 300) s = s.substr(0, 300) + "...";
    return s;
}

void Harness::log(const std::string& route, const Attempt& a) const {
    if (s_.log_path.empty()) return;
    std::FILE* f = std::fopen(s_.log_path.c_str(), "a");
    if (!f) return;
    std::time_t now = std::time(nullptr);
    std::tm tm{};
    gmtime_r(&now, &tm);
    char when[32];
    std::strftime(when, sizeof when, "%Y-%m-%dT%H:%M:%SZ", &tm);
    std::string line = std::string(when) + " route=" + route + " step=" + to_string(a.step) + " status=" +
                       std::to_string(a.status) + " ms=" + std::to_string(a.ms) +
                       (a.error.empty() ? " answered" : " handed over: " + scrub(a.error));
    std::fprintf(f, "%s\n", line.c_str());
    std::fclose(f);
}

std::vector<std::pair<Step, bool>> Harness::readiness(const std::string& route) const {
    std::vector<std::pair<Step, bool>> out;
    for (const auto& r : s_.routes)
        if (r.name == route)
            for (const auto& st : r.steps) {
                bool ready = st.provider == Provider::OpenRouter  ? !s_.openrouter_key.empty()
                             : st.provider == Provider::Anthropic ? !s_.anthropic_key.empty()
                             : st.provider == Provider::GeminiCli ? !s_.gemini_key.empty()
                                                                  : true;
                out.emplace_back(st, ready);
            }
    return out;
}

namespace {

std::string error_text(const http::Response& res) {
    if (res.status == 0) return res.error.empty() ? "no answer" : res.error;
    std::string msg;
    if (auto j = json::parse(res.body)) {
        const json::Value& e = (*j)["error"];
        msg = e.is_string() ? e.as_string() : e["message"].str();
    }
    return "HTTP " + std::to_string(res.status) + (msg.empty() ? "" : ": " + msg);
}

std::string transcript(const Request& r) {
    std::string t;
    if (!r.system.empty()) t += r.system + "\n\n";
    for (const auto& m : r.messages) {
        if (r.messages.size() > 1) t += (m.role == "assistant" ? "Assistant: " : "User: ");
        t += m.text + "\n";
    }
    return t;
}

} // namespace

Attempt Harness::try_step(const Step& st, const Request& r, std::string& text) const {
    Attempt a;
    a.step = st;
    auto t0 = std::chrono::steady_clock::now();
    auto done = [&]() {
        a.ms = long(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count());
        a.error = scrub(a.error);
        return a;
    };
    http::Request q;
    q.timeout_ms = s_.timeout_ms;
    q.headers.emplace_back("Content-Type", "application/json");
    switch (st.provider) {
    case Provider::OpenRouter:
        if (s_.openrouter_key.empty()) {
            a.skipped = true;
            a.error = "no key";
            return done();
        }
        q.url = s_.openrouter_base + "/chat/completions";
        q.headers.emplace_back("Authorization", "Bearer " + s_.openrouter_key);
        q.headers.emplace_back("X-Title", "PlayPlay Star Edit");
        q.body = json::dump(openai_body(st, r));
        break;
    case Provider::Anthropic:
        if (s_.anthropic_key.empty()) {
            a.skipped = true;
            a.error = "no key";
            return done();
        }
        q.url = s_.anthropic_base + "/v1/messages";
        q.headers.emplace_back("x-api-key", s_.anthropic_key);
        q.headers.emplace_back("anthropic-version", "2023-06-01");
        q.body = json::dump(anthropic_body(st, r));
        break;
    case Provider::Local:
        q.url = s_.local_base + "/chat/completions";
        q.body = json::dump(openai_body(st, r));
        break;
    case Provider::GeminiCli: {
        if (s_.gemini_key.empty() || r.vision) {
            a.skipped = true;
            a.error = r.vision ? "text only" : "no key";
            return done();
        }
        std::vector<std::string> argv{s_.gemini_cli};
        if (st.model != "default") {
            argv.push_back("-m");
            argv.push_back(st.model);
        }
        std::string why;
        auto outp = run_(argv, {"GEMINI_API_KEY=" + s_.gemini_key}, transcript(r), s_.timeout_ms, &why);
        if (!outp) {
            a.error = why.empty() ? "the command failed" : why;
            return done();
        }
        std::string t = *outp;
        while (!t.empty() && (t.back() == '\n' || t.back() == ' ' || t.back() == '\r')) t.pop_back();
        if (t.empty()) {
            a.error = "empty answer";
            return done();
        }
        text = std::move(t);
        a.status = 200;
        return done();
    }
    }
    http::Response res = http_(q);
    a.status = res.status;
    if (res.status < 200 || res.status >= 300) {
        a.error = error_text(res);
        return done();
    }
    auto j = json::parse(res.body);
    if (!j) {
        a.error = "the answer was not JSON";
        return done();
    }
    std::string t;
    if (st.provider == Provider::Anthropic) {
        for (const auto& block : (*j)["content"].items())
            if (block["type"].str() == "text") t += block["text"].str();
    } else {
        const json::Value& choices = (*j)["choices"];
        if (choices.size() > 0) t = choices.items()[0]["message"]["content"].str();
    }
    if (t.find_first_not_of(" \n\r\t") == std::string::npos) {
        a.error = "empty answer";
        return done();
    }
    text = std::move(t);
    return done();
}

Result Harness::complete(const Request& r) const {
    Result out;
    const Route* route = nullptr;
    for (const auto& x : s_.routes)
        if (x.name == r.route) route = &x;
    if (!route) {
        out.error = "no route called " + r.route;
        return out;
    }
    for (const auto& st : route->steps) {
        std::string text;
        Attempt a = try_step(st, r, text);
        out.attempts.push_back(a);
        if (a.skipped) continue;
        log(route->name, a);
        if (a.error.empty()) {
            out.ok = true;
            out.text = std::move(text);
            out.answered_by = st;
            return out;
        }
    }
    out.error = "no model answered";
    for (const auto& a : out.attempts)
        if (!a.skipped) out.error += "; " + to_string(a.step) + ": " + a.error;
    bool any = std::any_of(out.attempts.begin(), out.attempts.end(), [](const Attempt& a) { return !a.skipped; });
    if (!any) out.error = "no model is set up: add a key (OpenRouter, Anthropic or Gemini) or run a local model";
    return out;
}

} // namespace playplay::edit::ai
