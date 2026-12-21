// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// pp: the PlayPlay command line. Talk to the station's assistant, or run any
// action of the console directly, from a terminal on this box.
//
//   pp                              chat with the assistant (a session of its own)
//   pp ai "fill tomorrow with news" one job, then exit when it's done
//   pp switcher take                any action: GROUP VERB [values or name=value]
//   pp do schedule.hour day=friday hour=18
//   pp actions [GROUP] / pp help ACTION
//   pp state / pp events [-f] / pp log / pp sessions
//
// It uses the console's API on the loopback with the owner-only API token,
// like playplayctl. Steps the assistant may not take by itself wait for a
// yes here (y/N); with no terminal to ask, they are refused.
#include "cli_http.hpp"
#include "playplay/console/settings.hpp"
#include "playplay/edit/json.hpp"
#include "pp_lib.hpp"

#include <sys/ioctl.h>
#include <unistd.h>

#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace {

namespace json = playplay::json;
namespace pp = playplay::pp;

volatile std::sig_atomic_t g_interrupted = 0;
void on_sigint(int) { g_interrupted = 1; }

void usage(std::FILE* to) {
    std::fprintf(to,
                 "usage: pp [--at ADDR:PORT] [--token-file PATH] [--as NAME] [--session NAME] [--json] [COMMAND]\n"
                 "  (nothing) | chat          talk with the assistant; /allow /deny /stop /clear /quit\n"
                 "  ai TEXT...                one job for the assistant; exits when it's done\n"
                 "  GROUP VERB [ARGS]         run an action, e.g. pp switcher preview 2\n"
                 "  do ACTION [ARGS]          the same with the full name, e.g. pp do cg.take_out\n"
                 "                            ARGS: values in order, name=value, or one JSON object\n"
                 "  actions [GROUP]           what there is to run\n"
                 "  help ACTION               what an action does and what it needs\n"
                 "  state                     what is on air and what the console is doing\n"
                 "  events [-f] [AFTER]       what happened (-f: keep watching)\n"
                 "  log                       the last calls and who made them\n"
                 "  sessions                  the assistant's conversations\n"
                 "  completion bash           a bash completion script\n");
}

struct Api {
    std::string at = "127.0.0.1:8080", token, who = "pp";
    bool as_json = false;

    /// GET or POST; the parsed answer, or null with `err` set.
    std::optional<json::Value> req(const std::string& method, const std::string& path, const std::string& body,
                                   std::string& err, int* code_out = nullptr) const {
        int code = 0;
        std::string out;
        if (!playplay::cli::http(at, method, path, token, who, body, code, out, err))
            return std::nullopt;
        if (code_out)
            *code_out = code;
        auto v = json::parse(out);
        if (!v) {
            err = "the console sent something that isn't JSON (HTTP " + std::to_string(code) + ")";
            return std::nullopt;
        }
        return v;
    }

    /// One action. The result, or null with `err` (the action's own error).
    std::optional<json::Value> call(const std::string& action, const json::Value& args, std::string& err) const {
        json::Value r = json::Value::object();
        r["action"] = action;
        r["args"] = args;
        auto v = req("POST", "/api/v1/call", json::dump(r), err);
        if (!v)
            return std::nullopt;
        if (!(*v)["ok"].as_bool()) {
            err = (*v)["error"].str("the console said no");
            return std::nullopt;
        }
        return (*v)["result"];
    }
};

int term_width() {
    winsize w{};
    if (::ioctl(STDOUT_FILENO, TIOCGWINSZ, &w) == 0 && w.ws_col >= 40)
        return std::min<int>(w.ws_col, 120);
    return 80;
}

void print_result(const json::Value& v, bool as_json) {
    if (as_json || !v.is_object() || !v.find("kind") || !v.find("title")) {
        std::printf("%s\n", json::dump(v, 2).c_str());
        return;
    }
    std::printf("%s", pp::card_text(v, term_width()).c_str());
}

// --- the assistant ---------------------------------------------------------------------

bool interactive() { return ::isatty(STDIN_FILENO) && ::isatty(STDOUT_FILENO); }

/// Prints a conversation's new lines; returns false when the console stops answering.
bool show_lines(const Api& api, const json::Value& poll) {
    for (const auto& l : poll["lines"].items()) {
        const std::string who = l["who"].str();
        const std::string text = l["text"].str();
        if (api.as_json) {
            std::printf("%s\n", json::dump(l).c_str());
            continue;
        }
        if (who == "you")
            continue; // they typed it
        if (who == "widget" && l["widget"].is_object())
            std::printf("%s", pp::card_text(l["widget"], term_width()).c_str());
        else if (who == "assistant")
            std::printf("%s\n", text.c_str());
        else if (who == "action")
            std::printf("  > %s\n", text.c_str());
        else if (who == "result")
            ; // the card or the assistant's words say what came of it
        else if (who == "error")
            std::printf("  ! %s\n", text.c_str());
        else
            std::printf("  - %s\n", text.c_str());
    }
    std::fflush(stdout);
    return true;
}

