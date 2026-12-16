// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Star Edit's model harness with no network and no money spent: the
// request shapes (adaptive thinking, never a temperature), failover down a
// route on 402/429/5xx/empty answers, skipped steps, keys kept out of logs
// and errors, the key file, the command runner and the HTTP client against
// a server on this machine.
#include "check.hpp"
#include "loopback.hpp"
#include "playplay/edit/ai.hpp"
#include "playplay/edit/http.hpp"

#include <arpa/inet.h>
#include <atomic>
#include <cstdio>
#include <fstream>
#include <netinet/in.h>
#include <sstream>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

using namespace playplay::edit;
namespace json = playplay::json;

namespace {

void steps_and_routes() {
    auto s = ai::parse_step("openrouter:anthropic/claude-sonnet-5.5");
    CHECK(s && s->provider == ai::Provider::OpenRouter && s->model == "anthropic/claude-sonnet-5.5");
    auto l = ai::parse_step("local:qwen3:1.7b");
    CHECK(l && l->provider == ai::Provider::Local && l->model == "qwen3:1.7b");
    CHECK(!ai::parse_step("nobody:x"));
    CHECK(!ai::parse_step("anthropic:"));
    CHECK(!ai::parse_step("anthropic:a b"));
    CHECK(ai::to_string(*l) == "local:qwen3:1.7b");
    auto routes = ai::default_routes();
    CHECK(routes.size() == 3);
    for (const auto& r : routes) {
        CHECK(r.steps.size() == 4);
        CHECK(r.steps[0].provider == ai::Provider::OpenRouter);
        CHECK(r.steps[1].provider == ai::Provider::Anthropic);
        CHECK(r.steps[2].provider == ai::Provider::GeminiCli);
        CHECK(r.steps[3].provider == ai::Provider::Local);
    }
    CHECK(ai::adaptive_model("claude-sonnet-5-5"));
    CHECK(ai::adaptive_model("anthropic/claude-haiku-5.5"));
    CHECK(ai::adaptive_model("claude-opus-4-6"));
    CHECK(ai::adaptive_model("claude-sonnet-5"));
    CHECK(!ai::adaptive_model("claude-sonnet-4-5"));
    CHECK(!ai::adaptive_model("claude-haiku-4-5-20251001"));
    CHECK(!ai::adaptive_model("claude-3-5-sonnet-20241022"));
    CHECK(!ai::adaptive_model("qwen3:1.7b"));
}

void bodies() {
    ai::Request r;
    r.system = "You edit news.";
    r.messages = {{"user", "Write a script"}};
    r.think = true;
    r.max_tokens = 32000;
    json::Value b = ai::anthropic_body({ai::Provider::Anthropic, "claude-sonnet-5-5"}, r);
    CHECK(b["thinking"]["type"].str() == "adaptive");
    CHECK(b["thinking"]["display"].str() == "summarized");
    CHECK(b["output_config"]["effort"].str() == "high");
    CHECK(!b.find("temperature"));
    CHECK(!b["thinking"].find("budget_tokens"));
    CHECK(b["max_tokens"].as_int() == 32000);
    CHECK(b["system"].str() == "You edit news.");
    CHECK(b["messages"].items()[0]["content"].str() == "Write a script");
    r.think = false;
    r.effort = "low";
    b = ai::anthropic_body({ai::Provider::Anthropic, "claude-haiku-5-5"}, r);
    CHECK(!b.find("thinking"));
    CHECK(b["output_config"]["effort"].str() == "low");
    // older models keep the budget form
    r.think = true;
    r.effort.clear();
    r.max_tokens = 1000;
    b = ai::anthropic_body({ai::Provider::Anthropic, "claude-sonnet-4-5"}, r);
    CHECK(b["thinking"]["type"].str() == "enabled");
    CHECK(b["thinking"]["budget_tokens"].as_int() == 1024);
    CHECK(b["max_tokens"].as_int() == 2048);
    CHECK(!b.find("output_config"));
    // OpenAI-style bodies put the system prompt first
    b = ai::openai_body({ai::Provider::OpenRouter, "anthropic/claude-sonnet-5.5"}, r);
    CHECK(b["messages"].items()[0]["role"].str() == "system");
    CHECK(b["reasoning"]["effort"].str() == "high");
    CHECK(!b.find("temperature"));
    b = ai::openai_body({ai::Provider::Local, "qwen3:1.7b"}, r);
    CHECK(!b.find("reasoning"));
}

std::string read_file(const std::string& p) {
    std::ifstream f(p);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

void failover() {
    char dir[] = "/tmp/test_ai_XXXXXX";
    CHECK(mkdtemp(dir) != nullptr);
    std::string logp = std::string(dir) + "/chain.log";

    ai::Settings s;
    s.openrouter_key = "or-SECRET-1234";
    s.anthropic_key = "an-SECRET-5678";
    s.log_path = logp;
    ai::Harness h(s);
    std::vector<http::Request> seen;
    h.set_http([&](const http::Request& q) {
        seen.push_back(q);
        http::Response res;
        if (q.url.find("openrouter") != std::string::npos) {
            res.status = 402;
            res.body = R"({"error":{"message":"Insufficient credits for key or-SECRET-1234"}})";
        } else {
            res.status = 200;
            res.body = R"({"content":[{"type":"thinking","thinking":"hm"},{"type":"text","text":"Here is the script."}]})";
        }
        return res;
    });
    ai::Request r;
    r.messages = {{"user", "Write a script"}};
    auto out = h.complete(r);
    CHECK(out.ok);
    CHECK(out.text == "Here is the script.");
    CHECK(out.answered_by.provider == ai::Provider::Anthropic);
    CHECK(out.attempts.size() == 2);
    CHECK(out.attempts[0].status == 402);
    CHECK(out.attempts[0].error.find("Insufficient credits") != std::string::npos);
    CHECK(out.attempts[0].error.find("SECRET") == std::string::npos); // the key is scrubbed
    CHECK(seen.size() == 2);
    bool auth = false, ver = false;
    for (const auto& [k, v] : seen[1].headers) {
        if (k == "x-api-key" && v == s.anthropic_key) auth = true;
        if (k == "anthropic-version") ver = true;
    }
    CHECK(auth && ver);
    CHECK(seen[1].url == "https://api.anthropic.com/v1/messages");
    std::string log = read_file(logp);
    CHECK(log.find("step=openrouter:anthropic/claude-sonnet-5.5 status=402") != std::string::npos);
    CHECK(log.find("step=anthropic:claude-sonnet-5-5 status=200") != std::string::npos);
    CHECK(log.find("SECRET") == std::string::npos);

    // every kind of failure hands over; the Gemini step runs the command
    for (int code : {429, 500, 503, 401, 0}) {
        ai::Settings s2 = s;
        s2.gemini_key = "gm-SECRET-9";
        ai::Harness h2(s2);
        h2.set_http([&](const http::Request&) {
            http::Response res;
            res.status = code;
            if (code == 0) res.error = "timed out";
            return res;
        });
        std::vector<std::string> ran_env;
        std::string ran_input;
        h2.set_runner([&](const std::vector<std::string>& argv, const std::vector<std::string>& env,
                          const std::string& input, int, std::string*) -> std::optional<std::string> {
            CHECK(argv.size() == 1 && argv[0] == "gemini");
            ran_env = env;
            ran_input = input;
            return std::string("From Gemini.\n");
        });
        auto o = h2.complete(r);
        CHECK(o.ok);
        CHECK(o.text == "From Gemini.");
        CHECK(o.answered_by.provider == ai::Provider::GeminiCli);
        CHECK(ran_env.size() == 1 && ran_env[0] == "GEMINI_API_KEY=gm-SECRET-9");
        CHECK(ran_input.find("Write a script") != std::string::npos);
    }

    // an empty answer counts as a failure; pictures skip the Gemini step;
    // the local model is last
    {
        ai::Settings s3 = s;
        s3.gemini_key = "gm-SECRET-9";
        ai::Harness h3(s3);
        h3.set_http([&](const http::Request& q) {
            http::Response res;
            res.status = 200;
            res.body = q.url.find("11434") != std::string::npos
                           ? R"({"choices":[{"message":{"role":"assistant","content":"Local answer"}}]})"
                           : q.url.find("openrouter") != std::string::npos
                                 ? R"({"choices":[{"message":{"content":"   "}}]})"
                                 : R"({"content":[]})";
            return res;
        });
        h3.set_runner([&](auto&&...) -> std::optional<std::string> {
            CHECK(false); // never runs for a picture request
            return std::nullopt;
        });
        ai::Request pic = r;
        pic.vision = true;
        auto o = h3.complete(pic);
        CHECK(o.ok);
        CHECK(o.text == "Local answer");
        CHECK(o.attempts.size() == 4);
        CHECK(o.attempts[0].error == "empty answer");
        CHECK(o.attempts[2].skipped);
    }

    // no keys and no local model: a plain reason
    {
        ai::Settings none;
        ai::Harness hn(none);
        hn.set_http([](const http::Request&) {
            http::Response res;
            res.error = "can't connect to 127.0.0.1:11434";
            return res;
        });
        auto o = hn.complete(r);
        CHECK(!o.ok);
        CHECK(o.error.find("no model answered") != std::string::npos);
        CHECK(o.error.find("11434") != std::string::npos);
        auto ready = hn.readiness("sonnet");
        CHECK(ready.size() == 4 && !ready[0].second && !ready[1].second && !ready[2].second && ready[3].second);
        ai::Request bad = r;
        bad.route = "nope";
        CHECK(hn.complete(bad).error == "no route called nope");
    }
    std::remove(logp.c_str());
    rmdir(dir);
}

void key_file() {
    char dir[] = "/tmp/test_ai_XXXXXX";
    CHECK(mkdtemp(dir) != nullptr);
    std::string path = std::string(dir) + "/ai-keys";
    ai::Settings s;
    s.anthropic_key = "an-key";
    s.gemini_key = "gm-key";
    s.routes.back() = {"plan", {*ai::parse_step("anthropic:claude-sonnet-5-5"), *ai::parse_step("local:qwen3:8b")}};
    std::string why;
    CHECK(ai::save_keys(path, s, &why));
    struct stat st{};
    CHECK(stat(path.c_str(), &st) == 0 && (st.st_mode & 0777) == 0600);
    unsetenv("ANTHROPIC_API_KEY");
    unsetenv("GEMINI_API_KEY");
    setenv("OPENROUTER_API_KEY", "or-from-env", 1);
    auto back = ai::Settings::from_env(path);
    CHECK(back.anthropic_key == "an-key");
    CHECK(back.gemini_key == "gm-key");
    CHECK(back.openrouter_key == "or-from-env");
    CHECK(back.routes.size() == 3);
    CHECK(back.routes[2].name == "plan" && back.routes[2].steps.size() == 2);
    CHECK(back.routes[2].steps[1].model == "qwen3:8b");
    std::string text = read_file(path);
    CHECK(text.find("ROUTE_sonnet") == std::string::npos); // defaults aren't written
    // a key file others can read is ignored
    chmod(path.c_str(), 0644);
    CHECK(ai::Settings::from_env(path).anthropic_key.empty());
    unsetenv("OPENROUTER_API_KEY");
    std::remove(path.c_str());
    rmdir(dir);
}

void runner() {
    std::string why;
    auto o = ai::run_command({"cat"}, {}, "hello\n", 5000, &why);
    CHECK(o && *o == "hello\n");
    o = ai::run_command({"sh", "-c", "printf %s \"$PP_T\""}, {"PP_T=xyz"}, "", 5000, &why);
    CHECK(o && *o == "xyz");
    o = ai::run_command({"sh", "-c", "echo oops >&2; exit 3"}, {}, "", 5000, &why);
    CHECK(!o && why.find("oops") != std::string::npos);
    o = ai::run_command({"sleep", "5"}, {}, "", 200, &why);
    CHECK(!o && why == "timed out");
    o = ai::run_command({"/no/such/command"}, {}, "", 5000, &why);
    CHECK(!o && why == "command not found");
    // a big input doesn't block
    std::string big(1 << 20, 'x');
    o = ai::run_command({"wc", "-c"}, {}, big, 5000, &why);
    CHECK(o && o->find("1048576") != std::string::npos);
}

void client() {
    CHECK(http::parse_url("https://api.example.com/v1/messages").has_value());
    auto u = http::parse_url("http://127.0.0.1:11434/v1");
    CHECK(u && !u->tls && u->port == 11434 && u->path == "/v1");
    CHECK(!http::parse_url("ftp://x"));
    CHECK(!http::parse_url("http://user@host/"));
    CHECK(!http::parse_url("http://host:99999/"));
    CHECK(!http::parse_url("http://host/a b"));
    if (!playplay::check::loopback_ok()) {
        std::printf("skip: loopback is down here, so the HTTP client checks did not run\n");
        return;
    }

    int ls = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    CHECK(bind(ls, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0);
    socklen_t al = sizeof a;
    getsockname(ls, reinterpret_cast<sockaddr*>(&a), &al);
    listen(ls, 4);
    int port = ntohs(a.sin_port);
    std::string got;
    std::thread srv([&] {
        for (int k = 0; k < 2; ++k) {
            int c = accept(ls, nullptr, nullptr);
            if (c < 0) return;
            std::string req;
            char buf[4096];
            while (req.find("\r\n\r\n") == std::string::npos || req.size() < req.find("\r\n\r\n") + 4 + 9) {
                ssize_t n = recv(c, buf, sizeof buf, 0);
                if (n <= 0) break;
                req.append(buf, std::size_t(n));
            }
            if (k == 0) got = req;
            std::string ans = k == 0 ? "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nTransfer-Encoding: chunked\r\n\r\n"
                                       "5\r\n{\"a\":\r\n3\r\n42}\r\n0\r\n\r\n"
                                     : "HTTP/1.1 429 Too Many\r\nContent-Length: 7\r\n\r\nslow do";
            send(c, ans.data(), ans.size(), MSG_NOSIGNAL);
            close(c);
        }
    });
    http::Request q;
    q.url = "http://127.0.0.1:" + std::to_string(port) + "/v1/chat/completions";
    q.headers = {{"Content-Type", "application/json"}};
    q.body = "{\"x\":123}";
    q.timeout_ms = 5000;
    auto res = http::send(q);
    CHECK(res.status == 200);
    CHECK(res.body == "{\"a\":42}");
    CHECK(got.rfind("POST /v1/chat/completions HTTP/1.1\r\n", 0) == 0);
    CHECK(got.find("Content-Length: 9\r\n") != std::string::npos);
    CHECK(got.find("{\"x\":123}") != std::string::npos);
    res = http::send(q);
    CHECK(res.status == 429);
    CHECK(res.body == "slow do");
    srv.join();
    close(ls);
    // nobody listening: an error, not a hang
    q.url = "http://127.0.0.1:" + std::to_string(port) + "/";
    res = http::send(q);
    CHECK(res.status == 0 && !res.error.empty());
    q.headers = {{"X-Bad", "a\r\nInjected: 1"}};
    CHECK(http::send(q).error == "bad header");
}

} // namespace

int main() {
    steps_and_routes();
    bodies();
    failover();
    key_file();
    runner();
    client();
    CHECK_DONE();
}
