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

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>

namespace {

namespace json = playplay::json;

void usage() {
    std::fprintf(stderr, "usage: playplayctl [--at ADDR:PORT] [--token-file PATH] [--as NAME] COMMAND\n"
                         "  list                     the actions and what each needs\n"
                         "  call NAME [JSON-ARGS]    run an action, e.g. call switcher.preview '{\"source\":2}'\n"
                         "  events [AFTER]           events after a sequence number\n"
                         "  log                      the last calls and who made them\n");
}

/// The token file, read only when nobody but its owner can read it.
std::string read_token(const std::string& path) {
    struct stat st{};
    if (::stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || (st.st_mode & 077) != 0)
        return {};
    std::ifstream f(path);
    std::string t;
    std::getline(f, t);
    while (!t.empty() && (t.back() == '\r' || t.back() == ' '))
        t.pop_back();
    return t;
}

bool http(const std::string& at, const std::string& method, const std::string& path, const std::string& token,
          const std::string& who, const std::string& body, int& code, std::string& out, std::string& err) {
    const std::size_t colon = at.rfind(':');
    const std::string host = colon == std::string::npos ? "127.0.0.1" : at.substr(0, colon);
    const int port = std::atoi(colon == std::string::npos ? at.c_str() : at.c_str() + colon + 1);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(static_cast<std::uint16_t>(port));
    if (port <= 0 || port > 65535 || inet_pton(AF_INET, host.c_str(), &a.sin_addr) != 1) {
        err = "bad address " + at;
        return false;
    }
    const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0 || ::connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) {
        err = "the console isn't answering on " + at + " (" + std::strerror(errno) + ")";
        if (fd >= 0)
            ::close(fd);
        return false;
    }
    timeval tv{30, 0};
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    std::string req = method + " " + path + " HTTP/1.1\r\nHost: " + at + "\r\nAuthorization: Bearer " + token +
                      "\r\nConnection: close\r\n";
    if (!who.empty())
        req += "X-PlayPlay-Who: " + who + "\r\n";
    if (method == "POST")
        req += "Content-Type: application/json\r\nContent-Length: " + std::to_string(body.size()) + "\r\n";
    req += "\r\n" + body;
    std::size_t sent = 0;
    while (sent < req.size()) {
        const ssize_t n = ::send(fd, req.data() + sent, req.size() - sent, MSG_NOSIGNAL);
        if (n <= 0)
            break;
        sent += std::size_t(n);
    }
    std::string resp;
    char buf[8192];
    for (;;) {
        const ssize_t n = ::recv(fd, buf, sizeof buf, 0);
        if (n <= 0)
            break;
        resp.append(buf, std::size_t(n));
    }
    ::close(fd);
    const std::size_t hend = resp.find("\r\n\r\n");
    if (resp.rfind("HTTP/1.", 0) != 0 || hend == std::string::npos) {
        err = "no answer from the console";
        return false;
    }
    code = std::atoi(resp.c_str() + 9);
    out = resp.substr(hend + 4);
    return true;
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