/// Follows a job until the assistant is idle. 0 done, 1 an error, 3 a step refused for want of a yes.
int follow(const Api& api, const std::string& session, std::int64_t& last, bool ask_here) {
    int rc = 0;
    bool asked_for = false;
    for (;;) {
        if (g_interrupted) {
            g_interrupted = 0;
            std::string err;
            json::Value a = json::Value::object();
            a["session"] = session;
            api.call("agent.stop", a, err);
            std::printf("\n(stopped)\n");
            return 1;
        }
        std::string err;
        json::Value a = json::Value::object();
        a["session"] = session;
        a["after"] = last;
        auto p = api.call("agent.poll", a, err);
        if (!p) {
            std::fprintf(stderr, "pp: %s\n", err.c_str());
            return 1;
        }
        show_lines(api, *p);
        last = std::max(last, (*p)["last"].as_int(last));
        const json::Value& w = (*p)["waiting"];
        if (w.is_object() && !asked_for) {
            asked_for = true;
            const std::string what = w["action"].str() + " " + json::dump(w["args"]);
            bool yes = false;
            if (ask_here) {
                std::printf("Allow %s? (%s step: %s) [y/N] ", what.c_str(), w["risk"].str("a").c_str(),
                            w["help"].str().c_str());
                std::fflush(stdout);
                std::string ans;
                if (!std::getline(std::cin, ans))
                    ans.clear();
                yes = !ans.empty() && (ans[0] == 'y' || ans[0] == 'Y');
            } else {
                std::fprintf(stderr, "pp: the assistant wants to run %s, which needs a yes; refused (no terminal)\n",
                             what.c_str());
                rc = 3;
            }
            json::Value s = json::Value::object();
            s["session"] = session;
            if (!api.call(yes ? "agent.allow" : "agent.deny", s, err)) {
                std::fprintf(stderr, "pp: %s\n", err.c_str());
                return 1;
            }
            continue;
        }
        if (!w.is_object())
            asked_for = false;
        if (!(*p)["busy"].as_bool() && !w.is_object())
            return rc;
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
    }
}

int ask(const Api& api, const std::string& session, const std::string& text, std::int64_t& last, bool ask_here) {
    std::string err;
    json::Value a = json::Value::object();
    a["session"] = session;
    a["text"] = text;
    if (!api.call("agent.ask", a, err)) {
        std::fprintf(stderr, "pp: %s\n", err.c_str());
        return 1;
    }
    return follow(api, session, last, ask_here);
}

std::int64_t newest_line(const Api& api, const std::string& session) {
    std::string err;
    json::Value a = json::Value::object();
    a["session"] = session;
    a["after"] = std::int64_t(0);
    if (auto p = api.call("agent.poll", a, err))
        return (*p)["last"].as_int(0);
    return 0; // a new conversation
}

int chat(const Api& api, const std::string& session) {
    std::int64_t last = newest_line(api, session);
    std::printf("PlayPlay assistant (session %s). Ask for anything the console does; /quit to leave.\n",
                session.c_str());
    for (;;) {
        std::printf("pp> ");
        std::fflush(stdout);
        std::string line;
        if (!std::getline(std::cin, line)) {
            std::printf("\n");
            return 0;
        }
        while (!line.empty() && (line.back() == ' ' || line.back() == '\r'))
            line.pop_back();
        if (line.empty())
            continue;
        if (line == "/quit" || line == "/exit")
            return 0;
        if (line == "/help") {
            std::printf("/allow /deny   a waiting step\n/stop          stop the job\n/clear         forget this "
                        "conversation\n/quit          leave (the conversation stays for 30 minutes)\n");
            continue;
        }
        if (line == "/allow" || line == "/deny" || line == "/stop" || line == "/clear") {
            std::string err;
            json::Value a = json::Value::object();
            a["session"] = session;
            if (!api.call("agent." + line.substr(1), a, err))
                std::fprintf(stderr, "pp: %s\n", err.c_str());
            if (line == "/clear")
                last = 0;
            continue;
        }
        ask(api, session, line, last, true);
    }
}

// --- direct actions ----------------------------------------------------------------------

