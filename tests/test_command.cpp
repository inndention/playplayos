// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The command layer: actions, MCP, the assistant protocol, automations, the
// settings files and the HTTP API, with a fake model so nothing leaves the box.
#include "check.hpp"
#include "playplay/console/agent.hpp"
#include "playplay/console/console.hpp"
#include "playplay/console/desktop.hpp"
#include "playplay/console/settings.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

using namespace playplay;
using namespace playplay::console;

namespace {

bool has(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }

int mode_of(const std::string& path) {
    struct stat st{};
    return ::stat(path.c_str(), &st) == 0 ? int(st.st_mode & 0777) : -1;
}

json::Value obj(const std::string& text) {
    auto v = json::parse(text);
    return v ? *v : json::Value::object();
}

/// A model that answers from a list, and remembers what it was sent.
struct FakeModel {
    std::deque<std::string> replies;
    std::vector<std::string> seen; ///< the last message of each turn
    ModelCall fn() {
        return [this](const std::string&, const std::vector<std::pair<std::string, std::string>>& msgs,
                      std::string* err) -> std::string {
            seen.push_back(msgs.empty() ? std::string() : msgs.back().second);
            if (replies.empty()) {
                if (err)
                    *err = "out of replies";
                return {};
            }
            std::string r = replies.front();
            replies.pop_front();
            return r;
        };
    }
};

} // namespace

