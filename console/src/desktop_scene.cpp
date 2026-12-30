// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Star Edit's scene tools (anim/scene, see docs/scene.md): a mood grade or a
// sprite or NES look on a clip, spatial sound on a clip (width, a room's
// reverb, a phaser), a scene shot list rendered to a file, and the review
// timeline, a page where the operator pins notes to exact frames of a render
// and brings them back to Star Edit as markers.
//
// Looks, sound and renders run anim/pp_scene.py with $PLAYPLAY_PYTHON on a
// thread of their own, one process per job, and write new files to the
// Renders folder (the source is never changed). scene_tick() tells the
// operator when one ends. The engine is found when a job starts, so neither
// Python nor moderngl is needed to build or run the console.
#include "playplay/console/desktop.hpp"

#include "desktop_parts.hpp"
#include "render_queue.hpp"
#include "star_edit.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <spawn.h>
#include <sstream>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

extern char** environ;

namespace playplay::console {

namespace fs = std::filesystem;

namespace detail {

/// The scene jobs, shared with the threads that run them (a job that ends
/// after the desktop is gone has nobody to tell).
struct SceneJobs {
    struct Job {
        std::uint64_t id = 0;
        std::string kind; ///< look, audio, render
        std::string name; ///< what the operator sees
        std::string out;
        std::string log;
        std::string state = "running"; ///< running, done, failed
        std::string note;
    };
    std::mutex m;
    std::condition_variable idle;
    std::vector<Job> jobs;
    std::vector<Job> ended; ///< not yet told
    std::uint64_t next = 1;
    int running = 0;
    pid_t review_pid = 0;
    int review_port = 0;
    std::string review_folder;