int run_action(const Api& api, const json::Value& catalog, const std::string& name,
               const std::vector<std::string>& words) {
    const json::Value* spec = pp::find_action(catalog, name);
    if (!spec) {
        std::fprintf(stderr, "pp: no action called %s (pp actions lists them)\n", name.c_str());
        return 2;
    }
    json::Value args;
    std::string err;
    if (!pp::parse_args(words, *spec, args, err)) {
        std::fprintf(stderr, "pp: %s: %s (pp help %s)\n", name.c_str(), err.c_str(), name.c_str());
        return 2;
    }
    auto r = api.call(name, args, err);
    if (!r) {
        std::fprintf(stderr, "pp: %s: %s\n", name.c_str(), err.c_str());
        return 1;
    }
    print_result(*r, api.as_json);
    return 0;
}

void list_actions(const json::Value& catalog, const std::string& group) {
    for (const auto& a : catalog.items()) {
        const std::string n = a["name"].str();
        if (!group.empty() && n.rfind(group + ".", 0) != 0)
            continue;
        std::string help = a["help"].str();
        if (help.size() > 70)
            help = help.substr(0, 67) + "...";
        std::printf("%-26s %-7s %s\n", n.c_str(), a["risk"].str().c_str(), help.c_str());
    }
}

void help_action(const json::Value& a) {
    std::printf("%s  (%s)\n  %s\n", a["name"].str().c_str(), a["risk"].str().c_str(), a["help"].str().c_str());
    const json::Value& s = a["input_schema"];
    std::vector<std::string> req;
    for (const auto& r : s["required"].items())
        req.push_back(r.str());
    for (const auto& [k, p] : s["properties"].members()) {
        const bool must = std::find(req.begin(), req.end(), k) != req.end();
        std::string line = "  " + k + (must ? " (needed)" : "") + ": " + p["type"].str("any");
        if (!p["description"].str().empty())
            line += ", " + p["description"].str();
        if (p["enum"].size()) {
            line += " [";
            for (std::size_t i = 0; i < p["enum"].size(); ++i)
                line += (i ? " " : "") + p["enum"].items()[i].str();
            line += "]";
        }
        std::printf("%s\n", line.c_str());
    }
    const std::string n = a["name"].str();
    const std::size_t dot = n.find('.');
    std::printf("  e.g. pp %s %s%s\n", n.substr(0, dot).c_str(), n.substr(dot + 1).c_str(),
                req.empty() ? "" : (" " + req[0] + "=...").c_str());
}

void completion_bash() {
    std::printf(
        "# PlayPlay: bash completion for pp (source it, or put it in /etc/bash_completion.d/pp)\n"
        "_pp() {\n"
        "  local cur=${COMP_WORDS[COMP_CWORD]}\n"
        "  local names\n"
        "  names=$(pp actions 2>/dev/null | awk '{print $1}')\n"
        "  if [ \"$COMP_CWORD\" -eq 1 ]; then\n"
        "    local groups\n"
        "    groups=$(printf '%%s\\n' $names | cut -d. -f1 | sort -u)\n"
        "    COMPREPLY=( $(compgen -W \"chat ai do actions help state events log sessions completion $groups\" -- "
        "\"$cur\") )\n"
        "  elif [ \"$COMP_CWORD\" -eq 2 ]; then\n"
        "    case ${COMP_WORDS[1]} in\n"
        "      do|help) COMPREPLY=( $(compgen -W \"$names\" -- \"$cur\") ) ;;\n"
        "      *) COMPREPLY=( $(compgen -W \"$(printf '%%s\\n' $names | grep \"^${COMP_WORDS[1]}\\.\" | cut -d. "
        "-f2)\" -- \"$cur\") ) ;;\n"
        "    esac\n"
        "  fi\n"
        "}\n"
        "complete -F _pp pp\n");
}

} // namespace