int main() {
    char tmpl[] = "/tmp/pp-command-XXXXXX";
    const std::string dir = ::mkdtemp(tmpl);

    // --- actions: arguments are checked, calls are logged, events come out ----
    {
        Actions a;
        int value = 0;
        a.add({"test.set", "set a number", Risk::Change,
               {{"n", "integer", "the number", true, {}}, {"how", "string", "", false, {"add", "set"}}}},
              [&](const json::Value& args) {
                  if (args["how"].str() == "add")
                      value += int(args["n"].as_int(0));
                  else
                      value = int(args["n"].as_int(0));
                  return ActionResult::done(json::Value(value));
              });
        CHECK(a.has("test.set"));
        CHECK(a.call("test.set", obj(R"({"n":4})"), "test").ok);
        CHECK_EQ(value, 4);
        CHECK(a.call("test.set", obj(R"({"n":2,"how":"add"})"), "test").ok);
        CHECK_EQ(value, 6);
        CHECK(!a.call("test.set", obj("{}"), "test").ok);                      // missing
        CHECK(!a.call("test.set", obj(R"({"n":"x"})"), "test").ok);             // wrong type
        CHECK(!a.call("test.set", obj(R"({"n":1,"how":"times"})"), "test").ok); // not a choice
        CHECK(!a.call("test.set", obj(R"({"n":1,"extra":true})"), "test").ok);  // unknown
        CHECK(!a.call("no.such", obj("{}"), "test").ok);
        CHECK_EQ(value, 6);
        const auto log = a.log();
        CHECK(log.size() >= 6);
        CHECK(log.front().who == "test" && log.front().ok);
        bool done_event = false;
        for (const auto& e : a.events_since(0))
            done_event |= e.name == "action.done" && e.data["action"].str() == "test.set";
        CHECK(done_event);
        const json::Value schema = input_schema(*a.spec("test.set"));
        CHECK(schema["required"].items().size() == 1);

        // From another thread, a call waits for the owner's pump().
        std::atomic<bool> got{false};
        std::thread t([&] { got = a.call_wait("test.set", obj(R"({"n":9})"), "api", 5000).ok; });
        for (int i = 0; i < 200 && !got; ++i) {
            a.pump();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        t.join();
        CHECK(got);
        CHECK_EQ(value, 9);

        // MCP: initialize, list the tools, call one.
        const std::string init =
            mcp_handle(a, R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18"}})");
        CHECK(has(init, "\"protocolVersion\"") && has(init, "\"tools\""));
        CHECK(mcp_handle(a, R"({"jsonrpc":"2.0","method":"notifications/initialized"})").empty());
        const std::string tools = mcp_handle(a, R"({"jsonrpc":"2.0","id":2,"method":"tools/list"})");
        CHECK(has(tools, "test.set") && has(tools, "inputSchema"));
        const std::string call = mcp_handle(
            a, R"({"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"test.set","arguments":{"n":11}}})");
        CHECK(has(call, "\"isError\":false"));
        CHECK_EQ(value, 11);
        const std::string bad = mcp_handle(
            a, R"({"jsonrpc":"2.0","id":4,"method":"tools/call","params":{"name":"test.set","arguments":{}}})");
        CHECK(has(bad, "\"isError\":true"));
        CHECK(has(mcp_handle(a, "not json"), "-32700"));
    }

    // --- the assistant's reply format -----------------------------------------
    {
        AgentReply r = parse_agent_reply(
            "Sure.\n```json\n{\"say\":\"Cutting\",\"calls\":[{\"action\":\"switcher.take\",\"args\":{\"source\":1}}],"
            "\"done\":false}\n```");
        CHECK(r.parsed && r.say == "Cutting" && !r.done);
        CHECK(r.calls.size() == 1 && r.calls[0].action == "switcher.take");
        r = parse_agent_reply("just words");
        CHECK(!r.parsed && r.say == "just words" && r.done);
    }

    // --- the assistant: reads and changes run, on-air waits for the operator --
    {
        Actions a;
        int reads = 0, airs = 0;
        a.add({"test.look", "look", Risk::Read, {}}, [&](const json::Value&) {
            ++reads;
            return ActionResult::done(json::Value("all quiet"));
        });
        a.add({"test.air", "air", Risk::OnAir, {}}, [&](const json::Value&) {
            ++airs;
            return ActionResult::done();
        });
        FakeModel m;
        m.replies = {R"({"say":"Looking","calls":[{"action":"test.look","args":{}}],"done":false})",
                     R"({"say":"Taking it","calls":[{"action":"test.air","args":{}}],"done":false})",
                     R"({"say":"Done","calls":[],"done":true})"};
        Assistant ai(a, m.fn());
        CHECK(ai.ask("check and take"));
        ai.run_until_idle(5000);
        CHECK_EQ(reads, 1);
        CHECK(ai.waiting().has_value()); // on air: waits
        CHECK_EQ(airs, 0);
        CHECK(has(m.seen.back(), "all quiet"));
        ai.allow();
        ai.run_until_idle(5000);
        CHECK_EQ(airs, 1);
        CHECK(!ai.busy());

        // Said no: the model hears it and nothing runs.
        m.replies = {R"({"say":"Taking it","calls":[{"action":"test.air","args":{}}],"done":false})",
                     R"({"say":"OK","done":true})"};
        CHECK(ai.ask("take again"));
        ai.run_until_idle(5000);
        CHECK(ai.waiting().has_value());
        ai.deny();
        ai.run_until_idle(5000);
        CHECK_EQ(airs, 1);
        CHECK(has(m.seen.back(), "operator said no"));

        // Nobody there: refused, not waiting.
        m.replies = {R"({"say":"Taking it","calls":[{"action":"test.air","args":{}}],"done":false})",
                     R"({"say":"Could not","done":true})"};
        CHECK(ai.ask("take unattended", true, "automation:test"));
        ai.run_until_idle(5000);
        CHECK(!ai.waiting().has_value());
        CHECK_EQ(airs, 1);
        CHECK(has(m.seen.back(), "refused"));

        // Cards: what an action did comes back as a card line, numbered.
        ai.widget_for = [](const std::string& action, const json::Value&, const json::Value& value) {
            if (action != "test.look")
                return json::Value();
            json::Value w = json::Value::object();
            w["kind"] = "preview";
            w["title"] = "Look: " + value.str();
            return w;
        };
        m.replies = {R"({"say":"Looking","calls":[{"action":"test.look","args":{}}],"done":false})",
                     R"({"say":"Done","done":true})"};
        const auto before = ai.transcript().empty() ? 0 : ai.transcript().back().n;
        CHECK(ai.ask("look"));
        ai.run_until_idle(5000);
        bool card = false;
        std::uint64_t prev = before;
        for (const auto& l : ai.transcript_since(before)) {
            CHECK(l.n > prev); // numbered in order, none twice
            prev = l.n;
            if (l.who == "widget" && l.widget["title"].str() == "Look: all quiet")
                card = true;
        }
        CHECK(card);
        CHECK(ai.transcript_since(prev).empty());
        CHECK(ai.last_active_ms() > 0);
        ai.note("note", "pressed");
        CHECK(ai.transcript().back().who == "note");

        // No model: says so.
        Assistant none(a, nullptr);
        none.ask("hello");
        none.run_until_idle(1000);
        CHECK(!none.transcript().empty() && none.transcript().back().who == "error");
    }

    // --- automations ---------------------------------------------------------------
    {
        CHECK(parse_trigger("every 15m").kind == "every" && parse_trigger("every 15m").every_s == 900);
        CHECK(parse_trigger("every 2h").every_s == 7200);
        CHECK(parse_trigger("every 5s").kind.empty()); // under ten seconds
        CHECK(parse_trigger("at 06:30").kind == "at" && parse_trigger("at 06:30").minute == 30);
        CHECK(parse_trigger("at 25:00").kind.empty());
        CHECK(parse_trigger("on files.ingested").event == "files.ingested");
        CHECK(parse_trigger("sometimes").kind.empty());

        Actions a;
        int hits = 0;
        a.add({"test.hit", "hit", Risk::Change, {}}, [&](const json::Value&) {
            ++hits;
            return ActionResult::done();
        });
        const std::string path = dir + "/automations.json";
        Automations au(a, path);
        au.attach();
        CHECK(a.has("automation.add") && a.has("automation.run"));
        Automation x;
        x.name = "on-ingest";
        x.when = "on files.ingested";
        x.calls = obj(R"([{"action":"test.hit","args":{}}])");
        CHECK(au.add(x).empty());
        Automation y = x;
        y.name = "bad";
        y.when = "whenever";
        CHECK(!au.add(y).empty());
        a.emit("files.ingested");
        au.tick(1'000'000);
        CHECK_EQ(hits, 1);
        CHECK(au.run("on-ingest"));
        CHECK_EQ(hits, 2);
        CHECK(au.enable("on-ingest", false));
        a.emit("files.ingested");
        au.tick(2'000'000);
        CHECK_EQ(hits, 2);
        CHECK(au.save());
        CHECK_EQ(mode_of(path), 0600);
        Automations again(a, path);
        CHECK(again.load());
        CHECK(again.list().size() == 1 && !again.list()[0].on);
        // On air through an automation needs the operator, so the assistant
        // can't use one to get round asking.
        CHECK(a.spec("automation.add")->risk == Risk::OnAir);
        CHECK(a.spec("automation.run")->risk == Risk::OnAir);
    }

    // --- the files that hold secrets -------------------------------------------
    {
        const std::string f = dir + "/secret";
        CHECK(write_private(f, "abc\n"));
        CHECK_EQ(mode_of(f), 0600);
        CHECK(read_private(f) == "abc\n");
        ::chmod(f.c_str(), 0644);
        CHECK(read_private(f).empty()); // others can read it: refused
        const std::string tok = api_token(dir + "/api-token");
        CHECK(tok.size() == 67 && tok.rfind("pp_", 0) == 0);
        CHECK(api_token(dir + "/api-token") == tok);
        CHECK(api_token(dir + "/api-token", true) != tok);
        CHECK(same_secret("abc", "abc") && !same_secret("abc", "abd") && !same_secret("abc", "ab"));
        const std::string h = hash_password("correct horse");
        CHECK(check_password("correct horse", h) && !check_password("wrong", h));
        CHECK(masked("abcdef1234567890") == "\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2" "7890");
        const std::string conf = dir + "/console.conf";
        ConsoleSettings s;
        s.clock_24h = false;
        s.cpu_alert_pct = 75;
        CHECK(s.save(conf));
        const ConsoleSettings back = ConsoleSettings::load(conf);
        CHECK(!back.clock_24h && back.cpu_alert_pct == 75);
        CHECK(back.render_scaler == "bicubic" && back.whisper_model.empty());
        s.render_scaler = "lanczos";
        s.whisper_model = "ggml-base.en.bin";
        CHECK(s.save(conf));
        const ConsoleSettings back2 = ConsoleSettings::load(conf);
        CHECK(back2.render_scaler == "lanczos" && back2.whisper_model == "ggml-base.en.bin");
        CHECK(back2.render_rate.empty() && back2.render_retime == "motion");
        s.render_rate = "59.94";
        s.render_retime = "blend";
        CHECK(s.save(conf));
        const ConsoleSettings back3 = ConsoleSettings::load(conf);
        CHECK(back3.render_rate == "59.94" && back3.render_retime == "blend");
        CHECK(whisper_file_ok("ggml-tiny.en.bin") && !whisper_file_ok("../x.bin") && !whisper_file_ok("a/b.bin") &&
              !whisper_file_ok("ggml-base.en") && !whisper_file_ok(".bin"));
        {
            std::ofstream(conf) << "render_scaler = nearest-ish\nwhisper_model = ../../etc/passwd\n";
            const ConsoleSettings bad = ConsoleSettings::load(conf);
            CHECK(bad.render_scaler == "bicubic" && bad.whisper_model.empty());
        }
    }

    // --- the desktop as actions, and the HTTP API --------------------------------
    {
        DesktopConfig dc;
        dc.web = false;
        dc.state_dir = dir;
        dc.ai_key_file = dir + "/no-keys";
        ::setenv("PLAYPLAY_MODELS", (dir + "/models").c_str(), 1); // never the box's own
        Desktop dk(dc);
        Actions& a = dk.actions();
        for (const char* n : {"console.state", "window.open", "switcher.take", "graphics.lower_third",
                              "graphics.crawl", "schedule.week", "edit.status", "spot.status", "files.list",
                              "mesh.nodes", "mesh.nearby", "mesh.syncs", "mesh.sync_now", "settings.set", "alert.raise",
                              "automation.add"})
            CHECK(a.has(n));
        State st;
        st.sources = {"Bars", "Camera 1", "Web"};
        dk.tick(st);
        CHECK(a.call("window.open", obj(R"({"app":"assistant"})"), "test").ok);
        bool open = false;
        for (const auto& w : dk.windows())
            open |= w.app == App::Assistant;
        CHECK(open);
        dk.take_commands();
        CHECK(a.call("switcher.take", obj(R"({"source":"Camera 1"})"), "test").ok);
        auto cmds = dk.take_commands();
        CHECK(cmds.size() == 2 && cmds[0].op == Op::Preview && cmds[0].value == 1 && cmds[1].op == Op::Cut);
        CHECK(!a.call("switcher.take", obj(R"({"source":"Camera 9"})"), "test").ok);
        CHECK(a.call("graphics.lower_third", obj(R"({"name":"Jane","title":"Mayor","show":true})"), "test").ok);
        cmds = dk.take_commands();
        CHECK(cmds.size() == 2 && cmds[0].op == Op::SetLowerThird && cmds[0].text == "Jane" &&
              cmds[1].op == Op::LowerThird);
        // Asking for it up again before the switcher says so doesn't toggle it back down.
        CHECK(a.call("graphics.lower_third", obj(R"({"show":true})"), "test").ok);
        CHECK(dk.take_commands().empty());
        CHECK(!a.call("browser_input.load", obj(R"({"url":"file:///etc/passwd"})"), "test").ok);
        CHECK(a.call("settings.set", obj(R"({"key":"clock_24h","value":false})"), "test").ok);
        CHECK(!dk.settings().clock_24h);
        CHECK_EQ(mode_of(dir + "/console.conf"), 0600);
        CHECK(!a.call("settings.set", obj(R"({"key":"ai_on_air","value":true})"), "test").ok); // operator only
        // Speech and rendering: the resize filter, captions and speech models.
        {
            const auto sc = a.call("render.scalers", obj("{}"), "test");
            CHECK(sc.ok && sc.value["scalers"].size() == 5 && sc.value["current"].str() == "bicubic");
            CHECK(a.call("render.scaler", obj(R"({"name":"lanczos"})"), "test").ok);
            CHECK(!a.call("render.scaler", obj(R"({"name":"blurry"})"), "test").ok);
            CHECK(a.call("render.scalers", obj("{}"), "test").value["current"].str() == "lanczos");
            CHECK(ConsoleSettings::load(dir + "/console.conf").render_scaler == "lanczos");
            CHECK(a.spec("render.retime")->risk == Risk::Change);
            CHECK(a.call("render.retime", obj(R"({"rate":"59.94","retime":"motion"})"), "test").ok);
            CHECK(!a.call("render.retime", obj(R"({"rate":"59","retime":"motion"})"), "test").ok);
            CHECK(!a.call("render.retime", obj(R"({"rate":"50","retime":"warp"})"), "test").ok);
            const auto rt = a.call("render.scalers", obj("{}"), "test");
            CHECK(rt.value["rate"].str() == "59.94" && rt.value["retime"].str() == "motion");
            CHECK(ConsoleSettings::load(dir + "/console.conf").render_rate == "59.94");
            CHECK(a.call("render.retime", obj(R"({"rate":""})"), "test").ok);
            const auto ml = a.call("models.list", obj("{}"), "test");
            CHECK(ml.ok && ml.value["models"].size() >= 4 && ml.value["captions_model"].str().empty());
            bool kokoro = false;
            for (const auto& m : ml.value["models"].items()) {
                CHECK(m["state"].str() == "missing");
                kokoro |= m["kind"].str() == "kokoro";
            }
            CHECK(kokoro);
            const auto cap = a.call("render.captions", obj(R"({"path":"/nowhere/talk.mp4"})"), "test");
            CHECK(!cap.ok && cap.error.find("Whisper") != std::string::npos);
            CHECK(!a.call("models.captions_model", obj(R"({"file":"ggml-base.en.bin"})"), "test").ok);
            CHECK(a.call("models.captions_model", obj(R"({"file":""})"), "test").ok);
            CHECK(!a.call("models.get", obj(R"({"id":"whisper-giant"})"), "test").ok);
            CHECK(!a.call("models.remove", obj(R"({"id":"kokoro-en"})"), "test").ok);
            CHECK(a.call("models.cancel", obj("{}"), "test").ok);
            CHECK(a.spec("models.remove") && a.spec("models.remove")->risk == Risk::Remove);
        }
        CHECK(a.call("alert.raise", obj(R"({"text":"Disk nearly full","level":"warning"})"), "test").ok);
        CHECK(dk.alerts().size() == 1);
        const auto info = a.call("system.info", obj("{}"), "test");
        CHECK(info.ok && info.value["cpus"].as_int(0) > 0);

        // The CG editor's actions: make one from a brief, save it, air it, take it out.
        for (const char* n : {"cg.presets", "cg.list", "cg.get", "cg.generate", "cg.save", "cg.take_in", "cg.take_out",
                              "cg.set_field"})
            CHECK(a.has(n));
        CHECK(a.spec("cg.take_in")->risk == Risk::OnAir && a.spec("cg.generate")->risk == Risk::Change);
        CHECK(a.call("cg.presets", obj("{}"), "test").value["kinds"].size() >= 10);
        const auto made = a.call("cg.generate", obj(R"({"kind":"breaking","title":"Storm warning","accent":"blue"})"),
                                 "test");
        CHECK(made.ok);
        CHECK(!a.call("cg.generate", obj(R"({"kind":"fireworks","title":"x"})"), "test").ok);
        CHECK(a.call("cg.save", obj("{}"), "test").ok);
        const auto listed = a.call("cg.list", obj("{}"), "test");
        CHECK(listed.ok && listed.value["library"].size() == 1 && !listed.value["unsaved"].as_bool(true));
        const auto got = a.call("cg.get", obj("{}"), "test");
        CHECK(got.ok && has(json::dump(got.value), "Storm warning"));
        CHECK(!a.call("cg.save", obj(R"({"graphic":{"name":""}})"), "test").ok);
        dk.take_commands();
        CHECK(a.call("cg.take_in", obj("{}"), "test").ok);
        cmds = dk.take_commands();
        CHECK(cmds.size() == 2 && cmds[0].op == Op::CgLoad && cmds[1].op == Op::CgIn);
        CHECK(a.call("cg.set_field", obj(R"({"field":"title","value":"Flood watch"})"), "test").ok);
        cmds = dk.take_commands();
        CHECK(cmds.size() == 1 && cmds[0].op == Op::CgField && cmds[0].text2 == "Flood watch");
        CHECK(a.call("cg.take_out", obj("{}"), "test").ok);
        cmds = dk.take_commands();
        CHECK(cmds.size() == 1 && cmds[0].op == Op::CgOut);
        CHECK(a.call("window.open", obj(R"({"app":"cg"})"), "test").ok);

        // The conversations' own controls are for the operator and the command
        // line only: a model, an automation or MCP can't allow its own steps.
        CHECK(a.call("agent.sessions", obj("{}"), "operator").ok);
        CHECK(a.call("agent.sessions", obj("{}"), "api:pp").ok);
        CHECK(a.call("agent.sessions", obj("{}"), "api").ok);
        for (const char* who : {"assistant", "assistant:x", "mcp", "automation:night", "io", "test"})
            CHECK(!a.call("agent.allow", obj("{}"), who).ok);
        CHECK(!has(json::dump(a.catalog()), "agent."));
        CHECK(!a.call("agent.ask", obj(R"({"text":"hi","session":"no spaces please"})"), "api:pp").ok);
        CHECK(!a.call("agent.poll", obj(R"({"session":"never-made"})"), "api:pp").ok);
        CHECK(!a.call("io.bind", obj(R"({"trigger":"test:F9","action":"agent.allow"})"), "operator").ok);

        // Cards: ui.show gives one with its live parts filled in.
        auto shown = a.call("ui.show", obj(R"({"kind":"schedule","day":"monday","hour":18})"), "test");
        CHECK(shown.ok && shown.value["kind"].str() == "schedule" && shown.value["rows"].is_array());
        CHECK(!a.call("ui.show", obj(R"({"kind":"schedule","hour":18})"), "test").ok);
        CHECK(!a.call("ui.show", obj(R"({"kind":"graphic","name":"not there"})"), "test").ok);
        shown = a.call("ui.show", obj(R"({"kind":"week"})"), "test");
        CHECK(shown.ok && shown.value["days"].size() == 7);
        shown = a.call("ui.show", obj(R"({"kind":"transfers"})"), "test");
        CHECK(shown.ok && shown.value["items"].is_array());
        // An action run into the chat leaves its card there, which the command line reads.
        CHECK(dk.call_to_chat("ui.show", obj(R"({"kind":"preview","source":"program"})")).ok);
        CHECK(dk.assistant().transcript().back().who == "widget");
        const auto polled = a.call("agent.poll", obj(R"({"session":"desk","after":0})"), "api:pp");
        CHECK(polled.ok && polled.value["lines"].size() >= 2 && polled.value["waiting"].is_null());
        bool live = false;
        for (const auto& l : polled.value["lines"].items())
            if (l["who"].str() == "widget" && l["widget"].find("program"))
                live = true;
        CHECK(live);
        CHECK(a.call("agent.card", obj(R"({"session":"desk","n":)" +
                                       std::to_string(polled.value["last"].as_int(0)) + "}"),
                     "api:pp")
                  .ok);
        // A graphic card from the generator.
        CHECK(dk.call_to_chat("cg.generate", obj(R"({"kind":"breaking","title":"Storm"})")).ok);
        CHECK(dk.assistant().transcript().back().who == "widget" &&
              dk.assistant().transcript().back().widget["kind"].str() == "graphic");

        ControlBus bus;
        WebControl web(bus);
        const std::string token = api_token(dir + "/api-token");
        web.set_actions(&a, token);
        CHECK(has(web.handle("GET /api/v1/actions HTTP/1.1\r\nHost: x\r\n\r\n"), " 401 "));
        CHECK(has(web.handle("GET /api/v1/actions HTTP/1.1\r\nAuthorization: Bearer nope\r\n\r\n"), " 401 "));
        const std::string auth = "Authorization: Bearer " + token + "\r\n";
        const std::string list = web.handle("GET /api/v1/actions HTTP/1.1\r\n" + auth + "\r\n");
        CHECK(has(list, " 200 ") && has(list, "switcher.take"));
        // handle() runs here, on the owner thread, so call_wait runs it straight away.
        const std::string body = R"({"action":"alert.clear"})";
        const std::string resp = web.handle("POST /api/v1/call HTTP/1.1\r\n" + auth +
                                            "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body);
        CHECK(has(resp, " 200 ") && has(resp, "\"ok\":true"));
        CHECK(dk.alerts().empty());
        const std::string mcp = R"({"jsonrpc":"2.0","id":7,"method":"tools/list"})";
        const std::string tools = web.handle("POST /mcp HTTP/1.1\r\n" + auth + "\r\n" + mcp);
        CHECK(has(tools, "graphics.crawl") && !has(tools, "agent.allow"));
        const std::string mcp_call =
            R"({"jsonrpc":"2.0","id":8,"method":"tools/call","params":{"name":"agent.sessions","arguments":{}}})";
        CHECK(!has(web.handle("POST /mcp HTTP/1.1\r\n" + auth + "\r\n" + mcp_call), "\"session\":\"desk\""));
        const std::string sess = R"({"action":"agent.sessions"})";
        CHECK(has(web.handle("POST /api/v1/call HTTP/1.1\r\n" + auth + "X-PlayPlay-Who: pp\r\nContent-Length: " +
                             std::to_string(sess.size()) + "\r\n\r\n" + sess),
                  "\"session\":\"desk\""));
        const std::string events = web.handle("GET /api/v1/events?after=0 HTTP/1.1\r\n" + auth + "\r\n");
        CHECK(has(events, "action.done"));
        CHECK(has(web.handle("GET /api/v1/log HTTP/1.1\r\n" + auth + "\r\n"), "\"who\""));
        // The old control page keeps working without the token.
        CHECK(has(web.handle("GET /api/state HTTP/1.1\r\n\r\n"), " 200 "));
        WebControl off(bus);
        CHECK(has(off.handle("GET /api/v1/actions HTTP/1.1\r\n" + auth + "\r\n"), " 404 "));
    }

    // --- the render queue: Star Edit's timeline and single files to finished files ---
    {
        const std::string rdir = dir + "/render";
        ::mkdir(rdir.c_str(), 0755);
        ::mkdir((rdir + "/state").c_str(), 0755);
        ::mkdir((rdir + "/state/vapoursynth").c_str(), 0755);
        ::mkdir((rdir + "/bin").c_str(), 0755);
        DesktopConfig dc;
        dc.web = false;
        dc.state_dir = rdir + "/state";
        dc.ai_key_file = rdir + "/no-keys";
        dc.files_home = rdir;
        dc.media_folder = rdir + "/media";
        Desktop dk(dc);
        Actions& a = dk.actions();
        for (const char* n : {"render.presets", "render.scripts", "render.timeline", "render.file", "render.jobs",
                              "render.cancel", "render.clear", "edit.place", "edit.card", "edit.in_out"})
            CHECK(a.has(n));
        CHECK(a.call("render.presets", obj("{}"), "test").value.size() >= 5);
        // Nothing on the timeline yet.
        CHECK(!a.call("render.timeline", obj("{}"), "test").ok);
        CHECK(!a.call("render.timeline", obj(R"({"preset":"gif"})"), "test").ok);
        // Scripts only by name, from the console's own folders.
        CHECK(!a.call("render.file", obj(R"({"path":"/etc/hostname","preset":"h264","script":"../x"})"), "test").ok);
        CHECK(!a.call("render.file", obj(R"({"path":"/etc/hostname","preset":"h264","script":"nope"})"), "test").ok);
        CHECK(!a.call("render.file", obj(R"({"path":"/no/such/file","preset":"h264"})"), "test").ok);
        { std::ofstream(rdir + "/state/vapoursynth/upscale.vpy") << "# test\n"; }
        const json::Value scripts = a.call("render.scripts", obj("{}"), "test").value;
        CHECK(has(json::dump(scripts), "\"upscale\""));

        // A card and a marked part.
        CHECK(a.call("edit.card", obj(R"({"text":"Hello","sub":"World","style":"lower-third","at_us":0,"length_us":2000000})"), "test").ok);
        CHECK(!a.call("edit.card", obj(R"({"text":"x","colour":"red"})"), "test").ok);
        CHECK(!a.call("edit.in_out", obj(R"({"in_us":5,"out_us":2})"), "test").ok);

        const bool ff = std::system("ffmpeg -version >/dev/null 2>&1") == 0;
        if (ff) {
            const std::string clip = rdir + "/clip.mp4";
            CHECK(std::system(("ffmpeg -nostdin -loglevel error -f lavfi -i testsrc=s=320x240:r=25:d=3 -f lavfi -i "
                               "sine=d=3 -c:v libx264 -pix_fmt yuv420p -c:a aac -shortest '" + clip + "'").c_str()) == 0);
            CHECK(a.call("edit.open", obj(R"({"path":")" + clip + R"("})"), "test").ok);
            CHECK(a.call("edit.place", obj(R"({"media":"clip","at_us":0,"length_us":2000000})"), "test").ok);
            CHECK(!a.call("edit.place", obj(R"({"media":"nothing"})"), "test").ok);
            CHECK(a.call("edit.in_out", obj(R"({"in_us":500000,"out_us":1500000})"), "test").ok);
            // Captions: a .srt onto the Captions track, lined up with the clip.
            { std::ofstream(rdir + "/clip.srt") << "1\n00:00:00,500 --> 00:00:01,200\nHello\n\n2\n00:00:01,500 --> 00:00:02,000\nThere\n"; }
            const auto ic = a.call("edit.import_captions", obj(R"({"path":")" + rdir + R"(/clip.srt","media":"clip"})"), "test");
            CHECK(ic.ok && ic.value["added"].as_int() == 2);
            CHECK(has(ic.value["note"].str(), "lined up"));
            CHECK(!a.call("edit.import_captions", obj(R"({"path":"/no/such.srt"})"), "test").ok);
            CHECK(!a.call("edit.import_captions", obj(R"({"path":"/etc/hostname"})"), "test").ok);
            const auto ec = a.call("edit.captions", obj(R"({"media":"clip"})"), "test");
            CHECK(!ec.ok && has(ec.error, "Whisper"));
            CHECK(!a.call("edit.captions", obj(R"({"media":"nothing"})"), "test").ok);
            CHECK(a.call("edit.do", obj(R"({"what":"undo"})"), "test").ok);
            const auto r = a.call("render.timeline", obj(R"({"preset":"h264-proxy","name":"News open"})"), "test");
            CHECK(r.ok);
            // The same name again gets its own file.
            CHECK(a.call("render.timeline", obj(R"({"preset":"h264-proxy","name":"News open"})"), "test").ok);
            dk.render_wait();
            const json::Value jobs = a.call("render.jobs", obj("{}"), "test").value;
            CHECK(jobs.size() == 2);
            for (const auto& j : jobs.items()) {
                CHECK(j["state"].str() == "done");
                CHECK(::access(j["out"].str().c_str(), R_OK) == 0);
            }
            if (jobs.size() == 2) {
                CHECK(has(jobs.items()[0]["out"].str(), "/media/Renders/News open.mp4"));
                CHECK(has(jobs.items()[1]["out"].str(), "/media/Renders/News open (2).mp4"));
            }
            bool alerted = false;
            for (const auto& al : dk.alerts())
                alerted |= has(al.text, "Render finished");
            CHECK(alerted);
            bool event = false;
            for (const auto& e : a.events_since(0))
                event |= e.name == "render.done";
            CHECK(event);
            // A chat card shows the jobs.
            CHECK(dk.call_to_chat("render.jobs", obj("{}")).ok);

            // A file through a VapourSynth script, with a stand-in vspipe.
            {
                std::ofstream f(rdir + "/bin/vspipe");
                f << "#!/bin/sh\nexec ffmpeg -nostdin -loglevel error -f lavfi -i testsrc=s=320x240:r=25:d=2 "
                     "-f yuv4mpegpipe -pix_fmt yuv420p -\n";
            }
            ::chmod((rdir + "/bin/vspipe").c_str(), 0755);
            const std::string old_path = std::getenv("PATH") ? std::getenv("PATH") : "/usr/bin:/bin";
            ::setenv("PATH", (rdir + "/bin:" + old_path).c_str(), 1);
            CHECK(a.call("render.file",
                         obj(R"({"path":")" + clip + R"(","preset":"prores","script":"upscale"})"), "test").ok);
            CHECK(a.call("render.file", obj(R"({"path":")" + clip + R"(","preset":"mpeg2-air"})"), "test").ok);
            dk.render_wait();
            ::setenv("PATH", old_path.c_str(), 1);
            const json::Value more = a.call("render.jobs", obj("{}"), "test").value;
            CHECK(more.size() == 4);
            for (const auto& j : more.items()) {
                if (j["state"].str() != "done")
                    std::fprintf(stderr, "render %s: %s\n", j["name"].str().c_str(), j["note"].str().c_str());
                CHECK(j["state"].str() == "done");
            }
            CHECK(a.call("render.clear", obj("{}"), "test").value.as_int(0) == 4);
            CHECK(a.call("render.jobs", obj("{}"), "test").value.size() == 0);
            // Nothing half-made is left behind.
            CHECK(std::system(("ls -a '" + rdir + "/media/Renders' | grep -q rendering").c_str()) != 0);
        } else {
            // Without ffmpeg the job fails and says why.
            CHECK(a.call("render.timeline", obj(R"({"preset":"h264"})"), "test").ok);
            dk.render_wait();
            const json::Value jobs = a.call("render.jobs", obj("{}"), "test").value;
            CHECK(jobs.size() == 1 && jobs.items()[0]["state"].str() == "failed");
            CHECK(jobs.size() == 1 && has(jobs.items()[0]["note"].str(), "ffmpeg"));
        }
        CHECK(!a.call("render.cancel", obj(R"({"id":999})"), "test").ok);
    }

    // --- the media cache: the next day of the schedule, ready on this box or flagged ---
    {
        const std::string cdir = dir + "/cache";
        ::mkdir(cdir.c_str(), 0755);
        DesktopConfig dc;
        dc.web = false;
        dc.state_dir = cdir + "/state";
        dc.ai_key_file = cdir + "/no-keys";
        dc.files_home = cdir;
        dc.media_folder = cdir + "/media";
        dc.mesh_config = cdir + "/no-mesh.conf";
        // A schedule whose files are all somewhere they aren't.
        sched::Schedule sc = sched::demo_schedule();
        for (const auto& as : std::vector<sched::Asset>(sc.library.assets()))
            sc.library.set_file(as.id, cdir + "/gone/" + as.id + ".mp4");
        std::ofstream(cdir + "/schedule.txt") << sched::save_text(sc);
        dc.schedule_path = cdir + "/schedule.txt";
        Desktop dk(dc);
        Actions& a = dk.actions();
        CHECK(a.has("cache.status"));
        State st;
        json::Value status;
        for (int i = 0; i < 40; ++i) { // the cache's worker looks at the files within a few seconds
            dk.tick(st);
            status = a.call("cache.status", obj("{}"), "test").value;
            if (has(status["summary"].str(), "missing"))
                break;
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
        }
        CHECK(status["enabled"].as_bool());
        // Every file is gone, so everything due is missing, with an alert.
        CHECK(status["items"].size() > 0);
        CHECK(status["items"].size() > 0 && status["items"].items()[0]["state"].str() == "missing");
        CHECK(has(status["summary"].str(), "missing") && !has(status["summary"].str(), "ready"));
        bool alerted = false;
        for (const auto& al : dk.alerts())
            alerted = alerted || (al.from == "media" && has(al.text, "airs at") && has(al.text, "isn't where"));
        CHECK(alerted);
        CHECK(std::filesystem::is_directory(cdir + "/state/media-cache"));
    }
    {
        DesktopConfig dc; // no state folder: no cache
        dc.web = false;
        dc.ai_key_file = dir + "/no-keys";
        Desktop dk(dc);
        CHECK(!dk.actions().call("cache.status", obj("{}"), "test").value["enabled"].as_bool());
    }

    // The studio fabric: the desktop reads the master's registry and reports
    // the live count of engines and ports.
    {
        const std::string reg = dir + "/registry.json";
        if (FILE* f = std::fopen(reg.c_str(), "w")) {
            std::fputs("{\"nodes\": [{\"name\": \"studio-a\", \"online\": true, \"seen\": 1, \"counts\": {}},"
                       " {\"name\": \"render-b\", \"online\": false, \"seen\": 400, \"counts\": {}}],"
                       " \"count\": {\"encoder\": {\"nvidia\": 2, \"software\": 1}, \"port\": {\"professional\": 4}},"
                       " \"capacity\": {\"can_run\": {\"channels\": 4, \"render_workers\": 2, \"vmx_streams\": 18}},"
                       " \"events\": [{\"at\": 10, \"node\": \"studio-a\", \"what\": [\"studio-a joined\"]}]}", f);
            std::fclose(f);
        }
        DesktopConfig dc;
        dc.web = false;
        dc.ai_key_file = dir + "/no-keys";
        dc.studio_registry = reg;
        Desktop dk(dc);
        State st;
        dk.tick(st);
        const json::Value sv = dk.actions().call("studio.status", obj("{}"), "test").value;
        CHECK_EQ(sv["count"]["encoder"]["nvidia"].as_int(), 2);
        CHECK_EQ(sv["capacity"]["can_run"]["channels"].as_int(), 4);
        CHECK_EQ(sv["nodes"].size(), std::size_t(2));
        DesktopConfig none;
        none.web = false;
        none.ai_key_file = dir + "/no-keys";
        none.studio_registry = dir + "/no-registry.json";
        Desktop d2(none);
        d2.tick(st);
        CHECK(!d2.actions().call("studio.status", obj("{}"), "test").ok);
    }

    (void)!std::system(("rm -rf '" + dir + "'").c_str());
    CHECK_DONE();
}
