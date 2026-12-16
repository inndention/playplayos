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

#include "render_queue.hpp"
#include "star_edit.hpp"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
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

void Desktop::render_tick() {
    for (const auto& j : rq_->take_ended()) {
        json::Value d = job_json(j);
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

} // namespace playplay::console
