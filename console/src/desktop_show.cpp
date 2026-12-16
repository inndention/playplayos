// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The show's audio buses on the console (docs/nhtv.md): the bus.* actions,
// so the operator, the pp command line and (later) the show's agents all
// drive the same engine. Live, the engine runs on its own 10 ms clock and
// feeds PipeWire's null sinks; the recorder writes the ISO stems into the
// show archive.
#include "playplay/console/desktop.hpp"

#include "desktop_parts.hpp"
#include "playplay/show/show_audio.hpp"
#include "show_out.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <chrono>
#include <cmath>
#include <ctime>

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

std::uint32_t ramp_ms(const json::Value& a) {
    const std::int64_t v = a["ramp_ms"].as_int(0);
    return std::uint32_t(std::clamp<std::int64_t>(v, 0, 60000));
}

} // namespace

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
    return o;
}

void Desktop::register_show_actions() {
    const std::vector<std::string> chans{"gary", "vixen", "caller", "talkback", "radio"};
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
}

} // namespace playplay::console