    ~SceneJobs() {
        if (review_pid > 0) {
            ::kill(review_pid, SIGTERM);
            int st = 0;
            while (::waitpid(review_pid, &st, 0) < 0 && errno == EINTR) {
            }
        }
    }
};

} // namespace detail

namespace {

ActionParam P(std::string name, std::string type, std::string help, bool required = false,
              std::vector<std::string> choices = {}) {
    return ActionParam{std::move(name), std::move(type), std::move(help), required, std::move(choices)};
}

const std::vector<std::string>& moods() {
    static const std::vector<std::string> v = {"neutral", "joy",        "euphoria", "awe",     "romance", "calm",
                                               "nostalgia", "melancholy", "tension", "dread", "anger",   "mystery"};
    return v;
}
const std::vector<std::string>& styles() {
    static const std::vector<std::string> v = {"film", "sprite", "nes", "clean"};
    return v;
}
const std::vector<std::string>& rooms() {
    static const std::vector<std::string> v = {"capsule", "small_room", "studio", "control_room", "hall", "cathedral",
                                               "cave",    "outdoor",    "forest", "underwater",   "space"};
    return v;
}

/// The scene engine: anim/pp_scene.py, from $PLAYPLAY_ANIM or where PlayPlay is installed.
std::string scene_script() {
    std::vector<std::string> dirs;
    if (const char* e = std::getenv("PLAYPLAY_ANIM"); e && *e)
        dirs.emplace_back(e);
    dirs.emplace_back("/usr/share/playplay/anim");
    dirs.emplace_back("/usr/local/share/playplay/anim");
    for (const auto& d : dirs)
        if (std::error_code ec; fs::exists(d + "/pp_scene.py", ec))
            return d + "/pp_scene.py";
    return {};
}

std::string scene_python() {
    const char* py = std::getenv("PLAYPLAY_PYTHON"); // a venv with moderngl, if not the system one
    return py && *py ? py : "python3";
}

/// Runs argv (no shell) with its output going to `log`; the exit status, or -1 when it can't start.
int run_logged(const std::vector<std::string>& argv, const std::string& log) {
    std::vector<char*> a;
    for (const std::string& x : argv)
        a.push_back(const_cast<char*>(x.c_str()));
    a.push_back(nullptr);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 1, log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    posix_spawn_file_actions_adddup2(&fa, 1, 2);
    pid_t pid = 0;
    const int rc = posix_spawnp(&pid, a[0], &fa, nullptr, a.data(), environ);
    posix_spawn_file_actions_destroy(&fa);
    if (rc != 0)
        return -1;
    int st = 0;
    while (::waitpid(pid, &st, 0) < 0 && errno == EINTR) {
    }
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

/// The last line of a log that says something.
std::string last_line(const std::string& path) {
    std::ifstream f(path);
    std::string line, last;
    while (std::getline(f, line))
        if (line.find_first_not_of(" \t\r") != std::string::npos)
            last = line;
    if (last.size() > 200)
        last = last.substr(last.size() - 200);
    return last;
}

json::Value job_json(const detail::SceneJobs::Job& j) {
    json::Value o = json::Value::object();
    o["id"] = std::int64_t(j.id);
    o["kind"] = j.kind;
    o["name"] = j.name;
    o["out"] = j.out;
    o["state"] = j.state;
    if (!j.note.empty())
        o["note"] = j.note;
    return o;
}

/// A number as the engine's flags want it ("1.4", not "1.400000").
std::string num(double v) {
    std::ostringstream s;
    s << v;
    return s.str();
}

} // namespace

void Desktop::scene_tick() {
    std::vector<detail::SceneJobs::Job> ended;
    {
        std::lock_guard<std::mutex> l(scene_->m);
        ended.swap(scene_->ended);
    }
    for (const auto& j : ended) {
        if (j.state == "done") {
            alert("info", "Scene " + j.kind + " finished: " + fs::path(j.out).filename().string(), "scene");
            act_->emit("scene.done", job_json(j));
        } else {
            alert("warning", "Scene " + j.kind + " failed: " + j.name + " (" + j.note + ")", "scene");
            act_->emit("scene.failed", job_json(j));
        }
    }
}

void Desktop::scene_wait() {
    {
        std::unique_lock<std::mutex> l(scene_->m);
        scene_->idle.wait(l, [&] { return scene_->running == 0; });
    }
    scene_tick();
}

void Desktop::register_scene_actions() {
    scene_ = std::make_shared<detail::SceneJobs>();
    Actions& A = *act_;
    using Res = ActionResult;

    // A file from a Star Edit media id or name, or a path.
    auto source = [this](const json::Value& a, std::string* err) -> std::string {
        std::string p = a["path"].str();
        if (p.empty() && !a["media"].str().empty()) {
            const auto& proj = se_->editor.project();
            const std::string want = a["media"].str();
            const edit::Media* m = proj.find_media(want);
            for (const auto& x : proj.media)
                if (!m && (x.name == want || fs::path(x.name).stem().string() == want))
                    m = &x;
            if (!m) {
                *err = "Star Edit has no media " + want + " (edit.status lists them)";
                return {};
            }
            p = m->path;
        }
        if (p.empty()) {
            *err = "say which clip: media (from Star Edit's bin) or path";
            return {};
        }
        if (std::error_code ec; !fs::is_regular_file(p, ec)) {
            *err = "no file " + p;
            return {};
        }
        return p;
    };

    // Queues one engine run; returns the job id or 0 with `err` set.
    auto start = [this](const std::string& kind, const std::string& name, const std::string& out,
                        std::vector<std::string> args, std::string* err) -> std::uint64_t {
        const std::string script = scene_script();
        if (script.empty()) {
            *err = "the scene engine (anim/pp_scene.py) isn't installed";
            return 0;
        }
        std::error_code ec;
        fs::create_directories(fs::path(out).parent_path(), ec);
        const std::string logs = (cfg_.state_dir.empty() ? std::string("/tmp") : cfg_.state_dir) + "/scene-logs";
        fs::create_directories(logs, ec);
        std::vector<std::string> argv = {scene_python(), script};
        argv.insert(argv.end(), args.begin(), args.end());
        detail::SceneJobs::Job j;
        {
            std::lock_guard<std::mutex> l(scene_->m);
            j.id = scene_->next++;
            j.kind = kind;
            j.name = name;
            j.out = out;
            j.log = logs + "/" + std::to_string(j.id) + "-" + kind + ".log";
            scene_->jobs.push_back(j);
            ++scene_->running;
        }
        std::thread([jobs = scene_, j, argv = std::move(argv)]() mutable {
            const int rc = run_logged(argv, j.log);
            std::error_code e;
            const bool made = fs::is_regular_file(j.out, e) && fs::file_size(j.out, e) > 0;
            std::lock_guard<std::mutex> l(jobs->m);
            for (auto& x : jobs->jobs)
                if (x.id == j.id) {
                    x.state = rc == 0 && made ? "done" : "failed";
                    if (x.state == "failed")
                        x.note = rc < 0 ? "the engine didn't start: is Python installed?" : last_line(j.log);
                    jobs->ended.push_back(x);
                }
            --jobs->running;
            jobs->idle.notify_all();
        }).detach();
        return j.id;
    };

    auto started = [](std::uint64_t id, const std::string& out) {
        json::Value o = json::Value::object();
        o["id"] = std::int64_t(id);
        o["out"] = out;
        return Res::done(std::move(o));
    };

    A.add({"scene.look",
           "Give a clip a new look with the scene engine: a mood grade (neutral, joy, euphoria, awe, romance, calm, "
           "nostalgia, melancholy, tension, dread, anger, mystery), the automatic grade, or a style (film, sprite: "
           "flat artwork with ink lines, nes: the NES picture rules, clean). Writes a new file to the Renders folder; "
           "the clip itself never changes. Runs in the background (scene.jobs).",
           Risk::Change,
           {P("media", "string", "a clip in Star Edit's bin, by id or name"), P("path", "string", "or a file"),
            P("mood", "string", "the grade; neutral when left out", false, moods()),
            P("style", "string", "film when left out", false, styles()),
            P("auto", "boolean", "grade automatically from the picture (exposure, white balance), leaning on mood"),
            P("intensity", "number", "0 none, 1 full (the default), up to 2")}},
          [this, source, start, started](const json::Value& a) {
              std::string err;
              const std::string in = source(a, &err);
              if (in.empty())
                  return Res::fail(err);
              const std::string mood = a["mood"].str().empty() ? std::string("neutral") : a["mood"].str();
              const std::string style = a["style"].str().empty() ? std::string("film") : a["style"].str();
              const double k = a.find("intensity") ? a["intensity"].as_number() : 1.0;
              if (k < 0 || k > 2)
                  return Res::fail("intensity is 0 to 2");
              const std::string tag = style != "film" ? style : a["auto"].as_bool() ? "auto" : mood;
              const std::string out =
                  detail::free_name(render_folder(), detail::safe_name(fs::path(in).stem().string() + " " + tag), ".mp4");
              std::vector<std::string> args = {"look", in, out, "--style", style, "--keep-audio", "--intensity", num(k)};
              if (a["auto"].as_bool())
                  args.push_back("--auto");
              if (!a["auto"].as_bool() || !a["mood"].str().empty())
                  args.insert(args.end(), {"--mood", mood});
              const std::uint64_t id = start("look", fs::path(in).filename().string() + " " + tag, out, args, &err);
              return id ? started(id, out) : Res::fail(err);
          });

    A.add({"scene.audio",
           "Spatial sound for a clip with the scene engine: stereo width (with the bass kept mono), a Haas delay, a "
           "room's reverb at a distance (capsule, small_room, studio, control_room, hall, cathedral, cave, outdoor, "
           "forest, underwater, space) and a phaser. Writes a new 24-bit WAV to the Renders folder, ready for a sound "
           "track; the clip never changes. Runs in the background (scene.jobs).",
           Risk::Change,
           {P("media", "string", "a clip in Star Edit's bin, by id or name"), P("path", "string", "or a file"),
            P("room", "string", "the reverb's room; none when left out", false, rooms()),
            P("distance", "number", "metres from the listener, for the room's dry and wet mix; 2 when left out"),
            P("widen", "number", "0 mono, 1 as it is, up to 2"), P("haas", "number", "Haas delay, 0 to 30 ms"),
            P("phaser", "boolean", "add a slow phaser")}},
          [this, source, start, started](const json::Value& a) {
              std::string err;
              const std::string in = source(a, &err);
              if (in.empty())
                  return Res::fail(err);
              std::vector<std::string> args;
              std::string tag;
              if (!a["room"].str().empty()) {
                  const double d = a.find("distance") ? a["distance"].as_number() : 2.0;
                  if (d <= 0 || d > 500)
                      return Res::fail("distance is more than 0 and up to 500 metres");
                  args.insert(args.end(), {"--room", a["room"].str(), "--distance", num(d)});
                  tag = a["room"].str();
              }
              if (a.find("widen")) {
                  const double w = a["widen"].as_number();
                  if (w < 0 || w > 2)
                      return Res::fail("widen is 0 to 2");
                  args.insert(args.end(), {"--widen", num(w)});
                  tag += (tag.empty() ? "" : " ") + std::string("wide");
              }
              if (a.find("haas")) {
                  const double h = a["haas"].as_number();
                  if (h < 0 || h > 30)
                      return Res::fail("haas is 0 to 30 ms");
                  args.insert(args.end(), {"--haas", num(h)});
              }
              if (a["phaser"].as_bool()) {
                  args.push_back("--phaser");
                  tag += (tag.empty() ? "" : " ") + std::string("phaser");
              }
              if (args.empty())
                  return Res::fail("say what to do: room, widen, haas or phaser");
              const std::string out = detail::free_name(
                  render_folder(), detail::safe_name(fs::path(in).stem().string() + " " + tag), ".wav");
              args.insert(args.begin(), {"audio", in, out});
              const std::uint64_t id = start("audio", fs::path(in).filename().string() + " " + tag, out, args, &err);
              return id ? started(id, out) : Res::fail(err);
          });

    A.add({"scene.render",
           "Render a scene shot list (anim/scene: worlds, characters, fluids, looks) to an H.264 file in the Renders "
           "folder, optionally with a song under it. Runs in the background (scene.jobs).",
           Risk::Change,
           {P("shots", "string", "the shot list (.json)", true),
            P("name", "string", "the file's name, without the ending; the shot list's name when left out"),
            P("audio", "string", "a sound file to put under it")}},
          [this, start, started](const json::Value& a) {
              const std::string shots = a["shots"].str();
              std::error_code ec;
              if (!fs::is_regular_file(shots, ec))
                  return Res::fail("no shot list " + shots);
              const std::string name =
                  a["name"].str().empty() ? fs::path(shots).stem().string() : a["name"].str();
              const std::string out = detail::free_name(render_folder(), detail::safe_name(name), ".mp4");
              std::vector<std::string> args = {"render", shots, out};
              if (!a["audio"].str().empty()) {
                  if (!fs::is_regular_file(a["audio"].str(), ec))
                      return Res::fail("no sound file " + a["audio"].str());
                  args.insert(args.end(), {"--audio", a["audio"].str()});
              }
              std::string err;
              const std::uint64_t id = start("render", name, out, args, &err);
              return id ? started(id, out) : Res::fail(err);
          });

    A.add({"scene.jobs", "Scene looks, sound and renders: running and finished, oldest first.", Risk::Read, {}},
          [this](const json::Value&) {
              json::Value out = json::Value::array();
              std::lock_guard<std::mutex> l(scene_->m);
              for (const auto& j : scene_->jobs)
                  out.push(job_json(j));
              return Res::done(std::move(out));
          });

    A.add({"review.open",
           "Start the review timeline for the Renders folder (or another folder): a page on this box where the "
           "operator scrubs a render frame by frame and pins notes on timing, content, context, look or sound to "
           "exact frames. Notes save next to each render as NAME.review.json. Answers the page's address; it only "
           "listens on this box.",
           Risk::Change,
           {P("folder", "string", "the folder of renders; the Renders folder when left out"),
            P("port", "integer", "8791 when left out")}},
          [this](const json::Value& a) {
              const std::string folder = a["folder"].str().empty() ? render_folder() : a["folder"].str();
              const auto port = int(a.find("port") ? a["port"].as_int(8791) : 8791);
              if (port < 1024 || port > 65535)
                  return Res::fail("port is 1024 to 65535");
              std::error_code ec;
              fs::create_directories(folder, ec);
              if (!fs::is_directory(folder, ec))
                  return Res::fail("no folder " + folder);
              const std::string script = scene_script();
              if (script.empty())
                  return Res::fail("the scene engine (anim/pp_scene.py) isn't installed");
              std::lock_guard<std::mutex> l(scene_->m);
              if (scene_->review_pid > 0) { // still there?
                  int st = 0;
                  if (::waitpid(scene_->review_pid, &st, WNOHANG) != 0)
                      scene_->review_pid = 0;
              }
              if (scene_->review_pid > 0 && (scene_->review_folder != folder || scene_->review_port != port)) {
                  ::kill(scene_->review_pid, SIGTERM);
                  int st = 0;
                  while (::waitpid(scene_->review_pid, &st, 0) < 0 && errno == EINTR) {
                  }
                  scene_->review_pid = 0;
              }
              if (scene_->review_pid == 0) {
                  const std::string py = scene_python(), p = std::to_string(port);
                  std::vector<std::string> argv = {py, script, "review", folder, "--port", p, "--host", "127.0.0.1"};
                  std::vector<char*> av;
                  for (const auto& x : argv)
                      av.push_back(const_cast<char*>(x.c_str()));
                  av.push_back(nullptr);
                  posix_spawn_file_actions_t fa;
                  posix_spawn_file_actions_init(&fa);
                  posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
                  posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
                  posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
                  pid_t pid = 0;
                  const int rc = posix_spawnp(&pid, av[0], &fa, nullptr, av.data(), environ);
                  posix_spawn_file_actions_destroy(&fa);
                  if (rc != 0)
                      return Res::fail("couldn't start " + py);
                  scene_->review_pid = pid;
                  scene_->review_port = port;
                  scene_->review_folder = folder;
              }
              json::Value o = json::Value::object();
              o["url"] = "http://127.0.0.1:" + std::to_string(port) + "/";
              o["folder"] = folder;
              return Res::done(std::move(o));
          });

    A.add({"review.import",
           "Bring a render's review notes into Star Edit as markers, one per open note (\"[note timing] cut earlier\"), "
           "at the note's time plus an offset (where the render starts on the timeline). Notes already there as "
           "markers aren't added twice, and a marker already at that moment is kept (the note goes a microsecond "
           "later). One undo step per marker.",
           Risk::Change,
           {P("notes", "string", "the notes file (NAME.review.json), or the render it sits next to", true),
            P("offset_us", "integer", "where the render starts on the timeline, microseconds; 0 when left out"),
            P("done", "boolean", "bring resolved notes too")}},
          [this](const json::Value& a) {
              std::string path = a["notes"].str();
              std::error_code ec;
              if (!fs::is_regular_file(path, ec) && fs::is_regular_file(path + ".review.json", ec))
                  path += ".review.json";
              std::ifstream f(path);
              if (!f)
                  return Res::fail("no notes file " + path);
              std::stringstream ss;
              ss << f.rdbuf();
              const auto doc = json::parse(ss.str());
              if (!doc || !doc->is_object() || (*doc)["format"].str() != "playplay-review/1")
                  return Res::fail(path + " isn't a review notes file");
              const auto offset = a["offset_us"].as_int(0);
              const bool all = a["done"].as_bool();
              int added = 0, skipped = 0;
              for (const auto& n : (*doc)["notes"].items()) {
                  if (!all && n["done"].as_bool())
                      continue;
                  const double t = n["t"].as_number();
                  if (t < 0)
                      continue;
                  std::string text = n["text"].str();
                  std::replace(text.begin(), text.end(), '\n', ' ');
                  if (text.size() > 120)
                      text = text.substr(0, 117) + "...";
                  const std::string cat = n["cat"].str().empty() ? std::string("other") : n["cat"].str();
                  const std::string label = "[note " + cat + "] " + text;
                  auto at = std::max<std::int64_t>(0, offset + std::int64_t(t * 1e6 + 0.5));
                  // A marker is one per time: an operator's own marker (or another note) at the same moment
                  // stays, and this note goes a microsecond later.
                  bool there = false, taken = true;
                  while (taken && !there) {
                      taken = false;
                      for (const auto& m : se_->editor.project().markers)
                          if (m.at == at) {
                              there = m.label == label;
                              taken = !there;
                          }
                      if (taken)
                          ++at;
                  }
                  if (there) {
                      ++skipped;
                      continue;
                  }
                  se_->editor.add_marker(at, label);
                  ++added;
              }
              se_->status = "Added " + std::to_string(added) + " review note" + (added == 1 ? "" : "s") + " as markers";
              json::Value o = json::Value::object();
              o["added"] = std::int64_t(added);
              o["already_there"] = std::int64_t(skipped);
              return Res::done(std::move(o));
          });
}

} // namespace playplay::console
