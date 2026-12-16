// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The render queue in the desktop: the render.* actions (for the Star Edit
// buttons, the assistant, pp and the HTTP API), where finished files go,
// and an alert when a render ends.
//
// VapourSynth scripts are Python, so a render can only use a script from
// the console's own script folders (by name), never a path an action call
// brings: an assistant or an API caller can't run code it wrote itself.
#include "playplay/console/desktop.hpp"

#include "playplay/console/models.hpp"
#include "render_queue.hpp"
#include "star_edit.hpp"
#include "playplay/edit/srt.hpp"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <system_error>

namespace playplay::console {

namespace fs = std::filesystem;
namespace R = edit::render;

namespace {

ActionParam P(std::string name, std::string type, std::string help, bool required = false,
              std::vector<std::string> choices = {}) {
    return ActionParam{std::move(name), std::move(type), std::move(help), required, std::move(choices)};
}

std::vector<std::string> preset_names() {
    std::vector<std::string> v;
    for (const auto& p : R::presets())
        v.push_back(p.name);
    return v;
}

json::Value job_json(const detail::RenderJob& j) {
    json::Value o = json::Value::object();
    o["id"] = std::int64_t(j.id);
    o["name"] = j.name;
    o["preset"] = j.preset;
    o["source"] = j.source;
    if (!j.script.empty())
        o["script"] = fs::path(j.script).filename().string();
    o["state"] = detail::to_string(j.state);
    o["progress"] = j.progress;
    o["note"] = j.note;
    if (!j.out.empty())
        o["out"] = j.out;
    if (!j.log.empty())
        o["log"] = j.log;
    json::Value w = json::Value::array();
    for (const auto& s : j.warnings)
        w.push(json::Value(s));
    o["warnings"] = std::move(w);
    o["added_ms"] = j.added_ms;
    return o;
}

} // namespace

std::string Desktop::render_folder() const {
    if (!cfg_.render_folder.empty())
        return cfg_.render_folder;
    return files_media() + "/Renders";
}

std::vector<std::string> Desktop::render_script_dirs() const {
    std::vector<std::string> d;
    if (!cfg_.state_dir.empty())
        d.push_back(cfg_.state_dir + "/vapoursynth");
    if (const char* h = std::getenv("HOME"); h && *h)
        d.push_back(std::string(h) + "/PlayPlay/VapourSynth");
#ifdef PLAYPLAY_VAPOURSYNTH_DIR
    d.push_back(PLAYPLAY_VAPOURSYNTH_DIR);
#endif
    return d;
}

std::string Desktop::render_script(const std::string& name) const {
    if (name.empty() || name.find('/') != std::string::npos || name.find("..") != std::string::npos)
        return {};
    const std::string file = name.size() > 4 && name.compare(name.size() - 4, 4, ".vpy") == 0 ? name : name + ".vpy";
    std::error_code ec;
    for (const auto& d : render_script_dirs()) {
        const fs::path p = fs::path(d) / file;
        if (fs::is_regular_file(p, ec))
            return p.string();
    }
    return {};
}

std::string Desktop::render_timeline(const std::string& preset, const std::string& name, std::uint64_t* id) {
    std::string err;
    const std::uint64_t got = rq_->add_timeline(se_->editor.project(), preset, render_folder(), name, &err);
    if (id)
        *id = got;
    return got ? std::string() : err;
}

std::string Desktop::render_captions(const std::string& path, std::uint64_t* id) {
    const std::string model = models_->whisper_model(set_.whisper_model);
    if (model.empty())
        return "no Whisper model is installed yet (Settings, Speech and rendering, or models.get)";
    std::string err;
    const std::uint64_t got = rq_->add_captions(path, model, render_folder(), &err);
    if (id)
        *id = got;
    return got ? std::string() : err;
}

namespace {
/// Star Edit media by id, or by name with or without its ending.
const playplay::edit::Media* find_edit_media(const playplay::edit::Project& p, const std::string& want) {
    const playplay::edit::Media* m = p.find_media(want);
    for (const auto& x : p.media)
        if (!m && !want.empty() && (x.name == want || std::filesystem::path(x.name).stem().string() == want))
            m = &x;
    return m;
}
} // namespace

std::string Desktop::edit_captions(const std::string& media_id, std::uint64_t* id) {
    const edit::Media* m = find_edit_media(se_->editor.project(), media_id);
    if (!m)
        return "Star Edit has no media " + media_id;
    std::uint64_t got = 0;
    const std::string err = render_captions(m->path, &got);
    if (!err.empty())
        return err;
    caption_jobs_[got] = m->id;
    if (id)
        *id = got;
    return {};
}

int Desktop::edit_import_captions(const std::string& srt, const std::string& media_id, std::string* note) {
    auto say = [&](std::string s) {
        se_->status = s;
        if (note)
            *note = std::move(s);
    };
    std::error_code ec;
    const auto size = fs::file_size(srt, ec);
    if (ec || size > 8u * 1024 * 1024) {
        say(ec ? "Can't read " + fs::path(srt).filename().string() : "That captions file is too big");
        return 0;
    }
    std::ifstream f(srt, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    const auto cues = edit::parse_srt(ss.str());
    if (cues.empty()) {
        say("No captions in " + fs::path(srt).filename().string());
        return 0;
    }
    const edit::Project& p = se_->editor.project();
    edit::Us offset = se_->playhead;
    bool lined_up = false;
    const edit::Media* md = find_edit_media(p, media_id);
    if (md) {
        edit::Us best = -1;
        for (const auto& t : p.tracks)
            for (const auto& c : t.clips)
                if (c.media == md->id && (best < 0 || c.start < best)) {
                    best = c.start;
                    offset = c.start - c.in;
                    lined_up = true;
                }
    }
    const int n = se_->editor.add_captions(cues, offset);
    if (n == 0)
        say("The Captions track is locked");
    else
        say(std::to_string(n) + (n == 1 ? " caption" : " captions") + " on the Captions track" +
            (lined_up ? ", lined up with the clip" : ", from the playhead"));
    return n;
}

void Desktop::set_render_scaler(const std::string& name) {
    set_.render_scaler = name;
    rq_->set_scaler(name);
}

void Desktop::set_render_retime(const std::string& rate, const std::string& retime) {
    set_.render_rate = rate;
    set_.render_retime = retime;
    rq_->set_retime(rate, retime);
}

void Desktop::render_tick() {
    for (const auto& j : rq_->take_ended()) {
        json::Value d = job_json(j);
        const auto cj = caption_jobs_.find(j.id);
        if (cj != caption_jobs_.end()) {
            const std::string media = cj->second;
            caption_jobs_.erase(cj);
            if (j.state == detail::RenderJob::State::Done && !j.out.empty())
                edit_import_captions(j.out, media);
        }
        if (j.state == detail::RenderJob::State::Done) {
            alert("info", "Render finished: " + fs::path(j.out).filename().string(), "render");
            act_->emit("render.done", std::move(d));
        } else if (j.state == detail::RenderJob::State::Failed) {
            alert("warning", "Render failed: " + j.name + " (" + j.note + ")", "render");
            act_->emit("render.failed", std::move(d));
        }
    }
}

void Desktop::render_wait() {
    rq_->wait();
    render_tick();
}

void Desktop::register_render_actions() {
    Actions& A = *act_;
    using Res = ActionResult;
    A.add({"render.presets", "The render presets: what each makes.", Risk::Read, {}}, [](const json::Value&) {
        json::Value out = json::Value::array();
        for (const auto& p : R::presets()) {
            json::Value o = json::Value::object();
            o["name"] = p.name;
            o["label"] = p.label;
            o["ext"] = p.ext;
            o["picture"] = !p.video.empty();
            o["sound"] = !p.audio.empty();
            out.push(std::move(o));
        }
        return Res::done(std::move(out));
    });
    A.add({"render.scripts",
           "The VapourSynth scripts a file render can use (by name), and whether VapourSynth is installed.", Risk::Read,
           {}},
          [this](const json::Value&) {
              json::Value o = json::Value::object();
              o["vapoursynth"] = detail::RenderQueue::have_vspipe();
              json::Value names = json::Value::array();
              std::vector<std::string> seen;
              std::error_code ec;
              for (const auto& d : render_script_dirs())
                  for (fs::directory_iterator it(d, ec), end; !ec && it != end; it.increment(ec))
                      if (it->path().extension() == ".vpy") {
                          const std::string n = it->path().stem().string();
                          if (std::find(seen.begin(), seen.end(), n) == seen.end()) {
                              seen.push_back(n);
                              names.push(json::Value(n));
                          }
                      }
              o["scripts"] = std::move(names);
              o["folders"] = [&] {
                  json::Value f = json::Value::array();
                  for (const auto& d : render_script_dirs())
                      f.push(json::Value(d));
                  return f;
              }();
              return Res::done(std::move(o));
          });
    A.add({"render.timeline",
           "Render Star Edit's timeline (the marked in-to-out part, if marked) to a file in the Renders folder. "
           "Uses the project as it is now.",
           Risk::Change,
           {P("preset", "string", "what to make (render.presets); h264 when left out", false, preset_names()),
            P("name", "string", "the file's name, without the ending; the project's title when left out")}},
          [this](const json::Value& a) {
              const std::string preset = a.find("preset") ? a["preset"].str() : "h264";
              std::uint64_t id = 0;
              const std::string err = render_timeline(preset, a["name"].str(), &id);
              if (!err.empty())
                  return Res::fail(err);
              se_->status = "Rendering to " + render_folder();
              json::Value o = json::Value::object();
              o["id"] = std::int64_t(id);
              o["folder"] = render_folder();
              return Res::done(std::move(o));
          });
    A.add({"render.file",
           "Render one media file with a preset (to convert it for air, make a proxy, and so on), optionally "
           "through one of the console's VapourSynth scripts (render.scripts). The result goes in the Renders "
           "folder; the file itself is never changed.",
           Risk::Change,
           {P("path", "string", "the file", true), P("preset", "string", "what to make", true, preset_names()),
            P("script", "string", "a VapourSynth script's name from render.scripts")}},
          [this](const json::Value& a) {
              std::string script;
              if (a.find("script") && !a["script"].str().empty()) {
                  script = render_script(a["script"].str());
                  if (script.empty())
                      return Res::fail("no VapourSynth script called " + a["script"].str() +
                                       " (render.scripts lists them)");
              }
              std::string err;
              const std::uint64_t id = rq_->add_file(a["path"].str(), a["preset"].str(), render_folder(), script, &err);
              if (!id)
                  return Res::fail(err);
              json::Value o = json::Value::object();
              o["id"] = std::int64_t(id);
              o["folder"] = render_folder();
              return Res::done(std::move(o));
          });
    A.add({"render.captions",
           "Make captions for one media file: Whisper listens to its speech and writes a .srt subtitle file to the "
           "Renders folder. Needs a Whisper model (models.list).",
           Risk::Change, {P("path", "string", "the file", true)}},
          [this](const json::Value& a) {
              std::uint64_t id = 0;
              const std::string err = render_captions(a["path"].str(), &id);
              if (!err.empty())
                  return Res::fail(err);
              json::Value o = json::Value::object();
              o["id"] = std::int64_t(id);
              o["folder"] = render_folder();
              return Res::done(std::move(o));
          });
    A.add({"edit.captions",
           "Make captions for a clip in Star Edit's media bin with Whisper. When they're done they go on the "
           "timeline's Captions track, lined up with the clip. Needs a Whisper model (models.list).",
           Risk::Change, {P("media", "string", "the media id or name (edit.status lists them)", true)}},
          [this](const json::Value& a) {
              std::uint64_t id = 0;
              const std::string err = edit_captions(a["media"].str(), &id);
              if (!err.empty())
                  return Res::fail(err);
              json::Value o = json::Value::object();
              o["id"] = std::int64_t(id);
              return Res::done(std::move(o));
          });
    A.add({"edit.import_captions",
           "Put a .srt captions file on Star Edit's Captions track, lined up with a media clip on the timeline "
           "(or from the playhead). One undo step.",
           Risk::Change,
           {P("path", "string", "the .srt file", true), P("media", "string", "the media id or name to line up with", false)}},
          [this](const json::Value& a) {
              std::string note;
              const int n = edit_import_captions(a["path"].str(), a["media"].str(), &note);
              if (n == 0)
                  return Res::fail(note);
              json::Value o = json::Value::object();
              o["added"] = std::int64_t(n);
              o["note"] = note;
              return Res::done(std::move(o));
          });
    A.add({"render.scalers", "The resize filters renders can use, and the one in use.", Risk::Read, {}},
          [this](const json::Value&) {
              json::Value o = json::Value::object();
              json::Value v = json::Value::array();
              for (const auto& n : R::scalers())
                  v.push(json::Value(n));
              o["scalers"] = std::move(v);
              o["current"] = set_.render_scaler;
              o["rate"] = set_.render_rate;
              o["retime"] = set_.render_retime;
              return Res::done(std::move(o));
          });
    A.add({"render.scaler", "Pick the resize filter later renders use.", Risk::Change,
           {P("name", "string", "one of render.scalers", true, R::scalers())}},
          [this](const json::Value& a) {
              const std::string n = a["name"].str();
              if (!R::known_scaler(n))
                  return Res::fail("no resize filter called " + n + " (render.scalers lists them)");
              set_render_scaler(n);
              if (!cfg_.state_dir.empty()) {
                  std::string err;
                  if (!set_.save(cfg_.state_dir + "/console.conf", &err))
                      return Res::fail(err);
              }
              return Res::done();
          });
    A.add({"render.retime",
           "Change the frame rate later renders go out at. rate: 23.976, 24, 25, 29.97, 30, 50, 59.94, 60, 120 or "
           "n/d (empty: as the timeline or file is). retime: motion (new frames from estimated motion, smooth, "
           "slow), blend (neighbouring frames mixed) or repeat (frames dropped or repeated, quickest).",
           Risk::Change,
           {P("rate", "string", "empty for as it comes", false),
            P("retime", "string", "motion if left out", false, R::retimers())}},
          [this](const json::Value& a) {
              const std::string rate = a["rate"].str();
              const std::string rt = a["retime"].str().empty() ? std::string("motion") : a["retime"].str();
              if (!rate.empty() && !R::known_render_rate(rate))
                  return Res::fail("the rate is 23.976, 24, 25, 29.97, 30, 50, 59.94, 60, 120, or n/d up to 240 a "
                                   "second");
              if (!R::known_retimer(rt))
                  return Res::fail("retime is motion, blend or repeat");
              set_render_retime(rate, rt);
              if (!cfg_.state_dir.empty()) {
                  std::string err;
                  if (!set_.save(cfg_.state_dir + "/console.conf", &err))
                      return Res::fail(err);
              }
              return Res::done();
          });
    A.add({"render.jobs", "Renders: queued, running and finished, newest last.", Risk::Read, {}},
          [this](const json::Value&) {
              json::Value out = json::Value::array();
              for (const auto& j : rq_->jobs())
                  out.push(job_json(j));
              return Res::done(std::move(out));
          });
    A.add({"render.cancel", "Stop a queued or running render (its half-made file is removed).", Risk::Change,
           {P("id", "number", "the job (render.jobs)", true)}},
          [this](const json::Value& a) {
              const auto id = a["id"].as_int(0);
              if (id <= 0 || !rq_->cancel(std::uint64_t(id)))
                  return Res::fail("no queued or running render " + std::to_string(id));
              return Res::done();
          });
    A.add({"render.clear", "Take finished, failed and cancelled renders off the list (their files stay).",
           Risk::Change, {}},
          [this](const json::Value&) { return Res::done(json::Value(rq_->clear())); });
}

namespace {

const char* state_name(ModelStore::Status::State s) {
    using S = ModelStore::Status::State;
    switch (s) {
    case S::Missing: return "missing";
    case S::Downloading: return "downloading";
    case S::Checking: return "checking";
    case S::Installing: return "installing";
    case S::Installed: return "installed";
    case S::Failed: return "failed";
    }
    return "missing";
}

std::vector<std::string> model_ids() {
    std::vector<std::string> v;
    for (const auto& m : model_catalog())
        v.push_back(m.id);
    return v;
}

} // namespace

void Desktop::register_model_actions() {
    Actions& A = *act_;
    using Res = ActionResult;
    A.add({"models.list",
           "Speech models: the Whisper models captions use and the Kokoro voices Spot Lab speaks with, whether "
           "each is on this box, and which ones are in use.",
           Risk::Read, {}},
          [this](const json::Value&) {
              json::Value out = json::Value::object();
              json::Value list = json::Value::array();
              for (const auto& m : models_->catalog()) {
                  const auto st = models_->status(m.id);
                  json::Value o = json::Value::object();
                  o["id"] = m.id;
                  o["kind"] = m.kind;
                  o["label"] = m.label;
                  o["mb"] = std::int64_t(m.bytes / 1000000);
                  o["state"] = state_name(st.state);
                  if (st.state == ModelStore::Status::State::Downloading)
                      o["progress"] = st.progress;
                  if (!st.note.empty())
                      o["note"] = st.note;
                  list.push(std::move(o));
              }
              out["models"] = std::move(list);
              const std::string w = models_->whisper_model(set_.whisper_model);
              out["captions_model"] = w.empty() ? std::string() : fs::path(w).filename().string();
              out["voice_pack"] = models_->kokoro_pack();
              json::Value voices = json::Value::array();
              for (const auto& v : models_->kokoro_voices())
                  voices.push(json::Value(v));
              out["voices"] = std::move(voices);
              return Res::done(std::move(out));
          });
    A.add({"models.get",
           "Download a speech model from its pinned address and check it before it is used (one at a time; "
           "models.list shows progress).",
           Risk::Change, {P("id", "string", "a model from models.list", true, model_ids())}},
          [this](const json::Value& a) {
              std::string err;
              if (!models_->get(a["id"].str(), &err))
                  return Res::fail(err);
              return Res::done(json::Value("downloading " + a["id"].str()));
          });
    A.add({"models.cancel", "Stop the speech model download in progress.", Risk::Change, {}},
          [this](const json::Value&) {
              models_->cancel();
              return Res::done();
          });
    A.add({"models.remove", "Take a speech model off this box (it can be downloaded again).", Risk::Remove,
           {P("id", "string", "a model from models.list", true, model_ids())}},
          [this](const json::Value& a) {
              std::string err;
              if (!models_->remove(a["id"].str(), &err))
                  return Res::fail(err);
              return Res::done();
          });
    A.add({"models.captions_model", "Pick which installed Whisper model captions use (empty: the best one installed).",
           Risk::Change, {P("file", "string", "a model file such as ggml-base.en.bin, or empty")}},
          [this](const json::Value& a) {
              const std::string f = a["file"].str();
              if (!f.empty()) {
                  const auto files = models_->whisper_files();
                  if (!whisper_file_ok(f) || std::find(files.begin(), files.end(), f) == files.end())
                      return Res::fail(f + " isn't installed (models.list)");
              }
              set_.whisper_model = f;
              if (!cfg_.state_dir.empty()) {
                  std::string err;
                  if (!set_.save(cfg_.state_dir + "/console.conf", &err))
                      return Res::fail(err);
              }
              return Res::done();
          });
}

} // namespace playplay::console
