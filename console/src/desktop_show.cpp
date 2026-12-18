// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The show on the console (docs/nhtv.md): the bus.* and show.* actions, so
// the operator, the pp command line and (later) the show's agents all drive
// the same engine. Live, the audio engine runs on its own 10 ms clock and
// feeds PipeWire's null sinks; the recorder writes the ISO stems into the
// show archive. Batch renders of scenes run in the background, frame-locked.
// The operator override shuts every agent out of the show until the
// operator hands it back.
#include "playplay/console/desktop.hpp"

#include "desktop_parts.hpp"
#include "playplay/show/render.hpp"
#include "playplay/show/show_audio.hpp"
#include "show_out.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <thread>

namespace playplay::console {

using R = ActionResult;

namespace {

ActionParam P(std::string name, std::string type, std::string help, bool required = false,
              std::vector<std::string> choices = {}) {
    return ActionParam{std::move(name), std::move(type), std::move(help), required, std::move(choices)};
}

bool is_dir(const std::string& p) {
    struct stat st{};
    return ::stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

double rounded(double db) { return std::round(db * 10.0) / 10.0; }

std::int64_t wall_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::string today(const char* fmt) {
    const std::time_t t = std::time(nullptr);
    std::tm tm{};
    ::localtime_r(&t, &tm);
    char b[32];
    std::strftime(b, sizeof b, fmt, &tm);
    return b;
}

std::uint32_t ramp_ms(const json::Value& a) {
    const std::int64_t v = a["ramp_ms"].as_int(0);
    return std::uint32_t(std::clamp<std::int64_t>(v, 0, 60000));
}

} // namespace

// A batch render on its own thread. It holds its own copy of everything it
// needs, so the console can go on (or close) while it runs.
struct Desktop::ShowRender {
    std::string scene_name, out;
    std::uint64_t total = 0;
    std::atomic<std::uint64_t> done{0};
    std::atomic<bool> stop{false}, finished{false};
    show::RenderResult result; ///< read once finished is true
    std::thread th;
    ~ShowRender() {
        stop = true;
        if (th.joinable())
            th.join();
    }
};

std::string Desktop::show_archive() const {
    if (!cfg_.show_archive.empty())
        return cfg_.show_archive;
    if (is_dir("/srv/nhtv/archive"))
        return "/srv/nhtv/archive";
    if (!cfg_.state_dir.empty())
        return cfg_.state_dir + "/nhtv/archive";
    return {};
}

void Desktop::show_setup() {
    show_ = std::make_unique<show::ShowAudio>();
    show_pw_ = std::make_unique<PwBusOut>();
    show_->set_tap([this](const show::BusMatrix& m) {
        if (show_pw_ && show_pw_->running())
            show_pw_->write(m);
    });
}

void Desktop::show_tick() {
    if (!show_)
        return;
    if (show_render_ && !show_render_told_ && show_render_->finished) {
        show_render_told_ = true;
        const auto& r = show_render_->result;
        const std::string name = std::filesystem::path(show_render_->out).filename().string();
        if (r.ok)
            alert("info", "Render finished: " + name, "show");
        else
            alert(show_render_->stop ? "info" : "error",
                  "Render of " + name + (show_render_->stop ? " stopped" : " failed: " + r.error), "show");
    }
    if (const std::string e = show_->record_error(); !e.empty() && e != show_alerted_error_) {
        show_alerted_error_ = e;
        alert("error", "Show recording: " + e, "show");
    }
    const std::uint64_t x = show_->xruns();
    if (x > show_xruns_seen_) {
        alert("warning",
              "Show audio fell behind " + std::to_string(x - show_xruns_seen_) + " time(s); the box may be too busy",
              "show");
        show_xruns_seen_ = x;
    }
}

std::string Desktop::show_live(bool on, bool pipewire) {
    if (!on) {
        show_->stop_live();
        show_pw_->stop();
        return {};
    }
    if (show_->live())
        return {};
    show_pw_note_.clear();
    if (pipewire) {
        const std::string prog = cfg_.pw_cat.empty() ? find_pw_cat() : cfg_.pw_cat == "off" ? "" : cfg_.pw_cat;
        std::string err;
        if (prog.empty())
            show_pw_note_ = "no pw-cat on this box, so the buses aren't sent to PipeWire";
        else if (!show_pw_->start(prog, &err))
            show_pw_note_ = err;
    }
    std::string err;
    if (!show_->start_live(&err)) {
        show_pw_->stop();
        return err;
    }
    show_xruns_seen_ = show_->xruns();
    return {};
}

json::Value Desktop::show_json() const {
    json::Value o = json::Value::object();
    o["rate"] = std::int64_t(show::kRate);
    o["live"] = show_->live();
    o["position_samples"] = std::int64_t(show_->position());
    o["xruns"] = std::int64_t(show_->xruns());
    o["bleed_db"] = rounded(show_->bleed_db());
    json::Value pw = json::Value::object();
    pw["sending"] = show_pw_->running();
    pw["dropped_blocks"] = std::int64_t(show_pw_->dropped());
    if (!show_pw_note_.empty())
        pw["note"] = show_pw_note_;
    o["pipewire"] = std::move(pw);
    json::Value chans = json::Value::array();
    for (const std::string& n : show_->channel_names()) {
        const show::PlayerState p = show_->player(n);
        json::Value c = json::Value::object();
        c["name"] = n;
        c["gain_db"] = rounded(show_->gain_db(n));
        c["playing"] = p.playing;
        if (!p.file.empty()) {
            c["file"] = p.file;
            c["loop"] = p.loop;
            c["at_ms"] = std::int64_t(p.at * 1000 / std::uint64_t(show::kRate));
            c["length_ms"] = std::int64_t(p.length * 1000 / std::uint64_t(show::kRate));
        }
        chans.push(std::move(c));
    }
    o["channels"] = std::move(chans);
    json::Value buses = json::Value::array();
    for (int b = 0; b < show::kBusCount; ++b)
        buses.push(json::Value(std::string(show::bus_name(show::Bus(b)))));
    o["buses"] = std::move(buses);
    json::Value rec = json::Value::object();
    rec["on"] = show_->recording();
    rec["archive"] = show_archive();
    json::Value stems = json::Value::array();
    for (const show::StemFile& s : show_->stems()) {
        json::Value f = json::Value::object();
        f["name"] = s.name;
        f["path"] = s.path;
        f["seconds"] = double(s.frames) / show::kRate;
        stems.push(std::move(f));
    }
    rec["stems"] = std::move(stems);
    if (const std::string e = show_->record_error(); !e.empty())
        rec["error"] = e;
    o["recording"] = std::move(rec);
    json::Value ov = json::Value::object();
    ov["on"] = show_override_;
    if (show_override_) {
        ov["since_ms"] = show_override_since_ms_;
        if (!show_override_note_.empty())
            ov["note"] = show_override_note_;
    }
    o["override"] = std::move(ov);
    if (show_render_) {
        const ShowRender& j = *show_render_;
        json::Value r = json::Value::object();
        r["scene"] = j.scene_name;
        r["out"] = j.out;
        r["frames_done"] = std::int64_t(j.done.load());
        r["frames"] = std::int64_t(j.total);
        const bool fin = j.finished;
        r["state"] = !fin ? "running" : j.result.ok ? "done" : j.stop ? "stopped" : "failed";
        if (fin && j.result.ok) {
            char h[20];
            std::snprintf(h, sizeof h, "%016llx", static_cast<unsigned long long>(j.result.hash));
            r["hash"] = std::string(h);
            r["seconds"] = std::round(j.result.seconds * 10) / 10;
        }
        if (fin && !j.result.ok)
            r["error"] = j.result.error;
        o["render"] = std::move(r);
    }
    return o;
}

void Desktop::register_show_actions() {
    const std::vector<std::string> chans{"gary", "vixen", "caller", "talkback", "radio"};
    // The operator override: while it is on, only a person (the operator,
    // or the command line and API with the token) can change the show.
    act_->set_gate([this](const std::string& name, const ActionSpec& spec, const std::string& who) -> std::string {
        if (!show_override_ || spec.risk == Risk::Read || Actions::trusted(who))
            return {};
        // The ad slots and the phone lines are the operator's too while they
        // have the show.
        if (name.rfind("bus.", 0) != 0 && name.rfind("show.", 0) != 0 && name.rfind("ledger.ad.", 0) != 0 &&
            name.rfind("caller.", 0) != 0)
            return {};
        return "the operator has taken over the show, so " + name + " is theirs until they hand it back";
    });
    act_->add({"bus.status",
               "The show's audio: the four buses (BUS_TX_MAIN, BUS_CALLER_MIXMINUS, BUS_TALKBACK_IFB, "
               "BUS_RADIO_DOWNTHEDIAL), each channel's gain and what it is playing, the radio's bleed into the "
               "program, the live clock and its xruns, and the stems being recorded. meters=true adds each bus's "
               "peak and overs since the last read.",
               Risk::Read,
               {P("meters", "boolean", "add the bus meters (reading them starts them again)")},
               false},
              [this](const json::Value& a) {
                  json::Value o = show_json();
                  if (a["meters"].as_bool()) {
                      json::Value m = json::Value::array();
                      const auto meters = show_->take_meters();
                      for (int b = 0; b < show::kBusCount; ++b) {
                          json::Value e = json::Value::object();
                          e["bus"] = std::string(show::bus_name(show::Bus(b)));
                          e["peak_db"] = rounded(show::gain_to_db(meters[std::size_t(b)].peak));
                          e["overs"] = std::int64_t(meters[std::size_t(b)].overs);
                          m.push(std::move(e));
                      }
                      o["meters"] = std::move(m);
                  }
                  return R::done(std::move(o));
              });
    act_->add({"bus.play",
               "Plays a 48 kHz WAV file on one of the show's channels from its start: gary and vixen (the hosts) and "
               "caller go to BUS_TX_MAIN (the caller is left out of the mix-minus), talkback to the crew intercom, "
               "radio to the radio bus.",
               Risk::OnAir,
               {P("channel", "string", "", true, chans), P("file", "string", "the WAV file's full path", true),
                P("loop", "boolean", "start again at the end")},
               false},
              [this](const json::Value& a) {
                  std::string err;
                  if (!show_->play_file(a["channel"].str(), a["file"].str(), a["loop"].as_bool(), &err))
                      return R::fail(err);
                  return R::done(show_json());
              });
    act_->add({"bus.stop", "Stops what a show channel is playing.", Risk::OnAir,
               {P("channel", "string", "", true, chans)}, false},
              [this](const json::Value& a) {
                  std::string err;
                  if (!show_->stop(a["channel"].str(), &err))
                      return R::fail(err);
                  return R::done(show_json());
              });
    act_->add({"bus.gain", "Sets a show channel's fader, in dB (0 = as recorded; -96 or less = off), moving in a "
                           "straight line over ramp_ms.",
               Risk::OnAir,
               {P("channel", "string", "", true, chans), P("db", "number", "-96 to +12", true),
                P("ramp_ms", "integer", "how long the move takes, 0 to 60000 (0 = at once)")},
               false},
              [this](const json::Value& a) {
                  const double db = a["db"].as_number(0);
                  if (!std::isfinite(db) || db > 12.0)
                      return R::fail("the gain must be at most +12 dB");
                  std::string err;
                  if (!show_->set_gain_db(a["channel"].str(), std::max(db, -96.0), ramp_ms(a), &err))
                      return R::fail(err);
                  return R::done(show_json());
              });
    act_->add({"bus.bleed",
               "Sets how much of the radio bus (BUS_RADIO_DOWNTHEDIAL) bleeds into the program (BUS_TX_MAIN), in "
               "dB (-96 or less = none), moving in a straight line over ramp_ms.",
               Risk::OnAir,
               {P("db", "number", "-96 to 0", true),
                P("ramp_ms", "integer", "how long the move takes, 0 to 60000 (0 = at once)")},
               false},
              [this](const json::Value& a) {
                  const double db = a["db"].as_number(-96);
                  if (!std::isfinite(db) || db > 0.0)
                      return R::fail("the bleed must be at most 0 dB");
                  show_->set_bleed_db(std::max(db, -96.0), ramp_ms(a));
                  return R::done(show_json());
              });
    act_->add({"bus.live",
               "Starts or stops the show's live audio clock (10 ms blocks). While it runs, the buses go to "
               "PipeWire's null sinks of the same names, when this box has PipeWire.",
               Risk::OnAir,
               {P("on", "boolean", "true = run, false = stop", true),
                P("pipewire", "boolean", "send the buses to PipeWire (default true)")},
               false},
              [this](const json::Value& a) {
                  const bool pw = !a.find("pipewire") || a["pipewire"].as_bool(true);
                  if (const std::string why = show_live(a["on"].as_bool(), pw); !why.empty())
                      return R::fail(why);
                  return R::done(show_json());
              });
    act_->add({"bus.record",
               "Starts or stops a take of ISO stems: one 24-bit 48 kHz Broadcast WAV per channel "
               "(<name>_iso.wav), and one per bus with buses=true, in <archive>/<date>/stems/. All the stems of a "
               "take start on the same sample. A later take the same day is _take2 and so on; nothing is written "
               "over. Starting a take starts the live clock if it isn't running.",
               Risk::Change,
               {P("on", "boolean", "true = start a take, false = finish it", true),
                P("buses", "boolean", "also record the four buses")},
               false},
              [this](const json::Value& a) {
                  std::string err;
                  if (!a["on"].as_bool()) {
                      if (!show_->stop_recording(&err))
                          return R::fail(err);
                      return R::done(show_json());
                  }
                  const std::string archive = show_archive();
                  if (archive.empty())
                      return R::fail("this console has no show archive folder");
                  const auto now = std::chrono::system_clock::now();
                  const std::time_t t = std::chrono::system_clock::to_time_t(now);
                  std::tm tm{};
                  ::localtime_r(&t, &tm);
                  char date[16];
                  std::strftime(date, sizeof date, "%Y-%m-%d", &tm);
                  const std::int64_t ms_today =
                      (std::int64_t(tm.tm_hour) * 3600 + tm.tm_min * 60 + tm.tm_sec) * 1000 +
                      std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000;
                  if (!show_->start_recording(archive, date, std::uint64_t(ms_today) * 48, a["buses"].as_bool(),
                                              &err))
                      return R::fail(err);
                  show_alerted_error_.clear();
                  if (!show_->live())
                      if (const std::string why = show_live(true, true); !why.empty()) {
                          show_->stop_recording();
                          return R::fail(why);
                      }
                  return R::done(show_json());
              });
    act_->add({"show.status",
               "The show: everything bus.status gives, whether the operator override is on, and the batch render "
               "running or last run.",
               Risk::Read, {}, false},
              [this](const json::Value&) { return R::done(show_json()); });
    act_->add({"show.override",
               "Turns the operator override on or off. While it is on, the show's agents (and automations, links and "
               "MCP) can't change the show: every bus.* and show.* change is the operator's alone.",
               Risk::OnAir,
               {P("on", "boolean", "true = the operator takes the show, false = hand it back", true),
                P("note", "string", "why, for the log")},
               true},
              [this](const json::Value& a) {
                  const bool on = a["on"].as_bool();
                  if (on != show_override_) {
                      show_override_ = on;
                      show_override_since_ms_ = wall_ms();
                      show_override_note_ = on ? a["note"].str().substr(0, 200) : std::string();
                      alert(on ? "warning" : "info",
                            on ? "Operator override on: the show's agents are locked out"
                               : "Operator override off: the show's agents can work again",
                            "show");
                      json::Value d = json::Value::object();
                      d["on"] = on;
                      act_->emit("show.override", std::move(d));
                  }
                  return R::done(show_json());
              });
    act_->add({"show.render",
               "Renders a show scene to a video in the background, frame-locked (not the wall clock): the puppets "
               "lip-sync to their ISO stems, and the program audio goes under the picture. The file goes in "
               "<archive>/renders/ and is never written over. show.status follows it.",
               Risk::Change,
               {P("scene", "string", "the scene file's full path, or \"sample\" for the built-in sample", true),
                P("stems", "string", "the folder of <name>_iso.wav stems (default: today's take in the archive)"),
                P("name", "string", "the video's file name, ending .mp4, .mov or .mkv (default: scene and time)"),
                P("audio", "string", "a WAV for the sound (default: bus_tx_main.wav in the stems folder, if there)"),
                P("start", "integer", "the first frame"), P("frames", "integer", "how many frames (0 = to the end)")},
               false},
              [this](const json::Value& a) {
                  namespace fs = std::filesystem;
                  if (show_render_ && !show_render_->finished)
                      return R::fail("a render is running; stop it with show.render.stop first");
                  const std::string archive = show_archive();
                  if (archive.empty())
                      return R::fail("this console has no show archive folder");
                  std::string err;
                  const std::string scene_arg = a["scene"].str();
                  std::optional<show::Scene> scene =
                      scene_arg == "sample" ? std::optional<show::Scene>(show::sample_scene())
                                            : show::load_scene(scene_arg, &err);
                  if (!scene)
                      return R::fail(err);
                  std::string stems = a["stems"].str();
                  if (stems.empty())
                      stems = archive + "/" + today("%Y-%m-%d") + "/stems";
                  if (!is_dir(stems))
                      return R::fail("there is no stems folder at " + stems);
                  std::string name = a["name"].str();
                  if (name.empty()) {
                      std::string base;
                      for (char c : scene->name)
                          base += std::isalnum(static_cast<unsigned char>(c)) ? char(std::tolower(static_cast<unsigned char>(c))) : '-';
                      name = base.substr(0, 40) + "-" + today("%Y%m%d-%H%M%S") + ".mp4";
                  }
                  const std::string ext = fs::path(name).extension().string();
                  if (name.find('/') != std::string::npos || name.front() == '.' ||
                      (ext != ".mp4" && ext != ".mov" && ext != ".mkv"))
                      return R::fail("the name is a plain file name ending .mp4, .mov or .mkv");
                  std::error_code ec;
                  fs::create_directories(archive + "/renders", ec);
                  show::RenderOptions o;
                  o.out = archive + "/renders/" + name;
                  if (fs::exists(o.out, ec))
                      return R::fail(name + " is there already; renders never write over a file");
                  o.audio = a["audio"].str();
                  if (o.audio.empty() && fs::is_regular_file(stems + "/bus_tx_main.wav", ec))
                      o.audio = stems + "/bus_tx_main.wav";
                  o.start = std::uint64_t(std::max<std::int64_t>(0, a["start"].as_int(0)));
                  o.count = std::uint64_t(std::max<std::int64_t>(0, a["frames"].as_int(0)));
                  if (o.start >= scene->frames)
                      return R::fail("the scene has " + std::to_string(scene->frames) + " frames");
                  std::vector<std::string> missing;
                  show::Stems st = show::load_stems(*scene, stems, &missing);
                  auto job = std::make_shared<ShowRender>();
                  job->scene_name = scene->name;
                  job->out = o.out;
                  job->total = o.count ? std::min(o.count, scene->frames - o.start) : scene->frames - o.start;
                  ShowRender* jp = job.get();
                  o.progress = [jp](std::uint64_t done, std::uint64_t) {
                      jp->done = done;
                      return !jp->stop.load();
                  };
                  jp->th = std::thread([jp, sc = std::move(*scene), st = std::move(st), o = std::move(o)] {
                      jp->result = show::render(sc, st, o);
                      jp->finished = true;
                  });
                  show_render_ = std::move(job);
                  show_render_told_ = false;
                  json::Value out = show_json();
                  if (!missing.empty()) {
                      std::string m;
                      for (const auto& x : missing)
                          m += (m.empty() ? "" : ", ") + x;
                      out["note"] = "no stem for " + m + ", so that mouth stays shut";
                  }
                  return R::done(std::move(out));
              });
    act_->add({"show.render.stop", "Stops the batch render that is running (the part made so far is kept).",
               Risk::Change, {}, false},
              [this](const json::Value&) {
                  if (!show_render_ || show_render_->finished)
                      return R::fail("no render is running");
                  show_render_->stop = true;
                  return R::done(show_json());
              });
}

} // namespace playplay::console
