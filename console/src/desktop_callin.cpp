// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The call-in bridge on the console (docs/nhtv.md, phase 4). The bridge
// listens only when <state_dir>/callin.conf (or the file the config names)
// says where; with no file the show takes no calls. Calls come in over
// AudioSocket from the phone system, the caller goes on the show's caller
// channel, BUS_CALLER_MIXMINUS goes back down the line, and a caller
// talking over a host cuts the host off and switches the host's rig to
// listening. Everything the bridge sees goes into the station ledger, and
// each thing a caller says is written to the archive and, when a Whisper
// model is installed, transcribed for the show's director.
#include "playplay/console/desktop.hpp"

#include "desktop_parts.hpp"
#include "playplay/console/models.hpp"
#include "playplay/edit/render.hpp"
#include "playplay/edit/srt.hpp"
#include "playplay/show/callin.hpp"
#include "playplay/show/ledger.hpp"
#include "playplay/show/scene.hpp"

#include <chrono>
#include <csignal>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <spawn.h>
#include <sstream>
#include <string>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

extern char** environ;

namespace playplay::console {

using R = ActionResult;
namespace fs = std::filesystem;

namespace {

ActionParam P(std::string name, std::string type, std::string help, bool required = false,
              std::vector<std::string> choices = {}) {
    return ActionParam{std::move(name), std::move(type), std::move(help), required, std::move(choices)};
}

std::string trim(std::string s) {
    const auto a = s.find_first_not_of(" \t\r");
    const auto b = s.find_last_not_of(" \t\r");
    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}

std::string on_path(const std::string& name) {
    const char* p = std::getenv("PATH");
    std::stringstream ss(p && *p ? p : "/usr/local/bin:/usr/bin:/bin");
    std::string dir;
    while (std::getline(ss, dir, ':')) {
        const std::string f = dir + "/" + name;
        if (!dir.empty() && ::access(f.c_str(), X_OK) == 0)
            return f;
    }
    return {};
}

/// Runs a program with no input or output and waits for it, up to `seconds`.
bool run_quiet(const std::vector<std::string>& argv, int seconds) {
    if (argv.empty())
        return false;
    std::vector<char*> args;
    for (const auto& s : argv)
        args.push_back(const_cast<char*>(s.c_str()));
    args.push_back(nullptr);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    pid_t pid = 0;
    const int rc = ::posix_spawnp(&pid, args[0], &fa, nullptr, args.data(), environ);
    posix_spawn_file_actions_destroy(&fa);
    if (rc != 0)
        return false;
    int status = 0;
    for (int i = 0; i < seconds * 20; ++i) {
        if (::waitpid(pid, &status, WNOHANG) == pid)
            return WIFEXITED(status) && WEXITSTATUS(status) == 0;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    ::kill(pid, SIGKILL);
    ::waitpid(pid, &status, 0);
    return false;
}

} // namespace

std::string Desktop::callin_conf_path() const {
    if (!cfg_.callin_conf.empty())
        return cfg_.callin_conf == "off" ? std::string() : cfg_.callin_conf;
    return cfg_.state_dir.empty() ? std::string() : cfg_.state_dir + "/callin.conf";
}

void Desktop::callin_setup() {
    const std::string path = callin_conf_path();
    std::error_code ec;
    if (path.empty() || !fs::exists(path, ec)) {
        callin_note_ = "off: no callin.conf";
        return;
    }
    show::CallBridgeOptions o;
    o.listen.clear();
    std::ifstream f(path);
    std::string line;
    while (std::getline(f, line)) {
        line = trim(line.substr(0, line.find('#')));
        const auto eq = line.find('=');
        if (eq == std::string::npos)
            continue;
        const std::string k = trim(line.substr(0, eq)), v = trim(line.substr(eq + 1));
        if (k == "listen") {
            o.listen = v;
        } else if (k == "allow") {
            std::stringstream ss(v);
            std::string ip;
            while (std::getline(ss, ip, ','))
                if (!trim(ip).empty())
                    o.allow.push_back(trim(ip));
        } else if (k == "barge_in") {
            o.barge_in = v != "off" && v != "no" && v != "false";
        } else if (k == "hosts") {
            o.host_channels.clear();
            std::stringstream ss(v);
            std::string h;
            while (std::getline(ss, h, ','))
                if (!trim(h).empty())
                    o.host_channels.push_back(trim(h));
        }
    }
    if (o.listen.empty()) {
        callin_note_ = "off: callin.conf has no listen = address:port";
        return;
    }
    show::CallBridgeHooks h;
    h.event = [this](const std::string& type, const json::Value& d) {
        if (ledger_)
            ledger_->log(type, d, "callin");
        if (type == "CALLER_UTTERANCE") {
            std::lock_guard<std::mutex> g(callin_m_);
            json::Value e = d;
            e["seq"] = std::int64_t(++callin_seq_);
            callin_said_.push_back(std::move(e));
            while (callin_said_.size() > 50)
                callin_said_.pop_front();
        }
    };
    h.barge_in = [this](const show::BargeIn& b) {
        std::lock_guard<std::mutex> g(callin_m_);
        rig_states_[b.host] = b.state;
    };
    h.transcribe = [this](const std::vector<float>& pcm) { return callin_transcribe(pcm); };
    callin_ = std::make_unique<show::CallBridge>(*show_, o, h);
    std::string err;
    if (!callin_->start(&err)) {
        callin_note_ = "not taking calls: " + err;
        alert("warn", "The call-in bridge " + callin_note_, "show");
        callin_.reset();
        return;
    }
    callin_note_ = "taking calls on port " + std::to_string(callin_->port());
}

std::string Desktop::callin_transcribe(const std::vector<float>& pcm16k) {
    std::string model, archive;
    {
        std::lock_guard<std::mutex> g(callin_m_);
        model = callin_whisper_;
        archive = callin_archive_;
    }
    if (archive.empty())
        return {};
    // Each thing a caller says is kept, transcribed or not.
    const auto now = std::chrono::system_clock::now();
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm tm{};
    ::localtime_r(&t, &tm);
    char day[16], stamp[16];
    std::strftime(day, sizeof day, "%Y-%m-%d", &tm);
    std::strftime(stamp, sizeof stamp, "%H%M%S", &tm);
    const fs::path dir = fs::path(archive) / day / "callers";
    std::error_code ec;
    fs::create_directories(dir, ec);
    std::uint64_t n = 0;
    {
        std::lock_guard<std::mutex> g(callin_m_);
        n = ++callin_clips_;
    }
    const std::string wav = (dir / (std::string(stamp) + "-" + std::to_string(n) + ".wav")).string();
    {
        show::WavWriter w;
        if (!w.open(wav, 16000, 1, 0, "No Humans TV caller") || !w.write(pcm16k.data(), pcm16k.size()))
            return {};
    }
    const std::string ff = on_path("ffmpeg");
    if (model.empty() || ff.empty())
        return {};
    edit::render::Tools tools;
    tools.ffmpeg = ff;
    const std::string srt = wav.substr(0, wav.size() - 4) + ".srt";
    const auto length = edit::Us(double(pcm16k.size()) / 16000.0 * 1e6);
    const auto plan = edit::render::plan_captions(wav, length, model, srt, tools);
    if (!plan.ok() || !run_quiet(plan.argv, 120))
        return {};
    std::ifstream in(srt);
    std::stringstream ss;
    ss << in.rdbuf();
    std::string text;
    for (const auto& c : edit::parse_srt(ss.str()))
        text += (text.empty() ? "" : " ") + c.text;
    return text;
}

void Desktop::callin_tick() {
    std::string model = models_ ? models_->whisper_model(set_.whisper_model) : std::string();
    std::lock_guard<std::mutex> g(callin_m_);
    callin_whisper_ = std::move(model);
    callin_archive_ = show_archive();
}

json::Value Desktop::callin_json() {
    json::Value o = callin_ ? callin_->status() : json::Value::object();
    o["bridge"] = callin_note_;
    std::lock_guard<std::mutex> g(callin_m_);
    o["transcribes"] = !callin_whisper_.empty();
    json::Value rigs = json::Value::object();
    for (const auto& [rig, st] : rig_states_)
        rigs[rig] = st;
    o["rigs"] = std::move(rigs);
    return o;
}

void Desktop::register_callin_actions() {
    Actions& A = *act_;
    A.add({"caller.status",
           "The call-in bridge: whether it is taking calls (and on which port), the call on the air (how long, "
           "whether the caller is talking, their level and the line's noise), how many calls, busy signals and "
           "barge-ins there have been, the last barge-in's delay, and each host rig's state.",
           Risk::Read,
           {},
           false},
          [this](const json::Value&) { return R::done(callin_json()); });
    A.add({"caller.said",
           "What callers have said (each thing from when they started talking to when they stopped), newest last, "
           "with its text when a Whisper model is installed. after: only those after that number.",
           Risk::Read,
           {P("after", "integer", "the seq of the last one already read")},
           false},
          [this](const json::Value& a) {
              const std::int64_t after = a["after"].as_int(0);
              json::Value list = json::Value::array();
              std::lock_guard<std::mutex> g(callin_m_);
              for (const auto& e : callin_said_)
                  if (e["seq"].as_int() > after)
                      list.push(e);
              json::Value o = json::Value::object();
              o["said"] = std::move(list);
              return R::done(std::move(o));
          });
    A.add({"caller.hangup", "Hangs up the call on the air.", Risk::OnAir, {}, false},
          [this](const json::Value&) {
              if (!callin_)
                  return R::fail("the call-in bridge isn't taking calls (" + callin_note_ + ")");
              std::string err;
              if (!callin_->hangup(&err))
                  return R::fail(err);
              return R::done();
          });
    A.add({"caller.bargein",
           "Lets callers cut the hosts off by talking over them (on), or not (off).",
           Risk::Change,
           {P("on", "boolean", "", true)},
           false},
          [this](const json::Value& a) {
              if (!callin_)
                  return R::fail("the call-in bridge isn't taking calls (" + callin_note_ + ")");
              callin_->set_barge_in(a["on"].as_bool());
              return R::done(callin_json());
          });
    A.add({"show.rig",
           "Sets a host rig's look: talking, listening, listening_annoyed or listening_surprised. The listening "
           "looks hold the mouth at rest. A barge-in sets listening_annoyed or listening_surprised by itself.",
           Risk::Change,
           {P("rig", "string", "the rig, like gary", true),
            P("state", "string", "", true, {"talking", "listening", "listening_annoyed", "listening_surprised"})},
           false},
          [this](const json::Value& a) {
              const std::string rig = a["rig"].str();
              if (rig.empty() || rig.size() > 32)
                  return R::fail("name the rig, like gary");
              const auto st = show::rig_state_from_name(a["state"].str());
              if (!st)
                  return R::fail("unknown state");
              {
                  std::lock_guard<std::mutex> g(callin_m_);
                  rig_states_[rig] = show::rig_state_name(*st);
              }
              if (ledger_) {
                  json::Value d = json::Value::object();
                  d["rig"] = rig;
                  d["state"] = show::rig_state_name(*st);
                  ledger_->log("RIG_STATE", d, act_->caller());
              }
              return R::done(callin_json());
          });
}

} // namespace playplay::console