int main(int argc, char** argv) {
    Api api;
    std::string token_file, session;
    if (const char* l = std::getenv("PLAYPLAY_LISTEN"); l && *l)
        api.at = l;
    int i = 1;
    for (; i < argc && argv[i][0] == '-' && argv[i][1] == '-'; ++i) {
        const std::string a = argv[i];
        if ((a == "--at" || a == "--token-file" || a == "--as" || a == "--session") && i + 1 < argc) {
            const std::string v = argv[++i];
            if (a == "--at")
                api.at = v;
            else if (a == "--token-file")
                token_file = v;
            else if (a == "--as")
                api.who = v;
            else
                session = v;
        } else if (a == "--json") {
            api.as_json = true;
        } else if (a == "--help") {
            usage(stdout);
            return 0;
        } else {
            usage(stderr);
            return 2;
        }
    }
    std::vector<std::string> words(argv + i, argv + argc);
    if (!words.empty() && words[0] == "completion") {
        if (words.size() == 2 && words[1] == "bash") {
            completion_bash();
            return 0;
        }
        usage(stderr);
        return 2;
    }
    if (!words.empty() && (words[0] == "-h" || words[0] == "help") && words.size() == 1) {
        usage(stdout);
        return 0;
    }

    if (token_file.empty()) {
        token_file = "/var/lib/playplay/api-token";
        if (::access(token_file.c_str(), R_OK) != 0)
            token_file = playplay::console::state_dir() + "/api-token";
    }
    api.token = playplay::cli::read_token(token_file);
    if (api.token.empty()) {
        std::fprintf(stderr,
                     "pp: can't read the API token at %s (it must exist and be readable only by its owner; run as "
                     "the console's user or root)\n",
                     token_file.c_str());
        return 1;
    }
    std::signal(SIGINT, on_sigint);
    if (session.empty())
        session = "pp-" + std::to_string(::getuid()) + "-" + std::to_string(::getppid() % 100000);

    const std::string cmd = words.empty() ? "chat" : words[0];
    std::string err;
    if (cmd == "chat") {
        if (!interactive()) {
            std::fprintf(stderr, "pp: chat needs a terminal; use pp ai TEXT in scripts\n");
            return 2;
        }
        std::signal(SIGINT, SIG_DFL); // ^C leaves the chat; /stop stops a job
        return chat(api, session);
    }
    if (cmd == "ai") {
        std::string text;
        for (std::size_t k = 1; k < words.size(); ++k)
            text += (k > 1 ? " " : "") + words[k];
        if (text.empty() || text == "-") {
            std::string l;
            text.clear();
            while (std::getline(std::cin, l))
                text += l + "\n";
        }
        if (text.empty()) {
            usage(stderr);
            return 2;
        }
        std::int64_t last = newest_line(api, session);
        return ask(api, session, text, last, interactive());
    }
    if (cmd == "state" || cmd == "log" || cmd == "sessions") {
        const std::string action = cmd == "state" ? "console.state" : cmd == "log" ? "console.log" : "agent.sessions";
        auto r = api.call(action, json::Value::object(), err);
        if (!r) {
            std::fprintf(stderr, "pp: %s\n", err.c_str());
            return 1;
        }
        std::printf("%s\n", json::dump(*r, 2).c_str());
        return 0;
    }
    if (cmd == "events") {
        bool follow_on = false;
        std::int64_t after = 0;
        for (std::size_t k = 1; k < words.size(); ++k) {
            if (words[k] == "-f")
                follow_on = true;
            else
                after = std::atoll(words[k].c_str());
        }
        do {
            auto v = api.req("GET", "/api/v1/events?after=" + std::to_string(after), {}, err);
            if (!v) {
                std::fprintf(stderr, "pp: %s\n", err.c_str());
                return 1;
            }
            for (const auto& e : v->items()) {
                after = std::max(after, e["seq"].as_int(after));
                if (api.as_json)
                    std::printf("%s\n", json::dump(e).c_str());
                else
                    std::printf("%lld %s %s\n", static_cast<long long>(e["seq"].as_int(0)), e["name"].str().c_str(),
                                json::dump(e["data"]).c_str());
            }
            std::fflush(stdout);
            if (follow_on)
                std::this_thread::sleep_for(std::chrono::seconds(1));
        } while (follow_on && !g_interrupted);
        return 0;
    }

    // Everything else needs the list of actions.
    auto catalog = api.req("GET", "/api/v1/actions", {}, err);
    if (!catalog || !catalog->is_array()) {
        std::fprintf(stderr, "pp: %s\n", err.empty() ? "no list of actions from the console" : err.c_str());
        return 1;
    }
    if (cmd == "actions") {
        list_actions(*catalog, words.size() > 1 ? words[1] : std::string());
        return 0;
    }
    if (cmd == "help") {
        std::size_t used = 0;
        const std::vector<std::string> rest(words.begin() + 1, words.end());
        const std::string name = pp::resolve(rest, *catalog, used);
        const json::Value* a = name.empty() ? nullptr : pp::find_action(*catalog, name);
        if (!a) {
            std::fprintf(stderr, "pp: no action like that (pp actions lists them)\n");
            return 2;
        }
        help_action(*a);
        return 0;
    }
    if (cmd == "do") {
        if (words.size() < 2) {
            usage(stderr);
            return 2;
        }
        return run_action(api, *catalog, words[1], {words.begin() + 2, words.end()});
    }
    std::size_t used = 0;
    const std::string name = pp::resolve(words, *catalog, used);
    if (name.empty()) {
        std::fprintf(stderr, "pp: \"%s\" isn't a command or an action. pp actions lists them; pp ai \"...\" asks "
                             "the assistant.\n",
                     cmd.c_str());
        return 2;
    }
    return run_action(api, *catalog, name, {words.begin() + std::ptrdiff_t(used), words.end()});
}
