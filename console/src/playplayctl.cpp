// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// playplayctl: runs the console's actions from a shell or a script, through
// its API on this box. Everything the screen can do is an action, so this is
// full control of the console from the command line.
//
//   playplayctl list                     the actions, with what each needs
//   playplayctl call NAME ['{"k":"v"}']  run one; prints its result as JSON
//   playplayctl events [AFTER]           what happened since a sequence number
//   playplayctl log                      the last calls and who made them
//
// The API token is read from the console's state folder (mode 600), so run it
// as the console's user (sudo -u playplay playplayctl ...) or as root.
#include "playplay/console/settings.hpp"
#include "playplay/edit/json.hpp"
#include "cli_http.hpp"

#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <string>

namespace {

namespace json = playplay::json;
using playplay::cli::http;
using playplay::cli::read_token;

void usage() {
    std::fprintf(stderr, "usage: playplayctl [--at ADDR:PORT] [--token-file PATH] [--as NAME] COMMAND\n"
                         "  list                     the actions and what each needs\n"
                         "  call NAME [JSON-ARGS]    run an action, e.g. call switcher.preview '{\"source\":2}'\n"
                         "  events [AFTER]           events after a sequence number\n"
                         "  log                      the last calls and who made them\n");
}

} // namespace

int main(int argc, char** argv) {
    std::string at = "127.0.0.1:8080", token_file, who = "cli";
    if (const char* l = std::getenv("PLAYPLAY_LISTEN"); l && *l)
        at = l;
    int i = 1;
    for (; i < argc && argv[i][0] == '-'; ++i) {
        const std::string a = argv[i];
        if ((a == "--at" || a == "--token-file" || a == "--as") && i + 1 < argc) {
            (a == "--at" ? at : a == "--token-file" ? token_file : who) = argv[++i];
        } else if (a == "-h" || a == "--help") {
            usage();
            return 0;
        } else {
            usage();
            return 2;
        }
    }
    if (i >= argc) {
        usage();
        return 2;
    }
    const std::string cmd = argv[i++];
    if (token_file.empty()) {
        // The service's own folder first (when run as root), then this user's.
        token_file = "/var/lib/playplay/api-token";
        if (::access(token_file.c_str(), R_OK) != 0)
            token_file = playplay::console::state_dir() + "/api-token";
    }
    const std::string token = read_token(token_file);
    if (token.empty()) {
        std::fprintf(stderr,
                     "playplayctl: can't read the API token at %s (it must exist and be readable only by its "
                     "owner; run as the console's user or root)\n",
                     token_file.c_str());
        return 1;
    }

    std::string method = "GET", path, body;
    if (cmd == "list") {
        path = "/api/v1/actions";
    } else if (cmd == "log") {
        path = "/api/v1/log";
    } else if (cmd == "events") {
        path = "/api/v1/events?after=" + std::string(i < argc ? argv[i] : "0");
    } else if (cmd == "call" && i < argc) {
        method = "POST";
        path = "/api/v1/call";
        json::Value req = json::Value::object();
        req["action"] = std::string(argv[i++]);
        if (i < argc) {
            auto args = json::parse(argv[i]);
            if (!args || !args->is_object()) {
                std::fprintf(stderr, "playplayctl: the arguments must be a JSON object, e.g. '{\"source\":2}'\n");
                return 2;
            }
            req["args"] = *args;
        }
        body = json::dump(req);
    } else {
        usage();
        return 2;
    }
    int code = 0;
    std::string out, err;
    if (!http(at, method, path, token, who, body, code, out, err)) {
        std::fprintf(stderr, "playplayctl: %s\n", err.c_str());
        return 1;
    }
    if (auto v = json::parse(out))
        out = json::dump(*v, 2);
    std::printf("%s\n", out.c_str());
    return code == 200 ? 0 : 1;
}
